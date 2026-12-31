#include "domain/PluginFiles.h"

#include "base/Log.h"
#include "base/os/File.h"
#include "plugin/clap/StateFiles.h"
#include "services/library/Locations.h"
#include "services/library/SfzFiles.h"
#include "services/store/Pace.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>

namespace domain::pluginFiles
{
namespace fs = std::filesystem;
namespace lib = services::library;
using plugin::clap::NamedFileStamp;
using services::store::Pace;

namespace
{
static_assert(std::string_view(plugin::clap::kPluginFilesFolder) == services::store::kPluginFiles);
constexpr std::size_t kPiece = 64 * 1024;
constexpr std::uint64_t kSpare = 8u << 20;      // what the rest of the save may need
constexpr std::size_t kMostState = 1024 * 1024; // the settings of these plug-ins are far smaller

bool isPlainFile(const fs::path& p)
{
    std::error_code ec;
    return fs::is_regular_file(fs::symlink_status(p, ec));
}

bool isSfz(const fs::path& file)
{
    const auto end = file.extension().string();
    return end.size() == 4 && (end[1] | 0x20) == 's' && (end[2] | 0x20) == 'f' && (end[3] | 0x20) == 'z';
}

void addOnce(std::vector<std::string>& names, const std::string& name)
{
    if (std::ranges::find(names, name) == names.end())
        names.push_back(name);
}

struct File // to copy
{
    fs::path from, to; // `to` from the bundle
};
struct Unit
{
    std::string name;        // in the states
    std::vector<File> files; // all of them are copied or none; an SFZ comes after what it names
    bool replaces = false;   // what the project has of it
    bool gone = false;       // the file that the player picked: these are what the project's older one lacks
};

struct Found
{
    std::vector<Unit> units;
    std::uint64_t bytes = 0; // of them all
    Played played;
    std::set<std::string> done; // already (Collected::done)
};

class Finder
{
public:
    // `bundles`: where the project's copies are, the first one first ({}: none).
    Finder(const Sources& sources, std::array<fs::path, 2> bundles) : sources_(sources), bundles_(std::move(bundles)) {}

    void add(const std::string& id, const std::string& name)
    {
        const auto to = plugin::clap::projectCopyOf(name);
        if (to.empty() || ! seen_.insert(name).second)
            return;
        const auto there = inProject(to);
        const auto it = sources_.picked.find(name);
        const bool picked = it != sources_.picked.end(), replace = picked && it->second.there(),
                   gone = picked && ! replace && ! there.empty(); // or it is another one by now
        if (! sources_.all && (there.empty() || ! picked))
            return;
        if (gone)
            addOnce(found.played.older, to.filename().string());
        const auto shared = sources_.shared.find(id);
        const auto folder = shared != sources_.shared.end() ? shared->second : plugin::clap::sharedFolderOf({});
        auto from = picked ? it->second.file : folder / name; // an absolute name stays as it is
        std::vector<File> files;
        std::set<fs::path> way; // the folders that the names in an instrument go through
        if (isSfz(to))
        {
            std::error_code ec;
            if (const auto real = fs::canonical(from, ec); ! ec)
                from = real;
            for (const auto& file : lib::sfzFiles(there.empty() || replace ? from : there))
            {
                files.push_back({from.parent_path() / file, besideOf(to, file)});
                auto at = to.parent_path();
                for (const auto& part : fs::path(file))
                {
                    way.insert(at);
                    at = part == ".." ? at.parent_path() : at / part;
                }
            }
        }
        files.push_back({from, to});
        const auto hasPlace = [](const File& f) { return ! f.to.empty(); };
        const auto isMade = [&files](const fs::path& p) {
            return std::ranges::any_of(files, [&p](const File& f) { return isBelow(f.to, p); });
        };
        if (! std::ranges::all_of(files, hasPlace) || ! std::ranges::all_of(way, isMade))
            return addOnce(replace && ! there.empty() ? found.played.older : found.played.missing, // the plug-in would not
                           to.filename().string());                                               // find all of it there
        Unit unit {name, {}, replace && ! there.empty(), gone};
        for (const auto& file : files)
            take(unit, file, replace);
        if (! unit.files.empty())
            found.units.push_back(std::move(unit));
        else if (! gone && ! there.empty())
            found.done.insert(name);
    }
    Found found;

private:
    static bool isBelow(const fs::path& file, const fs::path& folder)
    {
        return std::mismatch(folder.begin(), folder.end(), file.begin(), file.end()).first == folder.end();
    }
    fs::path inProject(const fs::path& relative) const
    {
        for (const auto& bundle : bundles_)
            if (! bundle.empty() && isPlainFile(bundle / relative))
                return bundle / relative;
        return {};
    }
    // `file` from the folder of `to`. {}: not in the part of the project that `to` is in.
    static fs::path besideOf(const fs::path& to, const std::string& file)
    {
        const auto path = (to.parent_path() / file).lexically_normal();
        const auto part = std::next(to.begin(), 2); // plugin-files, and shared or other
        const auto same = std::mismatch(to.begin(), part, path.begin(), path.end());
        return same.first == part && same.second != path.end() ? path : fs::path {};
    }
    void take(Unit& unit, const File& file, bool replace)
    {
        const auto there = inProject(file.to);
        const auto now = NamedFileStamp::of(file.from), has = NamedFileStamp::of(there);
        if (! has && ! now)
            return addOnce(found.played.missing, file.to.filename().string());
        if (has && (! replace || ! now || now->same(*has)))
        {
            found.played.files.try_emplace(file.to, there); // unless another instrument replaces it
            return;
        }
        found.played.files.insert_or_assign(file.to, file.from);
        if (copies_.insert(file.to).second) // else another instrument has it too
            found.bytes += now->bytes;
        unit.files.push_back(file);
    }

