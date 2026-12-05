// The native project bundle (plan §11.1):
//
//   <name>.sixteen/
//     manifest.cbor            {1: format "freesp16-bundle", 2: bundle schema, 3: app version,
//                               4: [{1: chunk file, 2: chunk schema, 3: size, 4: crc32c}]}
//     project.cbor             the Project without its scenes
//     scene-01.cbor … scene-16.cbor
//     plugins/ samples/ source/ and any file a newer build added: carried over by every save, never read here
//
// Saves go through AtomicWriter (one complete bundle at every instant). A save names the dirty chunks: the others are
// hard-linked from the bundle as it is (autosave rewrites only what changed). A chunk whose schema is newer than this
// build opens the project read-only, with the reason. A chunk that fails its checksum or does not decode keeps the
// defaults for what it holds (one scene, not the project) and is reported. Worker threads only.
#pragma once

#include "base/Result.h"
#include "model/Project.h"
#include "services/store/ModelCodec.h"

#include <bitset>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace services::store
{
inline constexpr std::string_view kBundleFormat = "freesp16-bundle";
inline constexpr int kBundleSchema = 1;  // the manifest's layout
inline constexpr int kProjectSchema = 2; // project.cbor (2: SWING in % of a step, 0–75)
inline constexpr int kSceneSchema = 1;   // scene-NN.cbor

struct Dirty
{
    bool project = true;
    std::bitset<base::kScenes> scenes = std::bitset<base::kScenes>().set();
    static Dirty all() { return {}; }
    static Dirty none() { return {false, {}}; }
};

struct SaveOptions
{
    Dirty dirty = Dirty::all();
    std::string appVersion = "2";
    // Files written into the bundle beside the chunks (not in the manifest): the autosave copy's header.
    std::vector<std::pair<std::string, std::vector<std::byte>>> extraFiles {};
    // SAVE AS replaces samples and import files. An empty source means the project has never been saved.
    std::optional<std::filesystem::path> copyAssetsFrom {};
    // Bundles that may hold a frozen track's recording the save finds nowhere else (no working copy, not in the bundle
    // or copyAssetsFrom): the autosave copy a restore of unsaved changes came from.
    std::vector<std::filesystem::path> recordingsFrom {};
    // Scenes whose chunk in the bundle the project was not read from whole (OpenedProject::unreadScenes). While a save
    // carries such a chunk as it is, it may name recordings the project does not: the save keeps every recording.
    std::bitset<base::kScenes> unreadScenes {};
};

struct OpenedProject
{
    std::unique_ptr<model::Project> project;
    DecodeReport report;
    bool readOnly = false;      // a chunk is newer than this build: saving would lose what it does not understand
    std::string readOnlyReason; // for the user
    std::vector<std::string> recovery; // what start-of-open recovery did (an interrupted save finished)
    // Scene chunks that could not be read, or did not decode without a warning: the project holds defaults for what
    // they hold, which may include frozen tracks' recordings. A save that carries one passes it on (SaveOptions).
    std::bitset<base::kScenes> unreadScenes {};
};

std::string sceneChunkName(int scene); // "scene-01.cbor" … "scene-16.cbor"

base::Result<void> saveBundle(const model::Project& project, const std::filesystem::path& bundle,
                              const SaveOptions& options = {});
struct OpenOptions
{
    int threads = 0; // scene chunks decode on up to this many threads (0: the cores, at most 4)
    // False: frozen tracks keep their recordings' references with no working copy made (an inspection, or a rewrite
    // whose save keeps the bundle's recordings), and a recording missing or damaged is no warning.
    bool recordings = true;
};
base::Result<OpenedProject> openBundle(const std::filesystem::path& bundle, const OpenOptions& options = {});

// The CRC-32C (Castagnoli) of a chunk, as the manifest stores it.
std::uint32_t crc32c(std::span<const std::byte> bytes) noexcept;
} // namespace services::store
