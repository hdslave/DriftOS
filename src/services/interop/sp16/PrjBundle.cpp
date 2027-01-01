#include "services/interop/sp16/PrjBundle.h"

#include "base/Sha256.h"
#include "base/os/File.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/interop/sp16/StockEdits.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/interop/sp16/StockZip.h"
#include "services/store/ModelCodec.h"
#include "services/universal/sp16app/TristanSidecar.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <vector>

namespace services::interop::sp16
{
static_assert(store::kStockSwingImporter == kStockTransportImporterVersion, "the store's SWING rule follows importer 14");
static_assert(store::kStockMixerLockImporter == kStockMixerLockImporterVersion,
              "store::openBundle converts the scenes of projects that importers before this one read");

namespace
{
constexpr std::string_view kForeignSidecarFile = "source/foreign.prj.sp16x";

Result<std::vector<std::byte>> readOptionalSidecar(const fs::path& file)
{
    std::error_code ec;
    if (! fs::exists(file, ec) && ! ec)
        return std::vector<std::byte> {};
    auto bytes = base::os::readFile(file.string(), kMaxProjectSidecarBytes);
    if (! bytes)
        return Result<std::vector<std::byte>>::failure("Could not read " + file.filename().string(), bytes.error().detail);
    return bytes;
}

using Bytes = std::vector<std::byte>;

// A package's stock project and the DriftOS settings in it.
struct Package
{
    fs::path file;
    Node tree;
    Bytes settings;
};

struct SampleUrls
{
    std::set<std::string> files;   // names without their folder
    std::set<std::string> folders; // of Samples/[Imported]
};

// With `samples`, only a package that holds one of those files.
std::optional<Package> readSettingsOf(const fs::path& file, const std::set<std::string>* samples = nullptr)
{
    std::error_code ec;
    if (file.empty() || ! fs::is_regular_file(fs::symlink_status(file, ec)))
        return {};
    auto mapped = base::os::MappedFile::open(file.string());
    if (! mapped)
        return {};
    if (samples != nullptr && std::ranges::none_of(zipNames(mapped->bytes()), [&](const auto& n) { return samples->contains(n); }))
        return {};
    // The project's own copy: the package's ".prj.sp16x" can be another app's.
    auto entries = readZipEntries(mapped->bytes(), kMaxPrjBytes, ".prj");
    if (! entries || entries->size() != 1)
        return {};
    auto tree = readProjectContainer(entries->front().data);
    const auto* settings = tree ? tree->prop(kInlineExtras) : nullptr;
    if (settings == nullptr || settings->t != Var::T::Binary || ! isDriftSidecar(settings->bin))
        return {};
    auto bytes = settings->bin;
    return Package {file, std::move(tree.value()), std::move(bytes)};
}

void sampleUrls(const Node& node, SampleUrls& out)
{
    if (const auto* url = node.prop("audioSourceUrl"); url != nullptr && url->t == Var::T::String && ! url->s.empty())
    {
        const auto slash = url->s.rfind('/');
        out.files.insert(url->s.substr(slash + 1)); // npos + 1 = 0
        const auto mark = "/" + std::string(kImportedFolder) + "/";
        if (const auto at = url->s.find(mark); at != std::string::npos && at + mark.size() < slash)
            out.folders.insert(url->s.substr(at + mark.size(), slash - at - mark.size()));
    }
    for (const auto& child : node.children)
        sampleUrls(child, out);
}

// How many of a package's values a project has too, to pick the likeliest of many packages.
std::size_t countEqual(const Node& package, const Node& saved)
{
    std::size_t same = 0;
    if (package.props.size() > 256) // no stock node has so many
        return same;
    for (const auto& [name, value] : package.props)
    {
        if (name == kInlineExtras || name == "audioSourceUrl")
            continue;
        const auto* there = saved.prop(name);
        same += there != nullptr && *there == value;
    }
    for (std::size_t i = 0; i < package.children.size(); ++i)
        if (i < saved.children.size() && saved.children[i].type == package.children[i].type)
            same += countEqual(package.children[i], saved.children[i]);
    return same;
}

// Where stock firmware may have opened the package a project was saved from.
std::vector<fs::path> packageFolders(const fs::path& prj, const std::vector<StockVolume>& volumes)
{
    std::vector<fs::path> folders {prj.parent_path()};
    std::error_code ec;
    for (const auto& volume : volumes)
        for (const auto name : {std::string_view("Projects"), kEarlyProjects})
        {
            auto folder = stockChild(volume.root / name);
            if (! folder.empty() && fs::is_directory(fs::symlink_status(folder, ec)) &&
                std::ranges::none_of(folders, [&](const auto& f) { return fs::equivalent(f, folder, ec); }))
                folders.push_back(std::move(folder));
        }
    return folders;
}

// The packages in `folders`, the newest first. A search by content reads each of them.
std::vector<fs::path> newestPackages(const std::vector<fs::path>& folders)
{
    constexpr std::size_t kMost = 32;
    std::vector<std::pair<fs::file_time_type, fs::path>> found;
    for (const auto& folder : folders)
    {
        std::error_code ec;
        for (fs::directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
        {
            const auto name = it->path().filename().string();
            const auto extension = it->path().extension().string();
            std::error_code timeError;
            if (! name.starts_with('.') && extension.size() == kPackageExtension.size() &&
                std::ranges::equal(extension, kPackageExtension, {}, [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }))
                found.emplace_back(fs::last_write_time(it->path(), timeError), it->path());
        }
    }
    std::ranges::sort(found, [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
    if (found.size() > kMost)
        found.resize(kMost);
    std::vector<fs::path> files;
    for (auto& [time, file] : found)
        files.push_back(std::move(file));
    return files;
}

struct Settings
{
    Bytes bytes;
    std::string note; // for the import report, when they come from a package
    bool otherProject = false; // PrjBundleOptions::otherProject
};

// Stock firmware opens a package and saves it as a .prj without the settings that only the package has. They come from
// the package with the .prj's name, or the one its samples were unpacked from. After a save under a new name both say
// the new name, and the package is found by its content. `tree` is what the project's `bytes` hold, and `own` its own
// sidecar, or empty.
Settings settingsFor(const fs::path& prj, std::span<const std::byte> bytes, const Node& tree, Bytes own,
                     const std::vector<StockVolume>& volumes)
{
    if (tree.prop(kInlineExtras) != nullptr) // stock would have removed those
        return {std::move(own), {}};
    const auto folders = packageFolders(prj, volumes);
    // The stock file that a DriftOS project was imported from stays as it is: not every later setting is its own.
    const auto content = base::Sha256::contentId(bytes);
    const auto read = [&](const fs::path& file, const std::set<std::string>* samples = nullptr) {
        auto package = readSettingsOf(file, samples);
        if (package && sidecarSource(package->settings) == content)
            package.reset();
        return package;
    };
    std::vector<Package> named;
    const auto add = [&](const std::string& stem) {
        for (const auto& folder : folders)
            if (auto package = read(stockChild(folder / (stem + std::string(kPackageExtension)))))
                named.push_back(std::move(*package));
    };
    const auto stem = prj.stem().string();
    add(stem);
    SampleUrls urls;
    sampleUrls(tree, urls);
    for (const auto& folder : urls.folders)
        if (folder != stem && isPlainEntryName(folder))
            add(folder);
    if (named.empty() && urls.folders.empty() && ! urls.files.empty()) // its samples never were in a package
        return {std::move(own), {}};
    // Without a package of that name one is found by its content. Without any package there is nothing to compare with.
    const auto others = named.empty() ? newestPackages(folders) : std::vector<fs::path> {};
    if (named.empty() && others.empty())
        return {std::move(own), {}};
    const auto saved = importTree(tree);
    if (! saved)
        return {std::move(own), {}};
    constexpr std::size_t kFewest = 16; // values that tell a project from any other
    const bool renamed = named.empty() && contentOf(*saved->project) >= kFewest;
    if (named.empty() && ! renamed)
        return {std::move(own), {}};

    const auto project = std::make_unique<model::Project>(*saved->project);
    if (! own.empty() && restoreProjectSidecar(own, tree, *project))
        return {std::move(own), {}};
    std::vector<std::pair<std::size_t, Package>> likeliest; // the most alike first, and of two the newer
    if (renamed)
    {
        constexpr std::size_t kTried = 3;
        for (const auto& file : others)
            if (auto package = read(file, urls.files.empty() ? nullptr : &urls.files))
            {
                const auto same = countEqual(package->tree, tree);
                const auto at = std::ranges::find_if(likeliest, [same](const auto& other) { return other.first < same; });
                likeliest.emplace(at, same, std::move(*package));
                if (likeliest.size() > kTried)
                    likeliest.pop_back();
            }
        if (likeliest.empty())
            return {std::move(own), {}};
    }

    // Saved without an edit: the settings apply as they are.
    const auto id = stockSaveId(tree);
    if (! id)
        return {std::move(own), {}};
    const auto from = [](const Package& package) { return "from the package " + package.file.filename().string(); };
    const auto unedited = [&](const Package& package) -> std::optional<Settings> {
        auto settings = packageSidecar(package.settings, package.tree);
        if (settings && stockSaveId(settings.value()) == id.value())
            return Settings {std::move(settings.value()), from(package)};
        return {};
    };
    for (const auto& package : named)
        if (auto settings = unedited(package))
            return std::move(*settings);

    // Saved with edits: they are merged with the settings of the package that is most like the project.
    Settings best;
    double most = 0.0;
    const auto edited = [&](const Package& package, const InCommon& least) {
        // Its samples would be in a folder of stock's. Without samples, an earlier release's package does not tell
        // whether this is the stock file it was made from.
        if (urls.files.empty() ? ! sidecarSource(package.settings).has_value() : urls.folders.empty())
            return false;
        InCommon found;
        auto settings = editedSidecar(package.settings, package.tree, tree, least, &found);
        if (! settings || settings->empty())
            return false;
        if (found.share > most)
        {
            most = found.share;
            best = {std::move(settings.value()), from(package) + ", with the changes made in the stock software"};
        }
        return true;
    };
    for (const auto& package : named)
        edited(package, {kFewest, 0.5});
    if (renamed)
    {
        for (const auto& [same, package] : likeliest)
            if (auto settings = unedited(package))
                return std::move(*settings);
        // Without the name of a sample, much more must be the same: sketches with MIDI tracks are often alike.
        const InCommon least {urls.files.empty() ? 4 * kFewest : kFewest, 0.75};
        for (const auto& [same, package] : likeliest)
            if (edited(package, least))
                break;
    }
    if (! best.bytes.empty())
        return best;
    if (own.empty() && ! named.empty()) // the import reports why they do not apply
        return {std::move(named.front().settings), {}, true};
    return {std::move(own), {}};
}

// Packages of earlier releases do not hold the project their settings were made for. If EMBER16 saved such a package as a
// project, the package itself has it. Returns the project with it added to the settings, to be merged with the edits.
std::optional<Node> withPackageOf(const fs::path& prj, const Node& tree, const std::vector<StockVolume>& volumes)
{
    const auto* settings = tree.prop(kInlineExtras);
    if (settings == nullptr || settings->t != Var::T::Binary || ! isDriftSidecar(settings->bin) || hasPackagedTree(settings->bin))
        return {};
    const auto folders = packageFolders(prj, volumes);
    std::vector<fs::path> files;
    for (const auto& folder : folders)
        if (auto named = stockChild(folder / (prj.stem().string() + std::string(kPackageExtension))); ! named.empty())
            files.push_back(std::move(named));
    for (auto& file : newestPackages(folders))
        if (std::ranges::find(files, file) == files.end())
            files.push_back(std::move(file));
    for (const auto& file : files)
        if (const auto package = readSettingsOf(file); package && package->settings == settings->bin)
        {
            auto merged = tree;
            for (auto& [name, value] : merged.props)
                if (name == kInlineExtras)
                    value.bin = withPackagedTree(package->settings, package->tree);
            return merged;
        }
    return {};
}

std::vector<std::byte> bytesOf(std::string_view s)
{
    const auto b = std::as_bytes(std::span(s.data(), s.size()));
    return {b.begin(), b.end()};
}

std::string textOf(std::span<const std::byte> b) { return {reinterpret_cast<const char*>(b.data()), b.size()}; }

// A pool entry the importer could not find: its path is the stock URL itself ("sp16:<url>", "<url>").
bool missing(const model::SampleRef& s) { return s.id.starts_with("sp16:") && s.path == s.id.substr(5); }

Result<void> save(const model::Project& p, const MigrationReport& report, const fs::path& bundle,
                  const PrjBundleOptions& options, const std::vector<std::byte>* original,
                  std::vector<std::byte> sidecar = {}, std::span<const std::byte> foreign = {},
                  std::vector<std::pair<std::string, std::vector<std::byte>>> pluginStates = {})
{
    store::SaveOptions so;
    so.appVersion = options.appVersion;
    so.extraFiles = std::move(pluginStates);
    if (original != nullptr)
    {
        so.extraFiles.emplace_back(std::string(kOriginalPrjFile), *original);
        // Unspecified files survive bundle saves. Clear both entries when a different import reuses the path.
        so.extraFiles.emplace_back(std::string(kOriginalSidecarFile), std::move(sidecar));
        so.extraFiles.emplace_back(std::string(kForeignSidecarFile), std::vector<std::byte>(foreign.begin(), foreign.end()));
    }
    so.extraFiles.emplace_back(std::string(kImportReportFile), bytesOf(report.toJson()));
    so.extraFiles.emplace_back(std::string(kImportStateFile), bytesOf(projectState(p)));
    return store::saveBundle(p, bundle, so);
}

// The origin of an import of `bytes` read from a file named `file`.
void setOrigin(model::Project& p, const std::string& file, std::span<const std::byte> bytes)
{
    p.origin.file = file;
    p.origin.contentId = base::Sha256::contentId(bytes);
}

// importPrjBytes, with the tree that `bytes` hold.
Result<PrjBundleImport> importRead(std::span<const std::byte> bytes, const Node& tree, const std::string& file,
                                   const fs::path& bundle, const PrjBundleOptions& options,
                                   std::span<const std::byte> sidecar, const Node* sidecarTree)
{
    StockDisk disk(options.disk);
    ImportOptions io;
    io.samples = disk.resolver();
    auto im = importTree(tree, io);
    if (! im)
        return im.error();
    auto& p = *im.value().project;
    setOrigin(p, file, bytes);
    const auto& extensionTree = sidecarTree != nullptr ? *sidecarTree : tree;
    if (sidecar.size() > kMaxProjectSidecarBytes)
        return Result<PrjBundleImport>::failure("The project sidecar exceeds its size limit");
    const auto extensions =
        restoreProjectExtras(extensionTree, sidecar, p, im.value().report, ! options.otherProject);
    std::vector<std::byte> extra;
    if (extensions.restored || extensions.noteSteps > 0)
    {
        if (extensions.restored && ! options.settingsNote.empty())
            im.value().report.add(Severity::Info, "DriftOS settings", "not in the stock file", "restored", options.settingsNote,
                                  Evidence::Observed);
        auto rebased = makeProjectSidecar(p, tree, -1, extensions.layout);
        if (! rebased)
            return rebased.error();
        extra = std::move(rebased.value());
    }
    const std::vector<std::byte> original(bytes.begin(), bytes.end());
    const auto foreign = extensions.keepSidecar ? sidecar : std::span<const std::byte> {};
    if (auto r = save(p, im.value().report, bundle, options, &original, std::move(extra), foreign,
                      tristanPluginStates(tree, sidecar, p)); ! r)
        return r.error();
    return PrjBundleImport {std::move(im.value().project), std::move(im.value().report)};
}
} // namespace

Result<ExportSource> readExportSource(const model::Project& project, const fs::path& bundle)
{
    using R = Result<ExportSource>;
    ExportSource source;
    if (project.origin.format != "sp16-prj" || project.origin.contentId.empty())
        return source;
    if (bundle.empty())
        return R::failure("The original project is unavailable");
    auto bytes = base::os::readFile((bundle / kOriginalPrjFile).string(), kMaxPrjBytes);
    if (! bytes || base::Sha256::contentId(bytes.value()) != project.origin.contentId)
        return R::failure("The original project is missing or has changed");
    auto tree = readProjectContainer(bytes.value());
    if (! tree)
        return tree.error();
    source.tree = std::move(tree.value());
    auto foreign = readOptionalSidecar(bundle / kForeignSidecarFile);
    if (! foreign)
        return foreign.error();
    source.foreignSidecar = std::move(foreign.value());
    return source;
}

std::string projectState(const model::Project& project)
{
    const auto bytes = store::cbor::encode(store::toCbor(project));
    return base::Sha256::contentId({bytes.data(), bytes.size()});
}

Result<PrjBundleImport> importPrjFile(const fs::path& prj, const fs::path& bundle, const PrjBundleOptions& options)
{
    auto bytes = base::os::readFile(prj.string(), kMaxPrjBytes);
    if (! bytes)
        return Result<PrjBundleImport>::failure("Could not read " + prj.filename().string(), bytes.error().detail);
    auto o = options;
    if (o.disk.diskRoot.empty())
        o.disk.diskRoot = inferDiskRoot(fs::absolute(prj));
    const auto extra = stockChild(prj.string() + std::string(kProjectSidecarSuffix));
    std::error_code ec;
    auto sidecar = extra.empty() || fs::is_symlink(extra, ec) ? Result<std::vector<std::byte>>(std::vector<std::byte> {})
                                                            : readOptionalSidecar(extra);
    if (! sidecar)
        return sidecar.error();
    const auto tree = readProjectContainer(bytes.value());
    if (! tree)
        return Result<PrjBundleImport>::failure(prj.filename().string() + ": " + tree.error().message,
                                                tree.error().detail);
    if (sidecar->empty() || isDriftSidecar(sidecar.value())) // another app's sidecar stays with its project
    {
        auto settings = settingsFor(prj, bytes.value(), tree.value(), std::move(sidecar.value()), o.disk.volumes);
        sidecar = std::move(settings.bytes);
        o.settingsNote = std::move(settings.note);
        o.otherProject = settings.otherProject;
    }
    const auto merging = withPackageOf(prj, tree.value(), o.disk.volumes);
    return importRead(bytes.value(), tree.value(), prj.filename().string(), bundle, o, sidecar.value(),
                      merging ? &*merging : nullptr);
}

Result<PrjBundleImport> importPrjBytes(std::span<const std::byte> bytes, const std::string& file, const fs::path& bundle,
                                       const PrjBundleOptions& options, std::span<const std::byte> sidecar,
                                       const Node* sidecarTree)
{
    const auto tree = readProjectContainer(bytes);
    if (! tree)
        return tree.error();
    return importRead(bytes, tree.value(), file, bundle, options, sidecar, sidecarTree);
}

Result<Refreshed> refreshImport(store::OpenedProject& opened, const fs::path& bundle, const PrjBundleOptions& options)
{
    Refreshed out;
    const auto& old = *opened.project;
    if (old.origin.format != "sp16-prj")
        return out;
    out.what = Refresh::Current;
    if (old.origin.importer >= kImporterVersion)
        return out;
    out.what = Refresh::ReadOnly;
    if (opened.readOnly)
        return out;
    out.what = Refresh::NoOriginal;
    const auto state = base::os::readFile((bundle / kImportStateFile).string(), 256);
    auto original = base::os::readFile((bundle / kOriginalPrjFile).string(), kMaxPrjBytes);
    if (! state || ! original || base::Sha256::contentId(original.value()) != old.origin.contentId)
        return out;
    auto sidecar = readOptionalSidecar(bundle / kOriginalSidecarFile);
    if (! sidecar)
        return out;
    out.what = Refresh::Edited;
    if (textOf(state.value()) != projectState(old))
        return out;

    // The first import's pool: a URL it found keeps its entry (the disk it was on may be gone). Two URLs may share
    // one entry (the same file), so each track's URL comes from an import without samples ("sp16:<url>" ids), its
    // entry from the same track of the first import.
    auto probe = importPrj(original.value(), {});
    if (! probe)
        return probe.error();
    std::map<std::string, model::SampleRef> pool;
    for (std::size_t sc = 0; sc < old.scenes.size(); ++sc)
        for (std::size_t t = 0; t < old.scenes[sc].tracks.size(); ++t)
        {
            const auto& id = probe.value().project->scenes[sc].tracks[t].playback.sample;
            if (const auto* ref = old.sample(old.scenes[sc].tracks[t].playback.sample);
                ref != nullptr && ! missing(*ref) && id.starts_with("sp16:"))
                pool.emplace(id, *ref);
        }
    std::optional<StockDisk> disk;
    if (! options.disk.diskRoot.empty())
        disk.emplace(options.disk);
    auto fromDisk = disk ? disk->resolver() : SampleResolver {};
    ImportOptions io;
    io.samples = [&](const std::string& url, MigrationReport& report) -> std::optional<model::SampleRef>
    {
        if (const auto it = pool.find("sp16:" + url); it != pool.end())
            return it->second;
        return fromDisk ? fromDisk(url, report) : std::nullopt;
    };
    auto im = importPrj(original.value(), io);
    if (! im)
        return im.error();
    auto& p = *im.value().project;
    setOrigin(p, old.origin.file, original.value());
    auto tree = readProjectContainer(original.value());
    if (! tree)
        return tree.error();
    const auto foreign = readOptionalSidecar(bundle / kForeignSidecarFile);
    if (! foreign)
        return foreign.error();
    if (sidecar->empty()) // nothing was restored then: this importer may read more
    {
        restoreProjectExtras(tree.value(), foreign.value(), p, im.value().report);
    }
    else
    {
        if (auto restored = restoreProjectSidecar(sidecar.value(), tree.value(), p, &im.value().report); ! restored)
            return restored.error(); // leave the saved native project and its settings intact
        restoreTristanPlugins(tree.value(), p, &im.value().report);
        noteTristanSettings(tree.value(), p, im.value().report);
    }
    if (auto r = save(p, im.value().report, bundle, options, nullptr, {}, {}, tristanPluginStates(tree.value(), foreign.value(), p));
        ! r)
        return r.error();
    opened.project = std::move(im.value().project);
    out.what = Refresh::Reimported;
    out.report = std::move(im.value().report);
    return out;
}
} // namespace services::interop::sp16