    const Sources& sources_;
    std::array<fs::path, 2> bundles_;
    std::set<std::string> seen_; // names
    std::set<fs::path> copies_;  // `to` of those to copy
};

Found find(const model::Project& project, const services::store::Folder& states, const Sources& sources,
           std::array<fs::path, 2> bundles)
{
    Finder finder(sources, std::move(bundles));
    std::set<std::pair<std::string, std::string>> seen;
    eachPlugin(project, [&](const auto& plugin) {
        if (! plugin::clap::namesFiles(plugin.id) || ! seen.emplace(plugin.id, plugin.state).second)
            return;
        const auto name = plugin::clap::StateStore::fileNameOf(plugin.state);
        const auto file = std::ranges::find(states.files, name, &std::pair<std::string, fs::path>::first);
        if (name.empty() || file == states.files.end())
            return;
        if (const auto state = base::os::readFile(file->second.string(), kMostState))
            for (const auto& named : plugin::clap::namedFiles(plugin.id, state.value()))
                finder.add(plugin.id, named);
        Pace::point(kPiece);
    });
    return std::move(finder.found);
}

class Copier
{
public:
    Copier(fs::path staging, fs::path kept, const std::atomic<bool>* stop)
        : staging_(std::move(staging)), kept_(std::move(kept)), stop_(stop)
    {
    }
    ~Copier()
    {
        std::error_code ec;
        if (replaced_ > 0)
            fs::remove_all(staging_ / kReplaced, ec);
    }
    Copier(const Copier&) = delete;
    Copier& operator=(const Copier&) = delete;
    bool stopped() const { return stop_ != nullptr && stop_->load(std::memory_order_relaxed); }

