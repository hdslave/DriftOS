#include "domain/ParamReferences.h"

#include "domain/FxEdits.h"
#include "domain/ModelSlots.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "model/PluginMotion.h"
#include "model/Project.h"

#include <algorithm>
#include <string>

namespace domain::plugins
{
namespace
{
constexpr std::string_view kLabel = "CLEAR PARAMETER";

bool holds(const model::Project& p, const PluginPlace& place, std::string_view id)
{
    if (! place.slot)
    {
        const auto& t = p.scenes[static_cast<std::size_t>(place.scene)].tracks[static_cast<std::size_t>(place.track)];
        return t.type == model::TrackType::Plugin && t.plugin.id == id;
    }
    const auto& fx = fxSlotOf(p, static_cast<int>(*place.slot), place.scene, place.track);
    return fx.type == model::EffectType::Plugin && fx.plugin.id == id;
}

template <typename List, typename Gone>
bool dropFrom(List& list, Gone gone)
{
    return std::erase_if(list, gone) != 0;
}

void clearMidiLinks(edit::CommandGroup& group, const model::Project& p, const PluginPlace& place, std::string_view id,
                    std::string_view param)
{
    const bool perTrack = ! place.slot || base::effectScope(*place.slot) == base::FxScope::Track;
    const auto key = place.slot ? std::string(base::effectSlotPrefix(*place.slot)) + ".plugin" : std::string("plugin");
    const auto elsewhere = [&](int linkTrack) {
        for (int s = 0; s < base::kScenes; ++s)
            for (int t = 0; t < (perTrack ? base::kTracks : 1); ++t)
            {
                if (perTrack && linkTrack >= 0 && t != linkTrack)
                    continue;
                if (s == place.scene && (! perTrack || t == place.track))
                    continue;
                if (holds(p, {s, t, place.slot}, id))
                    return true;
            }
        return false;
    };
    auto links = p.midiLearn;
    if (dropFrom(links, [&](const model::MidiLearn& l) {
            return l.param == key && l.pluginId == id && l.pluginParam == param &&
                   (l.track < 0 || (perTrack && l.track == place.track)) && ! elsewhere(l.track);
        }))
    {
        using Links = decltype(links);
        const edit::ExchangeSlot<Links> slot {
            [](model::Project& project, const edit::StructuralChange&) noexcept -> Links& { return project.midiLearn; },
            {edit::Structure::MidiLearn, base::Scope::project(), {}}};
        group.add(edit::makeSetValue(kLabel, slot, std::move(links), edit::Coalesce::No));
    }
}
} // namespace

std::unique_ptr<edit::Command> clearParamReferences(const model::Project& p, const PluginPlace& place,
                                                    std::string_view id, std::uint32_t param, ParamReferences which)
{
    if (place.scene < 0 || place.scene >= base::kScenes || place.track < 0 || place.track >= base::kTracks ||
        id.empty() || ! holds(p, place, id))
        return nullptr;
    const auto& scene = p.scenes[static_cast<std::size_t>(place.scene)];
    const auto& track = scene.tracks[static_cast<std::size_t>(place.track)];
    const auto decimal = std::to_string(param);
    const int insert = place.slot ? base::insertFxUnit(*place.slot) : -1;
    const bool onTrack = ! place.slot || insert >= 0; // SEND and MASTER have no automation and no track modulation
    auto group = std::make_unique<edit::CommandGroup>(std::string(kLabel));

    if (onTrack && (which.automation || which.everything))
    {
        auto lanes = track.motion;
        const auto key = model::pluginmotion::key(insert, id, param);
        if (dropFrom(lanes, [&](const model::MotionLane& l) { return l.param == key; }))
        {
            using Lanes = decltype(lanes);
            const edit::ExchangeSlot<Lanes> slot {
                [](model::Project& project, const edit::StructuralChange& w) noexcept -> Lanes&
                { return slots::trackOf(project, w).motion; },
                slots::trackChange(edit::Structure::Motion, place.scene, place.track)};
            group->add(edit::makeSetValue(kLabel, slot, std::move(lanes), edit::Coalesce::No));
        }
        const auto clip = [&](const model::PluginClip& c) {
            return c.track == place.track && c.insert == insert && c.pluginId == id && c.symbol.empty() &&
                   c.paramId == param;
        };
        for (int n = 0; n < base::kPatterns; ++n)
        {
            const auto& pattern = scene.patterns[static_cast<std::size_t>(n)];
            if (std::none_of(pattern.pluginClips.begin(), pattern.pluginClips.end(), clip))
                continue;
            auto next = pattern;
            dropFrom(next.pluginClips, clip);
            group->add(edit::makeSetValue(kLabel, patternValue(place.scene, n), std::move(next), edit::Coalesce::No));
        }
    }
    if (onTrack && (which.modulation || which.everything))
    {
        auto lfo = track.lfo;
        if (dropFrom(lfo.links, [&](const model::ModLink& l) {
                return l.insert == insert && l.pluginId == id && l.symbol.empty() && l.paramId == param;
            }))
            group->add(edit::makeSetValue(kLabel, modRouting(place.scene, place.track), std::move(lfo),
                                          edit::Coalesce::No));
    }
    if (which.everything)
    {
        if (! place.slot)
        {
            auto pins = track.plugin.homePins;
            std::replace(pins.begin(), pins.end(), decimal, std::string {});
            if (pins != track.plugin.homePins)
            {
                using Pins = decltype(pins);
                const edit::ExchangeSlot<Pins> slot {
                    [](model::Project& project, const edit::StructuralChange& w) noexcept -> Pins&
                    { return slots::trackOf(project, w).plugin.homePins; },
                    slots::trackChange(edit::Structure::PluginHome, place.scene, place.track)};
                group->add(edit::makeSetValue(kLabel, slot, std::move(pins), edit::Coalesce::No));
            }
        }
        else
            for (int axis = 0; axis < 2; ++axis)
                if (auto change = clearFxPluginAxis(p, static_cast<int>(*place.slot), place.scene, place.track, axis, param))
                    group->add(std::move(change));
        clearMidiLinks(*group, p, place, id, decimal);
    }
    if (group->empty())
        return nullptr;
    return group;
}
} // namespace domain::plugins
