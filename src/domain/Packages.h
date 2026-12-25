// SAVE AS PACKAGE (manual A p.74, PRJ-007) and EXPORT / IMPORT SCENE (the PROJECT menu): the open project as a stock .tpkg (services/interop/sp16/StockPackage.h)
// that the unit's stock firmware opens. Imported projects use the original tree in sourceBundle so other apps'
// fields survive. A new project gets a fresh stock tree. Include each sample with its .dat when present.
// Samples whose file cannot be found are left out (their tracks have none in the package; counted). The file is
// written next to the projects (<folder>/<name>.tpkg) through a staging file, so a failed save never leaves half a
// package. Blocking file I/O: message thread on request or a worker.
#pragma once

#include "base/Result.h"
#include "edit/CommandBus.h"
#include "model/Project.h"

#include <filesystem>
#include <functional>
#include <optional>
#include <string_view>

namespace domain::packages
{
struct Saved
{
    std::filesystem::path file;
    int samples = 0; // packed
    int missing = 0; // used but not found: left out
    int lost = 0;    // settings the stock format cannot hold, bars after four apart (of a scene: those of its tracks)
    int foreignLost = 0;      // changes to EMBER16's own settings that it cannot hold
    bool omittedBars = false; // the stock file omits data after bar four in an exported scene
    bool inlineOnly = false;  // another app owns .sp16x, so a stock re-save can drop the DriftOS extras
};

using SampleFile = std::function<std::optional<std::filesystem::path>(const model::SampleRef&)>;

base::Result<Saved> savePackage(const model::Project& project, std::string_view name,
                                const std::filesystem::path& folder, const SampleFile& fileOf,
                                const std::filesystem::path& sourceBundle = {});

// EXPORT SCENE: scene `scene` alone as a stock .scn (<folder>/<name>.scn; the unit's folder is Scenes/), its samples
// embedded and listed in uid.spid.
base::Result<Saved> exportScene(const model::Project& project, int scene, std::string_view name,
                                const std::filesystem::path& folder, const SampleFile& fileOf);

// IMPORT SCENE: scene 0 of `imported` (services::interop::sp16::importScenePackageFile) replaces scene `scene`; the
// pool entries its tracks use and the project lacks are added. One undo step. False: nothing to change.
// Conflicting project-wide pressure ranges leave the imported tracks' mappings disabled.
bool importScene(edit::CommandBus& bus, int scene, const model::Project& imported, bool* pressureConflict = nullptr);
} // namespace domain::packages
