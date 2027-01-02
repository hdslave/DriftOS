#include "services/store/AtomicWriter.h"
#include "services/store/InstallFile.h"
#include "services/store/Pace.h"

#include "services/library/Locations.h"

#include "base/Log.h"
#include "base/os/Fat.h"
#include "base/os/File.h"
#include "base/os/Process.h"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <optional>
#include <set>
#include <system_error>
#include <vector>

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
bool isEmptyFile(const fs::path& p)
{
    std::error_code ec;
    return isPlainFile(p) && fs::file_size(p, ec) == 0 && ! ec;
}
// What is at `p`. Nothing: the disk does not say, which is not the same as nothing there.
std::optional<fs::file_type> look(const fs::path& p)
{
    std::error_code ec;
    const auto type = fs::symlink_status(p, ec).type();
    return type == fs::file_type::none ? std::nullopt : std::optional(type);
}
void erase(const fs::path& p)
{
    std::error_code ec;
    fs::remove_all(p, ec);
}
std::error_code renamePath(const fs::path& from, const fs::path& to)
{
    std::error_code ec;
    const base::os::RoomForName room(str(to));
    fs::rename(from, to, ec);
    return ec;
}
void syncFolder(const fs::path& folder) { static_cast<void>(base::os::syncDirectory(str(folder))); }
// After the rename of `p` in its folder.
Result<void> syncMoved(const fs::path& p)
{
    if (auto r = base::os::syncRenamed(str(p)); ! r)
        return r;
    return base::os::syncDirectory(str(p.parent_path()));
}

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

// Renamed out of the way, for good: whatever shares its clusters with it keeps them. Its new name, or `f` if that failed.
fs::path setAside(const fs::path& f, const fs::path& of, std::error_code& ec)
{
    for (int i = 1;; ++i)
    {
        auto target = of.parent_path() / (of.filename().string() + ".orphan-" + std::to_string(i));
        if (present(target))
            continue;
        ec = renamePath(f, target);
        if (ec)
            return f;
        static_cast<void>(base::os::syncRenamed(str(target)));
        return target;
    }
}

// Both can be names of one file: a rename was cut off, and to delete one would free the data of the other. They have the
// same size and the same bytes at both ends.
bool mayBeOneFile(const fs::path& a, const fs::path& b)
{
    if (! isPlainFile(a) || ! isPlainFile(b))
        return false;
    const auto x = base::os::InputFile::open(str(a)), y = base::os::InputFile::open(str(b));
    if (! x || ! y)
        return true; // who knows
    if (x->size() != y->size() || x->size() == 0)
        return false;
    constexpr std::int64_t kEnd = 64 * 1024;
    const auto bytes = static_cast<std::size_t>(std::min(x->size(), kEnd));
    std::vector<std::byte> one(bytes), other(bytes);
    for (const std::int64_t at : {std::int64_t {0}, x->size() - static_cast<std::int64_t>(bytes)})
    {
        if (x->read(at, one.data(), bytes) != bytes || y->read(at, other.data(), bytes) != bytes)
            return true;
        if (one != other)
            return false;
    }
    return true;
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
        case AtomicWriter::Step::Move: return "move";
        case AtomicWriter::Step::Clean: return "clean";
    }
    return "?";
}

constexpr std::size_t kMostMoving = 16u << 20;  // of kMoving: far more names than a project has files
constexpr std::uint64_t kRoomToMove = 256u << 10; // for the folders that get more names; a cluster is 64 KB at most

// The journal fills one sector, and the next step's goes where it is: one write in place of the five that a new file costs,
// and at no time an empty one. After kTorn there is no more, which an earlier version of the app relies on: such a one is
// short. It is cut off only when empty lines follow, so a power cut leaves no old letters behind kTorn.
// A new one that holds something: its clusters are taken on the medium before its name is there (syncTable).
constexpr std::size_t kSector = 512;

Result<void> writeJournalFile(const fs::path& journal, std::string_view step)
{
    std::string text(step);
    if (text.size() < kSector)
        text.resize(kSector, '\n');
    const bool torn = step.find('\n') != std::string_view::npos;
    auto replaced = base::os::overwriteFileSynced(str(journal), bytesOf(text));
    if (torn)
    {
        text = step;
        if (replaced && replaced.value())
            replaced = base::os::overwriteFileSynced(str(journal), bytesOf(text));
    }
    if (! replaced)
        return replaced.error();
    if (replaced.value())
        return {};
    auto file = [&]
    {
        const base::os::RoomForName room(str(journal));
        return base::os::OutputFile::create(str(journal));
    }();
    if (! file)
        return file.error();
    if (auto r = file->write(0, bytesOf(text)); ! r)
        return r;
    if (auto r = base::os::syncTable(str(journal.parent_path())); ! r)
        return r;
    if (auto r = file->sync(); ! r)
        return r;
    return base::os::syncDirectory(str(journal.parent_path()));
}

std::string readSmallFile(const fs::path& p)
{
    auto r = base::os::readFile(str(p), 4096);
    if (! r)
        return {};
    return {reinterpret_cast<const char*>(r.value().data()), r.value().size()};
}

// What a journal says: the step and the staging folder, whose name can have spaces, then kTorn on a line of its own when a
// recovery that was cut off itself found it so.
struct Journal
{
    std::string step, staged;
    bool torn = false;
};
constexpr std::string_view kTorn = "torn";
constexpr std::string_view kPublish = "publish"; // commitNew()'s rename
constexpr std::string_view kStage = "stage";     // beginNew(): the staging folder can be deleted

// Read from the volume, and a USB stick can carry anything: only a staging folder of `bundle`, by its own name, never a path
// elsewhere ("seal ../../x") nor the bundle.
Journal readJournal(const fs::path& journal, const fs::path& bundle)
{
    const auto text = readSmallFile(journal);
    const auto line = text.substr(0, text.find('\n'));
    const auto space = std::min(line.find(' '), line.size());
    Journal out {line.substr(0, space), line.substr(std::min(space + 1, line.size()))};
    if (auto more = std::string_view(text).substr(std::min(line.size() + 1, text.size())); ! more.empty())
        out.torn = more.substr(0, more.find_first_of(std::string_view("\n\0", 2))) == kTorn; // zeros: a cut shortened it
    if (out.staged.find_first_of("/\\") != std::string::npos || tmpBase(out.staged) != bundle.filename().string())
        out.staged.clear();
    return out;
}

// FAT takes a name whose clusters are free for an error, and the kernel makes the disk read-only then. So the names go from
// the medium first: what is deleted keeps its clusters for as long as it is open.
class Erased
{
public:
    Erased() = default;
    ~Erased() { static_cast<void>(flush()); }
    Erased(const Erased&) = delete;
    Erased& operator=(const Erased&) = delete;

    // A file, or a folder with all that is in it.
    void add(const fs::path& p)
    {
        if (! present(p))
            return;
        within_.push_back(p.parent_path());
        remove(p, isFolder(p));
        within_.pop_back();
        touched_.insert(p.parent_path());
    }

    // The names go from the medium. Then the clusters are free, which the next sync on the disk writes.
    Result<void> flush()
    {
        Result<void> out;
        const auto sync = [&](const fs::path& folder)
        {
            if (auto r = base::os::syncDirectory(str(folder)); ! r && out)
                out = r;
        };
        std::for_each(within_.rbegin(), within_.rend(), sync);
        std::for_each(touched_.begin(), touched_.end(), sync);
        touched_.clear();
        held_.clear();
        return out;
    }

private:
    static constexpr std::size_t kOpen = 64;

