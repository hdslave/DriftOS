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

namespace services::interop::sp16
{
inline constexpr std::size_t kTristanSidecarMaxChildren = 16384;

// Returns the count of supported extensions restored to the native project. `report`: where a value SP-16 APP plays
// differently here, or one this app does not have, is noted (the stock import's report), when given; a note the inline
// pass already made is not repeated.
Result<int> restoreTristanSidecar(std::span<const std::byte> bytes, const Node& stock, model::Project&,
                                  MigrationReport* report = nullptr);
int restoreTristanInline(const Node& stock, model::Project&, MigrationReport* report = nullptr);
}
