#include "domain/LibraryFiles.h"

#include "base/StickFolders.h"
#include "base/os/File.h"
#include "domain/Projects.h"
#include "model/Project.h"
#include "plugin/clap/NamedFiles.h"
#include "services/interop/sp16/PrjBundle.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/library/AudioFile.h"
#include "services/library/FileOps.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Autosave.h"
#include "services/store/Bundle.h"
#include "services/universal/sp16app/TristanSidecar.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <set>

namespace domain::libraryFiles
{
namespace
{
namespace lib = services::library;
namespace sp = services::interop::sp16;
namespace store = services::store;
using base::Result;

constexpr std::string_view kTrash = ".hdslave-trash"; // persistent on-volume location, also used by prior releases
constexpr std::string_view kOrigin = "original-path";
constexpr std::string_view kData = "file";

fs::path normalized(const fs::path& p)
{
    std::error_code ec;
    auto canonical = fs::weakly_canonical(p, ec);
    return ec ? p.lexically_normal() : canonical;
}

bool stockSource(const fs::path& p)
{
    return projects::extensionIs(p, ".prj") || projects::extensionIs(p, ".tpkg") ||
           projects::extensionIs(p, ".scn") || projects::extensionIs(p, ".rsm") ||
           projects::extensionIs(p, sp::kProjectSidecarSuffix);
}

constexpr std::string_view kReadOnly = "Stock files are protected. Copy the file or save a new project.";

std::string_view sidecar(const fs::path& p)
{
    if (projects::extensionIs(p, ".prj"))
        return sp::kProjectSidecarSuffix;
    if (lib::isAudioFileName(p.filename().string()))
        return ".dat";
    return {};
}

fs::path pairOf(const fs::path& p, std::string_view suffix) { return p.string() + std::string(suffix); }

// Resolve the metadata as one unambiguous, ordinary file. The same spelling
// variants may all refer to one file on a case-insensitive USB stick.
Result<fs::path> existingPair(const fs::path& file, std::string_view suffix, bool generated = false)
{
    using R = Result<fs::path>;
    fs::path found;
    if (suffix.empty())
        return found;
    constexpr std::string_view variants[] = {".dat", ".DAT", ".Dat", ".dAt", ".daT", ".DAt", ".DaT", ".dAT"};
    for (auto spelling : variants)
    {
        const auto path = pairOf(file, suffix == ".dat" ? spelling : suffix);
        std::error_code ec;
        const auto status = fs::symlink_status(path, ec);
        if (status.type() != fs::file_type::not_found)
        {
            if (generated && ! ec)
                return path; // any existing entry reserves the recording name
            if (ec || ! fs::is_regular_file(status))
                return R::failure("The sidecar is unavailable or is not a regular file");
            if (found.empty())
                found = path;
            else if (! fs::equivalent(found, path, ec) || ec)
                return R::failure("Multiple sidecars match this sample");
        }
        if (suffix != ".dat")
            break;
    }
    if (! generated && suffix == ".dat" && found.empty() && ! sp::sampleSidecar(file).empty())
        return R::failure("A sample sidecar has an ambiguous name");
    return found;
}

Result<FileStamp> stamp(const fs::path& file)
{
    if (file.empty())
        return FileStamp {};
    std::error_code ec;
    if (! fs::is_regular_file(fs::symlink_status(file, ec)))
        return Result<FileStamp>::failure("The file is unavailable");
    const auto size = fs::file_size(file, ec);
    if (ec)
        return Result<FileStamp>::failure("Could not read the file size", ec.message());
    const auto time = fs::last_write_time(file, ec);
    if (ec)
        return Result<FileStamp>::failure("Could not read the file timestamp", ec.message());
    return FileStamp {file, size, time};
}

Result<FileSource> inspectSource(const fs::path& file, bool recording = false)
{
    const auto dir = base::os::OpenDirectory::open(file.parent_path().string());
    if (! dir)
        return dir.error();
    const auto main = stamp(file);
    if (! main)
        return main.error();
    const auto extra = existingPair(file, sidecar(file), recording);
    if (! extra)
        return extra.error();
    const auto companion = stamp(extra.value());
    if (! companion)
        return companion.error();
    return FileSource {dir->identity(), main.value(), companion.value()};
}

Result<void> removePair(const fs::path& p, RelinkedProject* progress = nullptr)
{
    const auto extra = existingPair(p, sidecar(p));
    if (! extra)
        return extra.error();
    std::error_code ec;
    if (! fs::remove(p, ec) || ec)
        return Result<void>::failure("Could not remove " + p.filename().string(), ec.message());
    if (progress)
        ++progress->removed;
    if (! extra->empty() && ! fs::remove(extra.value(), ec))
        return Result<void>::failure("The file moved but its old sidecar could not be removed", ec.message());
    return base::os::syncDirectory(p.parent_path().string());
}

using Paths = std::set<fs::path>;
void add(Paths& paths, const std::optional<fs::path>& file)
{
    if (file)
        paths.insert(normalized(*file));
}
// Where 0.0.7 kept a sample that it named as the stick's when it was started from the internal storage.
std::optional<fs::path> olderInside(const model::SampleRef& ref, const lib::SampleRoots& roots)
{
    using namespace base::stick;
    return ref.path.starts_with(kUsbOlder)
               ? lib::resolveSamplePath(std::string(kInsideOlder) + ref.path.substr(kUsbOlder.size()), roots)
               : std::nullopt;
}
void add(Paths& paths, std::span<const model::SampleRef> refs, const lib::SampleRoots& roots)
{
    for (const auto& ref : refs)
    {
        add(paths, lib::resolveSamplePath(ref.path, roots));
        add(paths, olderInside(ref, roots));
    }
}

using FileOf = std::function<std::optional<fs::path>(const model::SampleRef&)>;

// The samples of saved projects among the files of `changes`. Which of two files a project means is decided by the
// content id it has of its sample, as opening it does (Document::samplesOfInsideStart). That reads the file, so only for
// a file that is to be changed. Nothing that can be a project's goes to the Trash (a change without a target).
class SavedSamples
{
public:
    SavedSamples(const Catalog& catalog, std::span<const Change> changes) : catalog_(catalog)
    {
        for (const auto& c : changes)
            sources_.emplace(normalized(c.source), c.target.empty());
    }

