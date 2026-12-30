#include "services/store/Bundle.h"
#include "services/store/FreezeFiles.h"

#include "base/Sha256.h"
#include "base/os/Cpu.h"
#include "base/os/File.h"
#include "base/os/Thread.h"
#include "model/DrumPads.h"
#include "model/MusicTime.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Pace.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <map>
#include <optional>
#include <set>
#include <system_error>

namespace services::store
{
namespace fs = std::filesystem;
using base::Result;

namespace
{
constexpr std::string_view kManifest = "manifest.cbor";
constexpr std::string_view kProjectChunk = "project.cbor";
constexpr int kSettingsTag = 1; // Project::settings in fields.def
constexpr int kScenesTag = 3;   // Project::scenes in fields.def
constexpr int kSamplesTag = 8;  // Project::samples in fields.def
constexpr int kStockSwingTag = 18; // ProjectSettings::stockSwing in fields.def
constexpr int kStockMixerLocksTag = 16; // Scene::stockMixerLocks in fields.def
constexpr int kStockOffsetsTag = 17;    // Scene::stockOffsets in fields.def
constexpr std::array kAssetFolders {"samples", "source"};

struct ChunkEntry
{
    std::string file;
    int schema = 0;
    std::uint64_t size = 0;
    std::uint32_t crc = 0;
    cbor::Value raw; // the entry as read (keeps a newer build's extra keys)
};

struct Manifest
{
    int schema = 0;
    std::string app;
    std::vector<ChunkEntry> chunks;
    const ChunkEntry* find(std::string_view file) const
    {
        for (const auto& c : chunks)
            if (c.file == file)
                return &c;
        return nullptr;
    }
};

// A lock the importers before kStockMixerLockImporter read from the other word: VOLUME or SEND AMOUNT on a track the
// importer reads with its SAMPLE table (not MIDI or AS-1).
bool mixerLock(const model::StepLock& lock, const model::Scene& kinds) noexcept
{
    if (lock.slot != model::LockSlot::Volume && lock.slot != model::LockSlot::SendAmount)
        return false;
    if (lock.track >= kinds.tracks.size())
        return false;
    const auto type = kinds.tracks[lock.track].type;
    return type != model::TrackType::Midi && type != model::TrackType::As1;
}

// A scene with a trigger or a lock in any pattern: its chunk is larger than an empty scene's already.
bool holdsSteps(const model::Scene& scene) noexcept
{
    return std::any_of(scene.patterns.begin(), scene.patterns.end(), [](const model::Pattern& pattern) {
        Pace::point(sizeof pattern);
        const auto stepped = [](const auto& track) {
            return std::any_of(track.begin(), track.end(), [](const auto& cell) { return cell != model::StepCell {}; });
        };
        return ! pattern.pluginClips.empty() || ! pattern.locks.empty() || std::any_of(pattern.cells.begin(), pattern.cells.end(), stepped);
    });
}

cbor::Value entryValue(const ChunkEntry& e)
{
    cbor::Value v = e.raw.isMap() ? e.raw : cbor::Value(cbor::Map {});
    v.set(1, e.file);
    v.set(2, e.schema);
    v.set(3, static_cast<unsigned long long>(e.size));
    v.set(4, static_cast<unsigned long long>(e.crc));
    return v;
}

// Frees a scene's tree piece by piece (down to one step lock or cell row): at once, it is one long run of frees.
void release(cbor::Value& value, int depth = 4)
{
    if (depth > 0 && value.isMap())
        for (auto& entry : value.map())
            release(entry.second, depth - 1);
    else if (depth > 0 && value.isArray())
        for (auto& element : value.array())
            release(element, depth - 1);
    value = {};
    Pace::step();
}

base::Result<Manifest> readManifest(const fs::path& bundle)
{
    auto bytes = base::os::readFile((bundle / kManifest).string(), 1 << 20);
    if (! bytes)
        return base::Result<Manifest>::failure("This is not a project (no manifest)", bytes.error().detail);
    auto v = cbor::decode(bytes.value());
    if (! v)
        return base::Result<Manifest>::failure("The project's manifest is damaged", v.error().detail);
    const auto& root = v.value();
    const auto* format = root.find(1);
    if (format == nullptr || format->asText() != kBundleFormat)
        return base::Result<Manifest>::failure("This project bundle uses an unsupported format", (bundle / kManifest).string());
    Manifest m;
    m.schema = static_cast<int>(root.find(2) ? root.find(2)->asInt() : 0);
    m.app = root.find(3) ? root.find(3)->asText() : std::string();
    if (const auto* chunks = root.find(4))
        for (const auto& c : chunks->asArray())
        {
            ChunkEntry e;
            e.file = c.find(1) ? c.find(1)->asText() : std::string();
            e.schema = static_cast<int>(c.find(2) ? c.find(2)->asInt() : 0);
            e.size = static_cast<std::uint64_t>(c.find(3) ? c.find(3)->asInt() : 0);
            e.crc = static_cast<std::uint32_t>(c.find(4) ? c.find(4)->asInt() : 0);
            e.raw = c;
            // A chunk name from the volume never leaves the bundle.
            if (e.file.empty() || e.file.find_first_of("/\\") != std::string::npos || e.file[0] == '.')
                continue;
            m.chunks.push_back(std::move(e));
        }
    return m;
}

std::span<const std::byte> view(const cbor::Bytes& b) { return {b.data(), b.size()}; }

struct Chunk
{
    std::string file;
    int schema;
    cbor::Bytes bytes;
};
} // namespace

bool writtenByThisApp(const cbor::Value& entry) noexcept
{
    const auto* writer = entry.isMap() ? entry.find(kEntryWriterKey) : nullptr;
    return writer != nullptr && writer->isText() && writer->asText() == kWriter;
}

std::uint32_t crc32c(std::span<const std::byte> bytes) noexcept
{
    static const auto table = []
    {
        std::array<std::uint32_t, 256> t {};
        for (std::uint32_t i = 0; i < 256; ++i)
        {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1u) != 0 ? 0x82F63B78u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t crc = 0xFFFFFFFFu;
    constexpr std::size_t kPiece = 32 * 1024;
    for (std::size_t from = 0; from < bytes.size(); from += kPiece)
    {
        const auto piece = bytes.subspan(from, std::min(kPiece, bytes.size() - from));
        for (const auto b : piece)
            crc = table[(crc ^ static_cast<std::uint32_t>(b)) & 0xFFu] ^ (crc >> 8);
        Pace::point(piece.size());
    }
    return crc ^ 0xFFFFFFFFu;
}

std::optional<SceneSignatures> sceneSignatures(const fs::path& bundle)
{
    std::error_code ec;
    if (! fs::is_regular_file(fs::symlink_status(bundle / kManifest, ec)))
        return std::nullopt;
    const auto m = readManifest(bundle);
    if (! m || m.value().schema != kBundleSchema)
        return std::nullopt;
    SceneSignatures signatures {};
    for (int s = 0; s < base::kScenes; ++s)
    {
        const auto* entry = m.value().find(sceneChunkName(s));
        if (! entry || entry->schema > kSceneSchema)
            return std::nullopt;
        signatures[static_cast<std::size_t>(s)] = {entry->size, entry->crc};
    }
    return signatures;
}

std::string sceneChunkName(int scene)
{
    char name[24];
    std::snprintf(name, sizeof name, "scene-%02d.cbor", scene + 1);
    return name;
}

namespace
{
constexpr std::string_view kOffsetKey = "seq.offset"; // OFF SET's key (params/catalogue.def), for its motion lanes
// GENERATE's VEL DEPTH: ACCENT DEPTH up to 0.0.7.
constexpr std::string_view kAccentDepthKey = "seq.gen.accentDepth", kVelDepthKey = "seq.gen.velDepth";
} // namespace

int swingFromEarlierBuild(const model::Project& project) noexcept
{
    const int swing = project.settings.swing;
    if (project.origin.format == "sp16-prj" && project.origin.importer < kStockSwingImporter)
        return std::clamp(swing, 0, model::musictime::kMaxSwing); // the stock file's number, as its importer read it
    return model::musictime::swingFromStepPercent(swing);
}

bool holdsOffsets(const model::Scene& scene) noexcept
{
    const auto offset = [](const model::StepCell& cell) { return cell.offset != 0; };
    const auto trackOffset = [](const model::Track& t) {
        return t.seq.offset != 0 || std::any_of(t.motion.begin(), t.motion.end(), [](const model::MotionLane& l) {
                   return l.param == kOffsetKey && ! l.points.empty();
               });
    };
    return std::any_of(scene.tracks.begin(), scene.tracks.end(), trackOffset) ||
           std::any_of(scene.patterns.begin(), scene.patterns.end(), [&](const model::Pattern& pattern) {
               Pace::point(sizeof pattern + pattern.locks.size() * sizeof(model::StepLock));
               return std::any_of(pattern.locks.begin(), pattern.locks.end(),
                                  [](const model::StepLock& l) { return l.slot == model::LockSlot::Offset; }) ||
                      std::any_of(pattern.cells.begin(), pattern.cells.end(), [&](const auto& track) {
                          return std::any_of(track.begin(), track.end(), offset);
                      });
           });
}

bool convertOffsetsFrom24ths(model::Scene& scene) noexcept
{
    using model::musictime::offsetFrom24ths;
    bool any = false;
    for (auto& track : scene.tracks)
    {
        if (track.seq.offset != 0)
        {
            track.seq.offset = static_cast<int>(offsetFrom24ths(track.seq.offset));
            any = true;
        }
        for (auto& lane : track.motion)
            if (lane.param == kOffsetKey)
                for (auto& point : lane.points)
                    if (point.value != 0.0)
                    {
                        point.value = offsetFrom24ths(point.value);
                        any = true;
                    }
    }
    for (auto& pattern : scene.patterns)
    {
        for (auto& lock : pattern.locks)
            if (lock.slot == model::LockSlot::Offset && lock.value != 0.0)
            {
                lock.value = offsetFrom24ths(lock.value);
                any = true;
            }
        for (auto& track : pattern.cells)
            for (auto& cell : track)
                if (cell.offset != 0)
                {
                    cell.offset = static_cast<std::int8_t>(offsetFrom24ths(cell.offset));
                    any = true;
                }
    }
    return any;
}

bool importedBeforeStockMixerLocks(const model::Project& project) noexcept
{
    return project.origin.format == "sp16-prj" && project.origin.importer < kStockMixerLockImporter;
}

bool swapStockMixerLocks(model::Scene& scene, const model::Scene& kinds)
{
    using enum model::LockSlot;
    bool any = false;
    for (auto& pattern : scene.patterns)
    {
        bool swapped = false;
        for (auto& lock : pattern.locks)
            if (mixerLock(lock, kinds))
            {
                lock.slot = lock.slot == Volume ? SendAmount : Volume; // the two allow the same end modes (LockEnds.h)
                swapped = true;
            }
        if (swapped)
            std::sort(pattern.locks.begin(), pattern.locks.end(), model::StepLock::before);
        any = any || swapped;
    }
    return any;
}

std::string bundleManifestId(const fs::path& bundle)
{
    const auto manifest = base::os::readFile((bundle / kManifest).string(), 1 << 20);
    return manifest ? base::Sha256::contentId(manifest.value()) : std::string {};
}

Result<void> saveBundle(const model::Project& project, const fs::path& bundle, const SaveOptions& options,
                        bool* installed)
{
    if (installed != nullptr)
        *installed = false;
    // What the bundle holds now: chunks that are not dirty are carried over (when they are really there).
    Manifest old;
    bool haveOld = false;
    if (fs::is_directory(bundle))
        if (auto m = readManifest(bundle); m.ok() && m.value().schema <= kBundleSchema)
        {
            old = std::move(m.value());
            haveOld = true;
        }
    const auto carried = [&](std::string_view file)
    {
        const auto* e = haveOld ? old.find(file) : nullptr;
        std::error_code ec;
        return e != nullptr && fs::file_size(bundle / file, ec) == e->size && ! ec;
    };

    std::vector<Chunk> chunks;
    const bool writesProject = options.dirty.project || ! carried(kProjectChunk);
    const auto addProject = [&](const std::vector<model::SampleRef>* samples)
    {
        // A project with a SWING says it counts the unit's %, so the next open does not convert it again. One without
        // keeps its size and has nothing to convert.
        auto value = toCbor<model::Project, kScenesTag>(project);
        for (auto& [key, settings] : value.map())
            if (key.isInt() && key.asInt() == kSettingsTag && settings.isMap())
            {
                std::erase_if(settings.map(), [](const auto& field) {
                    return field.first.isInt() && field.first.asInt() == kStockSwingTag;
                });
                if (project.settings.swing != 0)
                    settings.set(kStockSwingTag, cbor::Value(true));
            }
        if (samples != nullptr)
            value.set(kSamplesTag, codec::encodeValue(*samples, {}));
        chunks.push_back({std::string(kProjectChunk), kProjectSchema, cbor::encode(value)});
    };
    if (writesProject && ! options.samples)
        addProject(nullptr);
    for (int s = 0; s < base::kScenes; ++s)
        if (options.dirty.scenes.test(static_cast<std::size_t>(s)) || ! carried(sceneChunkName(s)))
        {
            if (options.written != nullptr)
                options.written->set(static_cast<std::size_t>(s));
            const auto& scene = project.scenes[static_cast<std::size_t>(s)];
            // A four-bar scene keeps its original schema. Older builds open scenes with eight-bar data read-only.
            const bool extended = std::any_of(scene.patterns.begin(), scene.patterns.end(), [](const auto& pattern) {
                Pace::point(sizeof pattern + pattern.locks.size() * sizeof(model::StepLock));
                constexpr int kFourBarSteps = 4 * base::kStepsPerBar;
                return pattern.hasSequenceAfter(kFourBarSteps);
            });
            // An older stock import's scene with steps says it holds the unit's reading, so a lock an older build adds
            // to it later (they keep the field through their saves) is not converted.
            const bool marked = importedBeforeStockMixerLocks(project) && holdsSteps(scene);
            // A scene with an OFF SET says it counts 1/48 step, so the next open does not convert it again. A scene
            // without one keeps its size and has nothing to convert.
            const bool offsets = holdsOffsets(scene);
            auto value = toCbor(scene); // the field itself, not a copy of the scene (a save thread's stack is small)
            std::erase_if(value.map(), [](const auto& field) {
                return field.first.isInt() &&
                       (field.first.asInt() == kStockMixerLocksTag || field.first.asInt() == kStockOffsetsTag);
            });
            if (marked)
                value.set(kStockMixerLocksTag, cbor::Value(true));
            if (offsets)
                value.set(kStockOffsetsTag, cbor::Value(true));
            chunks.push_back({sceneChunkName(s), extended ? kSceneSchema : 1, cbor::encode(value)});
            release(value);
        }

    // A first save into a folder that does not exist yet (Projects/ on a new stick): create it, durably.
    if (const auto parent = bundle.parent_path(); ! parent.empty() && ! fs::is_directory(parent))
    {
        auto existing = parent;
        while (! existing.empty() && existing != existing.parent_path() && ! fs::is_directory(existing))
            existing = existing.parent_path();
        std::error_code ec;
        fs::create_directories(parent, ec);
        if (ec)
            return base::Error {"Could not save " + bundle.stem().string() + ": " + base::os::systemReason(ec.value()),
                                "Cannot create " + parent.string() + ": " + ec.message(), ec.value()};
        // Each new directory's entry, from the deepest up to the one that existed.
        for (auto p = parent; p != existing && ! p.empty(); p = p.parent_path())
            if (auto synced = base::os::syncDirectory(p.parent_path().string()); ! synced)
                return base::Error {"Could not create " + parent.string(), synced.error().detail, synced.error().code};
    }

    // A scene chunk carried as it is that the project was not read from whole may name recordings and plug-in states
    // the project does not: the save keeps those the bundle held as it was opened, until one writes that scene from
    // the project.
    bool keepUnnamed = false;
    for (int s = 0; s < base::kScenes; ++s)
        if (options.unreadScenes.test(static_cast<std::size_t>(s)) &&
            std::none_of(chunks.begin(), chunks.end(), [&](const Chunk& c) { return c.file == sceneChunkName(s); }))
            keepUnnamed = true;

    AtomicWriter writer(bundle);
    if (auto r = writer.ready(); ! r)
        return r;
    // Recordings and plug-in states are named by what they hold: those that the bundle has stay in it. Without this each
    // SAVE would write them all again on a FAT disk, which has no links.
    std::set<fs::path> kept;
    const auto keeps = [&](const fs::path& file, const fs::path& source)
    {
        std::error_code ec;
        const auto size = fs::file_size(source, ec);
        return ! ec && writer.has(file, size) && (kept.insert(file), true);
    };
    std::set<std::filesystem::path> unresolved;
    for (const auto& scene : project.scenes)
        for (const auto& track : scene.tracks)
            if (const auto& clip = track.plugin.frozen)
            {
                std::error_code ec;
                const auto relative = fs::path("frozen") / (clip->audio.id + ".wav");
                if (clip->audio.file && fs::exists(*clip->audio.file, ec))
                {
                    if (freeze::owned(relative) && keeps(relative, *clip->audio.file))
                        continue;
                    if (auto r = freeze::stage(clip->audio, writer.stagingFolder()); ! r)
                        return r;
                    continue;
                }
                // No recording at hand: a missing one, or a working copy that went with a cleaned temp folder.
                // Preserve the reference and any recoverable file. Other project edits can still be saved.
                if (freeze::owned(relative))
                    unresolved.insert(relative);
            }
    if (options.copyAssetsFrom && ! unresolved.empty() && *options.copyAssetsFrom != bundle)
        if (auto r = writer.carryOver(*options.copyAssetsFrom,
                                      [&](const fs::path& rel) { return ! unresolved.contains(rel); });
            ! r)
            return r;
    if (options.copyAssetsFrom && ! options.copyAssetsFrom->empty())
        for (const auto* folder : kAssetFolders)
            if (auto r = writer.copyFolder(*options.copyAssetsFrom, folder); ! r)
                return r;
    if (options.samples)
        if (const auto* samples = options.samples(writer.stagingFolder(), options.copyAssetsFrom ? fs::path {} : bundle);
            samples != nullptr || writesProject)
            addProject(samples);
    std::vector<ChunkEntry> entries;
    for (const auto& c : chunks)
    {
        if (auto r = writer.writeFile(c.file, view(c.bytes)); ! r)
            return r;
        cbor::Value mark(cbor::Map {}); // a chunk carried over keeps its entry as it was (above), marked or not
        mark.set(kEntryWriterKey, kWriter);
        mark.set(kEntryWriterRevisionKey, kWriterRevision);
        entries.push_back({c.file, c.schema, c.bytes.size(), crc32c(view(c.bytes)), std::move(mark)});
    }
    for (const auto& [file, bytes] : options.extraFiles)
        if (auto r = writer.writeFile(file, view(bytes)); ! r)
            return r;
    if (haveOld)
        for (const auto& e : old.chunks)
        {
            const bool rewritten =
                std::any_of(chunks.begin(), chunks.end(), [&](const Chunk& c) { return c.file == e.file; });
            if (! rewritten && fs::exists(bundle / e.file))
                entries.push_back(e); // unchanged, or a newer build's chunk: kept as it is
        }
    // The folders a save rebuilds (plugins/: the states the project names) hold exactly their files.
    for (const auto& folder : options.folders)
        for (const auto& [file, source] : folder.files)
            if (const auto relative = fs::path(folder.name) / file; ! keeps(relative, source))
                if (auto r = writer.linkIn(relative, source); ! r)
                    return r;
    // Ordinary saves keep the bundle's assets. SAVE AS takes samples and import files from the open project.
    const auto written = [&](const fs::path& rel)
    {
        if (kept.contains(rel))
            return false;
        const auto name = rel.generic_string();
        const bool unread = keepUnnamed && (! options.unreadFiles || options.unreadFiles->contains(rel));
        if (name == kManifest || (freeze::owned(rel) && ! unresolved.contains(rel) && ! unread))
            return true;
        if (options.copyAssetsFrom && std::any_of(kAssetFolders.begin(), kAssetFolders.end(),
                                                  [&](const char* folder) { return *rel.begin() == folder; }))
            return true;
        for (const auto& folder : options.folders) // rebuilt above
            if (! rel.empty() && *rel.begin() == folder.name)
                return ! unread || std::any_of(folder.files.begin(), folder.files.end(), [&](const auto& f)
                                               { return fs::path(folder.name) / f.first == rel; });
        for (const auto& extra : options.extraFiles)
            if (extra.first == name)
                return true;
        return std::any_of(chunks.begin(), chunks.end(), [&](const Chunk& c) { return c.file == name; });
    };
    if (auto r = writer.carryOver(bundle, written); ! r)
        return r;
    if (options.copyFrom)
        if (auto r = writer.copyOver(*options.copyFrom, written); ! r)
            return r;
    // A recording still not at hand, from the other bundles that may hold it (the bundle's own comes first).
    const auto notNeeded = [&](const fs::path& rel) { return ! unresolved.contains(rel); }; // carryOver's skip
    if (! unresolved.empty())
        for (const auto& from : options.recordingsFrom)
            if (! from.empty() && from != bundle)
                if (auto r = writer.carryOver(from, notNeeded); ! r)
                    return r;

    cbor::Value manifest(cbor::Map {});
    manifest.set(1, kBundleFormat);
    manifest.set(2, kBundleSchema);
    manifest.set(3, options.appVersion);
    cbor::Array list;
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.file < b.file; });
    for (const auto& e : entries)
        list.push_back(entryValue(e));
    manifest.set(4, std::move(list));
    const auto manifestBytes = cbor::encode(manifest);
    if (auto r = writer.writeFile(std::string(kManifest), view(manifestBytes)); ! r)
        return r;
    auto result = writer.commit();
    if (installed != nullptr)
        *installed = writer.installed();
    return result;
}

