// What a FAT disk (a USB stick) needs so that a power cut leaves nothing that the kernel takes for damage: it makes the
// whole disk read-only then. services/store/AtomicWriter saves projects with these. On other file systems they do nothing.
#pragma once

#include "base/Result.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace base::os
{
bool onFat(const std::string& path); // FAT32, not exFAT

// The table that says which clusters are taken, and no name, to the medium. Before the sync of a new file in `folder` that
// holds something: this writes its name ahead of the table, and a cut in between would leave the name of a file whose
// clusters are free.
Result<void> syncTable(const std::string& folder);

// Keeps a file or a folder open: when its name is deleted, its clusters are free only once this is gone.
class HeldOpen
{
public:
    static std::optional<HeldOpen> open(const std::string& path);
    ~HeldOpen();
    HeldOpen(HeldOpen&& other) noexcept;
    HeldOpen& operator= (HeldOpen&&) = delete;

private:
    explicit HeldOpen(int fd) noexcept : fd_(fd) {}
    int fd_;
};

// A long name takes several entries of its folder, which can lie in two sectors. When a cut leaves only the second one, the
// file has a short name that nobody looks for, or it stands behind the end of the folder, which is damage. The same when
// the folder got longer for it and that part is not written yet. There are two ways to avoid that.
//
// For a rename within a folder, or a new file or folder: while this is there, the next new name like `path` goes into one
// sector, and what is before it is on the medium. So the sync of what gets the name writes all of it or nothing. Nothing to
// do for a name that is there already. One of more than 195 letters fits into no sector and gets no such place.
class RoomForName
{
public:
    explicit RoomForName(const std::string& path);
    ~RoomForName();
    RoomForName(const RoomForName&) = delete;
    RoomForName& operator= (const RoomForName&) = delete;

    // It would go into one sector as it is, and it may get to the medium together with others that roomAhead() was for.
    static bool fits(const std::string& path);

private:
    void release() noexcept;

    std::vector<std::string> taken_; // empty files in the entries that lie across two sectors
};

// Before new names of so many entries in all come into `folder`: has the entries there ready for them, and `spare` more when
// that takes a sync of the folder.
void roomAhead(const std::string& folder, int entries, int spare = 0);

// Gives the file or folder `from` the name `to`, which is free and in another folder, and syncs it: for many that come one
// after the other. A folder gets a place as above, if there is one. For a file that would take longer than its rename, so the beginning of
// its name goes to the medium first, and all of `to`'s folder where that got longer. A cut leaves the old name then, the new
// one, both, or the old one and an empty file.
Result<void> moveInto(const std::string& from, const std::string& to);

// During recovery of a project or import folder, discard only an abandoned, empty FAT name reservation.
void discardFatReservation(const std::string& folder, std::string_view name);

// How many entries of a folder a name takes: a long name has several, and then comes the one with the length and the place.
int fatSlots(std::string_view name) noexcept;

// What a folder lists, with the sector of the folder that has the entry itself (the last of its name's). That is what the
// sync of a new file writes of the folder. Not for the topmost folder of a disk.
struct FatEntry
{
    std::string name;
    bool folder = false;
    std::int64_t sector = 0;
};
std::vector<FatEntry> fatEntries(const std::string& folder);
} // namespace base::os
