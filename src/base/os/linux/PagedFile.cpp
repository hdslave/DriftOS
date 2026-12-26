#include "base/os/PagedFile.h"

#include "base/os/File.h"
#include "base/os/Memory.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace base::os
{
namespace
{
// What the SIGBUS handler looks up: only atomics, as it may run on any thread at any time.
struct Slot
{
    std::atomic<std::uintptr_t> begin {0}, end {0}; // end 0: free
    std::atomic<bool> failed {false};
    std::atomic<std::uintptr_t> last {0}; // the page replaced last, and how often in a row
    std::atomic<int> again {0};
};
constexpr int kMostAgain = 64; // threads that meet the same page at once, with room to spare
std::array<Slot, 512> slots; // lint-ok: more files than a project has tracks with samples of their own
std::mutex slotsMutex;       // taking and giving back a slot
struct sigaction before {};

// A page of a paged file that the storage does not give any more becomes a page of zeros, and the read goes on. Any other
// bus error goes to the handler from before: the instruction runs again and meets it. So does one that the zeros do not
// end (qemu-arm tells a wrong address): the program must not stand still in here.
void onBusError(int, siginfo_t* info, void*) noexcept
{
    const int saved = errno;
    const auto at = reinterpret_cast<std::uintptr_t>(info->si_addr);
    for (auto& slot : slots)
    {
        const auto end = slot.end.load(std::memory_order_acquire);
        if (info->si_code != BUS_ADRERR || end == 0 || at < slot.begin.load(std::memory_order_relaxed) || at >= end)
            continue;
        const auto page = pageSize();
        const auto first = at & ~(page - 1);
        if (slot.last.exchange(first, std::memory_order_relaxed) != first)
            slot.again.store(0, std::memory_order_relaxed);
        else if (slot.again.fetch_add(1, std::memory_order_relaxed) >= kMostAgain)
            break;
        if (::mmap(reinterpret_cast<void*>(first), page, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED)
            break;
        slot.failed.store(true, std::memory_order_release);
        errno = saved;
        return;
    }
    ::sigaction(SIGBUS, &before, nullptr);
    errno = saved;
}

void installHandler() noexcept
{
    static std::once_flag once;
    std::call_once(once, [] {
        (void) pageSize(); // known before the handler needs it
        struct sigaction action {};
        action.sa_sigaction = &onBusError;
        sigemptyset(&action.sa_mask);
        action.sa_flags = SA_SIGINFO | SA_RESTART;
        ::sigaction(SIGBUS, &action, &before);
    });
}

struct Pages
{
    std::byte* first;
    std::size_t bytes;
};
Pages pagesOf(void* data, std::size_t size, std::size_t offset, std::size_t bytes) noexcept
{
    const auto page = pageSize();
    offset = std::min(offset, size);
    const auto from = offset & ~(page - 1);
    return {static_cast<std::byte*>(data) + from, std::min(bytes, size - offset) + (offset - from)};
}
} // namespace

std::uint64_t PagedFile::openBytes() noexcept
{
    std::uint64_t sum = 0;
    for (const auto& s : slots)
        if (const auto end = s.end.load(std::memory_order_acquire); end != 0)
            sum += end - s.begin.load(std::memory_order_relaxed);
    return sum;
}

Result<PagedFile> PagedFile::open(const std::string& path, std::uint64_t mostTogether)
{
    const auto refused = [&path](int error) {
        return Error {"Could not read a file", path + ": " + std::strerror(error), error};
    };
    const int fd = ::open64(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return refused(errno);
    struct stat64 st {};
    if (::fstat64(fd, &st) != 0 || st.st_size <= 0 || static_cast<std::uint64_t>(st.st_size) > SIZE_MAX / 4)
    {
        const int error = errno != 0 ? errno : EINVAL;
        ::close(fd);
        return refused(error);
    }
    installHandler();
    PagedFile file;
    {
        const std::lock_guard lock(slotsMutex);
        if (static_cast<std::uint64_t>(st.st_size) + openBytes() > mostTogether)
        {
            ::close(fd);
            return refused(ENOMEM);
        }
        const auto free = std::find_if(slots.begin(), slots.end(), [](const Slot& s) { return s.end.load() == 0; });
        if (free == slots.end())
        {
            ::close(fd);
            return refused(EMFILE);
        }
        file.size_ = static_cast<std::size_t>(st.st_size);
        void* data = ::mmap(nullptr, file.size_, PROT_READ, MAP_SHARED, fd, 0);
        const int error = errno;
        ::close(fd); // the mapping keeps the file
        if (data == MAP_FAILED)
            return refused(error);
        file.data_ = data;
        file.slot_ = static_cast<int>(free - slots.begin());
        free->failed.store(false);
        free->last.store(0);
        free->begin.store(reinterpret_cast<std::uintptr_t>(data));
        free->end.store(reinterpret_cast<std::uintptr_t>(data) + file.size_, std::memory_order_release);
    }
    return file;
}

PagedFile::~PagedFile()
{
    if (data_ == nullptr)
        return;
    const std::lock_guard lock(slotsMutex);
    ::munmap(data_, size_);
    slots[static_cast<std::size_t>(slot_)].end.store(0, std::memory_order_release);
}

PagedFile::PagedFile(PagedFile&& other) noexcept
    : data_(std::exchange(other.data_, nullptr)), size_(std::exchange(other.size_, 0)), slot_(std::exchange(other.slot_, -1))
{
}

PagedFile& PagedFile::operator= (PagedFile&& other) noexcept
{
    std::swap(data_, other.data_);
    std::swap(size_, other.size_);
    std::swap(slot_, other.slot_);
    return *this;
}

bool PagedFile::hold(std::size_t offset, std::size_t size, bool lock) const noexcept
{
    if (data_ == nullptr || offset >= size_ || size == 0)
        return false;
    const auto pages = pagesOf(data_, size_, offset, size);
    if (lock && ::mlock(pages.first, pages.bytes) == 0)
        return true;
    // Not allowed, lock == false, or not readable: reading tells which.
    const auto page = pageSize();
    for (std::size_t at = 0; at < pages.bytes; at += page)
        (void) *static_cast<const volatile std::byte*>(pages.first + at);
    return ! failed();
}

void PagedFile::letGo(std::size_t offset, std::size_t size) const noexcept
{
    if (data_ == nullptr || offset >= size_ || size == 0)
        return;
    const auto pages = pagesOf(data_, size_, offset, size);
    (void) ::munlock(pages.first, pages.bytes);
    (void) ::madvise(pages.first, pages.bytes, MADV_DONTNEED);
}

void PagedFile::adviseDontNeed(std::size_t offset, std::size_t size) const noexcept
{
    if (data_ == nullptr || offset >= size_ || size == 0)
        return;
    const auto pages = pagesOf(data_, size_, offset, size);
    (void) ::madvise(pages.first, pages.bytes, MADV_DONTNEED);
}

bool PagedFile::failed() const noexcept
{
    return slot_ >= 0 && slots[static_cast<std::size_t>(slot_)].failed.load(std::memory_order_acquire);
}

bool PagedFile::contains(std::uintptr_t address) noexcept
{
    return std::any_of(slots.begin(), slots.end(), [address](const Slot& s) {
        const auto end = s.end.load(std::memory_order_acquire);
        return end != 0 && address >= s.begin.load(std::memory_order_relaxed) && address < end;
    });
}
} // namespace base::os
