#include "base/os/File.h"
#include "base/os/Fat.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <string>
#include <string_view>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <utility>

namespace base::os
{
namespace
{
Error ioError(const char* what, const std::string& path)
{
    const int code = errno;
    return Error {what, path + ": " + std::strerror(code), code};
}

bool writeAll(int fd, const std::byte* p, std::size_t n) noexcept
{
    while (n > 0)
    {
        const ssize_t w = ::write(fd, p, n);
        if (w < 0)
        {
            if (errno == EINTR)
                continue;
            return false;
        }
        p += w;
        n -= static_cast<std::size_t>(w);
    }
    return true;
}

// Unescapes the octal escapes of /proc/self/mountinfo ("\040" = space).
std::string unescape(const char* s)
{
    std::string out;
    for (; *s != '\0'; ++s)
    {
        if (s[0] == '\\' && s[1] >= '0' && s[1] <= '7' && s[2] >= '0' && s[2] <= '7' && s[3] >= '0' && s[3] <= '7')
        {
            out.push_back(static_cast<char>((s[1] - '0') * 64 + (s[2] - '0') * 8 + (s[3] - '0')));
            s += 3;
        }
        else
            out.push_back(*s);
    }
    return out;
}
} // namespace

std::string systemReason(int code, std::string_view disk)
{
    switch (code)
    {
        case EROFS: return std::string(disk) + " is read-only";
        case ENOSPC: return std::string(disk) + " is full";
        case EIO: return "the disk could not be read or written";
        default: return std::strerror(code);
    }
}

Result<void> writeFileSynced(const std::string& path, std::span<const std::byte> bytes)
{
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return ioError("Could not write a file", path);
    const bool ok = writeAll(fd, bytes.data(), bytes.size()) && ::fdatasync(fd) == 0;
    const int e = errno;
    ::close(fd);
    errno = e;
    if (! ok)
        return ioError("Could not write a file", path);
    return {};
}

Result<bool> overwriteFileSynced(const std::string& path, std::span<const std::byte> bytes)
{
    const int fd = ::open(path.c_str(), O_WRONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat info {};
    constexpr off_t kSectorBytes = 512;
    const auto length = static_cast<off_t>(bytes.size());
    if (::fstat(fd, &info) != 0 || ! S_ISREG(info.st_mode) || info.st_size == 0 || info.st_size > kSectorBytes ||
        length == 0 || length > kSectorBytes)
    {
        ::close(fd);
        return false;
    }
    const bool ok = writeAll(fd, bytes.data(), bytes.size()) && (info.st_size <= length || ::ftruncate(fd, length) == 0) &&
                    ::fdatasync(fd) == 0;
    const int e = errno;
    ::close(fd);
    errno = e;
    if (! ok)
        return ioError("Could not write a file", path);
    return true;
}

Result<std::vector<std::byte>> readFile(const std::string& path, std::size_t maxBytes)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return ioError("Could not read a file", path);
    std::vector<std::byte> data;
    std::byte buf[65536];
    for (;;)
    {
        const ssize_t r = ::read(fd, buf, sizeof buf);
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            const auto err = ioError("Could not read a file", path);
            ::close(fd);
            return err;
        }
        if (r == 0)
            break;
        data.insert(data.end(), buf, buf + r);
        if (data.size() > maxBytes)
        {
            ::close(fd);
            return Result<std::vector<std::byte>>::failure("The file is too large", path);
        }
    }
    ::close(fd);
    return data;
}

