#include "base/os/Memory.h"

#include "base/os/PagedFile.h"

#include <algorithm>
#include <alloca.h>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>
#if defined(__linux__)
 #include <dlfcn.h>
 #include <link.h>
#endif

namespace base::os
{
namespace
{
std::atomic<bool> gCurrentLocked {false};
std::atomic<std::uint64_t> gAssumedAvailable {0};

// mlockall(MCL_CURRENT) reads every mapped file whole, and the samples that play from their files are there to keep them out
// of memory. With one open, each other mapping is locked by itself. What cannot be locked (a device's) is passed over, as
// mlockall does.
bool lockAllButPagedFiles() noexcept
{
    std::FILE* maps = std::fopen("/proc/self/maps", "r");
    if (maps == nullptr)
        return ::mlockall(MCL_CURRENT) == 0;
    struct Range
    {
        std::uintptr_t begin, end;
    };
    static std::array<Range, 4096> ranges; // the list is read whole first: locking changes it
    static std::mutex mutex;
    const std::lock_guard lock(mutex);
    std::size_t count = 0;
    bool paged = false;
    char line[512];
    while (std::fgets(line, sizeof line, maps) != nullptr)
    {
        unsigned long long begin = 0, end = 0;
        char access[5] {};
        if (std::sscanf(line, "%llx-%llx %4s", &begin, &end, access) != 3)
            continue; // the rest of a long name
        if (PagedFile::contains(static_cast<std::uintptr_t>(begin)))
            paged = true;
        else if (access[0] == 'r' && count < ranges.size())
            ranges[count++] = {static_cast<std::uintptr_t>(begin), static_cast<std::uintptr_t>(end)};
    }
    std::fclose(maps);
    if (! paged)
        return ::mlockall(MCL_CURRENT) == 0;
    std::size_t locked = 0;
    for (std::size_t i = 0; i < count; ++i)
        locked += ::mlock(reinterpret_cast<const void*>(ranges[i].begin), ranges[i].end - ranges[i].begin) == 0;
    return locked != 0;
}
} // namespace

std::uint64_t totalMemory() noexcept
{
    static const std::uint64_t bytes = [] {
        const long pages = ::sysconf(_SC_PHYS_PAGES);
        return pages > 0 ? static_cast<std::uint64_t>(pages) * pageSize() : std::uint64_t {0};
    }();
    return bytes;
}

std::uint64_t availableIn(std::string_view meminfo) noexcept
{
    std::uint64_t left = 0; // kB
    while (! meminfo.empty())
    {
        const auto end = meminfo.find('\n');
        const auto line = meminfo.substr(0, end);
        meminfo.remove_prefix(end == std::string_view::npos ? meminfo.size() : end + 1);
        const auto colon = line.find(':');
        const auto name = line.substr(0, colon);
        const bool all = name == "MemAvailable"; // since Linux 3.14: the kernel's own answer
        // Before that, what is free and the files' pages. Locked pages and memory files are in neither list.
        if (! all && name != "MemFree" && name != "Active(file)" && name != "Inactive(file)")
            continue;
        std::uint64_t kib = 0;
        for (const char c : line.substr(std::min(line.size(), colon)))
            if (c >= '0' && c <= '9')
                kib = kib * 10 + static_cast<std::uint64_t>(c - '0');
        if (all && kib != 0)
            return kib * 1024;
        left += kib;
    }
    return left * 1024;
}

void assumeAvailableMemory(std::uint64_t bytes) noexcept { gAssumedAvailable = bytes; }

std::uint64_t availableMemory() noexcept
{
    if (const auto assumed = gAssumedAvailable.load(); assumed != 0)
        return assumed;
    // The kernel makes the text anew for a read and gives it whole to one that has the room (about 1.5 KB).
    const int fd = ::open("/proc/meminfo", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    char text[4096];
    const auto got = ::read(fd, text, sizeof text);
    ::close(fd);
    return got > 0 ? availableIn({text, static_cast<std::size_t>(got)}) : 0;
}

std::size_t pageSize() noexcept
{
    static const std::size_t size = [] {
        const long p = ::sysconf(_SC_PAGESIZE);
        return p > 0 ? static_cast<std::size_t>(p) : std::size_t {4096};
    }();
    return size;
}

bool lockAllMemory() noexcept { return ::mlockall(MCL_CURRENT | MCL_FUTURE) == 0; }

bool lockCurrentMemory() noexcept
{
    if (! lockAllButPagedFiles())
        return false;
    gCurrentLocked.store(true, std::memory_order_release);
    return true;
}

bool currentMemoryLocked() noexcept { return gCurrentLocked.load(std::memory_order_acquire); }

void assumeCurrentMemoryLocked(bool locked) noexcept { gCurrentLocked.store(locked, std::memory_order_release); }

bool lockMemory(const void* address, std::size_t bytes) noexcept { return ::mlock(address, bytes) == 0; }

ModuleLock lockModuleMemory(const void* symbol) noexcept
{
    ModuleLock result;
#if defined(__linux__)
    if (symbol == nullptr)
        return result;
    Dl_info info {};
    if (::dladdr(symbol, &info) == 0 || info.dli_fbase == nullptr)
        return result;
    struct Match
    {
        ElfW(Addr) base;
        std::size_t page;
        ModuleLock* result;
    };
    Match m {reinterpret_cast<ElfW(Addr)>(info.dli_fbase), pageSize(), &result};
    ::dl_iterate_phdr(
        [](struct dl_phdr_info* ph, std::size_t, void* data) -> int {
            auto* state = static_cast<Match*>(data);
            if (ph->dlpi_addr != state->base)
                return 0;
            state->result->found = true;
            for (ElfW(Half) i = 0; i < ph->dlpi_phnum; ++i)
            {
                const ElfW(Phdr)& seg = ph->dlpi_phdr[i];
                if (seg.p_type != PT_LOAD || seg.p_memsz == 0)
                    continue;
                const std::uintptr_t start = static_cast<std::uintptr_t>(ph->dlpi_addr + seg.p_vaddr);
                const std::uintptr_t aligned = start & ~(state->page - 1);
                const std::size_t len = static_cast<std::size_t>(start - aligned) + static_cast<std::size_t>(seg.p_memsz);
                const std::size_t pages = (len + state->page - 1) / state->page * state->page;
                if (::mlock(reinterpret_cast<const void*>(aligned), len) == 0)
                    state->result->lockedBytes += pages;
                else
                {
                    if (state->result->error == 0)
                        state->result->error = errno;
                    state->result->refusedBytes += pages;
                }
            }
            return 1;
        },
        &m);
#else
    (void) symbol;
#endif
    return result;
}

std::vector<MemoryRange> moduleSegments(const void* symbol)
{
    std::vector<MemoryRange> out;
#if defined(__linux__)
    Dl_info info {};
    if (symbol == nullptr || ::dladdr(symbol, &info) == 0 || info.dli_fbase == nullptr)
        return out;
    // Collected without allocating: the callback runs under the dynamic loader's lock, from C.
    struct Match
    {
        ElfW(Addr) base;
        std::size_t page;
        std::array<MemoryRange, 16> found;
        std::size_t count;
    };
    Match m {reinterpret_cast<ElfW(Addr)>(info.dli_fbase), pageSize(), {}, 0};
    ::dl_iterate_phdr(
        [](struct dl_phdr_info* ph, std::size_t, void* data) -> int {
            auto* state = static_cast<Match*>(data);
            if (ph->dlpi_addr != state->base)
                return 0;
            for (ElfW(Half) i = 0; i < ph->dlpi_phnum; ++i)
            {
                const ElfW(Phdr)& seg = ph->dlpi_phdr[i];
                if (seg.p_type != PT_LOAD || seg.p_memsz == 0)
                    continue;
                if (state->count == state->found.size())
                {
                    state->count = 0; // let the caller fall back to locking every segment
                    return 1;
                }
                // The same widening as lockModuleMemory(): from the segment's page to the end of its last page.
                const std::uintptr_t start = static_cast<std::uintptr_t>(ph->dlpi_addr + seg.p_vaddr);
                const std::uintptr_t aligned = start & ~(state->page - 1);
                const std::size_t len =
                    static_cast<std::size_t>(start - aligned) + static_cast<std::size_t>(seg.p_memsz);
                const std::size_t pages = (len + state->page - 1) / state->page * state->page;
                state->found[state->count++] = {reinterpret_cast<const void*>(aligned), pages};
            }
            return 1;
        },
        &m);
    out.assign(m.found.begin(), m.found.begin() + static_cast<std::ptrdiff_t>(m.count));
#else
    (void) symbol;
#endif
    return out;
}

void prefault(void* address, std::size_t bytes) noexcept
{
    auto* p = static_cast<volatile unsigned char*>(address);
    const std::size_t step = pageSize();
    for (std::size_t i = 0; i < bytes; i += step)
        p[i] = p[i];
    if (bytes > 0)
        p[bytes - 1] = p[bytes - 1];
}

PageFaults threadPageFaults() noexcept
{
#if defined(RUSAGE_THREAD) || defined(__linux__)
 #if defined(RUSAGE_THREAD)
    constexpr int who = RUSAGE_THREAD;
 #else
    constexpr int who = 1; // Linux's RUSAGE_THREAD (2.6.26), for C library headers that lack the name
 #endif
    struct rusage usage {};
    if (::getrusage(who, &usage) != 0)
        return {};
    return {static_cast<std::int64_t>(usage.ru_minflt), static_cast<std::int64_t>(usage.ru_majflt)};
#else
    return {}; // no per-thread reading on this system
#endif
}

void prefaultStack(std::size_t bytes) noexcept
{
    auto* p = static_cast<unsigned char*>(alloca(bytes));
    std::memset(p, 0, bytes);
    __asm__ volatile("" : : "r"(p) : "memory"); // keep the stores
}
} // namespace base::os
