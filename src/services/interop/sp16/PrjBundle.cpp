#include "services/interop/sp16/PrjBundle.h"

#include "base/Sha256.h"
#include "base/os/File.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/store/ModelCodec.h"

#include <algorithm>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace services::interop::sp16
{
static_assert(store::kStockSwingImporter == kStockTransportImporterVersion, "the store's SWING rule follows importer 14");
static_assert(store::kStockMixerLockImporter == kStockMixerLockImporterVersion,
              "store::openBundle converts the scenes of projects that importers before this one read");

namespace
{
constexpr std::string_view kOriginalSidecarFile = "source/original.prj.sp16x";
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

// The DriftOS settings a package holds, or nothing.
std::vector<std::byte> packageSettings(const fs::path& file)
{
    std::error_code ec;
    if (file.empty() || ! fs::is_regular_file(fs::symlink_status(file, ec)))
        return {};
    auto mapped = base::os::MappedFile::open(file.string());
    if (! mapped)
        return {};
    // The project's own copy: the package's ".prj.sp16x" can be another app's.
    auto entries = readZipEntries(mapped->bytes(), kMaxPrjBytes, ".prj");
    if (! entries || entries->size() != 1)
        return {};
    auto tree = readContainer(entries->front().data);
    const auto* settings = tree ? tree->prop(kInlineExtras) : nullptr;
    if (settings == nullptr || settings->t != Var::T::Binary || ! isDriftSidecar(settings->bin))
        return {};
    auto current = packageSidecar(settings->bin, tree.value());
    return current ? std::move(current.value()) : std::vector<std::byte> {};
}

// Stock firmware opens "<name>.tpkg" and saves it as "<name>.prj", in the same folder or on the other disk, without the
// settings that only the package has. `own` is the project's own sidecar, or empty. Older files can have the same name,
// so with more than one to choose from, the first that matches the project is taken.
std::vector<std::byte> settingsFor(const fs::path& prj, std::span<const std::byte> bytes, std::vector<std::byte> own,
                                   const std::vector<StockVolume>& volumes)
{
    std::vector<std::vector<std::byte>> found;
    const auto add = [&found](std::vector<std::byte> settings) {
        if (! settings.empty() && std::ranges::find(found, settings) == found.end())
            found.push_back(std::move(settings));
    };
    add(std::move(own));
    const auto name = fs::path(prj.filename()).replace_extension(kPackageExtension);
    add(packageSettings(stockChild(prj.parent_path() / name)));
    for (const auto& volume : volumes)
        if (const auto folder = stockChild(volume.root / "Projects"); ! folder.empty())
            add(packageSettings(stockChild(folder / name)));
    if (found.empty())
        return {};
    if (found.size() > 1)
        if (const auto tree = readContainer(bytes))
            for (auto& settings : found)
                if (auto read = importTree(tree.value()); read && restoreProjectSidecar(settings, tree.value(), *read->project))
                    return std::move(settings);
    return std::move(found.front()); // the import reports why it does not apply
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
                  std::vector<std::byte> sidecar = {}, std::span<const std::byte> foreign = {})
{
    store::SaveOptions so;
    so.appVersion = options.appVersion;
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
    auto tree = readContainer(bytes.value());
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
    if (sidecar->empty() || isDriftSidecar(sidecar.value())) // another app's sidecar stays with its project
        sidecar = settingsFor(prj, bytes.value(), std::move(sidecar.value()), o.disk.volumes);
    return importPrjBytes(bytes.value(), prj.filename().string(), bundle, o, sidecar.value());
}

Result<PrjBundleImport> importPrjBytes(std::span<const std::byte> bytes, const std::string& file, const fs::path& bundle,
                                       const PrjBundleOptions& options, std::span<const std::byte> sidecar,
                                       const Node* sidecarTree)
{
    StockDisk disk(options.disk);
    ImportOptions io;
    io.samples = disk.resolver();
    auto tree = readContainer(bytes);
    if (! tree)
        return tree.error();
    auto im = importTree(tree.value(), io);
    if (! im)
        return im.error();
    auto& p = *im.value().project;
    setOrigin(p, file, bytes);
    const auto& extensionTree = sidecarTree != nullptr ? *sidecarTree : tree.value();
    if (sidecar.size() > kMaxProjectSidecarBytes)
        return Result<PrjBundleImport>::failure("The project sidecar exceeds its size limit");
    const auto extensions = restoreProjectExtras(extensionTree, sidecar, p, im.value().report);
    std::vector<std::byte> extra;
    if (extensions.restored)
    {
        auto rebased = makeProjectSidecar(p, tree.value(), -1, extensions.layout);
        if (! rebased)
            return rebased.error();
        extra = std::move(rebased.value());
    }
    const std::vector<std::byte> original(bytes.begin(), bytes.end());
    const auto foreign = extensions.keepSidecar ? sidecar : std::span<const std::byte> {};
    if (auto r = save(p, im.value().report, bundle, options, &original, std::move(extra), foreign); ! r)
        return r.error();
    return PrjBundleImport {std::move(im.value().project), std::move(im.value().report)};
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
    if (! sidecar.value().empty())
    {
        auto tree = readContainer(original.value());
        if (! tree)
            return tree.error();
        if (auto restored = restoreProjectSidecar(sidecar.value(), tree.value(), p, &im.value().report); ! restored)
            return restored.error(); // leave the saved native project and its settings intact
    }
    if (auto r = save(p, im.value().report, bundle, options, nullptr); ! r)
        return r.error();
    opened.project = std::move(im.value().project);
    out.what = Refresh::Reimported;
    out.report = std::move(im.value().report);
    return out;
}
} // namespace services::interop::sp16