Result<void> copyFile(const std::string& from, const std::string& to, void (*between)() noexcept)
{
    const int in = ::open64(from.c_str(), O_RDONLY | O_CLOEXEC);
    if (in < 0)
        return ioError("Could not read a file", from);
    const int out = ::open64(to.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out < 0)
    {
        const auto err = ioError("Could not write a file", to);
        ::close(in);
        return err;
    }
    Result<void> result;
    std::byte buf[65536];
    while (result)
    {
        const ssize_t r = ::read(in, buf, sizeof buf);
        if (r == 0)
            break;
        if (r < 0 && errno != EINTR)
            result = ioError("Could not read a file", from);
        else if (r > 0 && ! writeAll(out, buf, static_cast<std::size_t>(r)))
            result = ioError("Could not write a file", to);
        else if (r > 0 && between != nullptr)
            between();
    }
    ::close(in);
    if (::close(out) != 0 && result)
        result = ioError("Could not write a file", to);
    return result;
}

Result<std::uint64_t> readThrough(const std::string& path, std::size_t chunkBytes,
                                  const std::function<bool(std::uint64_t done, std::uint64_t total)>& between)
{
    const int fd = ::open64(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return ioError("Could not read a file", path);
    struct stat64 st {};
    if (::fstat64(fd, &st) != 0)
    {
        const auto err = ioError("Could not read a file", path);
        ::close(fd);
        return err;
    }
    const auto total = static_cast<std::uint64_t>(st.st_size);
    // Let the caller's chunk size drive read-ahead on this descriptor.
    (void) ::posix_fadvise(fd, 0, 0, POSIX_FADV_RANDOM);
    std::vector<std::byte> buf(std::max<std::size_t>(chunkBytes, 4096));
    std::uint64_t done = 0;
    for (;;)
    {
        const ssize_t r = ::read(fd, buf.data(), buf.size());
        if (r < 0)
        {
            if (errno == EINTR)
                continue;
            const auto err = ioError("Could not read a file", path);
            ::close(fd);
            return err;
        }
        if (r == 0)
            break;
        done += static_cast<std::uint64_t>(r);
        if (between && ! between(done, std::max(total, done)))
            break;
    }
    ::close(fd);
    return done;
}

Result<void> syncFile(const std::string& path)
{
    const int fd = ::open64(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return ioError("Could not save to the medium", path);
    const bool ok = ::fdatasync(fd) == 0;
    ::close(fd);
    if (! ok)
        return ioError("Could not save to the medium", path);
    return {};
}

Result<void> syncDirectory(const std::string& path)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
    {
        if (errno == EACCES) // a folder we may write into but not open: nothing more can be done there
            return {};
        return ioError("Could not save to the medium", path);
    }
    const int error = ::fsync(fd) == 0 ? 0 : errno;
    ::close(fd);
    // FAT and FUSE can refuse directory sync itself. A read-only remount or I/O failure
    // means the save could not be confirmed.
    if (error == 0 || error == EINVAL || error == ENOTSUP || error == EBADF)
        return {};
    errno = error;
    return ioError("Could not save to the medium", path);
}

static constexpr long kFat = 0x4d44; // MSDOS_SUPER_MAGIC

bool onFat(const std::string& path)
{
    struct statfs info {};
    return ::statfs(path.c_str(), &info) == 0 && static_cast<long>(info.f_type) == kFat;
}

bool canWriteOut(const std::string& path)
{
    utsname system {};
    int major = 0, minor = 0;
    return onFat(path) && ::uname(&system) == 0 &&
           std::sscanf(system.release, "%d.%d", &major, &minor) == 2 && (major > 5 || (major == 5 && minor >= 8));
}

bool littleWaits()
{
    constexpr long kMuchKb = 8 * 1024; // under a second for a slow stick
    std::ifstream memory("/proc/meminfo");
    long waiting = 0;
    int found = 0;
    for (std::string line; found < 2 && std::getline(memory, line);)
    {
        long kb = 0;
        if (std::sscanf(line.c_str(), "Dirty: %ld", &kb) == 1 || std::sscanf(line.c_str(), "Writeback: %ld", &kb) == 1)
        {
            waiting += kb;
            ++found;
        }
    }
    return found == 2 && waiting <= kMuchKb;
}

Result<void> writeOut(const std::string& path)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return ioError("Could not save to the medium", path);
    const bool ok = ::syscall(SYS_syncfs, fd) == 0; // the unit's C library is older than its name for this
    const int error = errno;
    ::close(fd);
    errno = error;
    if (! ok)
        return ioError("Could not save to the medium", path);
    return {};
}

