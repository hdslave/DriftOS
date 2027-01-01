// Crash-safe writes of a bundle folder or a single file (plan §11.1; v1 FMT-002, PRJ-010…014). Ported from v1
// services/store/AtomicWriter with the protocol unchanged; juce::File → std::filesystem, POSIX calls → base/os.
//
// Bundle protocol, for the bundle B = <parent>/<name> (every name stays in <parent>, nothing is written elsewhere):
//   0. write every file into the staging folder  B.tmp-<pid>-<random>/   (stagingFile / writeFile / carryOver)
//   1. seal:     sync every staged file and folder, rename staging → B.new, sync <parent>   (B.new = complete)
//   2. move-old: rename B → B.bak (when B exists), sync <parent>
//   3. install:  rename B.new → B, sync <parent>
//   4. clean:    delete B.bak, sync <parent>
// The old bundle is never deleted before the new one is in place, and at every instant one complete bundle exists
// under B, B.new or B.bak (or in two parts, see 3a below), so recover() (run by commit() itself, by the project open and by recoverLeftovers() at
// start-up) can always restore B: a staging folder is incomplete (deleted), B.new is complete (rolled forward), B.bak
// is the previous bundle (deleted once B is in place, restored when B is missing). So a B.new that is not wanted gets its
// staging name back before it is deleted.
//
// FAT32 / exFAT variant (USB sticks; Mode::Fat, detected by Mode::Auto): a directory rename there is not atomic
// across a power cut — the new directory entry is written before the old one is removed, so a torn rename leaves two
// names for one cluster chain. The same steps run, but before each of 1–3, and before commitNew()'s rename, a journal
// B.commit (a small plain file, synced) names the step in flight. recover() reads the journal: when both names of the
// in-flight rename exist, they may share clusters, so neither is ever deleted — the stale name is renamed aside to
// B.orphan-<n> (renaming never frees clusters), the newest complete bundle is installed as B, and the report asks for a
// disk check. The journal says "torn" until all of that is done. Orphans are never deleted by the app. The journal fills
// one sector and the next step is written over it, so a cut leaves the one step or the other. A single file has
// no journal: a leftover that looks the same as the finished file becomes an orphan. Nor does a renamed entry there say
// where its data is before the renamed file or folder is synced itself (base::os::syncRenamed): that comes before each
// sync of the folder it is in. The staged files are written together at seal where the kernel tells of every error then
// (syncTogether): a sync of each of a project's 18 parts would write the sector that names them up to 8 times.
//
// What the kernel finds damaged there makes the whole disk read-only. So no cut of a save of a bundle should leave
//   - a name whose clusters are free: what is deleted stays open until its name is off the medium (Erased), and the table
//     of clusters is written before the names of a new journal and of the staged files (base::os::syncTable);
//   - half a name, or one in a part of the folder that is not written yet: each new one gets its place in one sector first
//     (base::os::RoomForName), and the samples that move have theirs written in order (base::os::moveInto).
// The journal is made with empty lines before the staged files are written, and the table goes to the medium with these.
//
// FAT has no hard links either, and copying every sample of a project at each SAVE would take minutes on a stick. There a
// save of a bundle over itself does not copy the files in its folders that stay as they are: the new bundle lists them
// (kMoving; a folder that stays whole is one entry, and the new files for it wait in kAdding). Its step 2 comes first and
// renames B to B.rest, and one step follows the install:
//   3a. move:    rename each entry B.rest/x → B/x and sync it, then each new file B/.adding/x → B/x, sync the folders now
//                and then, delete B/.adding, delete B.rest and B.commit, sync <parent>, delete the list, sync B
// Until then B and B.rest are the project together.
// B.rest can have files that are nowhere else, so nothing deletes it before the moves are done: neither recover() nor an
// earlier version of the app, which deletes a B.bak that has a B beside it. Such a version takes any B.new for a whole bundle and deletes the B that
// it replaces, so there is no B.new with a list while B has its name. recover() finishes the moves first, and so does a
// writer before it writes over B or copies from it. When a file is found under both names or under none, B.rest becomes
// an orphan (B/.adding, when it is a new file). Only an empty new name beside a file that is not is moved over again.
//
// commitNew() puts a folder beside what the user has there, such as a sample folder, and recover() is not for such a place:
// it would take their "Song.bak" for its own. With beginNew() before the first file, tidyNew() clears what a cut leaves,
// and it has to know what it may delete: a folder on FAT that got longer without its new clusters being written shows what
// they held before, as names of files whose data is someone else's by now. So:
//   0. begin:    make an empty B.commit, then B.tmp-… (base::os::makeDirectory); make all its files, empty, and sync it: it
//                does not get longer any more; B.commit = "stage". Until it says so, B.tmp-… is deleted only when empty.
//   1. write the files; sync their data, then the table of clusters, then the files' entries
//   2. publish:  make an empty B; B.commit = "publish"; rename B.tmp-… over it, which changes one sector; delete B.commit
// With "publish" there, B.tmp-… is deleted only while the empty B is there. Else both can be one folder, and B is where the
// user moved it on a computer since.
//
// Before installation, a failed commit rolls back or leaves recovery files if rollback fails. A sync failure
// after installation keeps the new bundle and any backup or journal. Single files use writeFileAtomically:
// <file>.tmp-<pid>-<random> → sync → rename over the target → sync the folder. Worker threads only.
#pragma once

