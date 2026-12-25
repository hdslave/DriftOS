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
// under B, B.new or B.bak, so recover() (run by commit() itself, by the project open and by recoverLeftovers() at
// start-up) can always restore B: a staging folder is incomplete (deleted), B.new is complete (rolled forward), B.bak
// is the previous bundle (deleted once B is in place, restored when B is missing).
//
// FAT32 / exFAT variant (USB sticks; Mode::Fat, detected by Mode::Auto): a directory rename there is not atomic
// across a power cut — the new directory entry is written before the old one is removed, so a torn rename leaves two
// names for one cluster chain. The same steps run, but before each one a journal B.commit (a small plain file,
// synced) names the step in flight. recover() reads the journal: when both names of the in-flight rename exist, they
// may share clusters, so neither is ever deleted — the stale name is renamed aside to B.orphan-<n> (renaming never
// frees clusters), the newest complete bundle is installed as B, and the report asks for a disk check. Orphans are
// never deleted by the app.
//
// Before installation, a failed commit rolls back or leaves recovery files if rollback fails. A sync failure
// after installation keeps the new bundle and any backup or journal. Single files use writeFileAtomically:
// <file>.tmp-<pid>-<random> → sync → rename over the target → sync the folder. Worker threads only.
#pragma once

#include "base/Result.h"
#include "base/os/File.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace services::store
{
// Install an immutable file at a fresh path in a private working or staging directory.
// Across volumes and on FAT use buffered I/O, as for an independent bundle copy.
base::Result<void> linkOrCopyFile(const std::filesystem::path& source, const std::filesystem::path& dest);

class AtomicWriter
{
public:
    using Path = std::filesystem::path;
    enum class Mode { Auto, Posix, Fat };
    enum class Step { Seal, MoveOld, Install, Clean };

    explicit AtomicWriter(Path bundle, Mode mode = Mode::Auto);
    ~AtomicWriter(); // an uncommitted (or failed) writer removes its staging folder
    AtomicWriter(const AtomicWriter&) = delete;
    AtomicWriter& operator= (const AtomicWriter&) = delete;

    const Path& bundle() const noexcept { return bundle_; }
    const Path& stagingFolder() const noexcept { return staging_; }
    Mode mode() const noexcept { return mode_; }

    Path stagingFile(const Path& relativePath); // write here yourself (parent folders are created)
    // Writes one staged file in one call (the usual way: synced at once, not again at seal).
    base::Result<void> writeFile(const Path& relativePath, std::span<const std::byte> bytes);
    base::Result<void> writeFile(const Path& relativePath, std::string_view text);
    // Hard-links (copies where links are refused) every file of `from` into the staging folder unless
    // `skip(relativePath)` says so or the caller already wrote it. Keeps a bundle's samples/ and unknown files.
    base::Result<void> carryOver(const Path& from, const std::function<bool(const Path&)>& skip = {});
    // Stages independent copies of the files under a relative bundle folder.
    base::Result<void> copyFolder(const Path& from, const Path& folder);
    // Stages independent copies (never links) of every file of `from` unless `skip(relativePath)` says so or the
    // caller already wrote it; a link in `from` is not followed. A new bundle made from another app's
    // (SaveOptions::copyFrom).
    base::Result<void> copyOver(const Path& from, const std::function<bool(const Path&)>& skip = {});
    // One file into the staging folder at `relativePath`, hard-linked from `source` (copied where links are refused).
    base::Result<void> linkIn(const Path& relativePath, const Path& source);

    base::Result<void> commit();
    // The destination was installed. The result of commit still reports any subsequent sync error.
    bool installed() const noexcept { return done_; }
    // Publish a fresh directory under a parent folder lock. Existing siblings belong to the user.
    base::Result<void> commitNew();
    // Publish a single staged file to the fresh target, preserving any existing file.
    base::Result<void> commitNewFile(const Path& name);

    struct Recovery
    {
        std::vector<std::string> actions; // what was done, for the log
        bool needsDiskCheck = false;      // FAT: a torn rename was found (orphans kept)
    };
    static Recovery recover(const Path& bundle);
    static void recoverLeftovers(const Path& folder); // on start-up: recover() every bundle with leftovers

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

    static Path sealedOf(const Path& bundle);
    static Path backupOf(const Path& bundle);
    static Path journalOf(const Path& bundle);
    // Bundles recoverLeftovers() looks after (B.new / B.bak / B.commit are only touched for these).
    static constexpr const char* kBundleExtension = ".sixteen";

private:
    base::Result<void> stageFiles(const Path& from, const Path& prefix, const std::function<bool(const Path&)>& skip,
                                  bool allowLinks);
    base::Result<void> syncTree(const Path& folder);
    base::Result<void> writeJournal(Step);
    Fault fault(Step step) const { return faultHook_ ? faultHook_(step) : Fault::None; }

    Path bundle_, staging_;
    Mode mode_;
    bool done_ = false, crashed_ = false;
    std::optional<base::Error> initError_; // no staging folder: every call fails with it
    std::vector<Path> synced_; // staged files already synced by writeFile
    std::function<Fault(Step)> faultHook_;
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