Result<void> writeOutData(const std::string& path)
{
    const int fd = ::open64(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return ioError("Could not save to the medium", path);
    const bool ok = ::sync_file_range(fd, 0, 0, SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE |
                                                    SYNC_FILE_RANGE_WAIT_AFTER) == 0;
    const int error = errno;
    ::close(fd);
    errno = error;
    if (! ok && error != ENOSYS) // a C library without the call: writeOut() writes the data as well
        return ioError("Could not save to the medium", path);
    return {};
}

Result<void> makeDirectory(const std::string& path)
{
    const auto failed = [&](int error)
    { return Error {"Could not make the folder: " + systemReason(error), path + ": " + std::strerror(error), error}; };
    const auto parent = std::filesystem::path(path).parent_path().string();
    const auto folder = parent.empty() ? std::string(".") : parent, above = folder + "/..";
    struct stat64 here {}, there {};
    if (! onFat(folder) || ::stat64(folder.c_str(), &here) != 0 || ::stat64(above.c_str(), &there) != 0 ||
        here.st_dev != there.st_dev)
        return ::mkdir(path.c_str(), 0777) != 0 ? Result<void>(failed(errno)) : syncDirectory(folder);

    const int name = ::open64(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (name >= 0)
        ::close(name);
    else if (struct stat64 left {}; errno != EEXIST || ::lstat64(path.c_str(), &left) != 0 || ! S_ISREG(left.st_mode) ||
                                    left.st_size != 0) // else a cut left it
        return failed(errno);
    if (auto synced = syncDirectory(folder); ! synced)
    {
        ::unlink(path.c_str());
        return synced;
    }
    std::string made;
    std::random_device random;
    int error = EEXIST;
    for (int i = 0; i < 100 && error == EEXIST; ++i)
    {
        char unique[16];
        std::snprintf(unique, sizeof unique, "~%07X.TMP", static_cast<unsigned>(random()) & 0xfffffff);
        made = above + "/" + unique;
        error = ::mkdir(made.c_str(), 0777) == 0 ? 0 : errno;
    }
    ::unlink(path.c_str()); // no folder replaces a file. The new name takes its place in the sector
    if (error == 0 && ::rename(made.c_str(), path.c_str()) != 0)
    {
        error = errno;
        ::rmdir(made.c_str());
    }
    if (error != 0)
        return failed(error);
    if (auto synced = syncDirectory(above); ! synced) // the clusters, and the table that says they are taken
        return synced;
    return syncRenamed(path);
}

Result<void> makeDirectories(const std::string& path)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    std::vector<fs::path> missing; // the deepest first
    for (auto p = fs::path(path); ! p.empty() && p != p.parent_path() && ! fs::is_directory(p, ec); p = p.parent_path())
        if (p.has_filename()) // not what follows a last slash
            missing.push_back(p);
    for (; ! missing.empty(); missing.pop_back())
        if (auto made = makeDirectory(missing.back().string()); // another one can have made it meanwhile
            ! made && (made.error().code != EEXIST || ! fs::is_directory(missing.back(), ec)))
            return made;
    return {};
}

Result<void> removeDirectory(const std::string& path)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    Result<void> out;
    if (fd < 0 || ::rmdir(path.c_str()) != 0)
        out = ioError("Could not delete the folder", path);
    else
        static_cast<void>(syncDirectory(std::filesystem::path(path).parent_path().string()));
    if (fd >= 0)
        ::close(fd); // its clusters are free from now on
    return out;
}

