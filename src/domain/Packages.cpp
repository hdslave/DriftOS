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
#include "services/library/AudioFile.h"
#include "services/library/Decoder.h"
#include "services/library/PcmReader.h"
#include "services/library/Resampler.h"
#include "services/universal/sp16app/TristanSidecar.h"
#include "base/os/Memory.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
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
constexpr std::uint64_t kKeepOnDisk = std::uint64_t {32} << 20;
constexpr std::uint64_t kKeepInMemory = std::uint64_t {32} << 20;
constexpr std::size_t kWavHeaderBytes = 44;
constexpr std::int64_t kConvertChunkFrames = 4096;

bool compressed(const fs::path& path)
{
    return projects::extensionIs(path, ".flac") || projects::extensionIs(path, ".mp3");
}

std::array<std::byte, kWavHeaderBytes> pcm16WavHeader(int channels, double rate, std::uint32_t dataBytes)
{
    std::array<std::byte, kWavHeaderBytes> h {};
    std::size_t at = 0;
    const auto text = [&](const char* s) {
        std::memcpy(h.data() + at, s, 4);
        at += 4;
    };
    const auto num = [&](std::uint32_t v, std::size_t size) {
        for (std::size_t i = 0; i < size; ++i)
            h[at++] = static_cast<std::byte>((v >> (8 * i)) & 0xFFu);
    };
    const auto frameBytes = static_cast<std::uint32_t>(channels * 2);
    const auto hz = static_cast<std::uint32_t>(std::llround(rate));
    text("RIFF");
    num(static_cast<std::uint32_t>(kWavHeaderBytes - 8) + dataBytes + (dataBytes % 2), 4);
    text("WAVE");
    text("fmt ");
    num(16, 4); // lint-ok: PCM fmt chunk size
    num(1, 2);  // PCM
    num(static_cast<std::uint32_t>(channels), 2);
    num(hz, 4);
    num(hz * frameBytes, 4);
    num(frameBytes, 2);
    num(16, 2);
    text("data");
    num(dataBytes, 4);
    return h;
}

void encodeInt16Interleaved(const float* const* planes, int channels, std::int64_t frames, std::byte* out) noexcept
{
    std::size_t at = 0;
    for (std::int64_t i = 0; i < frames; ++i)
        for (int c = 0; c < channels; ++c)
        {
            const double raw = static_cast<double>(planes[c][i]);
            const double x = std::isfinite(raw) ? raw : 0.0;
            const auto q = static_cast<std::int32_t>(std::min(std::round(std::clamp(x, -1.0, 1.0) * 32768.0), 32767.0));
            const auto u = static_cast<std::uint32_t>(q);
            out[at++] = static_cast<std::byte>(u & 0xFFu);
            out[at++] = static_cast<std::byte>((u >> 8) & 0xFFu);
        }
}

base::Result<std::uint64_t> convertedWavSize(const fs::path& file)
{
    using namespace services::library;
    auto source = FileSource::open(file);
    if (! source)
        return base::Result<std::uint64_t>::failure("Could not convert " + file.filename().string(),
                                                     source.error().message);
    auto probed = probeAudio(*source.value());
    if (! probed)
        return base::Result<std::uint64_t>::failure("Could not convert " + file.filename().string(),
                                                     probed.error().message);
    const auto& info = probed.value();
    if (info.channels < 1)
        return base::Result<std::uint64_t>::failure("Could not convert " + file.filename().string(),
                                                     "no audio channels");
    const int channels = std::min(info.channels, 2);
    std::int64_t outFrames = info.frames;
    if (info.frames > 0 && std::fabs(info.sampleRate - base::kEngineRate) >= 1e-6)
        outFrames = Resampler(info.sampleRate, base::kEngineRate).outputFrames(info.frames);
    if (outFrames < 0)
        outFrames = 0;
    const std::uint64_t frameBytes = static_cast<std::uint64_t>(channels) * 2ull;
    if (static_cast<std::uint64_t>(outFrames) > (static_cast<std::uint64_t>(INT32_MAX) - kWavHeaderBytes) / frameBytes)
        return base::Result<std::uint64_t>::failure("A sample is too large for a package", file.filename().string());
    return static_cast<std::uint64_t>(kWavHeaderBytes) + static_cast<std::uint64_t>(outFrames) * frameBytes;
}

