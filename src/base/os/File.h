// File primitives that std::filesystem does not give: durability (sync a file or a directory entry), atomic
// replacement, free space, read-only mapping, a folder lock. services/store/AtomicWriter builds crash-safe saves on
// these.
#pragma once

#include "base/Result.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace base::os
{
// Why a disk refused, from an Error's code, in the user's words ("the disk is read-only"), else in the system's.
// `disk` names the one written to. A read or write error leaves it out: it can be the disk that was copied from.
std::string systemReason(int code, std::string_view disk = "the disk");
// Writes `bytes` to `path` (created or truncated) and syncs its data to the medium before returning.
Result<void> writeFileSynced(const std::string& path, std::span<const std::byte> bytes);
// The same for a file that is there, when neither it nor `bytes` is empty or longer than a sector of 512: they are replaced
// where they are, so that only they go to the medium, and on FAT the file keeps its cluster. A cut leaves the old bytes or
// the new ones, and the old length or the new one: with the old one, zeros can follow the new bytes. False: not such a file.
Result<bool> overwriteFileSynced(const std::string& path, std::span<const std::byte> bytes);
Result<std::vector<std::byte>> readFile(const std::string& path, std::size_t maxBytes = SIZE_MAX);
// Copies `from` into `to` (created or truncated) through ordinary reads and writes. Not synced. `between`, if any, runs
// after each piece of 64 KiB (the caller's pace).
Result<void> copyFile(const std::string& from, const std::string& to, void (*between)() noexcept = nullptr);
// Reads `path` from start to end in pieces of `chunkBytes` and keeps none of it: the pages stay in the page cache, so a
// mapping of the file made afterwards finds them there (a library's segments then lock without reading storage).
// `between(done, total)` runs after each piece (the caller's pace); false stops the read early. The bytes read.
Result<std::uint64_t> readThrough(const std::string& path, std::size_t chunkBytes,
                                  const std::function<bool(std::uint64_t done, std::uint64_t total)>& between);
// Makes a file's data durable (fdatasync) / a directory's entries durable (fsync of the directory).
Result<void> syncFile(const std::string& path);
Result<void> syncDirectory(const std::string& path);
// Many small files in one folder of a FAT disk: a sync of each writes the sector that names it, which is the same one for up
// to eight of them. writeOut() writes all that waits for the disk of `path` once, in the disk's order, and tells of any
// error since the last time, also of an earlier write that no writeOut() has told of. The disk can still hold it in its
// cache: syncDirectory() afterwards. canWriteOut(): this is such a disk and the kernel does tell (Linux before 5.8 can lose
// the error of a file here, and so can exFAT). littleWaits(): and there is no large copy that it would write out too.
bool canWriteOut(const std::string& path);
bool littleWaits();
Result<void> writeOut(const std::string& path);
// Before it, for each of the files: writes the data of this one, and waits for that. Not its folder entry.
Result<void> writeOutData(const std::string& path);
// Makes the folder `path` in one that is there, and it is on the medium then. On FAT a new folder's name can get there before
// its zeroed clusters, or one half of the name before the other. After a power cut in between, the kernel finds the disk
// damaged and makes all of it read-only. So there the name comes first, as an empty file, which is all that a cut leaves;
// the folder is made in the one above and moved to the name, and that changes one sector, once its clusters are written. In
// the top folder of a disk, which has none above, a cut can still do that damage.
Result<void> makeDirectory(const std::string& path);
// Makes `path` and the folders above it that are not there, each like that. Where makeDirectory() can have been cut off,
// this is what makes the folder, and not std::filesystem: that takes the empty file for a file of the user's.
Result<void> makeDirectories(const std::string& path);
// Deletes an empty folder. FAT also takes a name whose clusters are free for damage, so it keeps them until the name is off
// the medium. An error: it is still there, or was not one.
Result<void> removeDirectory(const std::string& path);
// After a rename of a file or a folder and before the sync of its directory: on FAT its new entry does not say yet where
// its data is, and a sync of the directory writes the entry like that. After a power cut it would name nothing, and the old
// name would be gone. This completes the entry. Nothing to do on other file systems.
Result<void> syncRenamed(const std::string& path);
// Atomically replaces `to` with `from` (same file system). The caller syncs `from` first and the directory after.
Result<void> replaceFile(const std::string& from, const std::string& to);
// Identity of the mounted filesystem containing an existing path.
Result<std::uint64_t> volumeId(const std::string& path);
// Bytes available to us on the file system holding `path`.
Result<std::uint64_t> freeBytes(const std::string& path);
Result<std::uint64_t> deviceOf(const std::string& path); // equal for two paths on the same mounted file system
// Flushes a stdio stream and makes its data durable (the log file).
bool syncStdioFile(std::FILE* f) noexcept;
// The file-system type holding `path` ("vfat", "ext4", "tmpfs", …), from the mount table.
std::string fileSystemType(const std::string& path);

// The sectors all disks have read and written so far, from /proc/diskstats: no heap, and no wait for a disk.
struct DiskTraffic
{
    std::uint64_t read = 0, written = 0;
    friend bool operator== (const DiskTraffic&, const DiskTraffic&) = default;
};
DiskTraffic parseDiskTraffic(std::string_view diskstats) noexcept;
DiskTraffic diskTraffic() noexcept;

// An open directory keeps I/O relative to that directory even if its original mount point is detached.
class OpenDirectory
{
public:
    struct Identity
    {
        std::uint64_t device = 0, inode = 0;
        std::uint64_t mount = 0; // what tells two mounts with the same numbers apart, as far as the kernel says
        friend bool operator== (const Identity&, const Identity&) = default;
    };

    ~OpenDirectory();
    OpenDirectory(const OpenDirectory&) = delete;
    OpenDirectory& operator= (const OpenDirectory&) = delete;
    OpenDirectory(OpenDirectory&& other) noexcept;
    OpenDirectory& operator= (OpenDirectory&& other) noexcept;

    static Result<OpenDirectory> open(const std::string& path);
    Identity identity() const noexcept { return identity_; }
    std::string path() const;

private:
    OpenDirectory(int fd, Identity identity) noexcept : fd_(fd), identity_(identity) {}
    int fd_;
    Identity identity_;
};

// An exclusive advisory lock on a folder (flock of the folder itself: no lock file is left on the medium), held until
// the object goes. Advisory: it orders the programs that take it (another app writing the same shared folder), not
// others. acquire() fails at once while another holder has it ("The folder is in use"). On a file system without
// locks (some network and FUSE mounts) it succeeds without one: held() is false and nothing is ordered.
class FolderLock
{
public:
    FolderLock() noexcept = default;
    ~FolderLock();
    FolderLock(const FolderLock&) = delete;
    FolderLock& operator= (const FolderLock&) = delete;
    FolderLock(FolderLock&& o) noexcept;
    FolderLock& operator= (FolderLock&& o) noexcept;

    static Result<FolderLock> acquire(const std::string& folder);
    bool held() const noexcept { return fd_ >= 0 && locked_; }

private:
    int fd_ = -1;
    bool locked_ = false;
};

// An open regular file with 64-bit positional reads.
class InputFile
{
public:
    InputFile() noexcept = default;
    ~InputFile();
    InputFile(const InputFile&) = delete;
    InputFile& operator=(const InputFile&) = delete;
    InputFile(InputFile&& other) noexcept;
    InputFile& operator=(InputFile&& other) noexcept;

    static Result<InputFile> open(const std::string& path);
    std::int64_t size() const noexcept { return size_; }
    std::size_t read(std::int64_t offset, void* dst, std::size_t bytes) const noexcept;
    void dropCache(std::int64_t offset = 0, std::int64_t bytes = 0) const noexcept;
    // Closing a long file lets go of what the system keeps of it in memory. Not of this one: it is read again soon.
    void keepCache() noexcept { keep_ = true; }

private:
    void close() noexcept;
    int fd_ = -1;
    std::int64_t size_ = 0;
    bool keep_ = false;
};

// A file written piece by piece (created or truncated): each refusal comes with the disk's reason. What is written can be
// read back and replaced.
class OutputFile
{
public:
    OutputFile() noexcept = default;
    ~OutputFile();
    OutputFile(const OutputFile&) = delete;
    OutputFile& operator= (const OutputFile&) = delete;
    OutputFile(OutputFile&& other) noexcept;
    OutputFile& operator= (OutputFile&& other) noexcept;

    static Result<OutputFile> create(const std::string& path);
    // Fails when the disk has something by this name. FAT finds a file by its short name too ("SONG~1.WAV"), so a name that
    // no list shows can be taken.
    static Result<OutputFile> createNew(const std::string& path);
    Result<void> write(std::int64_t offset, std::span<const std::byte> bytes);
    Result<void> read(std::int64_t offset, std::span<std::byte> into) const; // all of it, or an error
    Result<void> truncate(std::int64_t size);
    Result<void> sync(); // its data is on the medium
    // For a long file, after each write that ends at `end`: has the medium take the data along the way, and waits when it is
    // some megabytes behind. Without it the system collects a large part of the file in memory, and sync() at the end waits
    // for all of that. No promise that anything is on the medium. Written from its beginning again: starts over.
    Result<void> writeAlong(std::int64_t end);
    // For one of many files, each too short for the above: has the medium take all that was written, without waiting, and
    // waits for that. They order nothing and put no promise on the medium either: the folder's sync does.
    Result<void> beginOut();
    Result<void> awaitOut();
    void dropCache(std::int64_t offset = 0, std::int64_t bytes = 0) const noexcept;

private:
    static Result<OutputFile> open(const std::string& path, int flags);
    Result<void> out(unsigned flags);
    int fd_ = -1;
    std::string path_; // for the errors
    std::int64_t begun_ = 0; // up to here the medium was told to take it
};

// A read-only memory map of a whole file (sample loading, large stock projects).
class MappedFile
{
public:
    MappedFile() noexcept = default;
    ~MappedFile();
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator= (const MappedFile&) = delete;
    MappedFile(MappedFile&& o) noexcept;
    MappedFile& operator= (MappedFile&& o) noexcept;

    static Result<MappedFile> open(const std::string& path);
    std::span<const std::byte> bytes() const noexcept { return {static_cast<const std::byte*>(data_), size_}; }

private:
    void* data_ = nullptr;
    std::size_t size_ = 0;
};
} // namespace base::os