Result<void> syncRenamed(const std::string& path)
{
    const int fd = ::open64(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return errno == EACCES ? Result<void> {} : ioError("Could not save to the medium", path); // as syncDirectory()
    struct statfs info {};
    const bool ok = ::fstatfs(fd, &info) != 0 || static_cast<long>(info.f_type) != kFat || ::fsync(fd) == 0;
    const int error = errno;
    ::close(fd);
    errno = error;
    if (! ok)
        return ioError("Could not save to the medium", path);
    return {};
}

Result<void> replaceFile(const std::string& from, const std::string& to)
{
    if (::rename(from.c_str(), to.c_str()) != 0)
        return ioError("Could not replace a file", to);
    return syncRenamed(to);
}

DiskTraffic parseDiskTraffic(std::string_view diskstats) noexcept
{
    // Per line: major, minor, name, reads, merged, sectors, ms, writes, merged, sectors, …
    DiskTraffic total;
    std::uint64_t value = 0;
    int field = 0;
    bool inField = false;
    for (const char c : diskstats)
    {
        const bool blank = c == ' ' || c == '\n';
        if (! blank)
        {
            field += inField ? 0 : 1;
            value = (inField ? value * 10 : 0) + static_cast<unsigned char>(c - '0');
        }
        else if (inField && field == 6)
            total.read += value;
        else if (inField && field == 10)
            total.written += value;
        inField = ! blank;
        if (c == '\n')
            field = 0;
    }
    return total;
}

DiskTraffic diskTraffic() noexcept
{
    char text[16 * 1024];
    std::size_t length = 0;
    const int fd = ::open("/proc/diskstats", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return {};
    for (ssize_t n; length < sizeof text && (n = ::read(fd, text + length, sizeof text - length)) > 0;)
        length += static_cast<std::size_t>(n);
    ::close(fd);
    return parseDiskTraffic({text, length});
}

InputFile::~InputFile()
{
    close();
}

InputFile::InputFile(InputFile&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)), size_(std::exchange(other.size_, 0)), keep_(std::exchange(other.keep_, false))
{
}

InputFile& InputFile::operator=(InputFile&& other) noexcept
{
    if (this != &other)
    {
        close();
        fd_ = std::exchange(other.fd_, -1);
        size_ = std::exchange(other.size_, 0);
        keep_ = std::exchange(other.keep_, false);
    }
    return *this;
}

void InputFile::close() noexcept
{
    if (fd_ < 0)
        return;
    if (size_ >= 2 * 1024 * 1024 && ! keep_) // small files are browsed repeatedly
        (void)::posix_fadvise64(fd_, 0, 0, POSIX_FADV_DONTNEED);
    ::close(fd_);
    fd_ = -1;
}

Result<InputFile> InputFile::open(const std::string& path)
{
    constexpr int flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK;
    InputFile file;
    file.fd_ = ::open(path.c_str(), flags | O_NOATIME);
    if (file.fd_ < 0 && (errno == EPERM || errno == EINVAL || errno == EOPNOTSUPP))
        file.fd_ = ::open(path.c_str(), flags);
    if (file.fd_ < 0)
        return Result<InputFile>::failure(errno == ENOENT || errno == ENOTDIR ? "File not found" : "Cannot read the file",
                                          path);
    struct stat64 info {};
    if (::fstat64(file.fd_, &info) != 0)
        return Result<InputFile>::failure("Cannot read the file", path);
    if (! S_ISREG(info.st_mode))
        return Result<InputFile>::failure("File not found", path);
    file.size_ = info.st_size;
    if (file.size_ >= 2 * 1024 * 1024)
        (void)::posix_fadvise64(file.fd_, 0, 0, POSIX_FADV_SEQUENTIAL);
    return file;
}

std::size_t InputFile::read(std::int64_t offset, void* dst, std::size_t bytes) const noexcept
{
    if (fd_ < 0 || offset < 0 || offset >= size_ || bytes == 0)
        return 0;
    const auto remaining = static_cast<std::uint64_t>(size_ - offset);
    const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(bytes, remaining));
    std::size_t done = 0;
    while (done < count)
    {
        const auto pos = offset + static_cast<std::int64_t>(done);
        const auto chunk = std::min<std::size_t>(count - done, 1024 * 1024);
        const auto n = ::pread64(fd_, static_cast<std::byte*>(dst) + done, chunk, pos);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        done += static_cast<std::size_t>(n);
    }
    return done;
}

