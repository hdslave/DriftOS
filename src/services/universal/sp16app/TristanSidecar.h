// UNIVERSAL PROJECT LOADING › SP-16 APP (tristantinus's SP-16 APP; revision in ../upstreams.tsv): its projects are
// stock .prj files whose nodes carry its extras as extra properties and children, with a copy of those extras in
// <name>.prj.sp16x when it saved any. The stock importer (services/interop/sp16) reads the stock tree and calls these
// with it; they live in that importer's namespace because they extend its tree. Only SP-16 APP's own-design features
// are read (ported with its author's permission). Among them: an insert effect on the SEND or MASTER bus (its
// Sp16BusFx child, while the stock node says Off), the track LFO's DEST 2 and envelope destinations on the effects it
// added, and its lock end modes, applied after a TRANSIENT's locks moved to this app's knobs. Both passes (the .prj,
// then the .prj.sp16x copy) read the same extras: what was converted once is not converted again.
#pragma once

#include "services/interop/sp16/MigrationReport.h"
#include "services/interop/sp16/ProjectSidecar.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace services::interop::sp16
{
inline constexpr std::size_t kTristanSidecarMaxChildren = 16384;

// Returns the count of supported extensions restored to the native project. `report`: where a value SP-16 APP plays
// differently here, or one this app does not have, is noted (the stock import's report), when given; a note the inline
// pass already made is not repeated.
Result<int> restoreTristanSidecar(std::span<const std::byte> bytes, const Node& stock, model::Project&,
                                  MigrationReport* report = nullptr);
int restoreTristanInline(const Node& stock, model::Project&, MigrationReport* report = nullptr);

// Only its patterns longer than 64 steps, where the project has none of its own (restoreTristanInline calls it too).
int restoreTristanSequence(const Node& stock, model::Project&);
// Reports which of its settings are not used here (restoreTristanInline does it too).
void noteTristanSettings(const Node& stock, const model::Project&, MigrationReport& report);

// `stock` with what an SP-16 APP sidecar keeps for it, back in its places: all that belongs to the project as a whole, and
// what belongs to the scenes, tracks and patterns that are still as SP-16 APP saved them. `project`: read from `stock`.
Result<Node> withTristanExtras(std::span<const std::byte> bytes, const Node& stock, const model::Project& project);

// Stock firmware saved `saved` from `package`. It removes SP-16 APP's settings, and that app cannot give them back to a
// track or pattern that was edited: they are taken out of such parts of `package` too, so they do not look switched off.
void dropMissingExtras(Node& package, const Node& saved);
// Materialize scene destinations in a fresh package as well as on an EMBER16 re-save.
bool writeTristanRoutes(Node& tree, const model::Project&, int sourceScene = -1);
// Before DriftOS writes a package: SP-16 APP's settings in `tree` (the project just exported over its original) that
// differ from `project` get its values, or are removed when they cannot hold them (reported). New routes are included.
Result<void> updateTristanExtras(Node& tree, const model::Project&, MigrationReport& report);

// Whether any part of a project has a setting of SP-16 APP's.
bool holdsTristanSettings(const Node&);

// PLUGIN tracks (TristanPlugins.cpp). Read last, after either app's other settings: DriftOS's own do not hold a track's type.
int restoreTristanPlugins(const Node& stock, model::Project&, MigrationReport* report = nullptr);
// The states that the project's PLUGIN tracks name, from the project or its sidecar, as files of its bundle.
std::vector<std::pair<std::string, std::vector<std::byte>>> tristanPluginStates(const Node& stock,
                                                                                std::span<const std::byte> sidecar,
                                                                                const model::Project&);
// For a package, as updateTristanExtras. `states`: the folder of the project's plug-in states.
void updateTristanPlugins(Node& tree, const model::Project&, const std::filesystem::path& states, MigrationReport& report,
                          int sourceScene = -1);
inline constexpr std::string_view kPluginStateFolder = "plugins"; // in a bundle (app/PluginHost)
}