#include "base/Result.h"
#include "base/os/Fat.h"
#include "base/os/File.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace services::store
{
// Both can be read and hold the same. At the pace of a save.
bool sameContent(const std::filesystem::path& a, const std::filesystem::path& b);

// Install an immutable file at a fresh path in a private working or staging directory.
// Across volumes and on FAT use buffered I/O, as for an independent bundle copy.
base::Result<void> linkOrCopyFile(const std::filesystem::path& source, const std::filesystem::path& dest);

// Of the entries of a new folder on FAT: the last file (by index) in each sector that has entries, unless a folder's is there.
std::vector<std::size_t> oneInEachSector(std::span<const base::os::FatEntry> entries);

class AtomicWriter
{
public:
    using Path = std::filesystem::path;
    enum class Mode { Auto, Posix, Fat };
    enum class Step { Seal, MoveOld, Install, Move, Clean };

    explicit AtomicWriter(Path bundle, Mode mode = Mode::Auto);
    ~AtomicWriter(); // an uncommitted (or failed) writer removes its staging folder
    AtomicWriter(const AtomicWriter&) = delete;
    AtomicWriter& operator= (const AtomicWriter&) = delete;

    const Path& bundle() const noexcept { return bundle_; }
    const Path& stagingFolder() const noexcept { return staging_; }
    Mode mode() const noexcept { return mode_; }

    Path stagingFile(const Path& relativePath); // write here yourself (parent folders are created)
    // Writes one staged file in one call (the usual way: synced at once, not again at seal; or with all the others at
    // seal, see syncTogether).
    base::Result<void> writeFile(const Path& relativePath, std::span<const std::byte> bytes);
    base::Result<void> writeFile(const Path& relativePath, std::string_view text);
    // Hard-links (copies where links are refused) every file of `from` into the staging folder unless
    // `skip(relativePath)` says so or the caller already wrote it. Keeps a bundle's samples/ and unknown files.
    // On FAT the files in the folders of the writer's own bundle are moved once the new one is installed.
    base::Result<void> carryOver(const Path& from, const std::function<bool(const Path&)>& skip = {});
    // Stages independent copies of the files under a relative bundle folder.
    base::Result<void> copyFolder(const Path& from, const Path& folder);
    // Stages independent copies (never links) of every file of `from` unless `skip(relativePath)` says so or the
    // caller already wrote it; a link in `from` is not followed. A new bundle made from another app's
    // (SaveOptions::copyFrom).
    base::Result<void> copyOver(const Path& from, const std::function<bool(const Path&)>& skip = {});
    // One file into the staging folder at `relativePath`, hard-linked from `source` (copied where links are refused).
    base::Result<void> linkIn(const Path& relativePath, const Path& source);
    // Whoever wrote the staged files that are below `folder` now has flushed each: commit() does not do it again.
    void flushed(const Path& folder);
    // The bundle that this one replaces has a file of this name and size. carryOver() of it brings that along, without a
    // copy on FAT either: for a file whose name tells its content.
    bool has(const Path& relativePath, std::uintmax_t bytes) const;
    // Why every call would fail (no staging folder, or an earlier save that cannot be finished), before any work is done.
    base::Result<void> ready() const { return initError_ ? base::Result<void>(*initError_) : base::Result<void> {}; }

    // commit() calls it just before the bundle that is there moves aside. What it returns goes when the new one, with all
    // that it keeps of the old, is in its place.
    void whileAway(std::function<std::shared_ptr<void>()> hold) { hold_ = std::move(hold); }
    base::Result<void> commit();
    // The destination was installed. The result of commit still reports any subsequent sync error.
    bool installed() const noexcept { return done_; }
    // Publish a fresh directory under a parent folder lock. Existing siblings belong to the user.
    base::Result<void> commitNew();
    // For commitNew(), before the first staged file: a power cut from now on leaves what tidyNew() knows. `files`: the names
    // of all that will be staged, in no folder of their own.
    base::Result<void> beginNew(const std::vector<std::string>& files);
    // Publish a single staged file to the fresh target, preserving any existing file.
    base::Result<void> commitNewFile(const Path& name);

    struct Recovery
    {
        std::vector<std::string> actions; // what was done, for the log
        bool needsDiskCheck = false;      // FAT: a torn rename was found (orphans kept)
    };
    static Recovery recover(const Path& bundle);
    // Before `bundle` is read whole, renamed or deleted: brings over what a save that was cut off left in B.rest.
    static base::Result<void> finish(const Path& bundle);
    // On start-up: recover() every bundle with leftovers. What was done to all of them.
    static Recovery recoverLeftovers(const Path& folder, Mode mode = Mode::Auto);
    // Clears what a power cut left of writers that called beginNew(), and nothing else: the rest in `folder` is the user's.
    // One that is still at work keeps its own.
    static Recovery tidyNew(const Path& folder, Mode mode = Mode::Auto);

    static base::Result<void> writeFileAtomically(const Path& target, std::span<const std::byte> bytes);
    static base::Result<void> writeFileAtomically(const Path& target, std::string_view text);

    static Mode detectMode(const Path& folder); // Fat on vfat/msdos/exfat/fuseblk, else Posix

    // Fault injection (tests): called before each step. Crash stops there as a killed process would (nothing undone,
    // the staging folder stays); Torn (rename steps) leaves both names of the rename (a copy) and then crashes; Fail
    // makes the step fail with an I/O error (commit() undoes and reports).
    enum class Fault
    {
        None,
        Crash,
        Torn,
        Fail,
        SyncFail
    };
    void setFaultHook(std::function<Fault(Step)> hook) { faultHook_ = std::move(hook); }

    // The name that recovery gives what may share clusters with a bundle or file ("Song.sixteen.orphan-1"). To delete it
    // before the disk is checked can destroy that.
    static bool isOrphan(std::string_view name);
    // kMoving, kAdding or what is in a folder of that name, in any letters: FAT does not tell them apart.
    static bool isMoving(const Path& relativePath);

    static Path sealedOf(const Path& bundle);
    static Path backupOf(const Path& bundle);
    static Path restOf(const Path& bundle);
    static Path journalOf(const Path& bundle);
    // Bundles recoverLeftovers() looks after (B.new / B.bak / B.rest / B.commit are only touched for these).
    static constexpr const char* kBundleExtension = ".sixteen";
    static constexpr const char* kMoving = ".moving"; // in a bundle: what it still has to get from B.rest
    static constexpr const char* kAdding = ".adding"; // … and the folder with new files for what it gets
    // A package under construction in a projects folder (domain/DriftPackage): a power cut leaves it.
    static constexpr const char* kPackageWork = ".package.tmp";

private:
    enum class Stage
    {
        Copy,
        Link,
        Move // from the bundle this one replaces, after the install
    };
    base::Result<void> stageFrom(const Path& from, const Path& folder, const std::function<bool(const Path&)>& skip,
                                 Stage how);
    base::Result<void> stageFiles(const Path& from, const Path& prefix, const std::function<bool(const Path&)>& skip,
                                  Stage how);
    base::Result<void> addLater();
    std::set<std::string> moves() const; // kMoving's entries
    base::Result<void> tableFirst(const Path& folder);
    base::Result<void> syncTree(const Path& folder);
    base::Result<void> syncTogether(const Path& folder, const std::vector<Path>& files, const std::vector<Path>& needed,
                                    const std::vector<Path>& folders);
    base::Result<void> writeJournal(Step);
    Fault fault(Step step) const { return faultHook_ ? faultHook_(step) : Fault::None; }

    Path bundle_, staging_;
    Mode mode_;
    bool together_ = false; // a FAT disk that takes the staged files in one go: syncTogether()
    bool done_ = false, crashed_ = false;
    std::optional<base::os::FolderLock> atWork_; // since beginNew(): held on the staging folder
    std::optional<base::Error> initError_; // no staging folder: every call fails with it
    std::set<Path> synced_; // staged files that are on the medium already
    std::set<Path> moving_; // files of the own bundle that stay as they are
    std::set<Path> split_;     // its folders that do not move whole: something in them does not come along
    std::function<Fault(Step)> faultHook_;
    std::function<std::shared_ptr<void>()> hold_;
};

// A single file too long to hold in memory, as safe as with writeFileAtomically: it grows as <file>.tmp-<pid>-<random> in
// the file's folder and gets its name once it is whole and synced. One that is not committed is removed. A power cut can
// leave it behind: removeLeftovers().
class StagedFile
{
public:
    using Path = std::filesystem::path;
    static base::Result<StagedFile> create(const Path& target);
    ~StagedFile();
    StagedFile(StagedFile&& other) noexcept : path_(std::exchange(other.path_, {})), file_(std::move(other.file_)) {}
    StagedFile& operator= (StagedFile&&) = delete;

    base::os::OutputFile& file() noexcept { return file_; }
    base::Result<void> commit(const Path& target); // in the folder it was created in

    // Removes what interrupted writers left of files with this extension (".wav"). None may be running in the folder.
    static void removeLeftovers(const Path& folder, std::string_view extension);

private:
    StagedFile(Path path, base::os::OutputFile file) : path_(std::move(path)), file_(std::move(file)) {}
    Path path_; // empty once committed (or moved from)
    base::os::OutputFile file_;
};
} // namespace services::store
