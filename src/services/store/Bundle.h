// The native project bundle (plan §11.1):
//
//   <name>.sixteen/
//     manifest.cbor            {1: format "freesp16-bundle", 2: bundle schema, 3: app version,
//                               4: [{1: chunk file, 2: chunk schema, 3: size, 4: crc32c,
//                                    5: writer "DriftOS", 6: its revision (below)}]}
//     project.cbor             the Project without its scenes
//     scene-01.cbor … scene-16.cbor
//     samples/ source/ and any file a newer build added: carried over by every save, never read here
//     frozen/ plugins/         frozen tracks' recordings, plug-in states: each save keeps those the project names
//
// Saves go through AtomicWriter (one complete bundle at every instant). A save names the dirty chunks: the others are
// hard-linked from the bundle as it is, or copied on FAT (autosave rewrites only what changed). A chunk whose schema is newer than this
// build opens the project read-only, with the reason. A chunk that fails its checksum or does not decode keeps the
// defaults for what it holds (one scene, not the project) and is reported. An unrecognized enum value keeps its default.
// Counts by chunk let a save report just the values it replaced. Worker threads only.
//
// freesp16, LiveSP16 and this app write the same manifest, so each chunk this app writes carries its writer in its
// manifest entry (5: "DriftOS", 6: the writer's chunk revision). The other apps keep an entry's extra keys when they
// carry a chunk over and drop them when they rewrite it, so an entry without the mark is a chunk another app, or a
// build of this app from before the mark, wrote last. OpenOptions::adapter lets services/universal (UNIVERSAL PROJECT
// LOADING) read and convert those chunks, for its import of another app's bundle; this app's own opens pass none.
#pragma once

#include "base/Result.h"
#include "model/Project.h"
#include "services/store/ModelCodec.h"