void InputFile::dropCache(std::int64_t offset, std::int64_t bytes) const noexcept
{
    if (fd_ >= 0)
        (void) ::posix_fadvise64(fd_, offset, bytes, POSIX_FADV_DONTNEED);
}

OutputFile::~OutputFile()
{
    if (fd_ >= 0)
        ::close(fd_);
}

OutputFile::OutputFile(OutputFile&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)), path_(std::move(other.path_)), begun_(other.begun_)
{
}

OutputFile& OutputFile::operator= (OutputFile&& other) noexcept
{
    std::swap(fd_, other.fd_);
    std::swap(path_, other.path_);
    std::swap(begun_, other.begun_);
    return *this;
}

Result<OutputFile> OutputFile::create(const std::string& path) { return open(path, O_TRUNC); }
Result<OutputFile> OutputFile::createNew(const std::string& path) { return open(path, O_EXCL); }

Result<OutputFile> OutputFile::open(const std::string& path, int flags)
{
    OutputFile file;
    file.fd_ = ::open64(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | flags, 0644);
    if (file.fd_ < 0)
        return ioError("Could not write a file", path);
    file.path_ = path;
    return file;
}

Result<void> OutputFile::write(std::int64_t offset, std::span<const std::byte> bytes)
{
    while (! bytes.empty())
    {
        const auto n = ::pwrite64(fd_, bytes.data(), bytes.size(), offset);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return ioError("Could not write a file", path_);
        offset += n;
        bytes = bytes.subspan(static_cast<std::size_t>(n));
    }
    return {};
}

Result<void> OutputFile::read(std::int64_t offset, std::span<std::byte> into) const
{
    while (! into.empty())
    {
        const auto n = ::pread64(fd_, into.data(), into.size(), offset);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return ioError("Could not read a file", path_);
        if (n == 0)
            return Result<void>::failure("Could not read a file", path_ + ": it is shorter than what was written");
        offset += n;
        into = into.subspan(static_cast<std::size_t>(n));
    }
    return {};
}

Result<void> OutputFile::truncate(std::int64_t size)
{
    if (::ftruncate64(fd_, size) != 0)
        return ioError("Could not write a file", path_);
    return {};
}

// The kernel tells of a write error once: what sync_file_range() says and is not reported, sync() may not see any more. A
// file system that does not have that call takes the data later, as it would without us.
static bool tellsOfTheMedium(int error) { return error == EIO || error == ENOSPC || error == EDQUOT; }

Result<void> OutputFile::writeAlong(std::int64_t end)
{
    constexpr std::int64_t kPiece = 1 << 20;
    const auto failed = [](int result) { return result != 0 && tellsOfTheMedium(errno); };
    if (end < begun_)
        begun_ = 0;
    for (; end - begun_ >= kPiece; begun_ += kPiece)
    {
        if (failed(::sync_file_range(fd_, begun_, kPiece, SYNC_FILE_RANGE_WRITE)))
            return ioError("Could not write a file", path_);
        if (begun_ >= kPiece)
        {
            if (failed(::sync_file_range(fd_, begun_ - kPiece, kPiece,
                                         SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER)))
                return ioError("Could not write a file", path_);
            (void) ::posix_fadvise64(fd_, begun_ - kPiece, kPiece, POSIX_FADV_DONTNEED);
        }
    }
    return {};
}

Result<void> OutputFile::beginOut() { return out(SYNC_FILE_RANGE_WRITE); }
Result<void> OutputFile::awaitOut()
{
    return out(SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER);
}

