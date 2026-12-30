// Keeping real-time memory resident: no page fault may happen on the audio path.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace base::os
{
// Locks all current and future pages (mlockall). False when refused (RLIMIT_MEMLOCK); then lock() the arenas.
bool lockAllMemory() noexcept;
// Locks current pages only (mlockall(MCL_CURRENT)), avoiding MCL_FUTURE conflicts with DMA/GPU mmap drivers.
bool lockCurrentMemory() noexcept;
// True once lockCurrentMemory() has succeeded (so dynamically opened plug-ins need explicit segment locking).
bool currentMemoryLocked() noexcept;
// For tests: makes currentMemoryLocked() report `locked` without locking anything, so the plug-in loaders' segment
// locking can be checked in a process that may not lock all its memory (sanitizers, no CAP_IPC_LOCK).
void assumeCurrentMemoryLocked(bool locked) noexcept;
bool lockMemory(const void* address, std::size_t bytes) noexcept;
// What lockModuleMemory() did: the bytes of the object's segments it locked and those the kernel refused (each segment
// counted in whole pages), and the first refusal's errno. True when the object was found and nothing was refused.
struct ModuleLock
{
    std::size_t lockedBytes = 0, refusedBytes = 0;
    int error = 0;
    bool found = false;
    explicit operator bool() const noexcept { return found && refusedBytes == 0; }
};
// Locks every PT_LOAD segment of the loaded shared object that owns `symbol` (without enabling MCL_FUTURE).
ModuleLock lockModuleMemory(const void* symbol) noexcept;
// The PT_LOAD segments of the loaded shared object that owns `symbol`, each widened to whole pages, in program-header
// order (what lockModuleMemory() locks). Empty when no loaded object owns it. For locking a library in pieces.
struct MemoryRange
{
    const void* address = nullptr;
    std::size_t bytes = 0;
};
std::vector<MemoryRange> moduleSegments(const void* symbol);
// Touches every page of [address, address + bytes) so it is mapped now.
void prefault(void* address, std::size_t bytes) noexcept;
// Touches `bytes` of the calling thread's stack (call at thread start).
void prefaultStack(std::size_t bytes) noexcept;
std::size_t pageSize() noexcept;
// The memory this system has (Linux: MemTotal, without what the kernel keeps for itself). 0 when it does not tell.
std::uint64_t totalMemory() noexcept;
// The memory that programs can still get without swapping, as far as the kernel tells: what is free, and the pages of
// files that it can drop. 0 when it does not tell. For work that takes a lot at once and can be refused with a message:
// Linux grants an allocation it cannot back and ends the program when the pages are used.
std::uint64_t availableMemory() noexcept;
// The same from the text of a /proc/meminfo: its MemAvailable, or from a kernel before 3.14 (the SP-16's is 3.0) what is
// free and the pages of files.
std::uint64_t availableIn(std::string_view meminfo) noexcept;
// For tests: what availableMemory() tells from now on (0 = the kernel's again).
void assumeAvailableMemory(std::uint64_t bytes) noexcept;
// The calling thread's page faults since it started (getrusage RUSAGE_THREAD): minor = mapped without reading storage,
// major = read from storage. -1 each when unavailable. A system call: for diagnostics on a real-time thread.
struct PageFaults
{
    std::int64_t minor = -1, major = -1;
};
PageFaults threadPageFaults() noexcept;
} // namespace base::os