// Stream-decodes a compressed file (.flac/.mp3) directly into a 16-bit PCM WAV zip entry using < 1 MiB scratch.
base::Result<void> writeConvertedWavEntry(const fs::path& file, sp::ZipFileWriter& writer, std::string_view entryName,
                                          int level)
{
    using namespace services::library;
    using R = base::Result<void>;
    auto source = FileSource::open(file);
    if (! source)
        return R::failure("Could not convert " + file.filename().string(), source.error().message);
    auto probed = probeAudio(*source.value());
    if (! probed)
        return R::failure("Could not convert " + file.filename().string(), probed.error().message);
    const auto& info = probed.value();
    if (info.channels < 1)
        return R::failure("Could not convert " + file.filename().string(), "no audio channels");
    auto reader = PcmReader::open(*source.value(), info, base::kEngineRate, info.frames);
    if (! reader)
        return R::failure("Could not convert " + file.filename().string(), reader.error().message);
    auto& pcm = reader.value();
    const int channels = std::min(info.channels, 2);
    std::optional<Resampler> resampler;
    if (info.frames > 0 && std::fabs(info.sampleRate - base::kEngineRate) >= 1e-6)
        resampler.emplace(info.sampleRate, base::kEngineRate);
    const std::int64_t outFrames = resampler ? resampler->outputFrames(info.frames) : info.frames;
    const std::uint64_t frameBytes = static_cast<std::uint64_t>(channels) * 2ull;
    if (outFrames < 0 ||
        static_cast<std::uint64_t>(outFrames) > (static_cast<std::uint64_t>(INT32_MAX) - kWavHeaderBytes) / frameBytes)
        return R::failure("A sample is too large for a package", file.filename().string());
    const std::uint64_t dataBytes = static_cast<std::uint64_t>(outFrames) * frameBytes;
    const auto header = pcm16WavHeader(channels, base::kEngineRate, static_cast<std::uint32_t>(dataBytes));

    std::size_t pendingOff = 0;
    std::vector<std::byte> pending(header.begin(), header.end());
    std::array<std::vector<float>, 2> in, part;
    std::int64_t held = 0, readFrames = 0, emittedFrames = 0;
    bool eof = false;

    const auto appendEncoded = [&](const float* const* planes, std::int64_t frames) {
        const auto bytes = static_cast<std::size_t>(frames) * static_cast<std::size_t>(channels) * 2u;
        const auto before = pending.size();
        pending.resize(before + bytes);
        encodeInt16Interleaved(planes, channels, frames, pending.data() + before);
        emittedFrames += frames;
    };

    const auto produceMore = [&]() -> R {
        pending.clear();
        pendingOff = 0;
        while (pending.empty() && emittedFrames < outFrames)
        {
            if (! resampler)
            {
                if (! eof)
                {
                    const auto n = pcm.next();
                    if (n == 0)
                        eof = true;
                    else
                    {
                        std::array<float*, 2> to {};
                        for (int c = 0; c < channels; ++c)
                        {
                            in[static_cast<std::size_t>(c)].resize(static_cast<std::size_t>(n));
                            to[static_cast<std::size_t>(c)] = in[static_cast<std::size_t>(c)].data();
                        }
                        convertPcm(pcm.data(), info.encoding, info.bigEndian, info.channels, n, to.data(), channels);
                        const std::array<const float*, 2> planes {to[0], to[1]};
                        appendEncoded(planes.data(), std::min(n, outFrames - emittedFrames));
                        continue;
                    }
                }
                const auto pad = std::min(kConvertChunkFrames, outFrames - emittedFrames);
                pending.assign(static_cast<std::size_t>(pad) * static_cast<std::size_t>(channels) * 2u, std::byte {0});
                emittedFrames += pad;
                break;
            }
            const auto count = std::min(kConvertChunkFrames, outFrames - emittedFrames);
            const auto needs = resampler->partNeeds(emittedFrames, count, info.frames);
            while (! eof && readFrames < needs.end)
            {
                const auto n = pcm.next();
                if (n == 0)
                {
                    eof = true;
                    break;
                }
                std::array<float*, 2> to {};
                for (int c = 0; c < channels; ++c)
                {
                    auto& plane = in[static_cast<std::size_t>(c)];
                    const auto before = plane.size();
                    plane.resize(before + static_cast<std::size_t>(n));
                    to[static_cast<std::size_t>(c)] = plane.data() + before;
                }
                convertPcm(pcm.data(), info.encoding, info.bigEndian, info.channels, n, to.data(), channels);
                readFrames += n;
            }
            for (int c = 0; c < channels; ++c)
            {
                auto& plane = in[static_cast<std::size_t>(c)];
                const auto want = static_cast<std::size_t>(std::max<std::int64_t>(0, needs.end - held));
                if (plane.size() < want)
                    plane.resize(want, 0.0f);
            }
            std::array<const float*, 2> planes {};
            for (int c = 0; c < channels; ++c)
            {
                auto& dst = part[static_cast<std::size_t>(c)];
                dst.resize(static_cast<std::size_t>(count));
                resampler->processPart(in[static_cast<std::size_t>(c)].data(), held, info.frames, dst.data(),
                                       emittedFrames, count);
                planes[static_cast<std::size_t>(c)] = dst.data();
            }
            appendEncoded(planes.data(), count);
            if (emittedFrames < outFrames)
            {
                const auto next = std::min(resampler->partNeeds(emittedFrames, 1, info.frames).first,
                                           held + static_cast<std::int64_t>(in[0].size()));
                if (next > held)
                {
                    for (int c = 0; c < channels; ++c)
                    {
                        auto& plane = in[static_cast<std::size_t>(c)];
                        plane.erase(plane.begin(), plane.begin() + static_cast<std::ptrdiff_t>(next - held));
                    }
                    held = next;
                }
            }
        }
        return {};
    };

    return writer.addStream(entryName, level, [&](std::span<std::byte> dst) -> base::Result<std::size_t> {
        if (pendingOff >= pending.size())
            if (auto r = produceMore(); ! r)
                return r.error();
        if (pendingOff >= pending.size())
            return std::size_t {0};
        const auto n = std::min(dst.size(), pending.size() - pendingOff);
        std::memcpy(dst.data(), pending.data() + pendingOff, n);
        pendingOff += n;
        return n;
    });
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
    std::optional<base::Error> planError;
    auto plan = sp::planPackTree(
        ex.value().tree, name,
        [&](const std::string& url) -> std::optional<sp::PackFileSource> {
            const auto it = files.find(url);
            std::error_code ec;
            if (it == files.end() || ! fs::is_regular_file(it->second, ec))
            {
                ++out.missing;
                return std::nullopt;
            }
            sp::PackFileSource src;
            src.file = it->second;
            if (compressed(it->second))
            {
                auto sz = convertedWavSize(it->second);
                if (! sz)
                {
                    planError = sz.error();
                    return std::nullopt;
                }
                src.size = sz.value();
                src.convertToWav = true;
            }
            else
            {
                const auto sz = fs::file_size(it->second, ec);
                if (ec)
                {
                    planError = base::Error {"Could not read " + it->second.filename().string(), ec.message()};
                    return std::nullopt;
                }
                src.size = static_cast<std::uint64_t>(sz);
            }
            if (src.size > kMaxSampleBytes)
            {
                planError = base::Error {"A sample is too large for a package", it->second.filename().string()};
                return std::nullopt;
            }
            if (const auto dat = sp::sampleSidecar(it->second); ! dat.empty())
            {
                const auto dsz = fs::file_size(dat, ec);
                if (! ec && dsz <= kMaxSidecarBytes)
                {
                    src.sidecar = dat;
                    src.sidecarSize = static_cast<std::uint64_t>(dsz);
                }
            }
            ++out.samples;
            return src;
        },
        scene);
    if (planError)
        return *planError;
    if (! plan)
        return plan.error();
    std::error_code ec;
    if (fs::create_directories(folder, ec); ec)
        return base::Error {"Could not make the folder " + folder.filename().string(), ec.message(), ec.value()};
    const auto free = base::os::freeBytes(folder.string());
    if (free && free.value() < plan->estimatedBytes + kKeepOnDisk)
        return R::failure("Not enough space to save the package",
                          std::to_string((plan->estimatedBytes + kKeepOnDisk) >> 20) + " MB needed, " +
                              std::to_string(free.value() >> 20) + " MB free");
    if (const auto mem = base::os::availableMemory(); mem != 0 && mem < kKeepInMemory)
        return R::failure("Not enough memory to save the package",
                          std::to_string(kKeepInMemory >> 20) + " MB needed, " + std::to_string(mem >> 20) + " MB free");
    // Bind both copies to the final stock tree, after scene selection and sample URL rewrites.
    auto& tree = plan->project;
    std::erase_if(tree.props, [](const auto& prop) { return prop.first == sp::kInlineExtras; });
    if (!repacked && sp::writeTristanRoutes(tree, project, scene))
    {
        sp::MigrationReport routes;
        sp::updateTristanPlugins(tree, project, sourceBundle / sp::kPluginStateFolder, routes, scene);
        out.foreignLost += routes.count(sp::Severity::Lost);
    }
    auto sidecar = sp::makeProjectSidecar(project, tree, scene, {}, repacked);
    if (! sidecar)
        return sidecar.error();
    if (scene < 0 && ! sidecar->empty())
        sidecar = sp::withPackagedTree(std::move(sidecar.value()), tree);
    out.inlineOnly = ! source.foreignSidecar.empty() && ! sidecar->empty();
    plan->projectSidecar = std::move(source.foreignSidecar);
    if (! sidecar->empty())
    {
        if (plan->projectSidecar.empty())
            plan->projectSidecar = sidecar.value();
        tree.props.emplace_back(sp::kInlineExtras, sp::Var::ofBinary(std::move(sidecar.value())));
    }
    if (auto w = sp::writeStreamedPackage(plan.value(), out.file, writeConvertedWavEntry); ! w)
        return w.error();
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
        for (const auto* id : {&t.playback.sample, &t.deck.song})
            if (! id->empty() && p.sample(*id) == nullptr)
                if (const auto* ref = imported.sample(*id);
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