Result<void> OutputFile::out(unsigned flags)
{
    if (::sync_file_range(fd_, 0, 0, flags) != 0 && tellsOfTheMedium(errno))
        return ioError("Could not write a file", path_);
    return {};
}

void OutputFile::dropCache(std::int64_t offset, std::int64_t bytes) const noexcept
{
    if (fd_ >= 0)
        (void) ::posix_fadvise64(fd_, offset, bytes, POSIX_FADV_DONTNEED);
}

Result<void> OutputFile::sync()
{
    if (::fdatasync(fd_) != 0)
        return ioError("Could not write a file", path_);
    return {};
}

Result<std::uint64_t> volumeId(const std::string& path)
{
    struct stat64 info{};
    if (::stat64(path.c_str(), &info) != 0)
        return Result<std::uint64_t>::failure("Could not identify the volume", path);
    return static_cast<std::uint64_t>(info.st_dev);
}

Result<OpenDirectory> OpenDirectory::open(const std::string& path)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return ioError("Could not open the folder", path);
    struct stat64 info {};
    if (::fstat64(fd, &info) != 0)
    {
        const auto error = ioError("Could not identify the folder", path);
        ::close(fd);
        return error;
    }
    Identity identity {static_cast<std::uint64_t>(info.st_dev), static_cast<std::uint64_t>(info.st_ino)};
    // A remount can reuse the same device and inode numbers. Older kernels may omit mnt_id.
    std::ifstream fdInfo("/proc/self/fdinfo/" + std::to_string(fd));
    for (std::string field; fdInfo >> field;)
    {
        if (field == "mnt_id:")
        {
            fdInfo >> identity.mount;
            break;
        }
        std::string rest;
        std::getline(fdInfo, rest);
    }
    // A stick that takes another's place in the port has its device number, and on FAT the same root inode. The path of its
    // device in sysfs names the connection ("…/host3/…/sda/sda1"), which older kernels count up at each plug-in.
    std::array<char, 1024> link {};
    const auto device = "/sys/dev/block/" + std::to_string(major(info.st_dev)) + ':' + std::to_string(minor(info.st_dev));
    if (const auto length = ::readlink(device.c_str(), link.data(), link.size()); length > 0)
        identity.mount ^= std::hash<std::string_view> {}({link.data(), static_cast<std::size_t>(length)});
    return OpenDirectory(fd, identity);
}

OpenDirectory::~OpenDirectory()
{
    if (fd_ >= 0)
        ::close(fd_);
}

OpenDirectory::OpenDirectory(OpenDirectory&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)), identity_(other.identity_)
{
}

OpenDirectory& OpenDirectory::operator= (OpenDirectory&& other) noexcept
{
    std::swap(fd_, other.fd_);
    std::swap(identity_, other.identity_);
    return *this;
}

std::string OpenDirectory::path() const { return "/proc/self/fd/" + std::to_string(fd_) + "/."; }

Result<std::uint64_t> deviceOf(const std::string& path)
{
    struct stat64 st {};
    if (::stat64(path.c_str(), &st) != 0)
        return ioError("Could not read a file", path);
    return static_cast<std::uint64_t>(st.st_dev);
}

Result<std::uint64_t> freeBytes(const std::string& path)
{
    struct statvfs s {};
    if (::statvfs(path.c_str(), &s) != 0)
        return ioError("Could not read the free space", path);
    return static_cast<std::uint64_t>(s.f_bavail) * s.f_frsize;
}

bool syncStdioFile(std::FILE* f) noexcept
{
    return f != nullptr && std::fflush(f) == 0 && ::fdatasync(::fileno(f)) == 0;
}