    bool uses(std::span<const model::SampleRef> samples, const fs::path& bundle)
    {
        const auto file = in(bundle);
        return std::any_of(samples.begin(), samples.end(), [&](const auto& ref) {
            const auto at = file(ref);
            return at && sources_.contains(normalized(*at));
        });
    }

    // Those that name a file of `changes` which is another recording: they stay as they are.
    std::vector<model::SampleRef> others(std::span<const model::SampleRef> samples, const fs::path& bundle)
    {
        auto roots = catalog_.roots;
        roots.bundle = bundle;
        std::vector<model::SampleRef> out;
        const auto file = in(bundle);
        std::copy_if(samples.begin(), samples.end(), std::back_inserter(out), [&](const auto& ref) {
            const auto named = lib::resolveSamplePath(ref.path, roots);
            return source(named) != sources_.end() && file(ref) != named;
        });
        return out;
    }

    FileOf in(const fs::path& bundle)
    {
        auto roots = catalog_.roots;
        roots.bundle = bundle;
        const auto below = bundle.lexically_relative(catalog_.stick);
        const bool onStick = ! below.empty() && *below.begin() != "..";
        return [this, roots = std::move(roots), onStick](const model::SampleRef& ref) -> std::optional<fs::path> {
            const auto named = lib::resolveSamplePath(ref.path, roots), older = olderInside(ref, roots);
            if (catalog_.stick.empty() || ! base::stick::ofStick(ref.path) || ! ref.id.starts_with("sha256:"))
                return named;
            const auto first = source(named), second = source(older);
            if (first == sources_.end() && second == sources_.end())
                return named;
            if (first != sources_.end() && first->second)
                return named;
            if (second != sources_.end() && second->second)
                return older;
            const bool own = holds(named, ref);
            if (! (own && onStick) && holds(older, ref))
                return older;
            return own || onStick ? named : std::nullopt;
        };
    }

private:
    using Sources = std::map<fs::path, bool>; // to the Trash
    Sources::const_iterator source(const std::optional<fs::path>& file) const
    {
        return file ? sources_.find(normalized(*file)) : sources_.end();
    }
    bool holds(const std::optional<fs::path>& file, const model::SampleRef& ref)
    {
        if (! file)
            return false;
        auto [it, added] = ids_.try_emplace(*file);
        if (added)
            if (auto id = lib::contentIdOfFile(*file))
                it->second = std::move(id).value();
        return ! it->second.empty() && it->second == ref.id.substr(0, ref.id.find('#'));
    }

