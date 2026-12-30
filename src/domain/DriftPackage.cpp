#include "domain/DriftPackage.h"

#include "base/Sha256.h"
#include "base/os/File.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/lv2/Metadata.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/interop/sp16/StockZip.h"
#include "services/library/Locations.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Pace.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <system_error>
#include <utility>

namespace domain::driftPackage
{
namespace fs = std::filesystem;
namespace lib = services::library;
namespace sp = services::interop::sp16;
namespace store = services::store;

namespace
{
constexpr std::string_view kProject = "project/", kPlugins = "plugins/", kDocs = "plugin-docs/";
constexpr std::string_view kList = "package.txt", kMagic = "driftos-package", kFormat = "1", kEnd = "end";
constexpr std::string_view kPluginsFolder = "plugins", kDocsFolder = "PluginDocs"; // beside each other on a disk
constexpr std::string_view kClap = ".clap", kLv2 = ".lv2";
// Hidden, so that no list of projects or plug-ins shows them. Each is removed before it is used: a power cut leaves one.
constexpr const char* kWork = store::AtomicWriter::kPackageWork;
constexpr const char* kInstall = ".install.tmp";
constexpr std::size_t kMostList = 1u << 20;
constexpr std::uint64_t kSpare = 8u << 20;                       // the disk's own needs
constexpr std::uint64_t kMostBytes = 4095ull << 20;              // a zip file and a FAT disk both end at 4 GiB
constexpr std::uint64_t kEntryBytes = 256;                       // around each file in a zip, more than enough
constexpr std::size_t kMostEntry = std::numeric_limits<std::uint32_t>::max();
constexpr int kDeepest = 8; // folders in a plug-in's folder
constexpr std::size_t kMostPlugins = 200;  // more than a project on this machine can play
constexpr std::size_t kLongestName = 40;   // of a plug-in, as the player is asked about it

std::string lower(std::string_view s)
{
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    return out;
}

bool isPlainFile(const fs::path& p)
{
    std::error_code ec;
    return fs::is_regular_file(fs::symlink_status(p, ec));
}

bool isClap(std::string_view name) { return lower(name).ends_with(kClap); }
// What a scan takes for a plug-in, wherever it is in the Plugins folder.
bool isPlugin(std::string_view name) { return isClap(name) || lower(name).ends_with(kLv2); }

// A folder of our own that goes with what is in it.
class WorkFolder
{
public:
    explicit WorkFolder(fs::path path) : path_(std::move(path)) { clear(); }
    ~WorkFolder() { clear(); }
    WorkFolder(const WorkFolder&) = delete;
    WorkFolder& operator= (const WorkFolder&) = delete;
    const fs::path& path() const noexcept { return path_; }
    base::Result<void> make() const
    {
        std::error_code ec;
        fs::create_directories(path_, ec);
        return ec ? base::Result<void>(base::Error {"Could not write: " + base::os::systemReason(ec.value()),
                                                    path_.string() + ": " + ec.message(), ec.value()})
                  : base::Result<void> {};
    }

private:
    void clear() const
    {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    fs::path path_;
};

// An install that was cut off can have left a file under both its names, in `work` and in `place`: to delete one would free
// the data of the other. Then all of `work` is kept, under a name that nothing uses.
void keepTwins(const fs::path& work, const fs::path& place)
{
    std::error_code ec;
    bool twin = false;
    for (fs::recursive_directory_iterator it(work, ec), end; ! ec && it != end && ! twin; it.increment(ec))
        twin = isPlainFile(it->path()) && fs::exists(fs::symlink_status(place / it->path().lexically_relative(work), ec));
    for (int n = 1; twin && n < 1000; ++n)
        if (const auto kept = place / (".orphan-" + std::to_string(n)); ! fs::exists(fs::symlink_status(kept, ec)))
        {
            fs::rename(work, kept, ec);
            if (! ec)
                (void) base::os::syncRenamed(kept.string());
            (void) base::os::syncDirectory(place.string());
            return;
        }
}

base::Result<void> roomFor(std::uint64_t bytes, const fs::path& folder)
{
    const auto room = base::os::freeBytes(folder.string());
    if (room && room.value() < bytes + kSpare)
        return base::Error {"There is not enough room for it on that disk", {}, ENOSPC};
    return {};
}

// --- what goes into a package ----------------------------------------------------------------------------------------
struct File
{
    std::string entry;
    fs::path path;
    std::uint64_t bytes = 0;
};

class Files
{
public:
    void add(std::string entry, const fs::path& path)
    {
        std::error_code ec;
        const auto bytes = fs::file_size(path, ec);
        const auto name = path.filename().string();
        if (ec)
            return fail("Could not read " + name, ec.message());
        if (! sp::isFolderEntryName(entry))
            return fail(name + " has a name that a package cannot have. Rename it.", path.string());
        if (const auto [there, added] = seen_.try_emplace(lower(entry), Seen {entry, path}); ! added)
            return there->second.path == path ? void() : fail("Two files are named " + name + ". Rename one of them.", path.string());
        bytes_ += bytes + entry.size() * 2 + kEntryBytes;
        all_.push_back({std::move(entry), path, bytes});
    }
    // Everything below `folder` under `entry`. Not hidden files (what macOS leaves on sticks), and no link is followed.
    // `plugins`: and any plug-in that is there.
    void addFolder(const std::string& entry, const fs::path& folder, bool plugins = true, int depth = 0)
    {
        std::vector<fs::path> inside;
        std::error_code ec;
        for (fs::directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
            if (const auto name = it->path().filename().string(); ! name.starts_with('.') && (plugins || ! isPlugin(name)))
                inside.push_back(it->path());
        if (ec && ec != std::errc::no_such_file_or_directory)
            return fail("Could not read " + folder.filename().string(), ec.message());
        std::sort(inside.begin(), inside.end());
        for (const auto& path : inside)
        {
            const auto name = entry + path.filename().string();
            if (isPlainFile(path))
                add(name, path);
            else if (! fs::is_directory(fs::symlink_status(path, ec)))
                continue;
            else if (depth == kDeepest)
                return fail(path.filename().string() + " is in too many folders for a package", path.string());
            else
                addFolder(name + "/", path, plugins, depth + 1);
        }
    }
    // This very name, or this very file under another spelling of it.
    bool has(const std::string& entry, const fs::path& path) const
    {
        const auto there = seen_.find(lower(entry));
        std::error_code ec;
        return there != seen_.end() && (there->second.entry == entry || fs::equivalent(there->second.path, path, ec));
    }
    void fail(std::string message, std::string detail)
    {
        if (result_)
            result_ = base::Result<void>::failure(std::move(message), std::move(detail));
    }
    const std::vector<File>& all() const noexcept { return all_; }
    std::uint64_t bytes() const noexcept { return bytes_; }
    const base::Result<void>& result() const noexcept { return result_; } // the first thing that went wrong

private:
    struct Seen
    {
        std::string entry;
        fs::path path;
    };
    std::vector<File> all_;
    std::map<std::string, Seen> seen_; // by the name in small letters: FAT does not tell them apart
    std::uint64_t bytes_ = 0;
    base::Result<void> result_;
};

// The samples and import files of the open bundle that the save of the project left where they are.
void addKept(Files& files, const std::vector<model::SampleRef>& pool, const std::set<std::string>& played,
             const fs::path& bundle)
{
    if (bundle.empty())
        return;
    for (const auto& ref : pool)
    {
        const auto place = lib::splitLocation(ref.path);
        if (! played.contains(ref.id) || place.kind != lib::LocationKind::Bundle || ! lib::safeRelativePath(place.path))
            continue;
        const auto relative = fs::path(lib::kBundleSamplesFolder) / place.path;
        const auto entry = std::string(kProject) + relative.generic_string();
        const auto file = bundle / relative;
        if (files.has(entry, file) || ! isPlainFile(file))
            continue;
        files.add(entry, file);
        if (const auto tempo = sp::sampleSidecar(file); ! tempo.empty())
            files.add(std::string(kProject) + (relative.parent_path() / tempo.filename()).generic_string(), tempo);
    }
    files.addFolder(std::string(kProject) + "source/", bundle / "source");
}

// Letters and numbers alone: "hdslave Cortex Filter-docs" and "CortexFilter" have the same ones in the middle.
std::string letters(std::string_view s)
{
    auto out = lower(s);
    std::erase_if(out, [](char c) { return ! ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')); });
    return out;
}

// The folder in PluginDocs that has the documents of a plug-in: "<Name>-docs", with its maker's name before it or not.
fs::path docsOf(const Plugin& plugin, const fs::path& docs)
{
    const std::array names {letters(plugin.binary.stem().string()), letters(plugin.name)};
    std::vector<fs::path> found;
    std::error_code ec;
    for (fs::directory_iterator it(docs, ec), end; ! ec && it != end; it.increment(ec))
    {
        constexpr std::string_view kSuffix = "-docs";
        auto folder = lower(it->path().filename().string());
        if (! folder.ends_with(kSuffix) || ! fs::is_directory(it->symlink_status(ec)))
            continue;
        folder.resize(folder.size() - kSuffix.size());
        const auto maker = folder.find(' ');
        for (const auto& name : names)
            if (! name.empty() && (letters(folder) == name ||
                                   (maker != std::string::npos && letters(folder.substr(maker + 1)) == name)))
                found.push_back(it->path());
    }
    return found.empty() ? fs::path {} : *std::min_element(found.begin(), found.end());
}

bool isLicence(std::string_view name)
{
    const auto small = lower(name);
    return std::ranges::any_of(std::array<std::string_view, 5> {"license", "licence", "copying", "notice", "third_party"},
                               [&](std::string_view word) { return small.starts_with(word); });
}

// The files of an installed plug-in. Its line in the package's list comes back, but for the checksum.
Packed addPlugin(Files& files, const Plugin& plugin)
{
    Packed out {plugin.id, plugin.name, plugin.version, {}, {}, {}};
    const auto file = plugin.binary.filename().string();
    if (plugin.id.starts_with(plugin::lv2::kIdPrefix))
    {
        out.file = std::string(kPlugins) + file;
        files.addFolder(out.file + "/", plugin.binary, false);
        return out;
    }
    auto top = plugin.binary.parent_path(); // the Plugins folder it is in, if it is in one
    while (top.has_relative_path() && lower(top.filename().string()) != kPluginsFolder)
        top = top.parent_path();
    const bool shared = top.has_relative_path();

    const auto folder = plugin.binary.parent_path();
    std::error_code ec;
    int binaries = 0;
    fs::path data; // the folder of its name beside it
    for (fs::directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
    {
        const auto name = it->path().filename().string();
        binaries += isClap(name) && ! name.starts_with('.') ? 1 : 0;
        if (lower(name) == lower(plugin.binary.stem().string()) && fs::is_directory(it->symlink_status(ec)))
            data = it->path();
    }
    const auto unread = [&](const fs::path& what) {
        if (ec)
            files.fail("Could not read " + what.filename().string(), ec.message());
    };
    unread(folder);
    if (shared && folder != top && binaries == 1) // a folder of its own
    {
        const auto entry = std::string(kPlugins) + folder.filename().string() + "/";
        out.file = entry + file;
        files.add(out.file, plugin.binary);
        files.addFolder(entry, folder, false);
    }
    else
    {
        out.file = std::string(kPlugins) + file;
        files.add(out.file, plugin.binary);
        if (! data.empty())
            files.addFolder(std::string(kPlugins) + data.filename().string() + "/", data, false);
    }
    if (const auto docs = shared ? docsOf(plugin, top.parent_path() / kDocsFolder) : fs::path {}; ! docs.empty())
    {
        const auto entry = std::string(kDocs) + docs.filename().string() + "/";
        for (fs::directory_iterator it(docs, ec), end; ! ec && it != end; it.increment(ec))
        {
            const auto name = it->path().filename().string();
            if (! isLicence(name))
                continue;
            out.docs = docs.filename().string();
            if (isPlainFile(it->path()))
                files.add(entry + name, it->path());
            else if (fs::is_directory(it->symlink_status(ec)))
                files.addFolder(entry + name + "/", it->path());
        }
        unread(docs);
    }
    return out;
}

constexpr const char* kCancelled = "Cancelled";
bool isSet(const std::atomic<bool>* cancel) { return cancel != nullptr && cancel->load(std::memory_order_relaxed); }

base::Result<void> addFile(sp::ZipFileWriter& zip, const File& file, base::Sha256* hash, const std::atomic<bool>* cancel)
{
    auto in = base::os::InputFile::open(file.path.string());
    if (! in)
        return in.error();
    std::int64_t at = 0;
    return zip.addStream(file.entry, 0, [&](std::span<std::byte> into) -> base::Result<std::size_t> {
        if (isSet(cancel))
            return base::Result<std::size_t>::failure(kCancelled);
        const auto want = static_cast<std::size_t>(
            std::min<std::int64_t>(static_cast<std::int64_t>(into.size()), in->size() - at));
        if (in->read(at, into.data(), want) != want)
            return base::Result<std::size_t>::failure("Could not read " + file.path.filename().string(), file.path.string());
        if (hash != nullptr)
            hash->update(into.first(want));
        in->dropCache(at, static_cast<std::int64_t>(want));
        at += static_cast<std::int64_t>(want);
        return want;
    });
}

std::string field(std::string_view text) // one of a line: a tab or a new line would make two of it
{
    std::string out(text);
    std::replace_if(out.begin(), out.end(), [](char c) { return static_cast<unsigned char>(c) < ' '; }, ' ');
    return out;
}

std::string listOf(std::string_view name, const std::string& version, const std::vector<Packed>& plugins)
{
    std::string out;
    const auto line = [&out](std::initializer_list<std::string_view> fields) {
        for (const auto* f = fields.begin(); f != fields.end(); ++f)
            out += (f == fields.begin() ? "" : "\t") + field(*f);
        out += '\n';
    };
    line({kMagic, kFormat});
    line({"name", name});
    line({"version", version});
    for (const auto& p : plugins)
        line({"plugin", p.id, p.name, p.version, p.sha256, p.file, p.docs});
    line({kEnd});
    return out;
}

// `f` with each plug-in that a track or an effect of any scene uses (model::PluginInstrument or model::PluginFx).
template <typename F>
void eachPlugin(const model::Project& project, F&& f)
{
    const auto effect = [&f](const model::EffectSlot& slot) {
        if (slot.type == model::EffectType::Plugin && ! slot.plugin.id.empty())
            f(slot.plugin);
    };
    for (const auto& scene : project.scenes)
    {
        for (const auto& track : scene.tracks)
        {
            if (track.type == model::TrackType::Plugin && ! track.plugin.id.empty())
                f(track.plugin);
            for (const auto& slot : track.insertFx)
                effect(slot);
        }
        effect(scene.sendFx);
        for (const auto& slot : scene.sendFxExtra)
            effect(slot);
        effect(scene.masterFx);
        for (const auto& slot : scene.masterFxExtra)
            effect(slot);
    }
}

// What the project names and the staged bundle does not have.
void addMissing(std::vector<std::string>& missing, const model::Project& project, const fs::path& bundle)
{
    std::set<std::string> plugins;
    const auto state = [&](const std::string& name, const std::string& file) {
        if (! file.empty() && ! isPlainFile(bundle / "plugins" / file) && plugins.insert(name).second)
            missing.push_back(name + "'s settings");
    };
    eachPlugin(project, [&](const auto& plugin) {
        state(plugin.name.empty() ? plugin.id : plugin.name, plugin::clap::StateStore::fileNameOf(plugin.state));
    });
    for (std::size_t s = 0; s < project.scenes.size(); ++s)
        for (std::size_t t = 0; t < project.scenes[s].tracks.size(); ++t)
        {
            const auto& track = project.scenes[s].tracks[t];
            if (track.isFrozen() && ! isPlainFile(bundle / "frozen" / (track.plugin.frozen->audio.id + ".wav")))
                missing.push_back("Frozen track " + std::to_string(t + 1) + " of scene " + std::to_string(s + 1));
        }
}

// --- reading ---------------------------------------------------------------------------------------------------------
constexpr const char* kDamaged = "The package is damaged";

base::Result<sp::ZipFileReader> openZip(const fs::path& package)
{
    return sp::ZipFileReader::open(package, kMostEntry, sp::ZipNames::Folders);
}

std::vector<std::string> fieldsOf(std::string_view line)
{
    std::vector<std::string> out;
    for (;;)
    {
        const auto tab = line.find('\t');
        out.emplace_back(line.substr(0, tab));
        if (tab == std::string_view::npos)
            return out;
        line.remove_prefix(tab + 1);
    }
}

std::string shortened(std::string text)
{
    if (text.size() <= kLongestName)
        return text;
    auto keep = kLongestName;
    while (keep > 0 && (static_cast<unsigned char>(text[keep]) & 0xC0) == 0x80) // a UTF-8 sequence stays whole
        --keep;
    return text.substr(0, keep) + "...";
}

std::string_view topOf(std::string_view name) { return name.substr(0, name.find('/')); }

// `name` and `main` are below kPlugins; `main` is the plug-in that is to be installed.
bool isOtherPlugin(std::string_view name, std::string_view main)
{
    if (name == main)
        name = name.substr(0, name.rfind('/') == std::string_view::npos ? 0 : name.rfind('/'));
    else if (name.starts_with(main) && name.substr(main.size()).starts_with('/'))
        name.remove_prefix(main.size() + 1);
    for (;; name.remove_prefix(topOf(name).size() + 1))
        if (isPlugin(topOf(name)))
            return true;
        else if (topOf(name).size() == name.size())
            return false;
}

bool isLibrary(std::string_view name)
{
    const auto file = lower(name.substr(name.rfind('/') + 1));
    return file.ends_with(".so") || file.find(".so.") != std::string::npos;
}

// What a plug-in's installation puts into the Plugins folder: the folder it has there, or its file and the folder of its
// name beside that.
struct Own
{
    std::vector<std::size_t> entries;
    std::set<std::string> tops; // what appears in the Plugins folder
    std::uint64_t bytes = 0;
    bool otherPlugin = false, library = false;
};
Own ownOf(const sp::ZipFileReader& zip, const Packed& plugin)
{
    Own out;
    const auto main = std::string_view(plugin.file).substr(kPlugins.size());
    const auto top = topOf(main);
    const auto data = isClap(top) ? lower(top.substr(0, top.size() - kClap.size())) : std::string {};
    const auto& entries = zip.entries();
    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        std::string_view name = entries[i].name;
        if (! name.starts_with(kPlugins))
            continue;
        name.remove_prefix(kPlugins.size());
        const auto first = topOf(name);
        if (first != top && (data.empty() || first.size() == name.size() || lower(first) != data))
            continue;
        out.entries.push_back(i);
        out.tops.emplace(first);
        out.bytes += entries[i].usize;
        out.otherPlugin = out.otherPlugin || isOtherPlugin(name, main);
        out.library = out.library || isLibrary(name);
    }
    return out;
}

base::Result<Contents> contentsOf(const sp::ZipFileReader& zip)
{
    using Out = base::Result<Contents>;
    const auto& entries = zip.entries();
    const auto list = std::find_if(entries.begin(), entries.end(), [](const auto& e) { return e.name == kList; });
    if (list == entries.end())
        return Out::failure("This is not a DriftOS package");
    const auto bytes = zip.readEntry(static_cast<std::size_t>(list - entries.begin()), kMostList);
    if (! bytes)
        return bytes.error();
    std::string_view text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    Contents out;
    bool first = true, whole = false;
    while (! text.empty() && ! whole)
    {
        const auto end = text.find('\n');
        const auto fields = fieldsOf(text.substr(0, end));
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
        if (std::exchange(first, false))
        {
            if (fields.size() < 2 || fields[0] != kMagic)
                return Out::failure("This is not a DriftOS package");
            if (fields[1] != kFormat)
                return Out::failure("This package needs a newer version of DriftOS");
        }
        else if (fields[0] == "name" && fields.size() > 1)
            out.name = fields[1];
        else if (fields[0] == "version" && fields.size() > 1)
            out.version = fields[1];
        else if (fields[0] == "plugin")
        {
            enum { Word, Id, Name, Version, Sum, Path, Docs, Count }; // as listOf writes them
            if (fields.size() < Count || fields[Id].empty() || out.plugins.size() == kMostPlugins ||
                ! fields[Path].starts_with(kPlugins) || ! isPlugin(fields[Path]) ||
                ! sp::isFolderEntryName(fields[Path]) || (! fields[Docs].empty() && ! sp::isPlainEntryName(fields[Docs])))
                return Out::failure(kDamaged, "a plug-in's line");
            out.plugins.push_back({fields[Id], shortened(fields[Name]), shortened(fields[Version]), fields[Sum],
                                   fields[Path], fields[Docs]});
        }
        else
            whole = fields[0] == kEnd;
    }
    if (! whole)
        return Out::failure(kDamaged, "its list ends early");
    for (auto& p : out.plugins)
        if (isClap(p.file)) // install() compares its checksum
        {
            const auto own = ownOf(zip, p);
            p.sole = ! own.otherPlugin && ! own.library;
        }
    return out;
}

// Entry `index` as the new file `to`, whose folders are made. Never over a file that is there: two entries can mean the
// same one to a FAT disk.
base::Result<void> extract(const sp::ZipFileReader& zip, std::size_t index, const fs::path& to,
                           const std::atomic<bool>* cancel = nullptr)
{
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    auto out = base::os::OutputFile::createNew(to.string());
    if (! out && out.error().code == EEXIST)
        return base::Result<void>::failure(kDamaged, "two files are " + to.string());
    if (! out)
        return out.error();
    std::int64_t at = 0;
    auto written = zip.streamEntry(index, [&](std::span<const std::byte> bytes) -> base::Result<void> {
        if (auto r = out->write(at, bytes); ! r)
            return r;
        at += static_cast<std::int64_t>(bytes.size());
        return out->writeAlong(at);
    }, cancel);
    if (! written)
        return written;
    if (auto r = out->sync(); ! r)
        return r;
    out->dropCache();
    return {};
}

// FAT gives a long name a short one too: a file that is really called so ("KICKDR~1.WAV") has to be there before the others.
void shortNamesFirst(std::vector<std::size_t>& indices, const std::vector<sp::ZipFileReader::EntryInfo>& entries)
{
    std::stable_partition(indices.begin(), indices.end(), [&](std::size_t i) {
        return lib::isShortName(std::string_view(entries[i].name).substr(entries[i].name.rfind('/') + 1));
    });
}

base::Result<void> syncFolders(const fs::path& folder) // and those in it
{
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
        if (it->is_directory(ec))
            if (auto r = base::os::syncDirectory(it->path().string()); ! r)
                return r;
    return base::os::syncDirectory(folder.string());
}

base::Result<void> runsHere(const fs::path& binary, const plugin::scan::AbiPolicy& abi)
{
    namespace scan = plugin::scan;
    const auto* host = scan::hostElf();
    if (host == nullptr)
        return {}; // the scan decides
    const auto check = [&](const fs::path& file, scan::BinaryFormat format) -> base::Result<void> {
        const auto elf = scan::readElf(file.string());
        if (! elf)
            return elf.error();
        return scan::checkCompatible(elf.value(), *host, abi, format);
    };
    std::error_code ec;
    if (! fs::is_directory(binary, ec))
        return check(binary, scan::BinaryFormat::Clap);
    for (fs::directory_iterator it(binary, ec), end; ! ec && it != end; it.increment(ec))
        if (it->path().extension() == ".so")
            if (auto r = check(it->path(), scan::BinaryFormat::Lv2); ! r)
                return r;
    return {};
}
} // namespace

std::vector<Plugin> used(const model::Project& project)
{
    std::vector<Plugin> out;
    eachPlugin(project, [&out](const auto& plugin) {
        if (std::none_of(out.begin(), out.end(), [&](const auto& p) { return p.id == plugin.id; }))
            out.push_back({plugin.id, plugin.name.empty() ? plugin.id : plugin.name});
    });
    return out;
}

base::Result<Saved> save(const model::Project& project, const fs::path& file, const Source& source,
                         const std::atomic<bool>* cancel)
{
    Saved saved {{}, source.absent};
    const auto isThere = [](const Plugin& plugin) { // it can be gone since the scan
        std::error_code ec;
        return isPlainFile(plugin.binary) || fs::is_directory(plugin.binary, ec);
    };
    for (const auto& plugin : source.plugins)
        if (! isThere(plugin))
            saved.missing.push_back(plugin.name);
    for (auto& name : projectSamples::notFound(project, source.samples, source.bundle))
        saved.missing.push_back(std::move(name));
    if (! source.anyway && ! saved.missing.empty())
        return saved;

    // The project as a bundle of its own, but for the samples that the open one has: those go straight into the package.
    const auto folder = file.parent_path();
    const WorkFolder work(folder / kWork);
    store::StagedFile::removeLeftovers(folder, kExtension);
    const auto bundle = work.path() / "project.sixteen";
    projectSamples::Collected collected;
    store::SaveOptions options;
    options.folders = source.folders;
    options.recordingsFrom = source.recordings;
    options.recordingsFrom.push_back(source.bundle);
    options.samples = [&](const fs::path& staging, const fs::path&) -> const std::vector<model::SampleRef>* {
        collected = projectSamples::collect(project, source.samples, staging, source.bundle, cancel);
        return collected.samples.empty() ? nullptr : &collected.samples;
    };
    if (auto r = store::saveBundle(project, bundle, options); ! r)
        return r.error();
    if (isSet(cancel)) // before what it left out is named as missing
        return base::Result<Saved>::failure(kCancelled);
    if (collected.noRoom > 0)
        return base::Error {"There is not enough room for it on that disk", {}, ENOSPC};
    for (const auto& name : collected.missing)
        if (std::find(saved.missing.begin(), saved.missing.end(), name) == saved.missing.end())
            saved.missing.push_back(name);
    addMissing(saved.missing, project, bundle);
    if (! source.anyway && ! saved.missing.empty())
        return saved;

    Files files;
    files.addFolder(std::string(kProject), bundle);
    addKept(files, collected.samples.empty() ? project.samples : collected.samples, projectSamples::played(project),
            source.bundle);
    std::vector<Packed> plugins;
    for (const auto& plugin : source.plugins)
        if (isThere(plugin))
            plugins.push_back(addPlugin(files, plugin));
    if (! files.result())
        return files.result().error();
    if (files.bytes() > kMostBytes)
        return base::Result<Saved>::failure("The package would be larger than 4 GB, the most that one file can have");
    if (files.all().size() >= sp::kMaxZipEntries)
        return base::Result<Saved>::failure("The project has too many files for one package");
    if (auto r = roomFor(files.bytes(), folder); ! r)
        return r.error();

    auto staged = store::StagedFile::create(file);
    if (! staged)
        return staged.error();
    sp::ZipFileWriter zip(staged->file(), sp::ZipNames::Folders);
    for (const auto& one : files.all())
    {
        const auto isBinary = [&one](const Packed& p) { return p.file == one.entry; };
        base::Sha256 hash;
        const bool binary = std::any_of(plugins.begin(), plugins.end(), isBinary);
        if (auto r = addFile(zip, one, binary ? &hash : nullptr, cancel); ! r)
            return r.error();
        if (! binary)
            continue;
        const auto sum = base::Sha256::hex(hash.finish());
        for (auto& p : plugins)
            if (isBinary(p))
                p.sha256 = sum;
    }
    const auto list = listOf(file.stem().string(), source.version, plugins);
    if (auto r = zip.addBytes(kList, std::as_bytes(std::span(list.data(), list.size())), 0); ! r)
        return r.error();
    if (auto r = zip.finish(); ! r)
        return r.error();
    if (isSet(cancel))
        return base::Result<Saved>::failure(kCancelled);
    if (auto r = staged->commit(file); ! r)
        return r.error();
    saved.file = file;
    return saved;
}

base::Result<Contents> read(const fs::path& package)
{
    const auto zip = openZip(package);
    if (! zip)
        return zip.error();
    return contentsOf(zip.value());
}

base::Result<Contents> unpack(const fs::path& package, const fs::path& bundle, const std::atomic<bool>* cancel)
{
    using Out = base::Result<Contents>;
    const auto zip = openZip(package);
    if (! zip)
        return zip.error();
    auto contents = contentsOf(zip.value());
    if (! contents)
        return contents;
    const auto& entries = zip->entries();
    std::vector<std::size_t> ours;
    std::uint64_t bytes = 0;
    bool hasManifest = false;
    for (std::size_t i = 0; i < entries.size(); ++i)
        if (const auto& e = entries[i]; e.name.starts_with(kProject))
        {
            ours.push_back(i);
            if (store::AtomicWriter::isMoving(e.name.substr(kProject.size())))
                return Out::failure(kDamaged, "it has a list that only a save makes");
            bytes += e.usize;
            hasManifest = hasManifest || e.name == std::string(kProject) + "manifest.cbor";
        }
    if (! hasManifest)
        return Out::failure(kDamaged, "it has no project");

    const auto folder = bundle.parent_path();
    if (auto r = base::os::makeDirectories(folder.string()); ! r)
        return r.error();
    const auto lock = base::os::FolderLock::acquire(folder.string());
    if (! lock)
        return lock.error();
    if (auto r = roomFor(bytes, folder); ! r)
        return r.error();
    store::AtomicWriter writer(bundle);
    if (auto r = writer.ready(); ! r)
        return r.error();
    shortNamesFirst(ours, entries);
    for (const auto i : ours)
    {
        if (isSet(cancel))
            return Out::failure(kCancelled);
        if (auto r = extract(zip.value(), i, writer.stagingFile(entries[i].name.substr(kProject.size())), cancel); ! r)
            return r.error();
    }
    if (auto r = writer.commitNew(); ! r)
        return r.error();
    return contents;
}

base::Result<void> install(const fs::path& package, const Packed& plugin, const fs::path& folder,
                           const plugin::scan::AbiPolicy& abi, const std::atomic<bool>* cancel)
{
    using Out = base::Result<void>;
    if (! plugin.file.starts_with(kPlugins) || ! isPlugin(plugin.file))
        return Out::failure(kDamaged, "a plug-in's line");
    const auto zip = openZip(package);
    if (! zip)
        return zip.error();
    const auto& entries = zip->entries();
    const auto main = std::string_view(plugin.file).substr(kPlugins.size());
    const std::string top(topOf(main));
    auto [own, tops, bytes, otherPlugin, library] = ownOf(zip.value(), plugin);
    if (! tops.contains(top))
        return Out::failure(kDamaged, plugin.file + " is not in it");
    if (otherPlugin)
        return Out::failure(kDamaged, "a plug-in that its list does not name is with " + plugin.file);
    if (auto r = base::os::makeDirectories(folder.string()); ! r)
        return r;
    std::error_code ec;
    for (const auto& name : tops)
        if (fs::exists(fs::symlink_status(folder / name, ec)))
            return Out::failure("There is a " + name + " in the Plugins folder already. It stays as it is.");
    // Its licence texts. One that is there stays.
    const auto docs = folder.parent_path() / kDocsFolder;
    std::vector<std::size_t> texts;
    std::uint64_t textBytes = 0;
    if (! plugin.docs.empty())
        for (std::size_t i = 0; i < entries.size(); ++i)
            if (const auto& name = entries[i].name; name.starts_with(std::string(kDocs) + plugin.docs + "/") &&
                                                    ! fs::exists(fs::symlink_status(docs / name.substr(kDocs.size()), ec)))
            {
                texts.push_back(i);
                textBytes += entries[i].usize;
            }
    if (auto r = roomFor(bytes + textBytes, folder); ! r)
        return r;

    keepTwins(folder / kInstall, folder);
    keepTwins(docs / kInstall, docs);
    const WorkFolder work(folder / kInstall), docsWork(docs / kInstall);
    if (auto r = work.make(); ! r)
        return r;
    shortNamesFirst(own, entries);
    for (const auto i : own)
        if (auto r = extract(zip.value(), i, work.path() / entries[i].name.substr(kPlugins.size()), cancel); ! r)
            return r;
    if (isClap(main)) // the file as it is on the disk now
        if (const auto sum = lib::contentIdOfFile(work.path() / main); ! sum || sum.value() != "sha256:" + plugin.sha256)
            return Out::failure(kDamaged, plugin.file + " is not the file that its list names");
    if (auto r = runsHere(work.path() / main, abi); ! r)
        return base::Error {plugin.name + " cannot run on this machine: " + r.error().message, r.error().detail};
    for (const auto i : texts)
        if (auto r = extract(zip.value(), i, docsWork.path() / entries[i].name.substr(kDocs.size()), cancel); ! r)
            return r;
    if (auto r = syncFolders(work.path()); ! r)
        return r;
    if (isSet(cancel)) // from here on it takes a moment
        return Out::failure(kCancelled);

    // The licence first: the plug-in is never there without it. Then its data folder: the plug-in is what a scan finds.
    std::vector<std::pair<fs::path, fs::path>> moves;
    for (const auto i : texts)
    {
        const auto name = entries[i].name.substr(kDocs.size());
        moves.emplace_back(docsWork.path() / name, docs / name);
    }
    for (const auto& name : tops)
        if (name != top)
            moves.emplace_back(work.path() / name, folder / name);
    moves.emplace_back(work.path() / top, folder / top);
    std::set<fs::path> folders, left;
    for (std::size_t n = 0; n < moves.size(); ++n)
    {
        const auto& [from, to] = moves[n];
        left.insert(from.parent_path());
        fs::create_directories(to.parent_path(), ec);
        fs::rename(from, to, ec);
        const auto synced = ec ? Out {} : base::os::syncRenamed(to.string());
        if (ec || ! synced)
        {
            const auto error = ec ? base::Error {{}, ec.message(), ec.value()} : synced.error();
            for (std::size_t back = 0, done = ec ? n : n + 1; back < done; ++back) // no more than what came from here
                fs::remove_all(moves[back].second, ec);
            return base::Error {"Could not install " + plugin.name + ": " + base::os::systemReason(error.code),
                                error.detail, error.code};
        }
        for (auto up = to.parent_path(); folders.insert(up).second && up != docs && up != folder;)
            up = up.parent_path();
    }
    for (auto it = folders.rbegin(); it != folders.rend(); ++it) // the inner ones first
        if (auto r = base::os::syncDirectory(it->string()); ! r)
            return r;
    if (auto r = base::os::syncDirectory(folder.parent_path().string()); ! r) // PluginDocs can be new
        return r;
    for (const auto& from : left) // before the work folders go: they have none of it any more
        if (auto r = base::os::syncDirectory(from.string()); ! r)
            return r;
    return {};
}
} // namespace domain::driftPackage