std::string fileSystemType(const std::string& path)
{
    // The longest mount point that is a prefix of `path` wins.
    char real[4096];
    const std::string target = ::realpath(path.c_str(), real) != nullptr ? std::string(real) : path;
    std::FILE* f = std::fopen("/proc/self/mountinfo", "r");
    if (f == nullptr)
        return {};
    char line[4096];
    std::string best, type;
    while (std::fgets(line, sizeof line, f) != nullptr)
    {
        // id parent major:minor root mountpoint options [optional...] - fstype source superoptions
        char root[1024], mount[1024];
        if (std::sscanf(line, "%*s %*s %*s %1023s %1023s", root, mount) != 2)
            continue;
        const char* dash = std::strstr(line, " - ");
        if (dash == nullptr)
            continue;
        char fstype[64];
        if (std::sscanf(dash + 3, "%63s", fstype) != 1)
            continue;
        const std::string mp = unescape(mount);
        const bool prefix = target.compare(0, mp.size(), mp) == 0
                         && (target.size() == mp.size() || mp == "/" || target[mp.size()] == '/');
        if (prefix && mp.size() >= best.size())
        {
            best = mp;
            type = fstype;
        }
    }
    std::fclose(f);
    return type;
}

Result<MappedFile> MappedFile::open(const std::string& path)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return ioError("Could not read a file", path);
    struct stat st {};
    if (::fstat(fd, &st) != 0)
    {
        const auto err = ioError("Could not read a file", path);
        ::close(fd);
        return err;
    }
    MappedFile m;
    m.size_ = static_cast<std::size_t>(st.st_size);
    if (m.size_ > 0)
    {
        void* p = ::mmap(nullptr, m.size_, PROT_READ, MAP_PRIVATE, fd, 0);
        if (p == MAP_FAILED)
        {
            const auto err = ioError("Could not read a file", path);
            ::close(fd);
            return err;
        }
        m.data_ = p;
    }
    ::close(fd);
    return m;
}

MappedFile::~MappedFile()
{
    if (data_ != nullptr)
        ::munmap(data_, size_);
}

MappedFile::MappedFile(MappedFile&& o) noexcept : data_(o.data_), size_(o.size_)
{
    o.data_ = nullptr;
    o.size_ = 0;
}

MappedFile& MappedFile::operator= (MappedFile&& o) noexcept
{
    if (this != &o)
    {
        if (data_ != nullptr)
            ::munmap(data_, size_);
        data_ = o.data_;
        size_ = o.size_;
        o.data_ = nullptr;
        o.size_ = 0;
    }
    return *this;
}

Result<FolderLock> FolderLock::acquire(const std::string& folder)
{
    const int fd = ::open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return ioError("Could not open the folder", folder);
    int r = 0;
    while ((r = ::flock(fd, LOCK_EX | LOCK_NB)) != 0 && errno == EINTR)
    {
    }
    const bool unsupported =
        r != 0 && (errno == ENOLCK || errno == ENOTSUP || errno == EOPNOTSUPP || errno == ENOSYS || errno == EINVAL);
    if (r != 0 && ! unsupported)
    {
        const auto err =
            errno == EWOULDBLOCK ? Error {"The folder is in use", folder} : ioError("Could not lock the folder", folder);
        ::close(fd);
        return err;
    }
    FolderLock lock;
    lock.fd_ = fd;
    lock.locked_ = ! unsupported;
    return lock;
}

FolderLock::~FolderLock()
{
    if (fd_ >= 0)
        ::close(fd_); // closing the last descriptor releases the lock
}

FolderLock::FolderLock(FolderLock&& o) noexcept : fd_(o.fd_), locked_(o.locked_)
{
    o.fd_ = -1;
    o.locked_ = false;
}

FolderLock& FolderLock::operator= (FolderLock&& o) noexcept
{
    if (this != &o)
    {
        if (fd_ >= 0)
            ::close(fd_);
        fd_ = o.fd_;
        locked_ = o.locked_;
        o.fd_ = -1;
        o.locked_ = false;
    }
    return *this;
}
} // namespace base::os