    void remove(const fs::path& p, bool folder)
    {
        std::error_code ec;
        if (folder)
        {
            std::vector<std::pair<fs::path, bool>> inside;
            for (auto it = fs::directory_iterator(p, ec); ! ec && it != fs::directory_iterator(); it.increment(ec))
                inside.emplace_back(it->path(), isFolder(it->path()));
            within_.push_back(p);
            for (const auto& [one, inner] : inside)
                remove(one, inner);
            within_.pop_back();
        }
        if (auto open = base::os::HeldOpen::open(str(p)))
            held_.push_back(std::move(*open));
        fs::remove(p, ec);
        if (held_.size() >= kOpen)
            static_cast<void>(flush());
    }

    std::set<fs::path> touched_;   // the folders that had what was added
    std::vector<fs::path> within_; // while one is deleted: the folder that has it, and those in it that are not empty yet
    std::vector<base::os::HeldOpen> held_;
};

// What a cut leaves, or a save gave up. `fat`: as above.
void erase(const fs::path& p, bool fat)
{
    if (fat && present(p))
        Erased().add(p);
    else
        erase(p);
}

// The caller holds the lock on it, and with that its own clusters.
void eraseStaged(const fs::path& staging)
{
    std::error_code ec;
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(staging, ec))
        files.push_back(entry.path());
    {
        Erased erased;
        for (const auto& f : files)
        {
            erased.add(f);
            Pace::point();
        }
    }
    static_cast<void>(base::os::removeDirectory(str(staging)));
}

void eraseJournal(const fs::path& journal)
{
    if (isPlainFile(journal))
        Erased().add(journal);
}

// Takes the name from an empty folder or an empty file, and from nothing else.
void removeEmpty(const fs::path& p)
{
    std::error_code ec;
    if (isFolder(p))
        static_cast<void>(base::os::removeDirectory(str(p)));
    else if (isEmptyFile(p))
        fs::remove(p, ec);
}

// An entry of kMoving. The list is read from the volume: it must not lead out of the bundle.
bool inside(const fs::path& relative)
{
    return relative.has_filename() && relative.is_relative() && relative == relative.lexically_normal() &&
           *relative.begin() != ".." && *relative.begin() != ".";
}

std::string cannotRead(const fs::path& p) { return "Could not read " + str(p); }

std::string small(std::string s) // as FAT compares names, but for other alphabets
{
    for (auto& c : s)
        c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    return s;
}

// `file` is there by the name its folder lists, in any letters. FAT finds a long name by a short one of its own too.
bool hasOwnName(const fs::path& file)
{
    const auto name = small(file.filename().string());
    std::error_code ec;
    for (fs::directory_iterator it(file.parent_path(), ec), end; ! ec && it != end; it.increment(ec))
        if (small(it->path().filename().string()) == name)
            return true;
    return false;
}

// Another file is there, which FAT also finds by this short name.
bool isAlias(const fs::path& file)
{
    return library::isShortName(file.filename().string()) && present(file) && ! hasOwnName(file);
}

// The files below `folder`, by their paths there. None when it is not there; a link is none.
Result<std::vector<fs::path>> filesBelow(const fs::path& folder)
{
    const auto there = look(folder);
    if (! there)
        return Result<std::vector<fs::path>>::failure(cannotRead(folder));
    std::vector<fs::path> files;
    if (*there != fs::file_type::directory)
        return files;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
        if (isPlainFile(it->path()))
            files.push_back(it->path().lexically_relative(folder));
    if (ec)
        return Result<std::vector<fs::path>>::failure(cannotRead(folder));
    std::sort(files.begin(), files.end());
    return files;
}

// A save was cut off before `bundle` had all of the files it lists: the folder that has the rest. It is B.rest, or B.bak
// when all of it was moved and only the list was not deleted. {}: `bundle` is whole.
Result<fs::path> restFor(const fs::path& bundle)
{
    const auto list = look(bundle / AtomicWriter::kMoving);
    if (! list)
        return Result<fs::path>::failure(cannotRead(bundle));
    if (*list == fs::file_type::regular)
        for (const auto& folder : {AtomicWriter::restOf(bundle), AtomicWriter::backupOf(bundle)})
        {
            const auto there = look(folder);
            if (! there)
                return Result<fs::path>::failure(cannotRead(folder));
            if (*there == fs::file_type::directory)
                return folder;
        }
    return fs::path {};
}

Result<std::vector<fs::path>> entriesOf(const fs::path& bundle)
{
    const auto text = base::os::readFile(str(bundle / AtomicWriter::kMoving), kMostMoving);
    if (! text)
        return text.error();
    std::vector<fs::path> out;
    std::string_view left(reinterpret_cast<const char*>(text->data()), text->size());
    while (! left.empty())
    {
        const auto end = std::min(left.find('\n'), left.size());
        if (fs::path entry(left.substr(0, end)); inside(entry))
            out.push_back(std::move(entry));
        left.remove_prefix(std::min(end + 1, left.size()));
    }
    return out;
}

// Brings what `bundle` lists over from `rest`, then the new files that wait in kAdding. Any of it can be there already. The
// list stays, and so does kAdding. `restGoes`: unless it must be kept, `rest` is deleted next. So nobody waits for the old
// names in it to go from the medium.
struct Moves
{
    std::string error;
    bool keep = false; // an entry has both names, which may share clusters, or none: `rest` must not be deleted
    bool keepAdded = false; // the same of a new file: kAdding must not be
};
Moves bringOver(const fs::path& bundle, const fs::path& rest, bool restGoes)
{
    Moves out;
    const auto entries = entriesOf(bundle), added = filesBelow(bundle / AtomicWriter::kAdding);
    if (! entries || ! added)
    {
        out.error = (entries ? added : entries).error().message;
        return out;
    }
    std::set<fs::path> into, outOf;
    const auto touched = [](std::set<fs::path>& folders, fs::path folder, const fs::path& root) {
        for (; folders.insert(folder).second && folder != root && folder.has_relative_path(); folder = folder.parent_path())
        {
        }
    };
    // The new names first: at no time may the disk have neither.
    const auto syncFolders = [&]
    {
        for (auto* folders : {&into, &outOf})
        {
            for (const auto& folder : *folders)
            {
                const auto there = look(folder);
                if (there == fs::file_type::not_found)
                    continue;
                if (const auto synced = there ? base::os::syncDirectory(str(folder))
                                              : Result<void>::failure({}, cannotRead(folder));
                    ! synced)
                {
                    out.error = synced.error().detail;
                    return false;
                }
            }
            folders->clear();
        }
        return true;
    };
    int moved = 0;
    const auto bring = [&](const fs::path& root, const fs::path& entry, bool& keep) // false: `error`
    {
        const auto from = root / entry, to = bundle / entry;
        const auto there = look(from), here = look(to);
        if (! there || ! here)
        {
            out.error = cannotRead(there ? to : from);
            return false;
        }
        std::error_code ec;
        touched(outOf, from.parent_path(), root);
        touched(into, to.parent_path(), bundle);
        const bool gone = *there == fs::file_type::not_found;
        bool arrived = *here != fs::file_type::not_found; // on FAT, a look for a name that is not there reads the whole folder
        if (! gone && arrived && *there == *here && fs::is_empty(to, ec) && ! fs::is_empty(from, ec) && ! ec && ! isAlias(to))
        {
            removeEmpty(to); // the cut came after the new name and before what says where its data is
            arrived = present(to);
        }
        const auto failed = [&](const base::Error& error)
        {
            out.error = error.detail;
            return false;
        };
        if (gone && arrived) // by the save that was cut off, or one that failed since the start and could not sync it
        {
            const auto synced = base::os::syncRenamed(str(to));
            return synced ? true : failed(synced.error());
        }
        if (gone || arrived || (*there != fs::file_type::regular && *there != fs::file_type::directory))
        {
            keep = true;
            return true;
        }
        if (const auto made = base::os::makeDirectories(str(to.parent_path())); ! made)
            return failed(made.error());
        if (const auto renamed = base::os::moveInto(str(from), str(to)); ! renamed)
            return failed(renamed.error());
        Pace::point();
        return ++moved % 16 != 0 || syncFolders(); // a cut leaves both names of no more than these
    };
    for (const auto& entry : entries.value())
        if (! bring(rest, entry, out.keep))
            return out;
    for (const auto& entry : added.value()) // the folders they go into are there now
        if (! bring(bundle / AtomicWriter::kAdding, entry, out.keepAdded))
            return out;
    if (restGoes && ! out.keep)
        std::erase_if(outOf, [&](const fs::path& folder) { return *folder.lexically_relative(rest).begin() != ".."; });
    static_cast<void>(syncFolders());
    return out;
}

