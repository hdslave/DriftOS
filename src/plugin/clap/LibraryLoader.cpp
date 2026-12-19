#include "plugin/clap/LibraryLoader.h"

#include "base/Log.h"
#include "base/os/File.h"
#include "base/os/Memory.h"
#include "base/threads/Spawn.h"
#include "base/threads/ThreadMap.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>

namespace plugin::clap
{
namespace
{
constexpr const char* kTag = "clap-load";

std::int64_t nowNs() noexcept
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::uint32_t msSince(std::int64_t startNs) noexcept
{
    return static_cast<std::uint32_t>(std::max<std::int64_t>(0, nowNs() - startNs) / 1'000'000);
}
} // namespace

std::uint32_t LibraryLoader::plannedMs(const Pace& pace, std::uint64_t bytes) noexcept
{
    if (pace.bytesPerSecond == 0 || bytes == 0)
        return 0;
    const std::uint64_t ms = (bytes * 1000u + pace.bytesPerSecond - 1) / pace.bytesPerSecond;
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(ms, pace.maxMs));
}

LibraryLoader::LibraryLoader(DsoRegistry& registry, Pace pace, const base::threads::ThreadMap* threads)
    : registry_(registry), pace_(pace), map_(threads != nullptr ? *threads : base::threads::ThreadMap {}), openAs_(map_)
{
    using base::threads::Role;
    // As Bootstrap: the message thread takes the Ui role where that role is pinned to cores, else keeps the defaults.
    openAs_[Role::Worker] = map_[Role::Ui].cores != 0 ? map_[Role::Ui] : base::threads::RoleSpec {};
    auto t = base::threads::spawn(map_, Role::Worker, [this] { run(); }, "plugin_load");
    if (t)
        thread_ = std::move(t.value());
    else
        APP_LOG_WARN(kTag, "no loader thread (%s): binaries open when their plug-in is created",
                     t.error().message.c_str());
}

LibraryLoader::~LibraryLoader()
{
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    thread_.join();
}

LibraryLoader::State LibraryLoader::request(const std::string& path, bool urgent)
{
    std::lock_guard lock(mutex_);
    auto& e = entries_[path];
    if (urgent && e.state == State::Queued)
        if (const auto it = std::find(queue_.begin(), queue_.end(), path); it != queue_.begin() && it != queue_.end())
        {
            queue_.erase(it); // its scene plays now: next
            queue_.push_front(path);
        }
    if (e.state != State::Unknown)
        return e.state;
    if (registry_.holds(path) || ! thread_.joinable())
    {
        // Already loaded (another path to it, or created before), or no thread to load it: nothing to wait for.
        e.state = State::Ready;
        return e.state;
    }
    e.state = State::Queued;
    if (urgent)
        queue_.push_front(path);
    else
        queue_.push_back(path);
    wake_.notify_all();
    return e.state;
}

LibraryLoader::State LibraryLoader::state(const std::string& path) const
{
    std::lock_guard lock(mutex_);
    const auto it = entries_.find(path);
    return it != entries_.end() ? it->second.state : State::Unknown;
}

std::optional<LibraryLoader::Load> LibraryLoader::load(const std::string& path) const
{
    std::lock_guard lock(mutex_);
    const auto it = entries_.find(path);
    return it != entries_.end() ? it->second.load : std::nullopt;
}

bool LibraryLoader::waitUntilNs(std::int64_t deadline)
{
    std::unique_lock lock(mutex_);
    const auto at = std::chrono::steady_clock::time_point(std::chrono::nanoseconds(deadline));
    wake_.wait_until(lock, at, [this] { return stop_; });
    return ! stop_;
}

void LibraryLoader::run()
{
    for (;;)
    {
        std::string path;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stop_ || ! queue_.empty(); });
            if (stop_)
                return;
            path = std::move(queue_.front());
            queue_.pop_front();
            entries_[path].state = State::Loading;
        }
        Load load;
        const State done = loadOne(path, load);
        {
            std::lock_guard lock(mutex_);
            auto& e = entries_[path];
            e.state = done;
            e.load = load;
        }
    }
}