#include <array>
#include <bitset>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace services::store
{
inline constexpr std::string_view kBundleFormat = "freesp16-bundle";
inline constexpr int kBundleSchema = 1;  // the manifest's layout
inline constexpr int kProjectSchema = 2; // project.cbor (2: SWING 0–75 % of a step; stockSwing marks the unit's %)
inline constexpr int kSceneSchema = 2;   // scene-NN.cbor with steps beyond bar 4
// interop::sp16::kStockMixerLockImporterVersion: earlier importers read a SAMPLE track's slots 13 and 15 swapped.
inline constexpr int kStockMixerLockImporter = 12;
inline constexpr int kEntryWriterKey = 5;         // a manifest entry's writer
inline constexpr int kEntryWriterRevisionKey = 6; // … and the revision of its chunks' meaning
inline constexpr std::string_view kWriter = "DriftOS";
inline constexpr int kWriterRevision = 1;

// True when a manifest entry (as read) carries this app's writer mark.
bool writtenByThisApp(const cbor::Value& entry) noexcept;

// Reads and converts the chunks of a bundle another app wrote (services/universal). openBundle calls it with every
// chunk whose entry lacks this app's writer mark ("foreign" below): observe() on each (any thread, one call per chunk,
// never two at once for the same chunk; marked() instead for a chunk with the mark), then decide() once, then
// convert() on each foreign chunk right before it is decoded (any thread), then finish() with the decoded project. A
// chunk is -1 for project.cbor, else its scene. Nothing is called for a bundle without a foreign chunk but marked().
class ChunkAdapter
{
public:
    virtual ~ChunkAdapter() = default;
    virtual void marked(int chunk) = 0;
    virtual void observe(int chunk, const cbor::Value& value) = 0;
    virtual void decide() = 0;
    virtual void convert(int chunk, cbor::Value& value) = 0;
    virtual void finish(model::Project& project) = 0;
};

struct Dirty
{
    bool project = true;
    std::bitset<base::kScenes> scenes = std::bitset<base::kScenes>().set();
    static Dirty all() { return {}; }
    static Dirty none() { return {false, {}}; }
};

// A folder a save rebuilds (SaveOptions::folders): its files by name, each from `source` (any path; a file of the bundle
// itself too). A name tells the content: a file that the bundle has under it, of the same size, stays.
struct Folder
{
    std::string name;
    std::vector<std::pair<std::string, std::filesystem::path>> files; // (file name, source)
};

// The folder of the files that plug-ins play (plugin/clap/NamedFiles.h), which goes where samples/ goes.
inline constexpr const char* kPluginFiles = "plugin-files";

struct SaveOptions
{
    Dirty dirty = Dirty::all();
    std::string appVersion = "2";
    // Files written into the bundle beside the chunks (not in the manifest): the autosave copy's header.
    std::vector<std::pair<std::string, std::vector<std::byte>>> extraFiles {};
    // SAVE AS replaces samples and import files. An empty source means the project has never been saved.
    std::optional<std::filesystem::path> copyAssetsFrom {};
    // Folders of the bundle a save rebuilds (plugins/: the states the project names, app/PluginHost): each one holds
    // exactly its files afterwards, linked or copied from where they are; nothing else of it is carried over, unless
    // the save carries an unread scene chunk (unreadScenes).
    std::vector<Folder> folders {};
    // A new bundle made from another app's (services/universal's import): every file of that bundle but its manifest
    // and the chunks this save writes is staged as an independent copy, never a link (a link in it is not followed).
    std::optional<std::filesystem::path> copyFrom {};
    // Puts samples into the new bundle's samples/ (in `staging`) and returns the sample pool that names them there, or null:
    // the project's own. `kept`: the bundle whose samples/ the save carries over ({}: none; those of copyAssetsFrom are
    // in `staging` already). Called once, before the chunks are written. It flushes each file that it puts there.
    std::function<const std::vector<model::SampleRef>*(const std::filesystem::path& staging,
                                                       const std::filesystem::path& kept)> samples {};
    std::function<std::shared_ptr<void>()> away {}; // AtomicWriter::whileAway
    // Bundles that may hold a frozen track's recording the save finds nowhere else (no working copy, not in the bundle
    // or copyAssetsFrom): the autosave copy a restore of unsaved changes came from.
    std::vector<std::filesystem::path> recordingsFrom {};
    // Scenes whose chunk in the bundle the project was not read from whole (OpenedProject::unreadScenes). While a save
    // carries such a chunk as it is, it may name recordings and plug-in states the project does not: the save keeps
    // the bundle's recordings and the files of the folders it rebuilds that unreadFiles lists (all of them when it is
    // not set).
    std::bitset<base::kScenes> unreadScenes {};
    std::optional<std::set<std::filesystem::path>> unreadFiles {}; // OpenedProject::unreadFiles
    // When set: the scenes the save wrote from the project (dirty, or not in the bundle as its manifest lists them).
    std::bitset<base::kScenes>* written = nullptr;
};

struct OpenedProject
{
    std::unique_ptr<model::Project> project;
    DecodeReport report;
    // Rewrite these chunks on the next save without creating an edit: renamed plug-ins, corrected RETRIGGER SPEEDs.
    Dirty migrated = Dirty::none();
    // Project settings, then scenes 1–16. Damaged chunks require a new destination for a user save.
    std::bitset<1 + base::kScenes> damagedChunks {};
    bool readOnly = false;      // a chunk is newer than this build: saving would lose what it does not understand
    std::string readOnlyReason; // for the user
    // The values this build does not name (a newer build's), per chunk: project.cbor, then scene-01 … scene-16. They
    // hold their defaults in `project`, so a save that rewrites the chunk replaces them (app::Document says how many).
    std::array<int, 1 + base::kScenes> unknownValues {};
    std::vector<std::string> recovery; // what start-of-open recovery did (an interrupted save finished)
    // Scene chunks that could not be read, or did not decode without a warning: the project holds defaults for what
    // they hold, which may include frozen tracks' recordings and plug-in states. A save that carries one passes it on
    // (SaveOptions), with the bundle's files as it was opened: all such a chunk can name (unset if they could not be
    // listed).
    std::bitset<base::kScenes> unreadScenes {};
    std::optional<std::set<std::filesystem::path>> unreadFiles {};
};

std::string sceneChunkName(int scene); // "scene-01.cbor" … "scene-16.cbor"

// A project imported from a stock file before kStockMixerLockImporter holds a SAMPLE track's slot 13 as SEND AMOUNT and
// 15 as VOLUME. Its VOLUME and SEND AMOUNT locks trade places, as the unit reads them, on each track `kinds` has as a
// SAMPLE, THRU or PLUGIN track (the importer's SAMPLE table): openBundle does this to every scene saved without
// Scene::stockMixerLocks, a lock made by hand included. Returns whether a lock moved. Nothing may raise an opened
// project's origin.importer: a scene a save left unmarked would then never convert.
bool importedBeforeStockMixerLocks(const model::Project& project) noexcept;
bool swapStockMixerLocks(model::Scene& scene, const model::Scene& kinds);

// OFF SET counts 1/48 step (model::musictime::kOffsetsPerStep); earlier builds counted 1/24. A scene that holds an OFF
// SET (a track's, a cell's micro timing, an OFF SET lock or motion lane) is saved with Scene::stockOffsets, and
// openBundle converts every scene saved without it: each OFF SET doubles, within ±47
// (model::musictime::offsetFrom24ths). Older builds keep the field through their own saves. Returns whether a value
// changed.
bool holdsOffsets(const model::Scene& scene) noexcept;
bool convertOffsetsFrom24ths(model::Scene& scene) noexcept;

// SWING counts the unit's % (model::musictime::kSwingPerStep); earlier builds counted % of a step. A project whose SWING
// is not 0 is saved with ProjectSettings::stockSwing, and openBundle converts a project saved without it to what this
// returns: three times its SWING, within 225 % (model::musictime::swingFromStepPercent), except in a project an
// importer before kStockSwingImporter read from a stock file: that importer kept the stock file's number as it was, and
// the number stays (one changed by hand in an earlier build stays too: nothing here can tell the two apart). Older
// builds, freesp16 and LiveSP16 keep the field through their own saves, a SWING they change there included.
inline constexpr int kStockSwingImporter = 14; // interop::sp16::kStockTransportImporterVersion
int swingFromEarlierBuild(const model::Project& project) noexcept;

// When requested, installed records whether the destination was published even if its final sync failed.
base::Result<void> saveBundle(const model::Project& project, const std::filesystem::path& bundle,
                              const SaveOptions& options = {}, bool* installed = nullptr);
struct OpenOptions
{
    int threads = 0; // scene chunks decode on up to this many threads (0: the cores, at most 4)
    ChunkAdapter* adapter = nullptr; // reads the chunks another app wrote (nullptr: decoded as they are)
    // false: the bundle is read as it is, with no recovery of an interrupted save first (another app's bundle, which
    // this app never writes: services/universal's import).
    bool recover = true;
    // False: frozen tracks keep their recordings' references with no working copy made (an inspection, or a rewrite
    // whose save keeps the bundle's recordings), and a recording missing or damaged is no warning.
    bool recordings = true;
    // Universal Import can salvage decodable data into a separate bundle and reports the uncertainty.
    bool salvageChecksumMismatch = false;
};
base::Result<OpenedProject> openBundle(const std::filesystem::path& bundle, const OpenOptions& options = {});

// Read just the manifest for the project browser. Unrecognised or incomplete bundles have no reliable count.
struct SceneSignature
{
    std::uint64_t size;
    std::uint32_t crc;
    friend bool operator==(const SceneSignature&, const SceneSignature&) = default;
};
using SceneSignatures = std::array<SceneSignature, base::kScenes>;
std::optional<SceneSignatures> sceneSignatures(const std::filesystem::path& bundle);

// Fingerprint of the saved manifest, or an empty string when the manifest cannot be read.
std::string bundleManifestId(const std::filesystem::path& bundle);

// The CRC-32C (Castagnoli) of a chunk, as the manifest stores it.
std::uint32_t crc32c(std::span<const std::byte> bytes) noexcept;
} // namespace services::store