// Recovery of one bundle (see AtomicWriter.h). `keep` = a staging folder name never touched (the caller's own).
class Recoverer
{
public:
    Recoverer(const fs::path& bundle, std::string keep)
        : b_(bundle), n_(AtomicWriter::sealedOf(bundle)), k_(AtomicWriter::backupOf(bundle)),
          rest_(AtomicWriter::restOf(bundle)), j_(AtomicWriter::journalOf(bundle)), parent_(bundle.parent_path()),
          keep_(std::move(keep)),
          fat_(isPlainFile(j_) || AtomicWriter::detectMode(parent_) == AtomicWriter::Mode::Fat)
    {
    }

    AtomicWriter::Recovery run()
    {
        std::string phase, staged;
        const bool journaled = isPlainFile(j_);
        if (journaled)
        {
            auto said = readJournal(j_, b_);
            phase = std::move(said.step);
            staged = std::move(said.staged);
            r_.needsDiskCheck = torn_ = said.torn; // whoever found it so had no time to say it
        }
        // FAT journal: both names of the rename in flight exist → it may have been torn (shared clusters).
        if (phase == "seal" && ! staged.empty() && staged != keep_ && present(parent_ / staged) && present(n_))
        {
            orphan(parent_ / staged);
            orphan(n_);
            r_.needsDiskCheck = true;
        }
        if (phase == kPublish && ! staged.empty() && present(parent_ / staged) && present(b_))
        {
            orphan(parent_ / staged);
            r_.needsDiskCheck = true;
        }
        // B.rest beside a B that lists files is no torn rename: a save that was cut off left both, and then an earlier
        // version of the app began to save over B.
        const auto lists = look(b_ / AtomicWriter::kMoving);
        if (! lists)
            return failed("finish the interrupted save of " + str(b_), cannotRead(b_));
        const bool unfinished = *lists == fs::file_type::regular && present(rest_) && ! present(k_);
        if (phase == "move-old" && ! unfinished && present(b_) && (present(k_) || present(rest_)))
        {
            r_.needsDiskCheck = torn_ = true;
            journal("move-old");
            orphan(b_);
            if (present(k_) && isFolder(n_))
                orphan(k_);
            // Without a B.new the previous version is all there is: it was on its way back, and gets its name below. B.rest
            // keeps its name until B.new has got its files, wherever the next cut comes.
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
            if (isPlainFile(b_) && mayBeOneFile(p / b_.filename(), b_)) // of commitNewFile()
            {
                orphan(p);
                r_.needsDiskCheck = true;
                continue;
            }
            erase(p, fat_);
            note("removed the incomplete staging " + str(p));
        }

        if (isFolder(n_))
        {
            const auto list = look(n_ / AtomicWriter::kMoving);
            if (! list)
                return failed("install " + str(n_), cannotRead(n_));
            if (unfinished)
            {
                journal("seal"); // no rename is in flight
                if (auto why = finishMoves(); ! why.empty())
                    return failed("bring over the files of " + str(b_), why);
                erase(k_, fat_); // B is whole now, and the names are free
            }
            const auto& old = *list == fs::file_type::regular ? rest_ : k_;
            if (present(b_) && present(old)) // impossible with atomic renames; a torn FAT rename without its journal
            {
                orphan(old);
                r_.needsDiskCheck = torn_ = true;
            }
            if (present(b_))
            {
                journal("move-old");
                if (const auto e = renamePath(b_, old))
                    return failed("move " + str(b_) + " aside", e.message());
                if (const auto synced = syncMoved(old); ! synced)
                    return failed("move " + str(b_) + " aside", synced.error().detail);
            }
            journal("install");
            if (const auto e = renamePath(n_, b_))
                return failed("install " + str(n_), e.message());
            if (const auto synced = syncMoved(b_); ! synced)
                return failed("install " + str(n_), synced.error().detail);
            note("completed the interrupted save of " + str(b_));
        }
        if (auto why = finishMoves(); ! why.empty())
            return failed("bring over the files of " + str(b_), why);
        if (present(rest_))
        {
            if (present(b_)) // no list says what it is
            {
                orphan(rest_);
                r_.needsDiskCheck = true;
            }
            else if (auto why = restore(rest_); ! why.empty())
                return failed("restore " + str(rest_), why);
        }
        if (present(k_))
        {
            if (present(b_) && torn_)
                orphan(k_);
            else if (present(b_))
            {
                erase(k_, fat_);
                note("removed the previous version " + str(k_));
            }
            else if (auto why = restore(k_); ! why.empty())
                return failed("restore " + str(k_), why);
        }
        if (journaled || ! r_.actions.empty()) // else there was nothing to put right
        {
            eraseJournal(j_);
            syncFolder(parent_);
        }
        return r_;
    }