LibraryLoader::State LibraryLoader::loadOne(const std::string& path, Load& out)
{
    if (registry_.holds(path, true))
        return State::Ready; // opened meanwhile (request() does not wait for the registry to say so)
    // 1. Read through, at the pace.
    const std::int64_t start = nowNs();
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    out.plannedMs = plannedMs(pace_, ec ? 0 : static_cast<std::uint64_t>(size));
    bool stopped = false;
    const auto read = base::os::readThrough(path, pace_.readChunkBytes, [&](std::uint64_t done, std::uint64_t total) {
        // Piece k of the file is read by (k / n) of the planned time: early pieces wait, a slow medium never does.
        const auto due = start + static_cast<std::int64_t>(static_cast<double>(out.plannedMs) * 1e6 *
                                                           static_cast<double>(done) / static_cast<double>(total));
        if (! waitUntilNs(due))
            stopped = true;
        return ! stopped;
    });
    if (stopped)
        return State::Failed; // the app is closing: nothing waits for it
    out.bytes = read ? read.value() : 0;
    out.readMs = msSince(start);

    // 2. Open and initialise (the file is in the page cache now; a missing or broken one fails here as it would on
    // the message thread, and the registry remembers why).
    const std::int64_t opening = nowNs();
    (void) base::threads::adopt(openAs_, base::threads::Role::Worker); // (where the system lets it)
    auto dso = registry_.acquire(path, DsoRegistry::LockMode::Later);
    (void) base::threads::adopt(map_, base::threads::Role::Worker);
    out.openMs = msSince(opening);
    if (! dso)
    {
        APP_LOG_WARN(kTag, "%s: %s", path.c_str(), dso.error().message.c_str());
        return State::Failed;
    }

    // 3. Lock its segments in pieces.
    const std::int64_t locking = nowNs();
    bool complete = true;
    int firstError = 0;
    if (base::os::currentMemoryLocked())
    {
        const auto segments = base::os::moduleSegments(&dso.value()->entry());
        complete = ! segments.empty();
        for (const auto& seg : segments)
        {
            const auto* first = static_cast<const std::byte*>(seg.address);
            const std::size_t piece = pace_.lockChunkBytes != 0 ? pace_.lockChunkBytes : seg.bytes;
            for (std::size_t at = 0; at < seg.bytes; at += piece)
            {
                const auto gapNs = static_cast<std::int64_t>(pace_.lockGapMs) * 1'000'000;
                if (out.lockPieces > 0 && ! waitUntilNs(nowNs() + gapNs))
                    return State::Failed; // closing (its lock stays pending: a later acquire would finish it)
                const std::size_t len = std::min(piece, seg.bytes - at);
                ++out.lockPieces;
                if (base::os::lockMemory(first + at, len))
                    out.lockedBytes += len;
                else
                {
                    if (firstError == 0)
                        firstError = errno;
                    out.refusedBytes += len;
                    complete = false;
                }
            }
        }
        // A piece the kernel refused stays pending: the next acquire(…, Now) tries the whole binary again and logs it.
        if (complete)
            registry_.lockDone(*dso.value());
    }
    else
        registry_.lockDone(*dso.value());
    out.lockMs = msSince(locking);
    if (complete)
        APP_LOG_INFO(kTag, "%s: read %llu KiB in %u ms (paced for %u ms), opened in %u ms, locked %zu KiB in %d pieces "
                           "in %u ms",
                     path.c_str(), static_cast<unsigned long long>(out.bytes / 1024), out.readMs, out.plannedMs,
                     out.openMs, out.lockedBytes / 1024, out.lockPieces, out.lockMs);
    else
        APP_LOG_WARN(kTag, "%s: locked %zu KiB, %zu KiB refused (%s)", path.c_str(), out.lockedBytes / 1024,
                     out.refusedBytes / 1024, firstError != 0 ? std::strerror(firstError) : "could not list segments");
    return State::Ready;
}
} // namespace plugin::clap
