// Addresses of the model values the domain's edits replace (edit::SetValue / edit::Exchange accessors): each names
// its target with the structural change it is (scene / track scope, pattern), so the engine forwarder rebuilds the
// right image. Scenes, tracks and patterns 0-based. Header-only.
#pragma once

#include "base/FxSlot.h"
#include "base/TrackModRoute.h"

#include "edit/Commands.h"
#include "model/Project.h"

namespace domain
{
namespace slots
{
inline model::Scene& sceneOf(model::Project& p, const edit::StructuralChange& w) noexcept
{
    return p.scenes[static_cast<std::size_t>(w.scope.scene.value() & (base::kScenes - 1))];
}
inline model::Track& trackOf(model::Project& p, const edit::StructuralChange& w) noexcept
{
    return sceneOf(p, w).tracks[static_cast<std::size_t>(w.scope.track.value() & (base::kTracks - 1))];
}
inline edit::StructuralChange trackChange(edit::Structure kind, int scene, int track) noexcept
{
    return {kind,
            base::Scope::ofTrack(base::SceneIndex {scene & (base::kScenes - 1)},
                                 base::TrackIndex {track & (base::kTracks - 1)}),
            {}};
}
inline edit::StructuralChange sceneChange(edit::Structure kind, int scene) noexcept
{
    return {kind, base::Scope::ofScene(base::SceneIndex {scene & (base::kScenes - 1)}), {}};
}
} // namespace slots

inline edit::ExchangeSlot<model::RibbonSettings> ribbonValue() noexcept
{
    return {[](model::Project& p, const edit::StructuralChange&) noexcept -> model::RibbonSettings& { return p.ribbon; },
            {edit::Structure::Ribbon, base::Scope::project(), {}}};
}

inline edit::ExchangeSlot<model::Pattern> patternValue(int scene, int pattern) noexcept
{
    return edit::patternSlot(base::SceneIndex {scene & (base::kScenes - 1)},
                             base::PatternIndex {pattern & (base::kPatterns - 1)});
}

// One effect slot: one of a track's inserts, or the scene's SEND / MASTER.
template <auto Member, std::size_t... I>
inline edit::ExchangeSlot<model::EffectSlot> busDevices(int scene, std::size_t index,
                                                       std::index_sequence<I...>) noexcept
{
    using Access = model::EffectSlot& (*)(model::Project&, const edit::StructuralChange&) noexcept;
    static constexpr std::array<Access, sizeof...(I)> access{
        +[](model::Project& p, const edit::StructuralChange& w) noexcept -> model::EffectSlot& {
            return (slots::sceneOf(p, w).*Member)[I];
        }...};
    return {access[index], slots::sceneChange(edit::Structure::Effect, scene)};
}

inline edit::ExchangeSlot<model::EffectSlot> effectValueUnaddressed(int slot, int scene, int track) noexcept
{
    using W = edit::StructuralChange;
    using P = model::Project;
    const auto address = static_cast<base::FxSlot>(slot);
    const auto scope = base::effectScope(address);
    if (scope == base::FxScope::Send && address != base::FxSlot::Send)
        return busDevices<&model::Scene::sendFxExtra>(scene, static_cast<std::size_t>(address) -
                                                     static_cast<std::size_t>(base::FxSlot::Send2),
                                                     std::make_index_sequence<base::kSendFxSlots.size() - 1>{});
    if (scope == base::FxScope::Master && address != base::FxSlot::Master)
        return busDevices<&model::Scene::masterFxExtra>(scene, static_cast<std::size_t>(address) -
                                                       static_cast<std::size_t>(base::FxSlot::Master2),
                                                       std::make_index_sequence<base::kMasterFxSlots.size() - 1>{});
    switch (static_cast<base::FxSlot>(slot))
    {
    case base::FxSlot::Fx1:
        return {[](P& p, const W& w) noexcept -> model::EffectSlot& { return slots::trackOf(p, w).insertFx[0]; },
                slots::trackChange(edit::Structure::Effect, scene, track)};
    case base::FxSlot::Fx2:
        return {[](P& p, const W& w) noexcept -> model::EffectSlot& { return slots::trackOf(p, w).insertFx[1]; },
                slots::trackChange(edit::Structure::Effect, scene, track)};
    case base::FxSlot::Fx3:
        return {[](P& p, const W& w) noexcept -> model::EffectSlot& { return slots::trackOf(p, w).insertFx[2]; },
                slots::trackChange(edit::Structure::Effect, scene, track)};
    case base::FxSlot::Fx4:
        return {[](P& p, const W& w) noexcept -> model::EffectSlot& { return slots::trackOf(p, w).insertFx[3]; },
                slots::trackChange(edit::Structure::Effect, scene, track)};
    case base::FxSlot::Fx5:
        return {[](P& p, const W& w) noexcept -> model::EffectSlot& { return slots::trackOf(p, w).insertFx[4]; },
                slots::trackChange(edit::Structure::Effect, scene, track)};
    case base::FxSlot::Fx6:
        return {[](P& p, const W& w) noexcept -> model::EffectSlot& { return slots::trackOf(p, w).insertFx[5]; },
                slots::trackChange(edit::Structure::Effect, scene, track)};
    case base::FxSlot::Send:
        return {[](P& p, const W& w) noexcept -> model::EffectSlot& { return slots::sceneOf(p, w).sendFx; },
                slots::sceneChange(edit::Structure::Effect, scene)};
    default:
        return {[](P& p, const W& w) noexcept -> model::EffectSlot& { return slots::sceneOf(p, w).masterFx; },
                slots::sceneChange(edit::Structure::Effect, scene)};
    }
}

inline edit::ExchangeSlot<model::EffectSlot> effectValue(int slot, int scene, int track) noexcept
{
    auto out = effectValueUnaddressed(slot, scene, track);
    out.where.effectSlot = slot;
    return out;
}

inline edit::ExchangeSlot<base::InsertOrder> insertOrderValue(int scene, int track) noexcept
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> base::InsertOrder& {
                return slots::trackOf(p, w).insertOrder;
            },
            slots::trackChange(edit::Structure::InsertOrder, scene, track)};
}