    // What the bundle lists comes over from where restFor() says. Then B.rest goes, and after it the list. "", or why not:
    // nothing is lost then, and the next one goes on.
    std::string finishMoves()
    {
        const auto list = b_ / AtomicWriter::kMoving;
        const auto found = restFor(b_);
        if (! found)
            return found.error().message;
        const auto& rest = found.value();
        if (rest.empty())
            return {};
        // B.bak beside B.rest is what an earlier version of the app saved over: that has the list too, and nothing that is
        // needed. Without a list it can be B.rest itself, whose rename was torn.
        const bool both = rest == rest_ && present(k_);
        const bool twins = both && ! isPlainFile(k_ / AtomicWriter::kMoving);
        const bool goes = rest == rest_ && ! torn_ && ! twins;
        const auto moves = bringOver(b_, rest, goes);
        if (! moves.error.empty())
            return moves.error;
        Erased gone; // of B: what it has no use for now
        if (const auto adding = b_ / AtomicWriter::kAdding; present(adding))
        {
            if (moves.keepAdded)
            {
                r_.needsDiskCheck = true;
                if (orphan(adding) == adding)
                    return "Could not set " + str(adding) + " aside";
                if (const auto synced = base::os::syncDirectory(str(parent_)); ! synced)
                    return synced.error().detail;
            }
            else
                gone.add(adding); // its folders: the files are where they belong
            if (present(adding))
                return "Cannot delete " + str(adding);
        }
        if (moves.keep || torn_ || twins)
        {
            r_.needsDiskCheck = true;
            if ((twins && orphan(k_) == k_) || orphan(rest) == rest)
                return "Could not set " + str(rest) + " aside";
            if (const auto synced = base::os::syncDirectory(str(parent_)); ! synced)
                return synced.error().detail;
        }
        else if (goes)
        {
            // B has all that it lists, on the medium too. The list goes after B.rest: without it nobody could tell what that is.
            if (both)
                erase(k_, fat_);
            Erased old;
            old.add(rest_);
            if (isPlainFile(j_)) // no rename is in flight
                old.add(j_);
            if (const auto synced = old.flush(); ! synced)
                return synced.error().detail;
            if (present(rest_)) // some of it cannot be deleted
                if (auto why = giveUp(rest_); ! why.empty())
                    return why;
        }
        gone.add(list);
        if (present(list))
            return "Cannot delete " + str(list);
        if (const auto synced = gone.flush(); ! synced)
            return synced.error().detail;
        note("brought over the files that " + str(b_) + " keeps");
        return {};
    }
    bool needsDiskCheck() const noexcept { return r_.needsDiskCheck; }

private:
    void note(std::string s) { r_.actions.push_back(std::move(s)); }
    AtomicWriter::Recovery failed(const std::string& what, const std::string& error)
    {
        note("could not " + what + ": " + error);
        return r_;
    }
    void journal(std::string phase)
    {
        if (torn_)
            phase += "\n" + std::string(kTorn);
        if (fat_)
            static_cast<void>(writeJournalFile(j_, phase));
    }
    // B.rest becomes B.bak, which every recovery tries to delete. None of its folders may still list a file that B has now.
    std::string giveUp(const fs::path& rest) // "", or why not
    {
        std::vector<fs::path> folders {rest};
        std::error_code ec;
        for (fs::recursive_directory_iterator it(rest, ec), end; ! ec && it != end; it.increment(ec))
            if (isFolder(it->path()))
                folders.push_back(it->path());
        if (ec)
            return str(rest) + ": " + ec.message();
        for (const auto& folder : folders)
            if (const auto synced = base::os::syncDirectory(str(folder)); ! synced)
                return synced.error().detail;
        if (const auto e = renamePath(rest, k_))
            return str(rest) + ": " + e.message();
        const auto synced = syncMoved(k_);
        return synced ? std::string {} : synced.error().detail;
    }
    std::string restore(const fs::path& previous) // "", or why not
    {
        journal("move-old"); // between the same two names
        if (const auto e = renamePath(previous, b_))
            return e.message();
        if (const auto synced = syncMoved(b_); ! synced)
            return synced.error().detail;
        note("restored the previous version of " + str(b_));
        return {};
    }
    fs::path orphan(const fs::path& f) // its new name
    {
        std::error_code ec;
        const auto target = setAside(f, b_, ec);
        note(ec ? "could not set " + str(f) + " aside: " + ec.message()
                : "kept " + str(f) + " as " + str(target) + " (possibly cross-linked: check the disk)");
        return target;
    }

    fs::path b_, n_, k_, rest_, j_, parent_;
    std::string keep_;
    bool fat_;
    bool torn_ = false; // B.rest and B.bak may share clusters with an orphan
    AtomicWriter::Recovery r_;
};
} // namespace

bool AtomicWriter::isOrphan(std::string_view name)
{
    constexpr std::string_view kOrphan = ".orphan-";
    const auto at = name.rfind(kOrphan);
    return at != std::string_view::npos && at + kOrphan.size() < name.size() &&
           name.find_first_not_of("0123456789", at + kOrphan.size()) == std::string_view::npos;
}

bool AtomicWriter::isMoving(const Path& relative)
{
    const auto top = relative.empty() ? std::string {} : small(relative.begin()->string());
    return top == kMoving || top == kAdding;
}

Result<void> AtomicWriter::finish(const Path& bundle)
{
    // Beside anything but a project, such names are the user's own.
    const auto cutOff = [&]
    {
        return bundle.extension() == kBundleExtension &&
               (present(sealedOf(bundle)) || present(restOf(bundle)) || present(backupOf(bundle)));
    };
    if (const auto rest = restFor(bundle); rest && rest->empty() && ! cutOff())
        return {};
    const auto recovery = recover(bundle);
    const auto rest = restFor(bundle);
    if (rest && rest->empty() && (isFolder(bundle) || ! cutOff())) // what is left beside a whole one is in no one's way here
        return {};
    return Result<void>::failure("An earlier save of " + bundle.stem().string() + " is not finished",
                                 ! rest ? rest.error().message
                                        : recovery.actions.empty() ? std::string {} : recovery.actions.back());
}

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
    if (auto r = finish(bundle_); ! r)
    {
        initError_ = r.error();
        return;
    }
    std::error_code ec;
    for (const auto* left : {kMoving, kAdding}) // no save of this app left them without the files that the list names
        if (const auto there = bundle_ / left; isFolder(bundle_) && present(there))
        {
            erase(there, mode_ == Mode::Fat);
            if (present(there))
            {
                const auto why = "Cannot delete " + str(there);
                initError_ = base::Error {"Could not save " + bundle_.stem().string(), why};
                return;
            }
            syncFolder(bundle_);
        }
    together_ = mode_ == Mode::Fat && base::os::canWriteOut(str(parent));
    Pace::rest(); // the save was built in memory: from here on it writes
    if (mode_ == Mode::Fat)
        base::os::roomAhead(str(parent), 16, 48); // for the next saves too
    if (const base::os::RoomForName room(str(staging_)); ! fs::create_directory(staging_, ec) && ! ec)
        ec = std::make_error_code(std::errc::file_exists);
    Pace::rest();
    if (ec) // the staging folder is no name the user knows: its path is for the log
        initError_ = base::Error {
            "Could not save " + bundle_.stem().string() + ": " + base::os::systemReason(ec.value()),
            "Cannot create " + str(staging_) + ": " + ec.message(), ec.value()};
}

AtomicWriter::~AtomicWriter()
{
    if (done_ || crashed_ || ! present(staging_))
        return;
    if (atWork_)
        eraseStaged(staging_);
    else
        erase(staging_, mode_ == Mode::Fat);
    if (atWork_ && mode_ == Mode::Fat)
        eraseJournal(journalOf(bundle_));
}

AtomicWriter::Path AtomicWriter::sealedOf(const Path& b) { return b.parent_path() / (b.filename().string() + ".new"); }
AtomicWriter::Path AtomicWriter::backupOf(const Path& b) { return b.parent_path() / (b.filename().string() + ".bak"); }
AtomicWriter::Path AtomicWriter::restOf(const Path& b) { return b.parent_path() / (b.filename().string() + ".rest"); }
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
    if (together_)
    {
        auto file = base::os::OutputFile::create(str(f));
        if (! file)
            return failure("write", file.error());
        if (auto r = file->write(0, bytes); ! r)
            return failure("write", r.error());
        synced_.erase(f);
    }
    else
    {
        if (auto r = base::os::writeFileSynced(str(f), bytes); ! r)
            return failure("write", r.error());
        synced_.insert(f);
    }
    Pace::rest();
    return {};
}

