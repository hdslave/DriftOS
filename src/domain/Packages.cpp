#include "domain/Packages.h"

#include "base/os/File.h"
#include "base/Limits.h"
#include "domain/ModelSlots.h"
#include "domain/Projects.h"
#include "domain/Render.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/PrjBundle.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/library/Decoder.h"
#include "services/universal/sp16app/TristanSidecar.h"

#include <algorithm>
#include <map>
#include <system_error>

namespace domain::packages
{
namespace
{
namespace fs = std::filesystem;
namespace sp = services::interop::sp16;

constexpr std::size_t kMaxSampleBytes = std::size_t {1} << 30;   // lint-ok: 1 GiB (a WAV's practical limit here)
constexpr std::size_t kMaxSidecarBytes = sp::kMaxWavDatBytes;
constexpr std::int64_t kStockDecodeBytes = std::int64_t{64} << 20; // limit one package conversion's working buffer

bool compressed(const fs::path& path)
{
    return projects::extensionIs(path, ".flac") || projects::extensionIs(path, ".mp3");
}
} // namespace

namespace
{
base::Result<Saved> pack(const model::Project& project, int scene, std::string_view name, const fs::path& folder,
                         std::string_view extension, const SampleFile& fileOf, const fs::path& sourceBundle)
{
    using R = base::Result<Saved>;
    if (const auto why = projects::validateName(name))
        return R::failure(std::string(*why));
    // Each pool sample gets a URL of its own (two samples may share a file name: the package renames the second);
    // the file name part is what the package stores it as.
    std::map<std::string, fs::path> files; // URL → file
    std::map<std::string, std::string> urlOf; // pool id → URL (the exporter asks once per track)
    int index = 0;
    sp::ExportOptions eo;
    eo.explicitLoopVelocity = true;
    eo.sampleUrl = [&](const model::SampleRef& ref) -> std::optional<std::string> {
        if (const auto it = urlOf.find(ref.id); it != urlOf.end())
            return it->second;
        const auto file = fileOf ? fileOf(ref) : std::nullopt;
        std::string leaf = file ? file->filename().string() : (ref.name.empty() ? std::string("sample.wav") : ref.name);
        if (compressed(leaf))
            leaf = fs::path(leaf).replace_extension(".wav").string();
        const std::string url = "$Int0/%Smp/" + std::to_string(index++) + "/" + leaf;
        if (file)
            files.emplace(url, *file);
        urlOf.emplace(ref.id, url);
        return url;
    };
    // A .scn is a new one-scene project. A whole project's opaque settings cannot be remapped to scene 0.
    sp::ExportSource source;
    if (scene < 0)
    {
        auto original = sp::readExportSource(project, sourceBundle);
        if (! original)
            return original.error();
        source = std::move(original.value());
    }
    Saved out;
    out.file = folder / (std::string(name) + std::string(extension));
    if (auto check = sp::checkPackageReplacement(out.file, source.foreignSidecar); ! check)
        return check.error();
    const bool repacked = source.tree.has_value();
    // EMBER16 reads its settings from its own sidecar only when the project has none inside. DriftOS's are inside, so
    // the ones that are only in that sidecar go there too.
    if (repacked && ! source.foreignSidecar.empty() && ! sp::holdsTristanSettings(*source.tree) &&
        project.origin.importer >= sp::kStockCompressorOptionsImporterVersion)
        if (const auto read = sp::importTree(*source.tree); read)
            if (auto full = sp::withTristanExtras(source.foreignSidecar, *source.tree, *read->project); full)
                source.tree = std::move(full.value());
    auto ex = sp::exportTree(project, source.tree ? &*source.tree : nullptr, eo);
    if (! ex)
        return ex.error();
    source.tree.reset();
    if (repacked)
    {
        sp::MigrationReport theirs;
        if (auto updated = sp::updateTristanExtras(ex->tree, project, theirs); ! updated)
            return updated.error();
        if (project.origin.importer >= sp::kEmberSequenceImporterVersion)
            sp::updateTristanPlugins(ex->tree, project, sourceBundle / sp::kPluginStateFolder, theirs);
        out.foreignLost = theirs.count(sp::Severity::Lost);
    }
    // Patterns that go on after bar four have a line of their own in the report, and are said apart from the rest.
    const auto longPatterns = [&](const model::Scene& candidate) {
        return static_cast<int>(std::ranges::count_if(candidate.patterns, [](const model::Pattern& pattern)
                                                      { return pattern.hasSequenceAfter(sp::kStepCount); }));
    };
    int omitted = 0;
    if (scene >= 0)
        omitted = longPatterns(project.scenes[static_cast<std::size_t>(scene)]);
    else
        for (const auto& candidate : project.scenes)
            omitted += longPatterns(candidate);
    out.omittedBars = omitted > 0;
    const auto place = sp::scenePath(scene) + " ";
    out.lost = static_cast<int>(std::ranges::count_if(ex.value().report.items(), [&](const auto& item) {
        return item.severity == sp::Severity::Lost && (scene < 0 || item.path.starts_with(place));
    })) - omitted;
    std::optional<base::Error> readError;
    auto packed = sp::packTree(
        ex.value().tree, name,
        [&](const std::string& url) -> std::optional<sp::PackSample> {
            const auto it = files.find(url);
            std::error_code ec;
            if (it == files.end() || ! fs::is_regular_file(it->second, ec))
            {
                ++out.missing;
                return std::nullopt;
            }
            if (compressed(it->second))
            {
                using namespace services::library;
                DecodeReport report;
                auto decoded = Decoder::decode(it->second, base::kEngineRate, report,
                                               {.limitBytes = kStockDecodeBytes, .keepFloat = true});
                if (! decoded)
                {
                    readError = base::Error {"Could not convert " + it->second.filename().string(), decoded.error().message};
                    return std::nullopt;
                }
                const auto& b = *decoded.value().buffer;
                const auto frames = static_cast<std::size_t>(b.frames);
                const std::span<const float> left(b.floats(0), frames);
                const auto right =
                    b.channels == 2 ? std::span<const float>(b.floats(1), frames) : std::span<const float> {};
                double peakDb = 0;
                ++out.samples;
                return sp::PackSample {render::encodeWav(left, right, b.sampleRate, 16, false, peakDb), std::nullopt};
            }
            auto data = base::os::readFile(it->second.string(), kMaxSampleBytes);
            if (! data)
            {
                readError = base::Error {"Could not read " + it->second.filename().string(), data.error().detail};
                return std::nullopt;
            }
            sp::PackSample s {std::move(data.value()), std::nullopt};
            if (const auto dat = sp::sampleSidecar(it->second); ! dat.empty())
                if (auto d = base::os::readFile(dat.string(), kMaxSidecarBytes))
                    s.sidecar = std::move(d.value());
            ++out.samples;
            return s;
        },
        scene);
    if (readError)
        return *readError;
    if (! packed)
        return packed.error();
    // Bind both copies to the final stock tree, after scene selection and sample URL rewrites.
    auto& tree = packed->project;
    std::erase_if(tree.props, [](const auto& prop) { return prop.first == sp::kInlineExtras; });
    auto sidecar = sp::makeProjectSidecar(project, tree, scene, {}, repacked);
    if (! sidecar)
        return sidecar.error();
    if (scene < 0 && ! sidecar->empty())
        sidecar = sp::withPackagedTree(std::move(sidecar.value()), tree);
    out.inlineOnly = ! source.foreignSidecar.empty() && ! sidecar->empty();
    packed->projectSidecar = std::move(source.foreignSidecar);
    if (! sidecar->empty())
    {
        if (packed->projectSidecar.empty())
            packed->projectSidecar = sidecar.value();
        tree.props.emplace_back(sp::kInlineExtras, sp::Var::ofBinary(std::move(sidecar.value())));
    }
    auto bytes = sp::writePackage(packed.value());
    if (! bytes)
        return bytes.error();
    std::error_code ec;
    fs::create_directories(folder, ec);
    const fs::path staging = out.file.string() + ".new";
    if (auto w = base::os::writeFileSynced(staging.string(), bytes.value()); ! w)
    {
        fs::remove(staging, ec); // a part of it would only take room
        return R::failure("Could not write the package", w.error().detail);
    }
    fs::rename(staging, out.file, ec);
    if (ec)
    {
        fs::remove(staging, ec);
        return R::failure("Could not write the package", ec.message());
    }
    if (auto named = base::os::syncDirectory(folder.string()); ! named) // its name is on the medium too
        return named.error();
    return out;
}
} // namespace

base::Result<Saved> savePackage(const model::Project& project, std::string_view name, const fs::path& folder,
                                const SampleFile& fileOf, const fs::path& sourceBundle)
{
    return pack(project, -1, name, folder, sp::kPackageExtension, fileOf, sourceBundle);
}

base::Result<Saved> exportScene(const model::Project& project, int scene, std::string_view name, const fs::path& folder,
                                const SampleFile& fileOf)
{
    if (scene < 0 || scene >= base::kScenes)
        return base::Result<Saved>::failure("There is no such scene");
    return pack(project, scene, name, folder, sp::kScenePackExtension, fileOf, {});
}

bool importScene(edit::CommandBus& bus, int scene, const model::Project& imported, bool* pressureConflict)
{
    if (pressureConflict != nullptr)
        *pressureConflict = false;
    if (scene < 0 || scene >= base::kScenes)
        return false;
    const auto& p = bus.project();
    auto incoming = std::make_unique<model::Scene>(imported.scenes.front());
    const bool stockTiming = imported.stockEnvelopeTiming(0);
    incoming->stockEnvelopeTiming =
        stockTiming != p.origin.usesStockTiming() ? std::optional<bool> {stockTiming} : std::nullopt;
    auto group = std::make_unique<edit::CommandGroup>("IMPORT SCENE");
    const auto usesPressureMappings = [](const model::Scene& candidate) {
        return std::any_of(candidate.tracks.begin(), candidate.tracks.end(), [](const model::Track& track) {
            return track.type == model::TrackType::Sample && track.lfo.useAftertouchMappings;
        });
    };
    const auto& incomingRanges = imported.ribbon.aftertouch;
    if (usesPressureMappings(*incoming) && p.ribbon.aftertouch != incomingRanges)
    {
        const bool existingRanges = std::any_of(p.ribbon.aftertouch.begin(), p.ribbon.aftertouch.end(),
                                                [](const auto& range) { return ! range.target.empty(); });
        bool otherScenesUseMappings = false;
        for (int i = 0; i < base::kScenes && ! otherScenesUseMappings; ++i)
            otherScenesUseMappings = i != scene && usesPressureMappings(p.scenes[static_cast<std::size_t>(i)]);
        if (! existingRanges && ! otherScenesUseMappings)
        {
            auto settings = std::make_unique<model::RibbonSettings>(p.ribbon);
            settings->aftertouch = incomingRanges;
            group->add(edit::makeExchange("IMPORT AFTERTOUCH MAPPINGS", ribbonValue(), std::move(settings)));
        }
        else
        {
            for (auto& track : incoming->tracks)
                if (track.type == model::TrackType::Sample)
                    track.lfo.useAftertouchMappings = false;
            if (pressureConflict != nullptr)
                *pressureConflict = true;
        }
    }
    auto pool = p.samples;
    for (const auto& t : incoming->tracks)
        if (! t.playback.sample.empty() && p.sample(t.playback.sample) == nullptr)
            if (const auto* ref = imported.sample(t.playback.sample);
                ref != nullptr && std::none_of(pool.begin(), pool.end(), [&](const auto& r) { return r.id == ref->id; }))
                pool.push_back(*ref);
    if (pool.size() != p.samples.size())
        group->add(edit::makeSetValue("IMPORT SCENE", samplePoolValue(), std::move(pool), edit::Coalesce::No));
    if (*incoming != p.scenes[static_cast<std::size_t>(scene)])
        group->add(edit::makeSceneExchange("IMPORT SCENE", edit::sceneSlot(base::SceneIndex {scene}),
                                           p.scenes[static_cast<std::size_t>(scene)], std::move(incoming)));
    if (group->empty())
        return false;
    bus.execute(std::move(group));
    return true;
}
} // namespace domain::packages
