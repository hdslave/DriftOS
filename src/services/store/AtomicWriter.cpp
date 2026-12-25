#include "services/store/AtomicWriter.h"
#include "services/store/InstallFile.h"
#include "services/store/Pace.h"

#include "base/os/File.h"
#include "base/os/Process.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <random>
#include <optional>
#include <set>
#include <system_error>

namespace services::store
{
namespace fs = std::filesystem;
using base::Result;

namespace
{
std::string str(const fs::path& p) { return p.string(); }

std::span<const std::byte> bytesOf(std::string_view text)
{
    return {reinterpret_cast<const std::byte*>(text.data()), text.size()};
}

bool present(const fs::path& p)
{
    std::error_code ec;
    return fs::exists(fs::symlink_status(p, ec));
}
bool isFolder(const fs::path& p)
{
    std::error_code ec;
    return fs::is_directory(fs::symlink_status(p, ec));
}
bool isPlainFile(const fs::path& p)
{
    std::error_code ec;
    return fs::is_regular_file(fs::symlink_status(p, ec));
}
void erase(const fs::path& p)
{
    std::error_code ec;
    fs::remove_all(p, ec);
}
std::error_code renamePath(const fs::path& from, const fs::path& to)
{
    std::error_code ec;
    fs::rename(from, to, ec);
    return ec;
}
void syncFolder(const fs::path& folder) { static_cast<void>(base::os::syncDirectory(str(folder))); }

Result<void> failure(const std::string& what, const fs::path& p, std::error_code error)
{
    return base::Error {"Could not save: cannot " + what + " " + str(p) + " (" + error.message() + ")", error.message(),
                        error.value()};
}
Result<void> failure(const std::string& what, const base::Error& e)
{
    return base::Error {"Could not save: cannot " + what + " " + e.detail, e.detail, e.code};
}

Result<void> makeFolders(const fs::path& folder)
{
    std::error_code ec;
    fs::create_directories(folder, ec);
    return ec ? failure("create", folder, ec) : Result<void> {};
}

// Copies contents, including on mounts without hard links.
Result<void> copyFile(const fs::path& from, const fs::path& to)
{
    if (auto r = base::os::copyFile(str(from), str(to), []() noexcept { Pace::point(64 * 1024); }); ! r)
        return failure("copy", r.error());
    return {};
}

std::string uniqueSuffix()
{
    std::random_device random;
    char hex[9];
    std::snprintf(hex, sizeof hex, "%08x", static_cast<unsigned>(random()));
    return std::to_string(base::os::processId()) + "-" + hex;
}

bool isHex8(std::string_view s)
{
    return s.size() == 8 && s.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

// "<base>.tmp-<pid>-<8 hex>" → base, else "".
std::string tmpBase(const std::string& name)
{
    const auto at = name.rfind(".tmp-");
    if (at == std::string::npos || at == 0)
        return {};
    const std::string_view rest = std::string_view(name).substr(at + 5);
    const auto dash = rest.find('-');
    if (dash == std::string_view::npos || dash == 0 ||
        rest.substr(0, dash).find_first_not_of("0123456789") != std::string_view::npos || ! isHex8(rest.substr(dash + 1)))
        return {};
    return name.substr(0, at);
}

const char* stepName(AtomicWriter::Step s)
{
    switch (s)
    {
        case AtomicWriter::Step::Seal: return "seal";
        case AtomicWriter::Step::MoveOld: return "move-old";
        case AtomicWriter::Step::Install: return "install";
        case AtomicWriter::Step::Clean: return "clean";
    }
    return "?";
}

std::string readSmallFile(const fs::path& p)
{
    auto r = base::os::readFile(str(p), 4096);
    if (! r)
        return {};
    return {reinterpret_cast<const char*>(r.value().data()), r.value().size()};
}

// Recovery of one bundle (see AtomicWriter.h). `keep` = a staging folder name never touched (the caller's own).
class Recoverer
{
public:
    Recoverer(const fs::path& bundle, std::string keep)
        : b_(bundle), n_(AtomicWriter::sealedOf(bundle)), k_(AtomicWriter::backupOf(bundle)),
          j_(AtomicWriter::journalOf(bundle)), parent_(bundle.parent_path()), keep_(std::move(keep)),
          fat_(AtomicWriter::detectMode(parent_) == AtomicWriter::Mode::Fat)
    {
    }

    AtomicWriter::Recovery run()
    {
        std::string phase, staged;
        if (isPlainFile(j_))
        {
            const auto text = readSmallFile(j_);
            std::size_t pos = 0;
            const auto word = [&]
            {
                while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\n' || text[pos] == '\r'))
                    ++pos;
                const auto start = pos;
                while (pos < text.size() && text[pos] != ' ' && text[pos] != '\n' && text[pos] != '\r')
                    ++pos;
                return text.substr(start, pos - start);
            };
            phase = word();
            staged = word();
            // The journal is read from the volume (a USB stick can carry anything): only a staging folder of this
            // bundle, by its own name, may be set aside — never a path elsewhere ("seal ../../x") nor the bundle.
            if (staged.find_first_of("/\\") != std::string::npos || tmpBase(staged) != b_.filename().string())
                staged.clear();
        }
        // FAT journal: both names of the rename in flight exist → it may have been torn (shared clusters).
        if (phase == "seal" && ! staged.empty() && staged != keep_ && present(parent_ / staged) && present(n_))
        {
            orphan(parent_ / staged);
            orphan(n_);
            r_.needsDiskCheck = true;
        }
        else if (phase == "move-old" && present(b_) && present(k_))
        {
            orphan(b_);
            orphan(k_);
            r_.needsDiskCheck = true;
        }
        else if (phase == "install" && present(n_) && present(b_))
        {
            orphan(n_);
            r_.needsDiskCheck = true;
        }

        std::error_code ec;
        std::vector<fs::path> stale;
        for (const auto& entry : fs::directory_iterator(parent_, ec))
        {
            const auto name = entry.path().filename().string();
            if (name != keep_ && tmpBase(name) == b_.filename().string())
                stale.push_back(entry.path());
        }
        for (const auto& p : stale)
        {
            erase(p);
            note("removed the incomplete staging " + str(p));
        }

        if (isFolder(n_))
        {
            if (present(b_) && present(k_)) // impossible with atomic renames; a torn FAT rename without its journal
            {
                orphan(k_);
                r_.needsDiskCheck = true;
            }
            if (present(b_))
            {
                journal("move-old");
                if (const auto e = renamePath(b_, k_))
                    return failed("move " + str(b_) + " aside", e.message());
                syncFolder(parent_);
            }
            journal("install");
            if (const auto e = renamePath(n_, b_))
                return failed("install " + str(n_), e.message());
            syncFolder(parent_);
            note("completed the interrupted save of " + str(b_));
        }
        if (present(k_))
        {
            if (present(b_))
            {
                journal("clean");
                erase(k_);
                note("removed the previous version " + str(k_));
            }
            else if (const auto e = renamePath(k_, b_))
                return failed("restore " + str(k_), e.message());
            else
                note("restored the previous version of " + str(b_));
        }
        if (isPlainFile(j_))
            fs::remove(j_, ec);
        syncFolder(parent_);
        return r_;
    }

private:
    void note(std::string s) { r_.actions.push_back(std::move(s)); }
    AtomicWriter::Recovery failed(const std::string& what, const std::string& error)
    {
        note("could not " + what + ": " + error);
        return r_;
    }
    void journal(const char* phase)
    {
        if (fat_)
            static_cast<void>(base::os::writeFileSynced(str(j_), bytesOf(phase)));
    }
    void orphan(const fs::path& f)
    {
        for (int i = 1;; ++i)
        {
            const auto target = parent_ / (b_.filename().string() + ".orphan-" + std::to_string(i));
            if (present(target))
                continue;
            if (const auto e = renamePath(f, target))
                note("could not set " + str(f) + " aside: " + e.message());
            else
                note("kept " + str(f) + " as " + str(target) + " (possibly cross-linked: check the disk)");
            return;
        }
    }

    fs::path b_, n_, k_, j_, parent_;
    std::string keep_;
    bool fat_;
    AtomicWriter::Recovery r_;
};
} // namespace

Result<void> linkOrCopyFile(const fs::path& source, const fs::path& dest)
{
    std::error_code ec;
    fs::create_hard_link(source, dest, ec);
    if (! ec)
        return {};
    if (present(dest))
        return failure("create", dest, std::make_error_code(std::errc::file_exists));
    return copyFile(source, dest);
}

AtomicWriter::AtomicWriter(Path bundle, Mode mode) : bundle_(std::move(bundle)), mode_(mode)
{
    if (bundle_.has_filename() == false)
        bundle_ = bundle_.parent_path();
    const auto parent = bundle_.parent_path();
    if (mode_ == Mode::Auto)
        mode_ = detectMode(parent);
    staging_ = parent / (bundle_.filename().string() + ".tmp-" + uniqueSuffix());
    if (! isFolder(parent))
    {
        const auto why = "The folder " + str(parent) + " does not exist";
        initError_ = base::Error {"Could not save: " + why, why};
        return;
    }
    std::error_code ec;
    Pace::rest(); // the save was built in memory: from here on it writes
    if (! fs::create_directory(staging_, ec) && ! ec)
        ec = std::make_error_code(std::errc::file_exists);
    Pace::rest();
    if (ec) // the staging folder is no name the user knows: its path is for the log
        initError_ = base::Error {
            "Could not save " + bundle_.stem().string() + ": " + base::os::systemReason(ec.value()),
            "Cannot create " + str(staging_) + ": " + ec.message(), ec.value()};
}

AtomicWriter::~AtomicWriter()
{
    if (! done_ && ! crashed_ && present(staging_))
        erase(staging_);
}

AtomicWriter::Path AtomicWriter::sealedOf(const Path& b) { return b.parent_path() / (b.filename().string() + ".new"); }
AtomicWriter::Path AtomicWriter::backupOf(const Path& b) { return b.parent_path() / (b.filename().string() + ".bak"); }
AtomicWriter::Path AtomicWriter::journalOf(const Path& b)
{
    return b.parent_path() / (b.filename().string() + ".commit");
}

AtomicWriter::Path AtomicWriter::stagingFile(const Path& relativePath)
{
    auto f = staging_ / relativePath;
    (void) makeFolders(f.parent_path());
    return f;
}

Result<void> AtomicWriter::writeFile(const Path& relativePath, std::span<const std::byte> bytes)
{
    if (initError_)
        return *initError_;
    if (relativePath.is_absolute() || relativePath.lexically_normal().string().starts_with(".."))
        return Result<void>::failure("Could not save: " + relativePath.string() + " is outside the bundle");
    const auto f = staging_ / relativePath;
    if (auto r = makeFolders(f.parent_path()); ! r)
        return r;
    if (auto r = base::os::writeFileSynced(str(f), bytes); ! r)
        return failure("write", r.error());
    synced_.push_back(f);
    Pace::rest();
    return {};
}

Result<void> AtomicWriter::writeFile(const Path& relativePath, std::string_view text)
{
    return writeFile(relativePath, bytesOf(text));
}

Result<void> AtomicWriter::carryOver(const Path& from, const std::function<bool(const Path&)>& skip)
{
    return stageFiles(from, {}, skip, true);
}

Result<void> AtomicWriter::copyOver(const Path& from, const std::function<bool(const Path&)>& skip)
{
    return stageFiles(from, {}, skip, false);
}

Result<void> AtomicWriter::copyFolder(const Path& from, const Path& folder)
{
    if (folder.empty() || folder.is_absolute() || folder.lexically_normal().string().starts_with(".."))
        return Result<void>::failure("Could not save: " + str(folder) + " is outside the bundle");
    return stageFiles(from / folder, folder, {}, false);
}

Result<void> AtomicWriter::stageFiles(const Path& from, const Path& prefix, const std::function<bool(const Path&)>& skip,
                                      bool allowLinks)
{
    if (initError_)
        return *initError_;
    std::error_code ec;
    const auto status = fs::symlink_status(from, ec);
    if (ec == std::errc::no_such_file_or_directory)
        return {};
    if (ec)
        return failure("read", from, ec);
    if (! fs::is_directory(status))
        return {};
    for (auto it = fs::recursive_directory_iterator(from, ec); ! ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
    {
        const auto entryStatus = it->symlink_status(ec);
        if (ec)
            break;
        if (! fs::is_regular_file(entryStatus))
            continue; // folders are made as needed; a link is never followed out of the bundle
        const auto rel = it->path().lexically_relative(from);
        if (skip && skip(rel))
            continue;
        const auto dst = staging_ / prefix / rel;
        if (present(dst))
            continue; // the caller wrote a newer version
        if (auto r = makeFolders(dst.parent_path()); ! r)
            return r;
        if (auto r = allowLinks ? linkOrCopyFile(it->path(), dst) : copyFile(it->path(), dst); ! r)
            return r;
        Pace::point();
    }
    if (ec)
        return failure("read", from, ec);
    return {};
}

Result<void> AtomicWriter::linkIn(const Path& relativePath, const Path& source)
{
    if (initError_)
        return *initError_;
    if (relativePath.is_absolute() || relativePath.lexically_normal().string().starts_with(".."))
        return Result<void>::failure("Could not save: " + relativePath.string() + " is outside the bundle");
    const auto f = staging_ / relativePath;
    if (auto r = makeFolders(f.parent_path()); ! r)
        return r;
    return linkOrCopyFile(source, f);
}

Result<void> AtomicWriter::syncTree(const Path& folder)
{
    std::vector<Path> folders;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(folder, ec); ! ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
    {
        if (it->is_directory(ec))
        {
            folders.push_back(it->path());
            continue;
        }
        if (std::find(synced_.begin(), synced_.end(), it->path()) != synced_.end())
            continue;
        if (auto r = base::os::syncFile(str(it->path())); ! r)
            return failure("flush", r.error());
        Pace::point();
    }
    if (ec)
        return failure("read", folder, ec);
    folders.push_back(folder);
    for (const auto& f : folders)
        if (auto r = base::os::syncDirectory(str(f)); ! r)
            return failure("flush", r.error());
    return {};
}

Result<void> AtomicWriter::writeJournal(Step step)
{
    if (mode_ != Mode::Fat)
        return {};
    std::string text = stepName(step);
    if (step == Step::Seal)
        text += " " + staging_.filename().string();
    if (auto r = base::os::writeFileSynced(str(journalOf(bundle_)), bytesOf(text)); ! r)
        return failure("write", r.error());
    return {};
}

Result<void> AtomicWriter::commitNew()
{
    if (done_ || crashed_ || initError_)
        return Result<void>::failure("Cannot publish the staged folder", initError_ ? initError_->detail : "");
    if (auto r = syncTree(staging_); ! r)
        return r;
    if (present(bundle_))
        return Result<void>::failure("The destination already exists", str(bundle_));
    if (const auto e = renamePath(staging_, bundle_))
        return failure("publish", bundle_, e);
    done_ = true;
    return base::os::syncDirectory(str(bundle_.parent_path()));
}

Result<void> installNewFile(const fs::path& file, const fs::path& target)
{
    std::error_code ec;
    fs::create_hard_link(file, target, ec);
    if (ec)
    {
        if (ec != std::errc::operation_not_permitted && ec != std::errc::not_supported)
            return failure("publish", target, ec);
        // FAT has no hard links. Claim a fresh name exclusively before installing the completed file.
        auto* reserved = std::fopen(str(target).c_str(), "wbx");
        if (reserved == nullptr)
            return failure("reserve", target, {errno, std::generic_category()});
        std::fclose(reserved);
        if (auto moved = base::os::replaceFile(str(file), str(target)); ! moved)
        {
            fs::remove(target, ec);
            return moved;
        }
    }
    return {};
}

Result<void> AtomicWriter::commitNewFile(const Path& name)
{
    if (initError_ || done_ || crashed_ || name.empty() || name != name.filename() ||
        ! isPlainFile(staging_ / name))
        return Result<void>::failure("Cannot publish the staged file", initError_ ? initError_->detail : "");
    const auto file = staging_ / name;
    if (auto synced = base::os::syncFile(str(file)); ! synced)
        return synced;
    if (auto installed = installNewFile(file, bundle_); ! installed)
        return installed;
    erase(staging_);
    done_ = true;
    return base::os::syncDirectory(str(bundle_.parent_path()));
}

Result<void> AtomicWriter::commit()
{
    if (done_ || crashed_)
        return Result<void>::failure("Could not save: this writer was already committed");
    if (initError_)
        return *initError_;
    if (present(bundle_) && ! isFolder(bundle_))
        return Result<void>::failure("Could not save: " + str(bundle_) + " is a file, not a project folder");

    const auto parent = bundle_.parent_path();
    const auto sealed = sealedOf(bundle_), backup = backupOf(bundle_);
    // An earlier interrupted save of this bundle is finished (or undone) first, so the names below are free.
    Recoverer(bundle_, staging_.filename().string()).run();
    if (present(sealed) || present(backup))
        return Result<void>::failure("Could not save: " + str(sealed) + " or " + str(backup) +
                                     " is left from an earlier save and cannot be removed");

    std::optional<Step> syncFault;
    const auto syncParent = [&](Step step) -> Result<void>
    {
        if (syncFault == step)
            return failure("sync", parent, std::make_error_code(std::errc::io_error));
        if (auto result = base::os::syncDirectory(str(parent)); ! result)
            return failure("sync", result.error());
        return {};
    };
    // Runs the fault hook of one step: true = stop now (the result is in `out`).
    Result<void> out;
    const auto injected = [&](Step step, const Path& from, const Path& to) -> bool
    {
        switch (fault(step))
        {
            case Fault::None: return false;
            case Fault::SyncFail:
                syncFault = step;
                return false;
            case Fault::Torn:
                if (isFolder(from))
                {
                    std::error_code ec;
                    fs::copy(from, to, fs::copy_options::recursive, ec);
                }
                [[fallthrough]];
            case Fault::Crash:
                crashed_ = true;
                out = Result<void>::failure("simulated crash before " + std::string(stepName(step)));
                return true;
            case Fault::Fail:
                out = failure(stepName(step), from, std::make_error_code(std::errc::io_error));
                return true;
        }
        return false;
    };
    const auto cleanup = [&]
    {
        erase(staging_);
        erase(sealed);
        std::error_code ec;
        fs::remove(journalOf(bundle_), ec);
        syncFolder(parent);
    };

    // 1. seal
    if (auto r = writeJournal(Step::Seal); ! r)
        return cleanup(), r;
    if (auto r = syncTree(staging_); ! r)
        return cleanup(), r;
    if (injected(Step::Seal, staging_, sealed))
        return crashed_ ? out : (cleanup(), out);
    if (const auto e = renamePath(staging_, sealed))
        return cleanup(), failure("rename", staging_, e);
    if (auto r = syncParent(Step::Seal); ! r)
        return cleanup(), r;

    // 2. move the old bundle aside
    const bool hadOld = present(bundle_);
    if (hadOld)
    {
        if (auto r = writeJournal(Step::MoveOld); ! r)
            return cleanup(), r;
        if (injected(Step::MoveOld, bundle_, backup))
            return crashed_ ? out : (cleanup(), out);
        if (const auto e = renamePath(bundle_, backup))
            return cleanup(), failure("move aside", bundle_, e);
        if (auto r = syncParent(Step::MoveOld); ! r)
        {
            if (! renamePath(backup, bundle_))
                cleanup();
            else
                crashed_ = true; // keep the journal and backup for recovery
            return r;
        }
    }

    // 3. install
    const auto undoMove = [&]
    {
        if (hadOld && present(backup) && ! present(bundle_))
            renamePath(backup, bundle_);
        cleanup();
    };
    if (auto r = writeJournal(Step::Install); ! r)
        return undoMove(), r;
    if (injected(Step::Install, sealed, bundle_))
        return crashed_ ? out : (undoMove(), out);
    if (const auto e = renamePath(sealed, bundle_))
        return undoMove(), failure("install", sealed, e);
    done_ = true; // once installed, keep the old bundle and journal unless the rename is durable
    if (auto r = syncParent(Step::Install); ! r)
        return r;

    // 4. clean
    if (hadOld)
    {
        static_cast<void>(writeJournal(Step::Clean)); // without it recovery still sees B + B.bak and deletes B.bak
        const auto cleanFault = fault(Step::Clean);
        if (cleanFault == Fault::Crash || cleanFault == Fault::Torn)
        {
            crashed_ = true;
            return Result<void>::failure("simulated crash before clean");
        }
        if (cleanFault == Fault::None)
            erase(backup); // a failure only leaves B.bak for the next recovery
    }
    std::error_code ec;
    fs::remove(journalOf(bundle_), ec);
    syncFolder(parent);
    return {};
}

AtomicWriter::Recovery AtomicWriter::recover(const Path& bundle) { return Recoverer(bundle, {}).run(); }

void AtomicWriter::recoverLeftovers(const Path& folder)
{
    std::set<std::string> bundles;
    std::vector<Path> partialFiles;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(folder, ec))
    {
        const auto name = entry.path().filename().string();
        if (const auto base = tmpBase(name); ! base.empty())
        {
            if (isPlainFile(entry.path()))
                partialFiles.push_back(entry.path()); // a single-file write that never reached its rename
            else
                bundles.insert(base);
            continue;
        }
        for (const std::string_view suffix : {".new", ".bak", ".commit"})
            if (name.size() > suffix.size() && name.ends_with(suffix))
            {
                const auto base = name.substr(0, name.size() - suffix.size());
                if (base.ends_with(kBundleExtension))
                    bundles.insert(base);
            }
    }
    for (const auto& p : partialFiles)
        fs::remove(p, ec);
    for (const auto& base : bundles)
        recover(folder / base);
}

Result<void> AtomicWriter::writeFileAtomically(const Path& target, std::span<const std::byte> bytes)
{
    const auto folder = target.parent_path().empty() ? Path(".") : target.parent_path();
    const auto tmp = folder / (target.filename().string() + ".tmp-" + uniqueSuffix());
    std::error_code ec;
    if (auto r = base::os::writeFileSynced(str(tmp), bytes); ! r)
    {
        fs::remove(tmp, ec);
        return failure("write", r.error());
    }
    if (auto r = base::os::replaceFile(str(tmp), str(target)); ! r)
    {
        fs::remove(tmp, ec);
        return failure("replace", r.error());
    }
    if (auto r = base::os::syncDirectory(str(folder)); ! r)
        return failure("sync", r.error());
    return {};
}

Result<void> AtomicWriter::writeFileAtomically(const Path& target, std::string_view text)
{
    return writeFileAtomically(target, bytesOf(text));
}

base::Result<StagedFile> StagedFile::create(const Path& target)
{
    auto path = target.parent_path() / (target.filename().string() + ".tmp-" + uniqueSuffix());
    auto file = base::os::OutputFile::create(str(path));
    if (! file)
        return failure("write", file.error()).error();
    return StagedFile(std::move(path), std::move(file.value()));
}

StagedFile::~StagedFile()
{
    std::error_code ec;
    if (! path_.empty())
        fs::remove(path_, ec);
}

Result<void> StagedFile::commit(const Path& target)
{
    if (auto r = file_.sync(); ! r)
        return failure("write", r.error());
    if (auto r = base::os::replaceFile(str(path_), str(target)); ! r)
        return failure("replace", r.error());
    path_.clear();
    if (auto r = base::os::syncDirectory(str(target.parent_path())); ! r)
        return failure("sync", r.error());
    return {};
}

void StagedFile::removeLeftovers(const Path& folder, std::string_view extension)
{
    std::error_code ec;
    std::vector<Path> stale;
    for (const auto& entry : fs::directory_iterator(folder, ec))
        if (Path(tmpBase(entry.path().filename().string())).extension() == extension && isPlainFile(entry.path()))
            stale.push_back(entry.path());
    for (const auto& path : stale)
        fs::remove(path, ec);
}

AtomicWriter::Mode AtomicWriter::detectMode(const Path& folder)
{
    const auto type = base::os::fileSystemType(str(folder));
    return type == "vfat" || type == "msdos" || type == "exfat" || type == "fuseblk" ? Mode::Fat : Mode::Posix;
}
} // namespace services::store