bool AtomicWriter::has(const Path& relativePath, std::uintmax_t bytes) const
{
    std::error_code ec;
    const auto file = bundle_ / relativePath;
    return isPlainFile(file) && fs::file_size(file, ec) == bytes && ! ec;
}

Result<void> AtomicWriter::writeFile(const Path& relativePath, std::string_view text)
{
    return writeFile(relativePath, bytesOf(text));
}

Result<void> AtomicWriter::carryOver(const Path& from, const std::function<bool(const Path&)>& skip)
{
    if (initError_)
        return *initError_;
    // Not after a save that was cut off: commit() finishes that one first, and the bundle is another one then.
    const bool own = mode_ == Mode::Fat && from.lexically_normal() == bundle_.lexically_normal() &&
                     ! present(sealedOf(bundle_)) && ! present(backupOf(bundle_)) && ! present(restOf(bundle_));
    return stageFrom(from, {}, skip, own ? Stage::Move : Stage::Link);
}

Result<void> AtomicWriter::copyOver(const Path& from, const std::function<bool(const Path&)>& skip)
{
    return stageFrom(from, {}, skip, Stage::Copy);
}

Result<void> AtomicWriter::copyFolder(const Path& from, const Path& folder)
{
    if (folder.empty() || folder.is_absolute() || folder.lexically_normal().string().starts_with(".."))
        return Result<void>::failure("Could not save: " + str(folder) + " is outside the bundle");
    return stageFrom(from, folder, {}, Stage::Copy);
}

// The files below `folder` of the bundle `from` ({}: all of it).
Result<void> AtomicWriter::stageFrom(const Path& from, const Path& folder, const std::function<bool(const Path&)>& skip,
                                     Stage how)
{
    const auto finished = finish(from);
    if (auto r = stageFiles(folder.empty() ? from : from / folder, folder, skip, how); ! r || finished)
        return r;
    // Its disk takes no more writes, and this may be the player's way out: the rest is read where it is.
    const auto rest = restFor(from);
    const auto entries = entriesOf(from);
    if (! rest || ! entries)
        return finished;
    if (auto r = stageFiles(from / kAdding / folder, folder, skip, how); ! r)
        return r;
    for (const auto& entry : entries.value())
    {
        const auto below = entry.lexically_relative(folder);
        if (! folder.empty() && (below.empty() || *below.begin() == ".."))
            continue;
        const auto source = rest.value() / entry, dest = staging_ / entry;
        const auto there = look(source);
        if (! there)
            return finished;
        std::function<bool(const Path&)> skipped;
        if (skip)
            skipped = [&skip, &entry](const Path& relative) { return skip(entry / relative); };
        Result<void> staged;
        if (*there == fs::file_type::directory)
            staged = stageFiles(source, entry, skipped, how);
        else if (*there == fs::file_type::regular && ! present(dest) && ! (skip && skip(entry)))
        {
            staged = makeFolders(dest.parent_path());
            if (staged)
                staged = how == Stage::Copy ? copyFile(source, dest) : linkOrCopyFile(source, dest);
        }
        if (! staged)
            return staged;
    }
    return {};
}

bool sameContent(const fs::path& a, const fs::path& b)
{
    const auto one = base::os::InputFile::open(a.string()), other = base::os::InputFile::open(b.string());
    if (! one || ! other || one->size() != other->size())
        return false;
    std::vector<std::byte> x(64 * 1024), y(x.size());
    for (std::int64_t at = 0; at < one->size(); at += static_cast<std::int64_t>(x.size()))
    {
        const auto n = static_cast<std::size_t>(std::min<std::int64_t>(static_cast<std::int64_t>(x.size()), one->size() - at));
        if (one->read(at, x.data(), n) != n || other->read(at, y.data(), n) != n || ! std::equal(x.begin(), x.end(), y.begin()))
            return false;
        Pace::point(2 * n);
    }
    return true;
}

Result<void> AtomicWriter::stageFiles(const Path& from, const Path& prefix, const std::function<bool(const Path&)>& skip,
                                      Stage how)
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
    const bool own = from.lexically_normal() == bundle_.lexically_normal(); // nobody knows that of another folder's files
    const auto stays = [&](const Path& rel) // out of the new bundle: the folders above it do not move whole
    {
        for (auto folder = rel.parent_path(); ! folder.empty() && split_.insert(folder).second;)
            folder = folder.parent_path();
    };
    std::vector<Path> files;
    for (auto it = fs::recursive_directory_iterator(from, ec); ! ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
    {
        const auto entryStatus = it->symlink_status(ec);
        if (ec)
            break;
        if (fs::is_directory(entryStatus))
            continue; // made as needed
        auto rel = it->path().lexically_relative(from);
        if (! fs::is_regular_file(entryStatus) || isMoving(rel) || (skip && skip(rel)))
            stays(rel); // a link is never followed out of the bundle
        else
            files.push_back(std::move(rel));
    }
    if (ec)
        return failure("read", from, ec);
    std::stable_partition(files.begin(), files.end(), library::hasShortName);
    std::set<std::string> staged; // here, in small letters
    for (const auto& rel : files)
    {
        const auto source = from / rel, dst = staging_ / prefix / rel;
        if (moving_.contains(prefix / rel))
        {
            stays(rel);
            continue; // the own bundle has it
        }
        if (present(dst))
        {
            // One of two files that differ in letters only, or the short name of a longer one: this disk has one file for
            // both, and the project would play that for both. (An SFZ from a FAT disk can call one file by two such names.)
            if ((staged.contains(small(rel.generic_string())) && ! sameContent(source, dst)) || isAlias(dst))
                return Result<void>::failure("Could not save: this disk cannot tell " + rel.filename().string() +
                                                 " from another file of the project",
                                             str(source));
            stays(rel);
            continue; // the caller wrote a newer version
        }
        if (how == Stage::Move && rel.has_parent_path() && rel.generic_string().find('\n') == std::string::npos)
        {
            moving_.insert(rel);
            Pace::point();
            continue;
        }
        stays(rel);
        if (auto r = makeFolders(dst.parent_path()); ! r)
            return r;
        std::error_code refused;
        if (how != Stage::Copy)
            fs::create_hard_link(source, dst, refused);
        if (how == Stage::Copy || refused)
        {
            if (auto r = copyFile(source, dst); ! r)
                return r;
        }
        else if (own)
            synced_.insert(dst); // the save that made the bundle flushed it
        staged.insert(small(rel.generic_string()));
        Pace::point();
    }
    return {};
}

// A folder that only gets new files can go whole all the same, while they wait in kAdding. Else each file that it has
// would cost a rename and a flush of its own.
Result<void> AtomicWriter::addLater()
{
    const auto above = [](const Path& file, const auto& visit) {
        for (auto folder = file.parent_path(); ! folder.empty() && visit(folder); folder = folder.parent_path())
        {
        }
    };
    for (const auto& file : moving_)
        if (present(staging_ / file)) // the caller wrote one since
            above(file, [&](const Path& folder) { return split_.insert(folder).second; });
    std::map<Path, std::size_t> stay; // how many files, by folder: the outer ones first
    for (const auto& file : moving_)
        above(file, [&](const Path& folder) { return ! split_.contains(folder) && ++stay[folder] != 0; });
    for (const auto& [folder, count] : stay)
    {
        const auto added = filesBelow(staging_ / folder);
        if (! added || added->empty() || added->size() >= count)
            continue;
        const auto later = kAdding / folder;
        if (auto r = makeFolders((staging_ / later).parent_path()); ! r)
            return r;
        std::error_code ec; // not renamePath(): a cut leaves nothing of the staging folder
        fs::rename(staging_ / folder, staging_ / later, ec);
        if (ec)
            return failure("rename", staging_ / folder, ec);
        for (const auto& file : added.value())
            if (synced_.erase(staging_ / folder / file) != 0)
                synced_.insert(staging_ / later / file);
    }
    return {};
}