Result<OpenedProject> openBundle(const fs::path& bundle, const OpenOptions& options)
{
    OpenedProject out;
    if (options.recover)
        out.recovery = AtomicWriter::recover(bundle).actions; // an interrupted save of this bundle is finished first
    auto manifest = readManifest(bundle);
    if (! manifest)
        return base::Result<OpenedProject>::failure(manifest.error().message, manifest.error().detail);
    const auto& m = manifest.value();
    const auto newer = [&](const std::string& what)
    {
        if (! out.readOnly)
            out.readOnly = true, out.readOnlyReason = "This project was saved by a newer version (" +
                                                      (m.app.empty() ? std::string("unknown version") : m.app) +
                                                      "): it opens read-only (" + what + ")";
    };
    if (m.schema > kBundleSchema)
        newer("bundle schema " + std::to_string(m.schema));

    // Every member at its own default, not newProject(): the chunks are sparse against those defaults (a track set
    // back to palette colour 0 is stored as "nothing", and must not reopen with newProject()'s colour).
    out.project = std::make_unique<model::Project>();

    // One chunk into its target, with its own report (chunks decode in parallel). A chunk without this app's writer mark
    // goes to the adapter first (services/universal): its bytes are kept and decoded again once the adapter has seen
    // every such chunk and decided what wrote them, so no more than one chunk's tree is held per thread.
    struct Part
    {
        DecodeReport report;
        std::string newer; // the chunk's schema is newer than this build
        cbor::Bytes held;  // a foreign chunk's bytes, for the second pass
        bool foreign = false;
        bool validUnmarked = false;
    };
    const auto read = [&](std::string_view file, int knownSchema, const std::string& path,
                          Part& part) -> std::optional<cbor::Value>
    {
        const auto* e = m.find(file);
        if (e == nullptr)
        {
            part.report.warn(path, std::string(file) + " is missing (defaults kept)");
            return std::nullopt;
        }
        if (e->schema > knownSchema)
            part.newer = std::string(file) + " schema " + std::to_string(e->schema);
        auto bytes = base::os::readFile((bundle / file).string(), 64u << 20);
        if (! bytes)
        {
            part.report.warn(path, std::string(file) + " cannot be read (defaults kept): " + bytes.error().detail);
            return std::nullopt;
        }
        if (bytes.value().size() != e->size || crc32c(bytes.value()) != e->crc)
        {
            if (! options.salvageChecksumMismatch)
            {
                part.report.warn(path, std::string(file) + " does not match its checksum (defaults kept)");
                return std::nullopt;
            }
            part.report.warn(path, std::string(file) + " does not match its checksum (damaged)");
        }
        auto v = cbor::decode(bytes.value());
        if (! v)
        {
            part.report.warn(path, std::string(file) + " is damaged (defaults kept): " + v.error().detail);
            return std::nullopt;
        }
        const bool unmarked = ! writtenByThisApp(e->raw);
        // An intact chunk copied from another app can use a different type for a known field
        // (for example, track lengths). Keep reporting those fields without blocking a no-edit save.
        part.validUnmarked = unmarked && v.value().isMap() && part.report.damaged == 0;
        if (options.adapter != nullptr && unmarked)
        {
            part.foreign = true;
            part.held = std::move(bytes.value());
        }
        return std::move(v.value());
    };
    const auto load = [&](int chunk, std::string_view file, int knownSchema, const std::string& path, auto& target,
                          Part& part)
    {
        auto v = read(file, knownSchema, path, part);
        if (! v)
            return;
        if (part.foreign)
            options.adapter->observe(chunk, *v);
        else
        {
            if (options.adapter != nullptr)
                options.adapter->marked(chunk);
            fromCbor(*v, target, part.report, path);
        }
    };
    const auto convert = [&](int chunk, const std::string& path, auto& target, Part& part)
    {
        if (! part.foreign)
            return;
        auto v = cbor::decode(part.held);
        part.held = {};
        if (! v)
            return; // decoded once already: cannot fail
        options.adapter->convert(chunk, v.value());
        fromCbor(v.value(), target, part.report, path);
    };

    // project.cbor first (it is small), then the scenes, each into its own Scene, on up to `threads` threads.
    std::array<Part, 1 + base::kScenes> parts {};
    load(-1, kProjectChunk, kProjectSchema, "", *out.project, parts[0]);
    const auto sceneLoop = [&](auto&& each)
    {
        std::atomic<int> next {0};
        const auto work = [&]
        {
            for (int s; (s = next.fetch_add(1)) < base::kScenes;)
                each(s, "scenes[" + std::to_string(s) + "]", out.project->scenes[static_cast<std::size_t>(s)],
                     parts[static_cast<std::size_t>(s) + 1]);
        };
        const int threads = std::clamp(options.threads > 0 ? options.threads : base::os::coreCount(), 1, 4);
        std::vector<base::os::Thread> helpers;
        for (int i = 1; i < threads; ++i)
            if (auto t = base::os::Thread::start({.name = "open"}, work))
                helpers.push_back(std::move(t.value()));
        work();
        for (auto& h : helpers)
            h.join();
    };
    sceneLoop([&](int s, const std::string& path, model::Scene& scene, Part& part)
              { load(s, sceneChunkName(s), kSceneSchema, path, scene, part); });
    const bool anyForeign = std::any_of(parts.begin(), parts.end(), [](const Part& p) { return p.foreign; });
    if (anyForeign)
    {
        options.adapter->decide();
        convert(-1, "", *out.project, parts[0]);
        sceneLoop([&](int s, const std::string& path, model::Scene& scene, Part& part) { convert(s, path, scene, part); });
    }
    // Schema 1 kept SWING as 50–75 (50 = straight, the default, so never stored): 0–50 % of a step, which the rule
    // below then shows as the unit's %.
    if (const auto* e = m.find(kProjectChunk); e != nullptr && e->schema < 2)
    {
        auto& swing = out.project->settings.swing;
        if (swing != 0 && (swing < 50 || swing > 75))
            parts[0].report.warn("settings.swing", "invalid legacy swing (limited to 50–75)");
        swing = 2 * (std::clamp(swing, 50, 75) - 50);
    }
    if (anyForeign)
        options.adapter->finish(*out.project);

    std::map<std::string, model::FreezeAudio> audio;
    for (auto& scene : out.project->scenes)
        for (auto& track : scene.tracks)
            if (auto& clip = track.plugin.frozen; clip && options.recordings)
            {
                auto it = audio.find(clip->audio.id);
                if (it == audio.end())
                {
                    auto file = freeze::open(bundle, clip->audio.id);
                    if (! file)
                    {
                        out.report.warn("frozen", file.error().message);
                        continue;
                    }
                    it = audio.emplace(clip->audio.id, std::move(file.value())).first;
                }
                clip->audio = it->second;
            }

    for (int s = 0; s < base::kScenes; ++s)
        if (! parts[static_cast<std::size_t>(s) + 1].report.warnings.empty())
            out.unreadScenes.set(static_cast<std::size_t>(s));
    if (out.unreadScenes.any())
    {
        std::set<fs::path> files; // samples/ and source/ aside: every save keeps them
        std::error_code ec;
        for (fs::recursive_directory_iterator it(bundle, ec), end; ! ec && it != end; it.increment(ec))
        {
            const auto name = it->path().filename().string();
            if (it.depth() == 0 && std::find(kAssetFolders.begin(), kAssetFolders.end(), name) != kAssetFolders.end())
                it.disable_recursion_pending();
            else if (std::error_code typeEc; it->is_regular_file(typeEc))
                files.insert(it->path().lexically_relative(bundle));
        }
        if (! ec)
            out.unreadFiles = std::move(files);
    }
    for (std::size_t i = 0; i < parts.size(); ++i)
    {
        if (! parts[i].newer.empty())
            newer(parts[i].newer);
        out.damagedChunks.set(i, parts[i].report.damaged > 0 && ! parts[i].validUnmarked);
        out.unknownValues[i] = parts[i].report.unknownValues;
        // Never force a rewrite of a chunk we could not read in full.
        if (parts[i].report.migratedPluginIds && parts[i].report.warnings.empty())
        {
            if (i == 0)
                out.migratedPlugins.project = true;
            else
                out.migratedPlugins.scenes.set(i - 1);
        }
        out.report.merge(std::move(parts[i].report));
    }
    // An older stock import's scenes as the unit reads them: a scene saved without the mark converts at every open
    // until this build saves it.
    const bool older = importedBeforeStockMixerLocks(*out.project);
    for (auto& scene : out.project->scenes)
    {
        if (older && ! scene.stockMixerLocks)
            swapStockMixerLocks(scene, scene);
        scene.stockMixerLocks = false;
        // An earlier build's OFF SET values, in 1/24 step: a scene saved without the mark converts at every open
        // until this build saves it.
        if (! scene.stockOffsets)
            convertOffsetsFrom24ths(scene);
        scene.stockOffsets = false;
        // A Foundry track from before its pad map, with SET SCALE untouched: a pad plays the drum the plug-in shows in
        // its place. Its steps hold their pitches, so what they play does not change.
        for (auto& track : scene.tracks)
            if (model::drums::isFoundry(track) && track.midiScale == model::MidiScale {})
                track.midiScale = model::drums::foundryPadMap();
    }
    for (auto& link : out.project->midiLearn) // a controller stays linked to a renamed parameter
        if (link.param == kAccentDepthKey)
            link.param = kVelDepthKey;
    // An earlier build's SWING, in % of a step: a project saved without the mark converts at every open until this
    // build saves it.
    auto& settings = out.project->settings;
    if (! settings.stockSwing)
        settings.swing = swingFromEarlierBuild(*out.project);
    settings.stockSwing = false;
    return out;
}
} // namespace services::store