    base::Result<void> add(const std::vector<File>& unit)
    {
        if (! begun_)
            if (auto r = takeShortNames(); ! r)
                return r;
        begun_ = true;
        const auto before = written_.size();
        for (const bool shortOnes : {true, false}) // a long name could get one of them on a FAT disk
            for (const auto& file : unit)
                if (lib::hasShortName(file.to) == shortOnes && ! done_.contains(file.to))
                {
                    if (auto r = copy(file); ! r)
                    {
                        takeBack(before);
                        return r;
                    }
                    done_.insert(file.to);
                }
        return {};
    }
    void takeBack(std::size_t from = 0) // the copies from this one on
    {
        for (; written_.size() > from; written_.pop_back())
        {
            done_.erase(written_.back().to);
            undo(written_.back());
        }
    }

private:
    // Where the copies that others replace are until all is done: names that a FAT disk needs no short ones for.
    static constexpr const char* kReplaced = "plugin-files/old";
    struct Written
    {
        fs::path to;
        fs::path replaced {}; // in kReplaced
    };
    void undo(const Written& file) const
    {
        std::error_code ec;
        fs::remove(staging_ / file.to, ec);
        if (! file.replaced.empty())
            return fs::rename(staging_ / file.replaced, staging_ / file.to, ec);
        for (auto folder = file.to.parent_path(); ! folder.empty(); folder = folder.parent_path())
            fs::remove(staging_ / folder, ec); // stays when something is in it
    }
    // The project's files with such names go to the new folder first, for the same reason.
    base::Result<void> takeShortNames()
    {
        std::vector<File> files;
        std::error_code ec;
        if (! kept_.empty())
            for (fs::recursive_directory_iterator it(kept_ / plugin::clap::kPluginFilesFolder, ec), end; ! ec && it != end;
                 it.increment(ec))
                if (const auto to = it->path().lexically_relative(kept_); lib::hasShortName(to) && isPlainFile(it->path()))
                    files.push_back({it->path(), to});
        for (const auto& file : files)
            if (! isPlainFile(staging_ / file.to))
                if (auto r = copy(file); ! r)
                    return r;
        return {};
    }
    base::Result<void> copy(const File& file)
    {
        Written made {file.to};
        std::error_code ec;
        if (isPlainFile(staging_ / file.to))
        {
            fs::create_directories(staging_ / kReplaced, ec);
            const auto aside = fs::path(kReplaced) / std::to_string(replaced_++);
            fs::rename(staging_ / file.to, staging_ / aside, ec);
            if (ec)
                return base::Result<void>::failure("The project's copy cannot be replaced", ec.message());
            made.replaced = aside;
        }
        auto written = write(file.from, staging_ / file.to);
        if (written)
            written_.push_back(std::move(made));
        else
        {
            undo(made);
            APP_LOG_WARN("samples", "%s is not copied into the project: %s", file.from.c_str(),
                         (written.error().detail.empty() ? written.error().message : written.error().detail).c_str());
        }
        return written;
    }
    base::Result<void> write(const fs::path& from, const fs::path& to) const
    {
        std::error_code ec;
        const auto changed = fs::last_write_time(from, ec);
        const auto in = base::os::InputFile::open(from.string());
        if (! in)
            return in.error();
        fs::create_directories(to.parent_path(), ec);
        auto out = base::os::OutputFile::createNew(to.string());
        if (! out)
            return out.error();
        std::vector<std::byte> bytes(kPiece);
        for (std::int64_t at = 0; at < in->size();)
        {
            if (stopped())
                return base::Result<void>::failure("The save was cut short");
            const auto n = static_cast<std::size_t>(std::min<std::int64_t>(static_cast<std::int64_t>(kPiece), in->size() - at));
            if (in->read(at, bytes.data(), n) != n)
                return base::Result<void>::failure("The file cannot be read");
            in->dropCache(at, static_cast<std::int64_t>(n));
            if (auto r = out->write(at, std::span<const std::byte>(bytes).first(n)); ! r)
                return r;
            at += static_cast<std::int64_t>(n);
            if (auto r = out->writeAlong(at); ! r)
                return r;
            Pace::point(2 * n);
        }
        if (auto r = out->sync(); ! r)
            return r;
        out->dropCache();
        fs::last_write_time(to, changed, ec); // tells later whether the player picked another file by this name
        Pace::rest();
        return {};
    }

    fs::path staging_, kept_;
    const std::atomic<bool>* stop_;
    std::vector<Written> written_;
    std::set<fs::path> done_; // of the units
    int replaced_ = 0;
    bool begun_ = false;
};
} // namespace

Played played(const model::Project& project, const services::store::Folder& states, const Sources& sources,
              const fs::path& bundle)
{
    return find(project, states, sources, {bundle}).played;
}

Collected collect(const model::Project& project, const services::store::Folder& states, const Sources& sources,
                  const fs::path& staging, const fs::path& kept, const std::atomic<bool>* stop)
{
    const auto found = find(project, states, sources, {staging, kept});
    Collected out {found.played.missing, found.played.older, 0, found.done};
    if (found.units.empty())
        return out;
    const auto full = [&] {
        out = {found.played.missing, found.played.older, 0, found.done};
        for (const auto& unit : found.units)
            if (unit.replaces)
                addOnce(out.older, unit.files.back().to.filename().string());
            else
                ++out.noRoom;
        return out;
    };
    if (const auto room = base::os::freeBytes(staging.string()); room && room.value() < found.bytes + kSpare)
        return full();
    Copier copier(staging, kept, stop);
    for (const auto& unit : found.units)
    {
        const auto copied = copier.add(unit.files);
        if (copied && ! unit.gone)
            out.done.insert(unit.name);
        if (copied)
            continue;
        if (copier.stopped())
            break;
        if (copied.error().code == ENOSPC || copied.error().code == EDQUOT)
        {
            copier.takeBack();
            return full();
        }
        addOnce(unit.replaces ? out.older : out.missing, unit.files.back().to.filename().string());
    }
    return out;
}
} // namespace domain::pluginFiles