// The highest folder that has nothing to stay behind, and that the new bundle does not have, goes whole.
std::set<std::string> AtomicWriter::moves() const
{
    std::set<std::string> entries;
    for (const auto& file : moving_)
    {
        if (present(staging_ / file)) // the caller wrote one since
            continue;
        auto entry = file;
        for (auto folder = file.parent_path(); ! folder.empty() && ! split_.contains(folder) && ! present(staging_ / folder);
             folder = folder.parent_path())
            entry = folder;
        entries.insert(entry.generic_string());
    }
    return entries;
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

void AtomicWriter::flushed(const Path& folder)
{
    std::error_code ec;
    for (fs::recursive_directory_iterator it(staging_ / folder, ec), end; ! ec && it != end; it.increment(ec))
        if (isPlainFile(it->path()))
            synced_.insert(it->path());
}

std::vector<std::size_t> oneInEachSector(std::span<const base::os::FatEntry> entries)
{
    std::map<std::int64_t, std::size_t> last, folders; // by sector
    for (std::size_t i = 0; i < entries.size(); ++i)
        (entries[i].folder ? folders : last)[entries[i].sector] = i;
    std::vector<std::size_t> out;
    for (const auto& [sector, file] : last)
        if (! folders.contains(sector))
            out.push_back(file);
    return out;
}

// writeOut() writes in the order of the disk's sectors, and a cut may come at any of them. So `folder` is whole before that,
// else its name could be there first, and other files' old data would be taken for its entries. The sync of a new folder
// does not write its own first entries (they wait with the folder it is in). That of a file writes the sector with the
// file's entry, and the table that says where all is. `needed` has a file for each sector; after beginNew() all of `folder`
// is there but for the files' lengths, and only the table has to go first.
Result<void> AtomicWriter::syncTogether(const Path& folder, const std::vector<Path>& files, const std::vector<Path>& needed,
                                        const std::vector<Path>& folders)
{
    for (const auto& f : files) // one at a time: a sample that plays from this disk waits for one of them at most
    {
        if (auto r = base::os::writeOutData(str(f)); ! r)
            return r;
        Pace::point();
    }
    if (auto r = tableFirst(folder); ! r)
        return r;
    for (const auto& f : needed)
    {
        if (auto r = base::os::syncFile(str(f)); ! r)
            return r;
        Pace::point();
    }
    for (auto f = folders.rbegin(); f != folders.rend(); ++f)
        if (auto r = base::os::syncDirectory(str(*f)); ! r)
            return r;
    if (auto r = base::os::writeOut(str(folder)); ! r)
        return r;
    Pace::rest();
    return base::os::syncDirectory(str(folder));
}

// The table of clusters before the staged files' entries. The kernel writes what waits for 30 s by itself, and the name of
// `folder` can be on the medium with that.
Result<void> AtomicWriter::tableFirst(const Path& folder)
{
    if (mode_ != Mode::Fat)
        return {};
    return atWork_ ? base::os::syncDirectory(str(folder.parent_path())) // where nothing waits
                   : base::os::syncTable(str(folder.parent_path()));
}

Result<void> AtomicWriter::syncTree(const Path& folder)
{
    std::vector<Path> folders {folder}, files;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(folder, ec); ! ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
    {
        if (it->is_directory(ec))
            folders.push_back(it->path());
        else if (! synced_.contains(it->path()))
            files.push_back(it->path());
    }
    if (ec)
        return failure("read", folder, ec);
    const bool begun = atWork_ && mode_ == Mode::Fat;
    if (together_ && files.size() > 2 && base::os::littleWaits())
    {
        std::vector<Path> needed;
        for (const auto& in : begun ? std::vector<Path> {} : folders)
        {
            const auto entries = base::os::fatEntries(str(in));
            for (const auto i : oneInEachSector(entries))
                if (auto one = in / entries[i].name; in == folder || ! synced_.contains(one)) // its own sync did it
                    needed.push_back(std::move(one));
        }
        if (auto r = syncTogether(folder, files, needed, folders); ! r)
        {
            static_cast<void>(base::os::writeOut(str(folder))); // else the next save would be told of this error again
            return failure("flush", r.error());
        }
        return {};
    }
    if (auto r = tableFirst(folder); ! r)
        return failure("flush", r.error());
    for (const auto& f : files)
    {
        if (auto r = base::os::syncFile(str(f)); ! r)
            return failure("flush", r.error());
        Pace::point();
    }
    for (auto f = folders.rbegin(); f != folders.rend(); ++f) // what is in a folder before what names it
        if (auto r = base::os::syncDirectory(str(*f)); ! r)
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
    if (auto r = writeJournalFile(journalOf(bundle_), text); ! r)
        return failure("write", r.error());
    return {};
}

Result<void> AtomicWriter::beginNew(const std::vector<std::string>& files)
{
    if (done_ || crashed_ || initError_ || atWork_)
        return Result<void>::failure("Cannot begin the staged folder", initError_ ? initError_->detail : "");
    for (const auto& name : files)
        if (name.empty() || fs::path(name).filename() != name)
            return Result<void>::failure("Cannot begin the staged folder", name);
    const auto staging = str(staging_), journal = str(journalOf(bundle_));
    const auto lock = [&]() -> Result<void>
    {
        auto taken = base::os::FolderLock::acquire(staging);
        if (! taken)
            return failure("lock", taken.error());
        atWork_ = std::move(taken.value());
        return {};
    };
    if (mode_ != Mode::Fat)
        return lock();
    std::error_code ec;
    auto file = [&]
    {
        const base::os::RoomForName room(journal);
        return base::os::OutputFile::createNew(journal); // the user can have a file of this name
    }();
    if (! file)
        return failure("write", file.error());
    fs::remove(staging_, ec); // once more, so that a cut leaves it whole or not at all
    auto made = base::os::makeDirectory(staging);
    if (made)
        made = lock();
    if (! made)
        return fs::remove(journal, ec), failure("create", made.error());
    for (const auto& name : files)
    {
        if (auto one = base::os::OutputFile::create(str(staging_ / name)); ! one)
            return failure("write", one.error());
        Pace::point();
    }
    if (auto r = base::os::syncDirectory(staging); ! r)
        return failure("flush", r.error());
    auto text = std::string(kStage) + " " + staging_.filename().string();
    text.resize(std::max(text.size() + 1, kSector), '\n');
    if (auto r = file->write(0, bytesOf(text)); ! r)
        return failure("write", r.error());
    if (auto r = base::os::syncDirectory(staging); ! r) // nothing waits there: the table of clusters, before the entry
        return failure("flush", r.error());
    if (auto r = file->sync(); ! r)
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
    std::error_code ec;
    std::optional<base::os::FolderLock> taken; // keeps the clusters of the empty one until no name leads there
    const auto withdraw = [&] // what the rename needs
    {
        if (atWork_)
            removeEmpty(bundle_);
        else
            eraseJournal(journalOf(bundle_));
    };
    if (mode_ == Mode::Fat && atWork_)
    {
        if (auto r = base::os::makeDirectory(str(bundle_)); ! r)
            return withdraw(), failure("publish", r.error());
        auto held = base::os::FolderLock::acquire(str(bundle_));
        if (! held)
            return withdraw(), failure("publish", held.error());
        taken = std::move(held.value());
    }
    if (mode_ == Mode::Fat)
        if (auto r = writeJournalFile(journalOf(bundle_), std::string(kPublish) + " " + staging_.filename().string());
            ! r)
            return withdraw(), failure("write", r.error());
    switch (fault(Step::Install))
    {
        case Fault::Torn: fs::copy(staging_, bundle_, fs::copy_options::recursive, ec); [[fallthrough]];
        case Fault::Crash: crashed_ = true; return Result<void>::failure("simulated crash before publish");
        default: break;
    }
    if (const auto e = renamePath(staging_, bundle_))
    {
        if (mode_ == Mode::Fat)
            withdraw();
        return failure("publish", bundle_, e);
    }
    done_ = true;
    if (auto r = syncMoved(bundle_); ! r)
        return r;
    taken.reset();
    if (mode_ == Mode::Fat)
        eraseJournal(journalOf(bundle_));
    return {};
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
            if (present(file)) // else `target` is not the empty one any more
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
    done_ = true;
    if (auto synced = base::os::syncDirectory(str(bundle_.parent_path())); ! synced)
        return synced;
    syncFolder(staging_); // it has the file no more
    erase(staging_, mode_ == Mode::Fat);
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
    const auto sealed = sealedOf(bundle_), backup = backupOf(bundle_), rest = restOf(bundle_);
    // An earlier interrupted save of this bundle is finished (or undone) first, so the names below are free.
    Recoverer(bundle_, staging_.filename().string()).run();
    for (const auto& left : {sealed, backup, rest})
        if (present(left))
            return Result<void>::failure("Could not save: " + str(left) +
                                         " is left from an earlier save and cannot be removed");
    const auto& previous = moving_.empty() ? backup : rest;

    if (! moving_.empty())
    {
        if (! isFolder(bundle_))
            return Result<void>::failure("Could not save: the open project is gone", str(bundle_));
        if (auto r = addLater(); ! r)
            return r;
        std::string list; // an entry a line
        for (const auto& entry : moves())
        {
            // Its folder is made here, where a full disk stops the save and nothing else.
            if (auto r = makeFolders((staging_ / entry).parent_path()); ! r)
                return r;
            list += entry + "\n";
        }
        if (auto r = writeFile(kMoving, list); ! r)
            return r;
        // Once B.rest is what has the files, a full disk would keep the project in two parts.
        if (const auto room = base::os::freeBytes(str(parent)); room && room.value() < kRoomToMove + 4 * list.size())
            return failure("write to", parent, std::make_error_code(std::errc::no_space_on_device));
    }

    std::optional<Step> syncFault;
    const auto synced = [&](Step step, const Path& renamed) -> Result<void>
    {
        if (syncFault == step)
            return failure("sync", parent, std::make_error_code(std::errc::io_error));
        if (auto result = syncMoved(renamed); ! result)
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
    std::shared_ptr<void> held; // whileAway()'s
    bool aside = false;         // the old bundle is `previous`
    const auto undo = [&]
    {
        // First of all there is no B.new any more: half of one would count as a whole one if the power went while it is
        // deleted.
        if (present(sealed))
        {
            // Between the same two names as step 1. The sync after step 2 can be what failed: then those two may be torn.
            if (mode_ == Mode::Fat)
                static_cast<void>(writeJournalFile(
                    journalOf(bundle_), "seal " + staging_.filename().string() +
                                            (aside ? "\n" + std::string(kTorn) : std::string {})));
            if (! renamePath(sealed, staging_))
                static_cast<void>(syncMoved(staging_));
        }
        if (aside && ! present(bundle_))
        {
            static_cast<void>(writeJournal(Step::MoveOld)); // the rename back is between the same two names
            if (renamePath(previous, bundle_))
            {
                crashed_ = true; // the journal and the old bundle stay for the next recovery
                return;
            }
            static_cast<void>(syncMoved(bundle_));
        }
        erase(staging_, mode_ == Mode::Fat);
        erase(journalOf(bundle_), mode_ == Mode::Fat);
        syncFolder(parent);
    };

    // 1.
    const auto seal = [&]() -> Result<void>
    {
        if (auto r = writeJournal(Step::Seal); ! r)
            return r;
        if (injected(Step::Seal, staging_, sealed))
            return out;
        if (const auto e = renamePath(staging_, sealed))
            return failure("rename", staging_, e);
        return synced(Step::Seal, sealed);
    };
    // 2.
    const auto moveOld = [&]() -> Result<void>
    {
        if (! present(bundle_))
            return {};
        if (hold_)
            held = hold_();
        if (auto r = writeJournal(Step::MoveOld); ! r)
            return r;
        if (injected(Step::MoveOld, bundle_, previous))
            return out;
        if (const auto e = renamePath(bundle_, previous))
            return failure("move aside", bundle_, e);
        aside = true;
        return synced(Step::MoveOld, previous);
    };
    // 3.
    const auto install = [&]() -> Result<void>
    {
        if (auto r = writeJournal(Step::Install); ! r)
            return r;
        if (injected(Step::Install, sealed, bundle_))
            return out;
        if (const auto e = renamePath(sealed, bundle_))
            return failure("install", sealed, e);
        done_ = true; // once installed, keep the old bundle and journal unless the rename is durable
        return synced(Step::Install, bundle_);
    };
    // The journal's place is made before the staged files go to the medium: the table of clusters goes with these, and then the
    // first step only has to be written there. Until then its lines are empty, and it is nobody's step.
    if (const auto journal = journalOf(bundle_); together_ && ! present(journal) && base::os::RoomForName::fits(str(journal)))
        if (auto file = base::os::OutputFile::create(str(journal)))
            static_cast<void>(file->write(0, bytesOf(std::string(kSector, '\n'))));
    auto saved = syncTree(staging_);
    if (moving_.empty())
    {
        if (saved)
            saved = seal();
        if (saved)
            saved = moveOld();
    }
    else // a B.new that is not whole must not be there while B is
    {
        if (saved)
            saved = moveOld();
        if (saved)
            saved = seal();
    }
    if (saved)
        saved = install();
    if (! saved)
    {
        if (! done_ && ! crashed_)
            undo();
        return saved;
    }

    // 3a. move what the new bundle keeps of the old one. Left undone, the list and B.rest stay for the next recovery.
    if (! moving_.empty())
    {
        if (injected(Step::Move, {}, {}))
            return out;
        Recoverer moves(bundle_, {});
        if (const auto why = moves.finishMoves(); ! why.empty() || moves.needsDiskCheck())
            return Result<void>::failure("Could not save: some files of the project were not brought over", why);
    }

    held.reset();

    // 4. clean
    Erased gone;
    if (aside)
    {
        const auto cleanFault = fault(Step::Clean); // no journal: recovery sees B and B.bak, and deletes B.bak
        if (cleanFault == Fault::Crash || cleanFault == Fault::Torn)
        {
            crashed_ = true;
            return Result<void>::failure("simulated crash before clean");
        }
        if (cleanFault == Fault::None)
            mode_ == Mode::Fat ? gone.add(backup) : erase(backup); // a failure only leaves B.bak for the next recovery
    }
    if (mode_ == Mode::Fat)
    {
        if (const auto journal = journalOf(bundle_); isPlainFile(journal))
            gone.add(journal);
        static_cast<void>(gone.flush());
    }
    syncFolder(parent);
    return {};
}

AtomicWriter::Recovery AtomicWriter::tidyNew(const Path& folder, Mode mode)
{
    Recovery out;
    constexpr std::string_view kCommit = ".commit";
    std::error_code ec;
    std::vector<Path> journals, names;
    std::set<Path> stagings;
    for (const auto& entry : fs::directory_iterator(folder, ec))
    {
        const auto& path = entry.path();
        const auto name = path.filename().string();
        if (name.starts_with("~DR"))
            base::os::discardFatReservation(str(folder), name);
        if (const bool staging = ! tmpBase(name).empty(); staging && isFolder(path))
            stagings.insert(path);
        else if (staging && isEmptyFile(path))
            names.push_back(path);
        else if (name.size() > kCommit.size() && name.ends_with(kCommit) && isPlainFile(path))
            journals.push_back(path);
    }
    if (stagings.empty() && journals.empty() && names.empty())
        return out;
    const auto lockOf = [](const Path& staging) -> std::optional<base::os::FolderLock>
    {
        auto lock = base::os::FolderLock::acquire(str(staging));
        return lock && lock->held() ? std::optional(std::move(lock.value())) : std::nullopt;
    };
    const auto removed = [&](const Path& p)
    { out.actions.push_back((present(p) ? "could not remove" : "removed") + std::string(" the incomplete ") + str(p)); };
    const auto orphan = [&](const Path& p, const Path& of)
    {
        const auto kept = setAside(p, of, ec);
        syncFolder(folder);
        out.needsDiskCheck |= ec != std::errc::read_only_file_system; // else it would be said for every list
        out.actions.push_back("kept " + str(p) + " as " + str(kept) + " (check the disk)");
    };
    for (const auto& journal : journals)
    {
        const auto name = journal.filename().string();
        const auto bundle = folder / name.substr(0, name.size() - kCommit.size());
        const auto said = readJournal(journal, bundle);
        const auto staging = folder / said.staged;
        if (said.staged.empty() || (said.step != kStage && said.step != kPublish))
        {
            // Not written yet: it is empty, or its folder is there and it is as long as one. Else it is the user's.
            const auto own = std::ranges::find_if(stagings, [&](const Path& s)
                                                  { return tmpBase(s.filename().string()) == bundle.filename().string(); });
            const bool empty = isEmptyFile(journal), none = own == stagings.end();
            if (none ? empty : (empty || fs::file_size(journal, ec) == kSector) && lockOf(*own))
                eraseJournal(journal);
            continue;
        }
        if (stagings.erase(staging) != 0)
        {
            const auto lock = lockOf(staging);
            if (! lock)
                continue;
            // The rename can be on the medium in part, and then the finished folder has the same clusters, by its new name
            // or wherever the user moved it since. Only an empty folder that still has the name says that it is not.
            if (said.step == kPublish && (! isFolder(bundle) || ! fs::is_empty(bundle, ec) || fs::is_empty(staging, ec)))
            {
                orphan(staging, bundle);
                eraseJournal(journal);
                continue;
            }
            if (said.step == kPublish) // for a cut from now on
                if (! writeJournalFile(journal, std::string(kStage) + " " + said.staged))
                    continue;
            eraseStaged(staging);
            removed(staging);
        }
        removeEmpty(bundle); // took the name for the rename. What is not empty is the finished folder, or the user's
        eraseJournal(journal);
    }
    const bool fat = (mode == Mode::Auto ? detectMode(folder) : mode) == Mode::Fat;
    for (const auto& staging : stagings)
    {
        const auto lock = lockOf(staging);
        if (! lock)
            continue;
        if (! fat)
            eraseStaged(staging);
        else if (! base::os::removeDirectory(str(staging))) // no journal: what it lists can be what its clusters held before
        {
            orphan(staging, folder / tmpBase(staging.filename().string()));
            continue;
        }
        removed(staging);
    }
    for (const auto& name : names)
        fs::remove(name, ec);
    syncFolder(folder);
    for (const auto& action : out.actions)
        APP_LOG_INFO("store", "%s", action.c_str());
    return out;
}

AtomicWriter::Recovery AtomicWriter::recover(const Path& bundle) { return Recoverer(bundle, {}).run(); }

// A single-file write that never reached its rename.
static bool removePartial(const fs::path& partial, bool fat) // false: it was set aside
{
    std::error_code ec;
    const auto file = partial.parent_path() / tmpBase(partial.filename().string());
    if (fat && mayBeOneFile(partial, file))
    {
        const auto kept = setAside(partial, file, ec);
        APP_LOG_WARN("store", "kept %s as %s: check the disk", str(partial).c_str(), str(kept).c_str());
        return false;
    }
    fs::remove(partial, ec);
    return true;
}

AtomicWriter::Recovery AtomicWriter::recoverLeftovers(const Path& folder, Mode mode)
{
    Recovery out;
    std::set<std::string> bundles;
    std::vector<Path> partialFiles;
    std::error_code ec;
    if (isFolder(folder / kPackageWork))
        if (const auto lock = base::os::FolderLock::acquire(str(folder)); lock) // else one is being written
            erase(folder / kPackageWork, detectMode(folder) == Mode::Fat);
    for (const auto& entry : fs::directory_iterator(folder, ec))
    {
        const auto name = entry.path().filename().string();
        if (name.starts_with("~DR"))
            base::os::discardFatReservation(str(folder), name);
        if (const auto base = tmpBase(name); ! base.empty())
        {
            if (isPlainFile(entry.path()))
                partialFiles.push_back(entry.path());
            else
                bundles.insert(base);
            continue;
        }
        for (const std::string_view suffix : {".new", ".bak", ".rest", ".commit"})
            if (name.size() > suffix.size() && name.ends_with(suffix))
            {
                const auto base = name.substr(0, name.size() - suffix.size());
                if (base.ends_with(kBundleExtension))
                    bundles.insert(base);
            }
    }
    const bool fat = ! partialFiles.empty() && (mode == Mode::Auto ? detectMode(folder) : mode) == Mode::Fat;
    for (const auto& p : partialFiles)
        out.needsDiskCheck |= ! removePartial(p, fat);
    for (const auto& base : bundles)
    {
        auto one = recover(folder / base);
        std::move(one.actions.begin(), one.actions.end(), std::back_inserter(out.actions));
        out.needsDiskCheck |= one.needsDiskCheck;
    }
    return out;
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
    const bool fat = ! stale.empty() && AtomicWriter::detectMode(folder) == AtomicWriter::Mode::Fat;
    for (const auto& path : stale)
        removePartial(path, fat);
}

AtomicWriter::Mode AtomicWriter::detectMode(const Path& folder)
{
    const auto type = base::os::fileSystemType(str(folder));
    return type == "vfat" || type == "msdos" || type == "exfat" || type == "fuseblk" ? Mode::Fat : Mode::Posix;
}
} // namespace services::store