inline edit::ExchangeSlot<base::SendOrder> sendOrderValue(int scene) noexcept
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> base::SendOrder& {
                return slots::sceneOf(p, w).sendOrder;
            },
            slots::sceneChange(edit::Structure::InsertOrder, scene)};
}

inline edit::ExchangeSlot<base::MasterOrder> masterOrderValue(int scene) noexcept
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> base::MasterOrder& {
                return slots::sceneOf(p, w).masterOrder;
            },
            slots::sceneChange(edit::Structure::InsertOrder, scene)};
}

template <auto Member>
inline std::string& trackModDestination(model::Project& p, const edit::StructuralChange& where) noexcept
{
    return slots::trackOf(p, where).lfo.*Member;
}

inline edit::ExchangeSlot<model::Lfo> modRouting(int scene, int track) noexcept
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> model::Lfo& {
                return slots::trackOf(p, w).lfo;
            },
            slots::trackChange(edit::Structure::LfoTarget, scene, track)};
}

inline edit::ExchangeSlot<std::string> lfoDestination(int scene, int track, base::TrackModRoute route) noexcept
{
    constexpr auto access = std::array{&trackModDestination<&model::Lfo::destination>,
                                       &trackModDestination<&model::Lfo::destination2>,
                                       &trackModDestination<&model::Lfo::envelopeDestination>,
                                       &trackModDestination<&model::Lfo::aftertouchDestination>};
    return {access[static_cast<std::size_t>(route)], slots::trackChange(edit::Structure::LfoTarget, scene, track)};
}

inline edit::ExchangeSlot<model::MidiTrack> midiControlsValue(int scene, int track) noexcept
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> model::MidiTrack& {
                return slots::trackOf(p, w).midi;
            },
            slots::trackChange(edit::Structure::MidiControls, scene, track)};
}

inline edit::ExchangeSlot<model::SliceSettings> sliceValue(int scene, int track) noexcept
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> model::SliceSettings& {
                return slots::trackOf(p, w).slices;
            },
            slots::trackChange(edit::Structure::Slices, scene, track)};
}

inline edit::ExchangeSlot<model::MidiScale> midiScaleValue(int scene, int track) noexcept
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> model::MidiScale& {
                return slots::trackOf(p, w).midiScale;
            },
            slots::trackChange(edit::Structure::MidiControls, scene, track)};
}

// A track's playback block (the sample it plays and the region): a Sample change reloads the slot.
inline edit::ExchangeSlot<model::Playback> playbackValue(int scene, int track) noexcept
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> model::Playback& {
                return slots::trackOf(p, w).playback;
            },
            slots::trackChange(edit::Structure::Sample, scene, track)};
}

inline edit::ExchangeSlot<std::vector<model::SampleRef>> samplePoolValue() noexcept
{
    return {[](model::Project& p, const edit::StructuralChange&) noexcept -> std::vector<model::SampleRef>& {
                return p.samples;
            },
            {edit::Structure::Sample, base::Scope::project(), {}}};
}

inline edit::ExchangeSlot<model::MidiPortSettings> midiOutValue() noexcept
{
    return {[](model::Project& p, const edit::StructuralChange&) noexcept -> model::MidiPortSettings& {
                return p.midi.output;
            },
            {edit::Structure::MidiSettings, base::Scope::project(), {}}};
}

inline edit::ExchangeSlot<model::Track> trackValue(int scene, int track) noexcept
{
    return edit::trackSlot(base::SceneIndex {scene & (base::kScenes - 1)}, base::TrackIndex {track & (base::kTracks - 1)});
}
} // namespace domain