    const Catalog& catalog_;
    Sources sources_;
    std::map<fs::path, std::string> ids_;
};

bool rebindTo(std::vector<model::SampleRef>& samples, const lib::SampleRoots& roots, std::span<const Change> changes,
              const FileOf& fileOf)
{
    std::map<fs::path, fs::path> moves;
    for (const auto& change : changes)
        moves.emplace(normalized(change.source), change.target);
    bool changed = false;
    for (auto& sample : samples)
    {
        const auto file = fileOf(sample);
        if (! file)
            continue;
        const auto it = moves.find(normalized(*file));
        if (it == moves.end())
            continue;
        if (sample.name == it->first.filename().string())
            sample.name = it->second.filename().string();
        else if (sample.name == it->first.stem().string())
            sample.name = it->second.stem().string();
        sample.path = lib::modelPathOf(it->second, roots);
        changed = true;
    }
    return changed;
}

Result<std::vector<fs::path>> nativeProjects(const fs::path& dir)
{
    std::vector<fs::path> out;
    std::error_code ec;
    if (! fs::exists(dir, ec) && ! ec)
        return out;
    for (auto it = fs::directory_iterator(dir, ec); ! ec && it != fs::directory_iterator(); it.increment(ec))
        if (projects::extensionIs(it->path(), projects::kExtension) && fs::is_directory(it->symlink_status(ec)))
            out.push_back(it->path());
    if (ec)
        return Result<std::vector<fs::path>>::failure("Could not inspect the Projects folder", ec.message());
    std::sort(out.begin(), out.end());
    return out;
}

Result<std::vector<fs::path>> savedProjects(const Catalog& c)
{
    auto dirs = c.nativeRoots;
    dirs.push_back(c.projects);
    Paths paths;
    for (const auto& dir : dirs)
    {
        const auto files = nativeProjects(dir);
        if (! files)
            return files.error();
        for (const auto& file : files.value())
            paths.insert(normalized(file));
    }
    std::error_code ec;
    if (! c.roots.bundle.empty() && fs::is_directory(c.roots.bundle, ec))
        paths.insert(normalized(c.roots.bundle));
    else if (ec && ec != std::errc::no_such_file_or_directory)
        return Result<std::vector<fs::path>>::failure("Could not inspect the open project's bundle", ec.message());
    return std::vector<fs::path>(paths.begin(), paths.end());
}

Result<std::vector<fs::path>> stockProjects(const Catalog& c)
{
    Paths unique;
    for (const auto& root : c.stockRoots)
    {
        const auto files = sp::findStockProjects(root, sp::StockScan::References); // backups and subfolders too
        if (! files)
            return files.error();
        if (files.value().truncated)
            return Result<std::vector<fs::path>>::failure("Too many stock project folders to verify sample references");
        for (const auto& file : files.value().projects)
        {
            const auto withinBundle = std::any_of(file.begin(), file.end(), [](const auto& component) {
                return projects::extensionIs(component, projects::kExtension);
            });
            if (! withinBundle)
                unique.insert(file);
        }
    }
    return std::vector<fs::path>(unique.begin(), unique.end());
}

using Recovery = std::pair<fs::path, fs::path>; // recovery bundle, original bundle

Result<std::vector<Recovery>> recoverableProjects(const Catalog& catalog)
{
    auto paths = nativeProjects(catalog.roots.library / "System" / "autosave");
    if (! paths)
        return paths.error();
    std::vector<Recovery> copies;
    for (const auto& path : paths.value())
        if (const auto header = store::Autosave::readHeader(path);
            header && header->base == store::Autosave::stampOf(header->project))
            copies.emplace_back(path, header->project);
    return copies;
}

// The checks read only a project's samples. A value this build does not name (a newer build's) is not damage: such a
// project is checked, and References::replaced counts those a move would replace.
Result<store::OpenedProject> openNative(const fs::path& p)
{
    auto r = store::openBundle(p, {.threads = 1, .recordings = false}); // a rewrite's save keeps the bundle's
    if (! r || r.value().report.damaged > 0)
        return Result<store::OpenedProject>::failure("Could not check sample references in " + p.filename().string());
    return r;
}

void stockUrls(const sp::Node& node, std::set<std::string>& urls)
{
    if (node.type == "PlaybackData")
    {
        if (const auto* url = node.prop("audioSourceUrl"); url != nullptr && url->t == sp::Var::T::String &&
            ! url->s.empty())
            urls.insert(url->s);
    }
    if (node.type == "P")
    {
        const auto* key = node.prop("k");
        const auto* url = node.prop("v");
        if (key != nullptr && key->t == sp::Var::T::String && key->s == "audioSourceUrl" &&
            url != nullptr && url->t == sp::Var::T::String && ! url->s.empty())
            urls.insert(url->s);
    }
    for (const auto& child : node.children)
        stockUrls(child, urls);
}

// Protect each possible mounted target. A project on a backup drive also retains
// its own relative lookup, and two sticks can each contain the same sample path.
using StockDisks = std::vector<std::pair<std::string_view, sp::StockDisk>>;

StockDisks stockDisks(const Catalog& catalog)
{
    StockDisks disks;
    const auto add = [&](std::string_view volume, const fs::path& mount) {
        for (const auto& root : sp::stockDiskRoots(mount))
            disks.emplace_back(volume, sp::StockDisk({root, {}, false}));
    };
    if (! catalog.internalVolume.empty())
        add("$Int0", catalog.internalVolume);
    for (const auto& usb : catalog.removableVolumes)
        add("$Ext0", usb);
    return disks;
}

Result<Paths> stockSamples(const fs::path& p, StockDisks& disks)
{
    auto b = base::os::readFile(p.string(), sp::kMaxPrjBytes);
    if (! b)
        return b.error();
    auto tree = sp::readProjectContainer(b.value());
    if (! tree)
        return Result<Paths>::failure("Could not check stock references in " + p.filename().string());
    std::set<std::string> urls;
    stockUrls(tree.value(), urls);
    const auto sidecarFile = pairOf(p, sp::kProjectSidecarSuffix);
    std::error_code ec;
    const auto status = fs::symlink_status(sidecarFile, ec);
    if (ec && ec != std::errc::no_such_file_or_directory)
        return Result<Paths>::failure("Could not check the sidecar for " + p.filename().string(), ec.message());
    if (fs::is_regular_file(status))
    {
        auto extra = base::os::readFile(sidecarFile.string(), sp::kMaxProjectSidecarBytes);
        if (! extra)
            return extra.error();
        if (sp::hasContainerMagic(extra.value()))
        {
            auto sidecarTree = sp::readContainer(extra.value(), {.maxChildren = sp::kTristanSidecarMaxChildren});
            if (! sidecarTree)
                return Result<Paths>::failure("Could not check stock sidecar references in " + p.filename().string());
            if (sidecarTree.value().type == "Sp16xSidecar")
                stockUrls(sidecarTree.value(), urls);
        }
    }
    sp::StockDiskOptions options;
    options.diskRoot = sp::inferDiskRoot(p);
    options.searchByName = false;
    sp::StockDisk disk(std::move(options));
    sp::MigrationReport report;
    Paths used;
    // Protect paths named by extensions, including ones this app does not play.
    for (const auto& url : urls)
    {
        if (const auto sample = disk.locate(url, report))
            used.insert(normalized(sample->file));
        for (auto& [volume, mounted] : disks)
            if (url.starts_with(volume))
                if (const auto sample = mounted.locate(url, report))
                    used.insert(normalized(sample->file));
    }
    return used;
}

bool contains(const Paths& paths, std::span<const Change> changes)
{
    return std::any_of(changes.begin(), changes.end(), [&](const auto& change) {
        return paths.contains(normalized(change.source));
    });
}

bool safeOrigin(const fs::path& root, const fs::path& path)
{
    const auto relative = normalized(path).lexically_relative(normalized(root));
    return lib::safeRelativePath(relative.generic_string()) && *relative.begin() != kTrash;
}
} // namespace

bool reachableDrivePath(const fs::path& root, const fs::path& path)
{
    if (root.empty() || ! root.is_absolute() || root == root.root_path())
        return false;
    const auto relative = path.lexically_relative(root);
    if (path != root && ! lib::safeRelativePath(relative.generic_string()))
        return false;
    std::error_code ec;
    const auto resolvedRoot = fs::canonical(root, ec);
    if (ec)
        return false;
    const auto resolved = fs::weakly_canonical(path, ec);
    // Reject links below the browse root, including a link to another folder on the same drive.
    return ! ec && resolved == (path == root ? resolvedRoot : resolvedRoot / relative);
}

Protection driveProtection(const fs::path& root, DriveKind kind, const fs::path& path, const fs::path& source)
{
    const auto relative = path.lexically_relative(root);
    if (root.empty() || root == root.root_path() || relative.empty())
        return {WriteLock::Tree, "Outside the drive"};
    if (relative == ".")
        return {WriteLock::Item, "Top of this location"};
    if (! lib::safeRelativePath(relative.generic_string()))
        return {WriteLock::Tree, "Outside the drive"};
    for (const auto& part : relative)
        if (services::store::AtomicWriter::isOrphan(part.string()))
            return {WriteLock::Tree, "May share data with a project. Check the drive on a computer"};
    if (source.empty() && stockSource(path))
        return {WriteLock::Tree, kReadOnly};
    const auto lower = [](const fs::path& part) {
        auto name = part.string();
        for (auto& c : name)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        return name;
    };
    auto it = relative.begin();
    const auto first = lower(*it++);
    const bool sampler = first == "pioneer dj sampler" || first == "toraiz";
    if (first.starts_with('.'))
        return {WriteLock::Tree, "Hidden application or drive data"};
    if (kind == DriveKind::Library || sampler)
    {
        if (sampler && it == relative.end())
            return {WriteLock::Item, "Sampler library folder"};
        const auto name = sampler ? lower(*it++) : first;
        if (name == "system" || name.starts_with('.'))
            return {WriteLock::Tree, "Sampler settings and recovery data"};
        if (it == relative.end() && (name == "samples" || name == "projects" || name == "sp-16 projects" ||
                                     name == "midi" || name == "scenes" ||
                                     name == "renderedaudio"))
            return {WriteLock::Item, "The sampler expects this folder here"};
        return {};
    }
    if (kind == DriveKind::BootUsb)
    {
        if (first == "autoexec.bin" || first == "apps" || first == "kernel" || first == "updates" ||
            first.starts_with("bootmenu"))
            return {WriteLock::Tree, "Boot menu files"};
        if (first == "plugins" && it == relative.end())
            return {WriteLock::Item, "The programs expect this folder here"};
        if (first.ends_with("-app") || first.ends_with("-system")) // new for apps/, or an older layout's (sp16plugins STICK.md)
            return {WriteLock::Tree, "Files that come with a program"};
        if (first == "data" || first.ends_with("-data") || first.ends_with("-gui") || first.ends_with(".conf"))
            return {WriteLock::Tree, "Application settings or resources"};
    }
    if (first == "system volume information" || first == "lost+found")
        return {WriteLock::Tree, "Drive maintenance data"};
    if (it == relative.end())
    {
        const auto& input = source.empty() ? path : source;
        std::error_code ec;
        if (fs::is_regular_file(fs::symlink_status(input, ec)))
        {
            char magic[4];
            std::ifstream file(input, std::ios::binary);
            if (file.read(magic, sizeof(magic)) && std::string_view(magic, sizeof(magic)) == "\x7f" "ELF")
                return {WriteLock::Tree, "Boot menu application"};
        }
    }
    return {};
}

bool uses(std::span<const model::SampleRef> samples, const lib::SampleRoots& roots, std::span<const Change> changes,
          const SampleTest& other)
{
    // Opening a project settled which file an older name means; only the Trash counts both, to be sure.
    const bool trash = std::ranges::any_of(changes, [](const Change& change) { return change.target.empty(); });
    Paths paths;
    for (const auto& ref : samples)
        if (! other || ! other(ref))
        {
            add(paths, lib::resolveSamplePath(ref.path, roots));
            if (trash)
                add(paths, olderInside(ref, roots));
        }
    return contains(paths, changes);
}

bool rebind(std::vector<model::SampleRef>& samples, const lib::SampleRoots& roots, std::span<const Change> changes,
            const SampleTest& other)
{
    return rebindTo(samples, roots, changes, [&](const model::SampleRef& ref) {
        return other && other(ref) ? std::nullopt : lib::resolveSamplePath(ref.path, roots);
    });
}

std::vector<model::SampleRef> otherRecordings(const Catalog& catalog, std::span<const model::SampleRef> open,
                                              std::span<const Change> changes)
{
    return SavedSamples(catalog, changes).others(open, catalog.roots.bundle);
}

Result<FileSource> inspectRecording(const fs::path& file)
{
    return inspectSource(file, true);
}

Result<bool> recordingNameFree(const fs::path& file)
{
    std::error_code ec;
    const auto status = fs::symlink_status(file, ec);
    if (status.type() != fs::file_type::not_found)
        return ec ? Result<bool>::failure("Could not check the recording name", ec.message()) : Result<bool>(false);
    const auto extra = existingPair(file, ".dat", true);
    if (! extra)
        return extra.error();
    return extra->empty();
}

Result<References> references(const Catalog& catalog, std::span<const Change> changes)
{
    References found;
    for (const auto& change : changes)
    {
        if (stockSource(change.source))
            return Result<References>::failure(std::string(kReadOnly));
        if (change.target.empty()) // Trash checks its own stamp.
            continue;
        auto source = inspectSource(change.source);
        if (! source)
            return source.error();
        const auto destination = base::os::OpenDirectory::open(change.target.parent_path().string());
        if (! destination)
            return destination.error();
        found.sources.push_back(std::move(source).value());
        found.destinations.push_back(destination->identity());
    }
    if (std::none_of(changes.begin(), changes.end(), [](const Change& c) {
            return lib::isAudioFileName(c.source.filename().string());
        }))
        return found;
    auto paths = savedProjects(catalog);
    if (! paths)
        return paths.error();
    SavedSamples samples(catalog, changes);
    for (const auto& path : paths.value())
    {
        auto project = openNative(path);
        if (! project)
            return project.error();
        if (samples.uses(project.value().project->samples, path))
        {
            if (project.value().readOnly)
                return Result<References>::failure(path.filename().string() + " uses the sample and is read-only");
            found.native.push_back(path);
            found.replaced += project.value().unknownValues[0]; // relocate rewrites project.cbor only
        }
        if (! samples.others(project.value().project->samples, path).empty())
            found.others.push_back(path);
    }
    const auto recovery = recoverableProjects(catalog);
    if (! recovery)
        return recovery.error();
    for (const auto& [copy, original] : recovery.value())
    {
        auto saved = openNative(copy);
        if (! saved)
            return saved.error();
        // Rewriting a saved bundle also changes the stamp an unsaved recovery copy belongs to.
        if (std::find(found.native.begin(), found.native.end(), normalized(original)) != found.native.end() ||
            samples.uses(saved.value().project->samples, original))
            found.recovery.push_back(copy);
    }
    auto stock = stockProjects(catalog);
    if (! stock)
        return stock.error();
    auto disks = stockDisks(catalog);
    for (const auto& path : stock.value())
    {
        const auto used = stockSamples(path, disks);
        if (! used)
            return used.error();
        if (contains(used.value(), changes))
            found.stock.push_back(path);
    }
    return found;
}

Result<void> copy(const Change& change)
{
    std::error_code ec;
    if (! fs::is_regular_file(fs::symlink_status(change.source, ec)))
        return Result<void>::failure("The source file is unavailable");
    if (change.source == change.target)
        return Result<void>::failure("Choose a different destination");
    const auto suffix = sidecar(change.source);
    const auto extra = existingPair(change.source, suffix);
    if (! extra)
        return extra.error();
    const auto other = existingPair(change.target, suffix);
    if (! other)
        return other.error();
    if (! other->empty())
        return Result<void>::failure("A sidecar already exists at the destination");
    const lib::FileOps ops({});
    const auto main = ops.copyAs(change.source, change.target);
    if (! main)
        return main.error();
    if (! extra->empty())
    {
        auto result = ops.copyAs(extra.value(), pairOf(change.target, suffix));
        if (! result)
        {
            fs::remove(change.target, ec);
            return result.error();
        }
    }
    return {};
}

Result<void> relocate(const Catalog& catalog, std::span<const Change> changes, const References& confirmed,
                      RelinkedProject* relinked)
{
    if (relinked)
        *relinked = {};
    const auto current = references(catalog, changes);
    if (! current)
        return current.error();
    if (current.value() != confirmed || ! current.value().stock.empty() || ! current.value().recovery.empty())
        return Result<void>::failure("Files or project references changed. Review the move again.");
    if (changes.size() != confirmed.sources.size())
        return Result<void>::failure("Missing move destination");
    std::vector<FileSource> copied;
    const auto unchanged = [](const FileSource& expected) {
        const auto actual = inspectSource(expected.primary.path);
        return actual && actual.value() == expected;
    };
    for (std::size_t i = 0; i < changes.size(); ++i)
    {
        const auto& c = changes[i];
        const auto& original = confirmed.sources[i];
        if (! unchanged(original))
            return Result<void>::failure("The file changed during review. Originals kept.");
        if (auto result = copy(c); ! result)
        {
            for (const auto& done : copied)
                if (unchanged(done))
                    (void) removePair(done.primary.path);
            return result;
        }
        auto target = inspectSource(c.target);
        if (! target || target->directory != confirmed.destinations[i] ||
            target->primary.size != original.primary.size ||
            target->companion.path.empty() != original.companion.path.empty() ||
            target->companion.size != original.companion.size || ! unchanged(original))
            return Result<void>::failure("Files changed during copying. Originals kept.");
        copied.push_back(std::move(target).value());
    }
    const auto open = catalog.roots.bundle.empty() ? fs::path {} : normalized(catalog.roots.bundle);
    SavedSamples samples(catalog, changes);
    for (const auto& path : confirmed.native)
    {
        auto p = openNative(path);
        if (! p || p.value().readOnly)
            return Result<void>::failure("Both file copies were kept because a project could not be updated");
        auto roots = catalog.roots;
        roots.bundle = path;
        if (! rebindTo(p.value().project->samples, roots, changes, samples.in(path)))
            continue;
        store::SaveOptions opts;
        opts.dirty = store::Dirty::none();
        opts.dirty.project = true;
        const auto before = relinked && path == open ? store::bundleManifestId(path) : std::string {};
        bool installed = false;
        const auto saved = store::saveBundle(*p.value().project, path, opts, &installed);
        if (installed && relinked && path == open)
            *relinked = {before, store::bundleManifestId(path)};
        if (! saved)
            return Result<void>::failure("Both file copies were kept because a project could not be saved");
    }
    // The saves gave the projects new folders, with the same files in them.
    const auto stillThere = [&](const FileSource& expected) {
        const auto actual = inspectSource(expected.primary.path);
        const auto file = normalized(expected.primary.path);
        const bool saved = std::any_of(confirmed.native.begin(), confirmed.native.end(), [&](const fs::path& bundle) {
            return std::mismatch(bundle.begin(), bundle.end(), file.begin(), file.end()).first == bundle.end();
        });
        return actual && actual->primary == expected.primary && actual->companion == expected.companion &&
               (saved || actual->directory == expected.directory);
    };
    for (std::size_t i = 0; i < changes.size(); ++i)
    {
        if (! stillThere(confirmed.sources[i]) || ! stillThere(copied[i]))
            return Result<void>::failure("Files changed during the move. Remaining originals kept.");
        if (auto removed = removePair(changes[i].source, relinked); ! removed)
            return removed.error();
    }
    return {};
}

Result<TrashSource> inspectTrashSource(const fs::path& root, const fs::path& file)
{
    using R = Result<TrashSource>;
    if (stockSource(file))
        return R::failure(std::string(kReadOnly));
    if (! safeOrigin(root, file))
        return R::failure("This file is outside its library location");
    auto inspected = inspectSource(file);
    if (! inspected)
        return inspected.error();
    return TrashSource {root, std::move(inspected).value()};
}

Result<void> trash(const fs::path& root, const fs::path& file)
{
    const auto source = inspectTrashSource(root, file);
    return source ? trash(source.value()) : Result<void>(source.error());
}

// A new entry of root's Trash for `file`, with the record of where it was. The path that `file` gets in it.
static Result<fs::path> trashPlace(const fs::path& root, const fs::path& file)
{
    using R = Result<fs::path>;
    const auto relative = normalized(file).lexically_relative(normalized(root)).generic_string();
    std::error_code ec;
    const auto storage = root / kTrash;
    fs::create_directories(storage, ec);
    if (ec || ! fs::is_directory(fs::symlink_status(storage, ec)))
        return R::failure("Could not open this location's Trash");
    const lib::FileOps ops({});
    const auto entry = ops.newFolder(storage, "Item");
    if (! entry)
        return entry.error();
    const auto data = entry.value() / std::string(kData) / file.filename();
    fs::create_directory(data.parent_path(), ec);
    if (ec)
        return R::failure("Could not create the Trash entry", ec.message());
    const auto bytes = std::as_bytes(std::span(relative.data(), relative.size()));
    if (auto result = store::AtomicWriter::writeFileAtomically(entry.value() / kOrigin, bytes); ! result)
        return result.error();
    return data;
}

Result<void> trash(const TrashSource& source)
{
    const auto& root = source.root;
    const auto& file = source.files.primary.path;
    const auto unchanged = [&] {
        const auto current = inspectTrashSource(root, file);
        return current && current.value() == source;
    };
    if (! unchanged())
        return Result<void>::failure("The file changed. Review the move to Trash again.");
    const auto data = trashPlace(root, file);
    if (! data)
        return data.error();
    if (auto result = copy({file, data.value()}); ! result)
        return result;
    if (! unchanged())
        return Result<void>::failure("The file changed during copying. The original was kept.");
    return removePair(file);
}

// A folder's own move is one step on its disk.
static Result<void> moveFolder(const fs::path& from, const fs::path& to, const char* failed)
{
    std::error_code ec;
    if (fs::exists(fs::symlink_status(to, ec)))
        return Result<void>::failure("There is a project with this name already");
    fs::create_directories(to.parent_path(), ec);
    fs::rename(from, to, ec);
    if (ec)
        return Result<void>::failure(failed, ec.message());
    (void) base::os::syncRenamed(to.string());
    (void) base::os::syncDirectory(to.parent_path().string());
    (void) base::os::syncDirectory(from.parent_path().string());
    return {};
}

Result<void> trashProject(const fs::path& root, const fs::path& bundle)
{
    std::error_code ec;
    if (! safeOrigin(root, bundle) || ! projects::extensionIs(bundle, projects::kExtension) ||
        ! fs::is_directory(fs::symlink_status(bundle, ec)))
        return Result<void>::failure("Project not found: " + bundle.stem().string());
    if (auto whole = services::store::AtomicWriter::finish(bundle); ! whole)
        return whole;
    const auto data = trashPlace(root, bundle);
    if (! data)
        return data.error();
    auto moved = moveFolder(bundle, data.value(), "Could not delete the project");
    if (! moved)
        fs::remove_all(data->parent_path().parent_path(), ec); // the entry just made, which is empty
    return moved;
}

Result<std::vector<TrashItem>> trashed(const fs::path& root)
{
    std::vector<TrashItem> items;
    std::error_code ec;
    const auto storage = root / kTrash;
    if (! fs::exists(storage, ec) && ! ec)
        return items;
    if (! fs::is_directory(fs::symlink_status(storage, ec)))
        return Result<std::vector<TrashItem>>::failure("Could not open this location's Trash");
    for (auto it = fs::directory_iterator(storage, ec); ! ec && it != fs::directory_iterator(); it.increment(ec))
    {
        std::error_code e;
        if (! fs::is_directory(it->symlink_status(e)))
            continue;
        auto b = base::os::readFile((it->path() / kOrigin).string(), 4096);
        if (! b)
            continue;
        const auto relative = std::string(reinterpret_cast<const char*>(b.value().data()), b.value().size());
        const auto original = root / relative;
        const auto saved = fs::symlink_status(it->path() / kData / original.filename(), e);
        if (lib::safeRelativePath(relative) && safeOrigin(root, original) &&
            (fs::is_regular_file(saved) ||
             (fs::is_directory(saved) && projects::extensionIs(original, projects::kExtension))))
            items.push_back({it->path(), original});
    }
    if (ec)
        return Result<std::vector<TrashItem>>::failure("Could not list this location's Trash", ec.message());
    return items;
}

fs::path TrashItem::savedFile() const { return entry / kData / original.filename(); }

Result<void> restore(const fs::path& root, const TrashItem& item)
{
    if (! safeOrigin(root, item.original) || item.entry.parent_path() != root / kTrash)
        return Result<void>::failure("The original path is unavailable");
    const auto saved = item.savedFile();
    std::error_code ec;
    if (! fs::is_directory(fs::symlink_status(item.entry, ec)) ||
        ! fs::is_directory(fs::symlink_status(saved.parent_path(), ec)))
        return Result<void>::failure("The Trash entry is unavailable");
    if (fs::is_directory(fs::symlink_status(saved, ec))) // a project
    {
        if (auto result = moveFolder(saved, item.original, "Could not restore the project"); ! result)
            return result;
    }
    else
    {
        if (auto result = copy({saved, item.original}); ! result)
            return result;
        if (auto result = removePair(saved); ! result)
            return result;
    }
    fs::remove(saved.parent_path(), ec);
    fs::remove(item.entry / kOrigin, ec);
    fs::remove(item.entry, ec);
    return {};
}

Result<EmptiedTrash> emptyTrashOlderThan(const fs::path& root, int days, std::chrono::system_clock::time_point now)
{
    using namespace std::chrono;
    EmptiedTrash out;
    const system_clock::time_point clockFloor {seconds {1767225600}}; // 2026-01-01T00:00:00Z
    if (days <= 0 || now < clockFloor || root.empty() || ! root.is_absolute() || root == root.root_path())
        return out;
    const auto items = trashed(root);
    if (! items)
        return items.error();
    const auto storage = root / kTrash;
    const auto keep = hours {24} * days;
    for (const auto& item : items.value())
    {
        std::error_code ec;
        if (item.entry.parent_path() != storage || ! fs::is_directory(fs::symlink_status(item.entry, ec)) ||
            ! fs::is_regular_file(fs::symlink_status(item.entry / kOrigin, ec)))
            continue;
        const auto written = fs::last_write_time(item.entry / kOrigin, ec);
        if (ec)
            continue;
        const auto when = time_point_cast<system_clock::duration>(file_clock::to_sys(written));
        if (when < clockFloor || when >= now || now - when <= keep)
            continue;
        fs::remove_all(item.entry, ec);
        if (ec)
            ++out.failed;
        else
            out.removed.push_back(item.original);
    }
    return out;
}

std::vector<std::string> missingSamples(const model::Project& project, const lib::SampleRoots& roots)
{
    std::set<std::string> played; // pool ids a SAMPLE or DECK track plays, in any scene
    for (const auto& scene : project.scenes)
        for (const auto& track : scene.tracks)
            if (track.type == model::TrackType::Sample && ! track.playback.sample.empty())
                played.insert(track.playback.sample);
            else if (track.type == model::TrackType::Deck && ! track.deck.song.empty())
                played.insert(track.deck.song);
    std::vector<std::string> missing;
    std::set<std::string> listed;
    for (const auto& ref : project.samples)
    {
        if (! played.contains(ref.id))
            continue;
        const auto file = lib::resolveSamplePath(ref.path, roots);
        std::error_code ec;
        if (file && fs::is_regular_file(*file, ec))
            continue;
        auto name = ref.name.empty() ? ref.path : ref.name;
        if (listed.insert(name).second)
            missing.push_back(std::move(name));
    }
    return missing;
}

Result<std::vector<fs::path>> unused(const Catalog& catalog, const fs::path& folder,
                                     std::span<const model::SampleRef> open)
{
    Paths used;
    add(used, open, catalog.roots);
    auto native = savedProjects(catalog);
    if (! native)
        return native.error();
    for (const auto& path : native.value())
    {
        auto project = openNative(path);
        if (! project)
            return project.error();
        auto roots = catalog.roots;
        roots.bundle = path;
        add(used, project.value().project->samples, roots);
    }
    const auto recovery = recoverableProjects(catalog);
    if (! recovery)
        return recovery.error();
    for (const auto& [copy, original] : recovery.value())
    {
        auto saved = openNative(copy);
        if (! saved)
            return saved.error();
        auto roots = catalog.roots;
        roots.bundle = original;
        add(used, saved.value().project->samples, roots);
    }
    auto stock = stockProjects(catalog);
    if (! stock)
        return stock.error();
    auto disks = stockDisks(catalog);
    for (const auto& path : stock.value())
    {
        const auto samples = stockSamples(path, disks);
        if (! samples)
            return samples.error();
        used.insert(samples.value().begin(), samples.value().end());
    }
    std::vector<fs::path> files;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(folder, ec); ! ec && it != fs::recursive_directory_iterator(); it.increment(ec))
    {
        const auto path = it->path();
        const auto status = it->symlink_status(ec);
        if (fs::is_directory(status) && (path.filename().string().starts_with('.') ||
                                        projects::extensionIs(path, projects::kExtension)))
            it.disable_recursion_pending();
        if (fs::is_regular_file(status) && lib::isAudioFileName(path.filename().string()) &&
            ! used.contains(normalized(path)) && plugin::clap::originalOf(path.string()) == path.string()) // a plug-in may play it
            files.push_back(path);
    }
    if (ec)
        return Result<std::vector<fs::path>>::failure("Could not finish scanning this folder", ec.message());
    std::sort(files.begin(), files.end());
    return files;
}
} // namespace domain::libraryFiles
