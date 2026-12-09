// Keeping real-time memory resident: no page fault may happen on the audio path.
#pragma once

#include <cstddef>
#include <cstdint>

namespace base::os
{
// Locks all current and future pages (mlockall). False when refused (RLIMIT_MEMLOCK); then lock() the arenas.
bool lockAllMemory() noexcept;
// Locks current pages only (mlockall(MCL_CURRENT)), avoiding MCL_FUTURE conflicts with DMA/GPU mmap drivers.
bool lockCurrentMemory() noexcept;
// True once lockCurrentMemory() has succeeded (so dynamically opened plug-ins need explicit segment locking).
bool currentMemoryLocked() noexcept;
bool lockMemory(const void* address, std::size_t bytes) noexcept;
// Locks every PT_LOAD segment of the loaded shared object that owns `symbol` (without enabling MCL_FUTURE).
bool lockModuleMemory(const void* symbol) noexcept;
// Touches every page of [address, address + bytes) so it is mapped now.
void prefault(void* address, std::size_t bytes) noexcept;
// Touches `bytes` of the calling thread's stack (call at thread start).
void prefaultStack(std::size_t bytes) noexcept;
std::size_t pageSize() noexcept;
// The calling thread's page faults since it started (getrusage RUSAGE_THREAD): minor = mapped without reading storage,
// major = read from storage. -1 each when unavailable. A system call: for diagnostics on a real-time thread.
struct PageFaults
{
    std::int64_t minor = -1, major = -1;
};
PageFaults threadPageFaults() noexcept;
} // namespace base::os
