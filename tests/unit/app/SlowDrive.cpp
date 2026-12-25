// The test program's own versions of the calls come before the C library's (SlowDrive.h).
#include "unit/app/SlowDrive.h"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

#if defined(__linux__)
 #include <cstdio>
 #include <dlfcn.h>
 #include <fcntl.h>
 #include <unistd.h>
#endif

namespace slowdrive
{
namespace
{
struct State
{
    std::mutex mutex;
    std::condition_variable changed;
    std::optional<std::thread::id> own;
    std::optional<What> held;
    int waiting = 0, ownCalls = 0;
};
State& state()
{
    static auto* const s = new State; // threads may outlive static objects
    return *s;
}

[[maybe_unused]] void arrive(bool sync)
{
    auto& s = state();
    std::unique_lock lock(s.mutex);
    if (! s.own)
        return;
    if (*s.own == std::this_thread::get_id())
    {
        ++s.ownCalls;
        return;
    }
    const auto free = [&] { return ! s.held || (*s.held == What::Syncs && ! sync); };
    ++s.waiting;
    s.changed.wait_for(lock, std::chrono::seconds(60), free); // a test that fails ends all the same
    --s.waiting;
}
} // namespace

Hold::Hold(What what)
{
    auto& s = state();
    const std::lock_guard lock(s.mutex);
    s.own = std::this_thread::get_id();
    s.held = what;
    s.ownCalls = 0;
}

void Hold::release()
{
    auto& s = state();
    {
        const std::lock_guard lock(s.mutex);
        s.held.reset();
    }
    s.changed.notify_all();
}

Hold::~Hold()
{
    release();
    const std::lock_guard lock(state().mutex);
    state().own.reset();
}

int Hold::waiting()
{
    const std::lock_guard lock(state().mutex);
    return state().waiting;
}

int Hold::ownCalls()
{
    const std::lock_guard lock(state().mutex);
    return state().ownCalls;
}

bool Hold::works() noexcept
{
#if defined(__linux__)
    return true;
#else
    return false;
#endif
}
} // namespace slowdrive

#if defined(__linux__)
namespace
{
template <typename F> F* next(F*, const char* name)
{
    return reinterpret_cast<F*>(::dlsym(RTLD_NEXT, name));
}
} // namespace

extern "C"
{
ssize_t pwrite64(int fd, const void* data, size_t bytes, off64_t offset)
{
    static auto* const real = next(&pwrite64, "pwrite64");
    slowdrive::arrive(false);
    return real(fd, data, bytes, offset);
}
int sync_file_range(int fd, off64_t offset, off64_t bytes, unsigned flags)
{
    static auto* const real = next(&sync_file_range, "sync_file_range");
    slowdrive::arrive(false);
    return real(fd, offset, bytes, flags);
}
int fdatasync(int fd)
{
    static auto* const real = next(&fdatasync, "fdatasync");
    slowdrive::arrive(true);
    return real(fd);
}
int fsync(int fd)
{
    static auto* const real = next(&fsync, "fsync");
    slowdrive::arrive(true);
    return real(fd);
}
int rename(const char* from, const char* to) noexcept
{
    static auto* const real = next(&rename, "rename");
    slowdrive::arrive(true);
    return real(from, to);
}
}
#endif
