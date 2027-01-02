#include "base/os/Fat.h"
#include "base/os/File.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace base::os
{
namespace
{
constexpr std::int64_t kEntryBytes = 32, kSectorBytes = 512;

// Calls more(entry, at) for each entry from `at` on, which is 0 or where a name begins. `at` is in bytes: the kernel says
// it with the name before. Ends when `more` returns false.
template <typename More>
void eachEntry(DIR* folder, std::int64_t at, const More& more)
{
    at == 0 ? ::rewinddir(folder) : ::seekdir(folder, static_cast<long>(at));
    for (const dirent64* entry = ::readdir64(folder); entry != nullptr && more(*entry, at); entry = ::readdir64(folder))
        at = entry->d_off;
}

struct DirCloser
{
    void operator() (DIR* folder) const noexcept { ::closedir(folder); }
};
using Dir = std::unique_ptr<DIR, DirCloser>;

// Where the entry itself is, after those of its long name.
std::int64_t sectorOf(std::int64_t at, std::string_view name) noexcept
{
    return (at + (fatSlots(name) - 1) * kEntryBytes) / kSectorBytes;
}

// Where the entries of a name begin, in bytes, and those of the one before it.
struct NamePlace
{
    std::int64_t at = 0, beforeAt = 0;
    std::string before;
};
std::optional<NamePlace> placeOf(const std::string& folder, std::string_view name)
{
    // New names mostly come one after the other. So the search begins at the one that was before the last that was found, if
    // that is still there: a project can have hundreds of samples.
    thread_local struct
    {
        dev_t device = 0;
        ino64_t inode = 0;
        NamePlace place;
    } last;
    const Dir open {::opendir(folder.c_str())};
    struct stat64 info {};
    if (open == nullptr || ::fstat64(::dirfd(open.get()), &info) != 0)
        return std::nullopt;
    bool found = false;
    NamePlace out;
    const auto search = [&](std::int64_t from, const std::string& known)
    {
        out = {from, from, known};
        bool first = from > 0;
        eachEntry(open.get(), from, [&](const dirent64& entry, std::int64_t at) {
            if (std::exchange(first, false))
                return known == entry.d_name;
            out.at = at;
            found = name == entry.d_name;
            if (! found)
            {
                out.before = entry.d_name;
                out.beforeAt = at;
            }
            return ! found;
        });
    };
    if (last.place.beforeAt > 0 && last.device == info.st_dev && last.inode == info.st_ino && last.place.before != name)
        search(last.place.beforeAt, std::string(last.place.before));
    if (! found)
        search(0, {});
    if (! found)
        return std::nullopt;
    last = {info.st_dev, info.st_ino, out};
    return out;
}

std::pair<std::string, std::string> folderAndName(const std::string& path)
{
    const std::filesystem::path p(path);
    const auto folder = p.parent_path().string();
    return {folder.empty() ? std::string(".") : folder, p.filename().string()};
}

std::int64_t folderBytes(const std::string& folder)
{
    struct stat64 info {};
    return ::stat64(folder.c_str(), &info) == 0 ? static_cast<std::int64_t>(info.st_size) : -1;
}

// The helper can be killed between reserving a directory slot and releasing it. Use a distinct
// 8.3 name for one slot and pad just the stem for longer names. Generic .tmp files are not ours.
std::mutex reservationLock;
// The same folder can be reached through its path or an open directory descriptor.
std::set<std::string, std::less<>> reservations;

bool reserve(const std::string& path)
{
    const std::lock_guard hold(reservationLock);
    const auto name = path.substr(path.rfind('/') + 1);
    if (reservations.contains(name))
    {
        errno = EEXIST;
        return false;
    }
    const int fd = ::open64(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (fd < 0)
        return false;
    ::close(fd);
    reservations.insert(name);
    return true;
}

void releaseReservation(const std::string& path)
{
    const std::lock_guard hold(reservationLock);
    ::unlink(path.c_str());
    reservations.erase(path.substr(path.rfind('/') + 1));
}

// A new empty file of `folder` that takes as many entries: where the next such name goes. Nothing: it could not be made.
std::optional<std::string> emptyFile(const std::string& folder, int entries)
{
    static std::atomic<unsigned> next {std::random_device {}()};
    for (int i = 0; i < 100; ++i)
    {
        char unique[16];
        std::snprintf(unique, sizeof unique, "~DR%05X", next++ * 0x9e3779b1U >> 12);
        std::string name = unique;
        if (entries > 1)
            name.resize(static_cast<std::size_t>(entries - 1) * 13 - 4, 'x');
        const auto path = folder + "/" + name + ".F16";
        if (reserve(path))
            return path;
        if (errno != EEXIST)
            break;
    }
    return std::nullopt;
}

// What a folder has never used is zero, and there it ends. Up to `end` it is known to have none of that on the medium: a
// deleted entry is marked as such for good. Of the folders that were written to last.
struct Used
{
    OpenDirectory::Identity folder;
    std::int64_t end = 0;
};
std::mutex usedLock;
std::array<Used, 4> used;

bool isUsed(const std::string& folder, std::int64_t end)
{
    const auto open = OpenDirectory::open(folder);
    const std::lock_guard hold(usedLock);
    return open && std::any_of(used.begin(), used.end(),
                               [&](const Used& u) { return u.folder == open->identity() && end <= u.end; });
}

// No entry of `folder` before `end` is one that was never taken. With that on the medium, a new entry there cannot stand
// behind the end, whatever gets there first.
void markUsed(const std::string& folder, std::int64_t end)
{
    const auto open = OpenDirectory::open(folder);
    if (! open || ! syncDirectory(folder))
        return;
    const std::lock_guard hold(usedLock);
    auto found = std::find_if(used.begin(), used.end(), [&](const Used& u) { return u.folder == open->identity(); });
    if (found == used.end())
    {
        std::rotate(used.begin(), used.end() - 1, used.end());
        found = used.begin();
        *found = {open->identity(), 0};
    }
    found->end = std::max(found->end, end);
}

// Where the next name of so many entries goes in a folder. The file that showed it is gone again, and left its entries
// marked as deleted.
struct Place
{
    std::string file; // {}: it could not be made
    std::int64_t end = 0;
    bool whole = true;   // in one sector
    bool longer = false; // the folder got longer for it
};
Place placeFor(const std::string& folder, int entries)
{
    const auto before = folderBytes(folder);
    const auto file = emptyFile(folder, entries);
    if (! file)
        return {};
    Place out {*file};
    if (const auto there = placeOf(folder, folderAndName(*file).second))
    {
        out.end = there->at + entries * kEntryBytes;
        out.whole = there->at / kSectorBytes == (out.end - 1) / kSectorBytes;
    }
    out.longer = folderBytes(folder) != before;
    releaseReservation(*file);
    return out;
}

// How many entries `path` will take. 0: nothing to do for it.
int entriesToPlace(const std::string& path)
{
    struct stat64 there {};
    const auto [folder, name] = folderAndName(path);
    if (! onFat(folder) || ::lstat64(path.c_str(), &there) == 0)
        return 0;
    const int entries = fatSlots(name);
    return entries * kEntryBytes <= kSectorBytes ? entries : 0;
}
// After the rename of a file from another folder: the sector with the beginning of the new name to the medium, before
// whatever writes the other one. It does no harm alone. Not after a rename within the folder, whose old name can be in that
// sector: it would be gone before the new one is there.
// A folder whose entry has no data yet is damage for the kernel, so for one nothing but that sector is written.
Result<void> syncNameStart(const std::string& path, bool isFolder)
{
    const auto [folder, name] = folderAndName(path);
    const auto place = onFat(folder) ? placeOf(folder, name) : std::nullopt;
    if (! place)
        return {};
    const auto first = place->at / kSectorBytes, last = sectorOf(place->at, name);
    if (first == last)
        return {};
    const auto all = [&] { return isFolder ? Result<void> {} : syncDirectory(folder); };
    const auto& before = place->before;
    if (last - first > 1 || before.empty() || before == "." || before == ".." || sectorOf(place->beforeAt, before) != first)
        return all(); // one right after the other, most likely
    // The one before has its entry in the same sector, and the sync of a file writes that when something changed there.
    const int fd = ::open64((folder + "/" + before).c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    struct stat64 info {};
    bool ok = fd >= 0 && ::fstat64(fd, &info) == 0;
    if (ok)
    {
        const timespec same[2] = {info.st_atim, info.st_mtim};
        ok = ::futimens(fd, same) == 0 && ::fsync(fd) == 0;
    }
    if (fd >= 0)
        ::close(fd);
    return ok ? Result<void> {} : all();
}
} // namespace

void discardFatReservation(const std::string& folder, std::string_view name)
{
    if (! name.starts_with("~DR") || ! name.ends_with(".F16") || name.size() < 12 ||
        (name.size() != 12 && (name.size() % 13 != 0 || name.size() > 19 * 13)) ||
        name.substr(3, 5).find_first_not_of("0123456789ABCDEF") != std::string_view::npos ||
        name.substr(8, name.size() - 12).find_first_not_of('x') != std::string_view::npos || ! onFat(folder))
        return;
    const auto path = folder + "/" + std::string(name);
    const std::lock_guard hold(reservationLock);
    struct stat64 info {};
    if (! reservations.contains(name) && ::lstat64(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) && info.st_size == 0)
        ::unlink(path.c_str());
}

Result<void> syncTable(const std::string& folder)
{
    if (! onFat(folder))
        return {};
    const auto path = emptyFile(folder, 1);
    if (! path)
        return {}; // a full disk: what comes next says so
    const int fd = ::open64(path->c_str(), O_RDONLY | O_CLOEXEC);
    releaseReservation(*path); // no name leads to it, so that its sync writes none
    const bool ok = fd >= 0 && ::fsync(fd) == 0;
    const int error = errno;
    if (fd >= 0)
        ::close(fd);
    if (! ok)
        return Error {"Could not save to the medium", folder + ": " + std::strerror(error), error};
    return {};
}

std::optional<HeldOpen> HeldOpen::open(const std::string& path)
{
    const int fd = ::open64(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    return fd < 0 ? std::nullopt : std::optional(HeldOpen(fd));
}

HeldOpen::HeldOpen(HeldOpen&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

HeldOpen::~HeldOpen()
{
    if (fd_ >= 0)
        ::close(fd_);
}

RoomForName::RoomForName(const std::string& path)
{
    const int entries = entriesToPlace(path);
    const auto folder = folderAndName(path).first;
    for (int tries = 0; entries > 0 && tries < 16; ++tries) // one for each such place that deleted names left
    {
        const auto place = placeFor(folder, entries);
        if (place.file.empty()) // a full disk: the name can need what these take
        {
            release();
            return;
        }
        if (place.whole && ! place.longer)
            return;
        if (place.longer || ! isUsed(folder, place.end))
            markUsed(folder, place.end);
        if (place.whole)
            return;
        if (reserve(place.file)) // the next name goes behind this one
            taken_.push_back(place.file);
    }
}

RoomForName::~RoomForName() { release(); }

void RoomForName::release() noexcept
{
    for (const auto& file : taken_)
        releaseReservation(file);
    taken_.clear();
}

bool RoomForName::fits(const std::string& path)
{
    const int entries = entriesToPlace(path);
    if (entries == 0)
        return true;
    const auto folder = folderAndName(path).first;
    const auto place = placeFor(folder, entries);
    return place.whole && ! place.longer && isUsed(folder, place.end);
}

void roomAhead(const std::string& folder, int entries, int spare)
{
    constexpr int kInSector = kSectorBytes / kEntryBytes, kMost = 20; // of one file
    if (entries <= 0 || ! onFat(folder))
        return;
    const auto next = placeFor(folder, std::min(entries, kInSector));
    if (next.file.empty() ||
        (entries <= kInSector && ! next.longer && (next.whole || isUsed(folder, next.end))))
        return;
    std::vector<std::string> files;
    auto end = next.end;
    for (int left = entries + spare; left > 0; left -= kMost)
    {
        const auto file = emptyFile(folder, kMost);
        if (! file)
            break; // a full disk: what comes next says so
        files.push_back(*file);
        if (const auto place = left <= kMost ? placeOf(folder, folderAndName(*file).second) : std::nullopt)
            end = std::max(end, place->at + kMost * kEntryBytes);
    }
    for (const auto& file : files)
        releaseReservation(file);
    markUsed(folder, end);
}

Result<void> moveInto(const std::string& from, const std::string& to)
{
    const auto folder = folderAndName(to).first;
    const bool fat = onFat(folder);
    struct stat64 info {};
    const bool isFolder = fat && ::lstat64(from.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
    std::optional<RoomForName> room;
    if (isFolder)
        room.emplace(to);
    const auto before = fat ? folderBytes(folder) : 0;
    if (::rename(from.c_str(), to.c_str()) != 0)
    {
        const int error = errno;
        return Error {"Could not move", from + ": " + std::strerror(error), error};
    }
    Result<void> first;
    if (fat)
        first = ! isFolder && folderBytes(folder) != before ? syncDirectory(folder) : syncNameStart(to, isFolder);
    const auto second = syncRenamed(to); // also after an error: the new name has to say where the data is
    return first ? second : first;
}

int fatSlots(std::string_view name) noexcept
{
    const auto dot = std::min(name.rfind('.'), name.size());
    const auto base = name.substr(0, dot), extension = name.substr(std::min(dot + 1, name.size()));
    const auto plain = [](std::string_view part) // with the mount options of the unit, small letters make a long name
    {
        constexpr std::string_view kNever = " .*?<>|\":/\\[];,+=";
        return std::all_of(part.begin(), part.end(), [&](char c) {
            return c > ' ' && c < 127 && ! (c >= 'a' && c <= 'z') && kNever.find(c) == std::string_view::npos;
        });
    };
    if (! base.empty() && base.size() <= 8 && extension.size() <= 3 && (dot == name.size() || ! extension.empty()) &&
        plain(base) && plain(extension))
        return 1;
    int units = 0; // UTF-16
    for (const char c : name)
    {
        const auto byte = static_cast<unsigned char>(c);
        units += (byte & 0xc0) == 0x80 ? 0 : byte >= 0xf0 ? 2 : 1;
    }
    return 1 + (units + 12) / 13;
}

std::vector<FatEntry> fatEntries(const std::string& folder)
{
    std::vector<FatEntry> out;
    if (const Dir open {::opendir(folder.c_str())}; open != nullptr)
        eachEntry(open.get(), 0, [&](const dirent64& entry, std::int64_t at) {
            if (const std::string_view name = entry.d_name; name != "." && name != "..")
                out.push_back({entry.d_name, entry.d_type == DT_DIR, sectorOf(at, name)});
            return true;
        });
    return out;
}
} // namespace base::os
