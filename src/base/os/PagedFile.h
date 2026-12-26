// A whole file used as memory while only the parts that hold() asked for are in memory for certain. The rest is read when
// it is used and dropped when the kernel needs the room, so the length of the file takes no memory. A real-time thread may
// read held parts only: anything else waits for the storage. A file that can no longer be read (its stick was pulled
// out) reads as zeros instead of ending the program with SIGBUS, and says so in failed().
#pragma once

#include "base/Result.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace base::os
{
class PagedFile
{
public:
    PagedFile() noexcept = default;
    ~PagedFile();
    PagedFile(PagedFile&& other) noexcept;
    PagedFile& operator= (PagedFile&& other) noexcept;
    PagedFile(const PagedFile&) = delete;
    PagedFile& operator= (const PagedFile&) = delete;

    // Refused with the code ENOMEM when all open files together would be longer than `mostTogether`: their length takes no
    // memory, but it takes addresses, and a 32-bit program has few.
    static Result<PagedFile> open(const std::string& path, std::uint64_t mostTogether = UINT64_MAX);
    static std::uint64_t openBytes() noexcept; // the length of all open files together
    std::span<const std::byte> bytes() const noexcept { return {static_cast<const std::byte*>(data_), size_}; }

    // Reads the pages of this range and keeps them in memory (where the system allows no locking: only reads them).
    // With lock = false, touches pages without mlock. False when the storage could not give them. Waits for storage.
    bool hold(std::size_t offset, std::size_t size, bool lock = true) const noexcept;
    void letGo(std::size_t offset, std::size_t size) const noexcept;
    // Advises the kernel that unheld pages in this range can be dropped from page cache immediately.
    void adviseDontNeed(std::size_t offset, std::size_t size) const noexcept;
    bool failed() const noexcept;

    // Whether this address is in a file that is open now: lockCurrentMemory() leaves those out, or it would read them whole.
    static bool contains(std::uintptr_t address) noexcept;

private:
    void* data_ = nullptr;
    std::size_t size_ = 0;
    int slot_ = -1; // its entry for the SIGBUS handler
};
} // namespace base::os
