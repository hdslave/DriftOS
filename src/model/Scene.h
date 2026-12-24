// One scene: 16 tracks, 16 patterns, Send and Master FX, routing, AFS (plan §4.1; stock SceneData).
#pragma once

#include "base/Limits.h"
#include "model/Pattern.h"
#include "model/Track.h"

#include <array>
#include <optional>
#include <string>

namespace model
{
struct SceneRouting // RoutingData
{
    AssignMode assignMode = AssignMode::MasterPlus6;
    int headphoneSource = 0; // HP CUE: 0 = master, else a pair/channel
    FxMode fxMode = FxMode::Both;
    Unknown unknown {};
    friend bool operator== (const SceneRouting&, const SceneRouting&) = default;
};

struct AfsSettings // the analog filter send (stock DaveSmith*): per project and per scene (A p.24)
{
    bool enabled = false;
    AfsRouteMode routeMode = AfsRouteMode::Off; // OFF = never set: read it through route()
    int sendMode = 0;
    int sendTrack = -1; // −1 = none
    Unknown unknown {};
    // MASTER until a track is chosen, as the stock software makes it. No screen offers OFF.
    AfsRouteMode route() const noexcept { return routeMode == AfsRouteMode::Off ? AfsRouteMode::Master : routeMode; }
    friend bool operator== (const AfsSettings&, const AfsSettings&) = default;
};

struct Scene
{
    std::string name {};
    int colour = -1;              // −1 = none
    std::optional<double> bpm {}; // none = the project tempo
    int masterVolume = -1;        // -1 = the project's level
    std::array<Track, base::kTracks> tracks;
    std::array<Pattern, base::kPatterns> patterns;
    EffectSlot sendFx {};
    EffectSlot masterFx {};
    std::array<EffectSlot, 4> rackFx {}; // Legacy scene tag 12, retained for project round-trips only.
    std::array<EffectSlot, base::kSendFxSlots.size() - 1> sendFxExtra {};
    std::array<EffectSlot, 4> sendBFx {}; // Retired send devices stored by older projects.
    std::array<EffectSlot, base::kMasterFxSlots.size() - 1> masterFxExtra {};
    base::SendOrder sendOrder = base::kDefaultSendOrder; // the order each bus's devices run in, as Track::insertOrder
    base::MasterOrder masterOrder = base::kDefaultMasterOrder;
    SceneRouting routing {};
    std::optional<AfsSettings> afs {}; // none = the project's
    std::optional<bool> stockEnvelopeTiming {}; // none = use the project origin
    FollowRule follow {}; // FOLLOW ACTIONS: after COUNT plays (or bars) of the scene
    // Only in a saved scene of a project imported before importer 12: its VOLUME and SEND AMOUNT locks are already as
    // the unit reads them (store::saveBundle writes it, store::openBundle reads it and clears it).
    bool stockMixerLocks = false;
    // Only in a saved scene that holds an OFF SET: its OFF SET values (the tracks', the cells' micro timing, the locks)
    // count 1/48 step. Earlier builds counted 1/24 step, and opening a scene saved without it converts them
    // (store::saveBundle writes it, store::openBundle reads it and clears it).
    bool stockOffsets = false;
    Unknown unknown {};
    friend bool operator== (const Scene&, const Scene&) = default;
};
} // namespace model
