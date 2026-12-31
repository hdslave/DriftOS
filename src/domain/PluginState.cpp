#include "domain/PluginState.h"

#include "base/Limits.h"
#include "domain/ModelSlots.h"
#include "edit/Command.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "model/Project.h"

#include <memory>
#include <vector>

namespace domain::plugins
{
namespace
{
class SetFrozenLoop final : public edit::Command
{
public:
    // `label`: the edit's, for its inverse, which holds the opposite.
    SetFrozenLoop(int scene, int track, std::optional<model::FrozenLoop> clip, bool detach, std::string_view label = {})
        : Command(edit::CommandKind::Other), scene_(scene), track_(track), clip_(std::move(clip)), detach_(detach),
          label_(! label.empty() ? label
                 : detach        ? "DETACH MISSING RECORDING"
                 : clip_         ? "FREEZE PLUGIN"
                                 : "UNFREEZE PLUGIN")
    {
    }
    std::string_view label() const override { return label_; }
    void requiredInstruments(edit::InstrumentTracks& slots) const override
    {
        if (! clip_ && ! detach_)
            slots.require(scene_, track_);
    }
    void apply(model::Project& p) override { p.scenes[scene_].tracks[track_].plugin.frozen = clip_; }
    std::unique_ptr<edit::Command> inverse(const model::Project& p) const override
    {
        return std::make_unique<SetFrozenLoop>(scene_, track_, p.scenes[scene_].tracks[track_].plugin.frozen, detach_,
                                               label_);
    }
    void collectChanges(edit::ChangeSet& changes) const override
    {
        changes.add(slots::trackChange(edit::Structure::Scene, scene_, track_));
    }
    std::size_t sizeBytes() const override { return sizeof(*this) + edit::heapBytes(clip_); }

private:
    int scene_, track_;
    std::optional<model::FrozenLoop> clip_;
    bool detach_;
    std::string_view label_; // a literal
};

class RelinkLoop final : public edit::Command
{
public:
    struct Place
    {
        int scene, track;
    };
    RelinkLoop(std::vector<Place> places, model::FreezeAudio audio)
        : Command(edit::CommandKind::Other), places_(std::move(places)), audio_(std::move(audio))
    {
    }
    std::string_view label() const override { return "REOPEN RECORDING"; }
    void apply(model::Project& p) override
    {
        for (const auto& [scene, track] : places_)
            if (auto& clip = p.scenes[scene].tracks[track].plugin.frozen;
                clip && ! clip->audio.file && clip->audio.id == audio_.id)
                clip->audio = audio_;
    }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; } // no undo step
    void collectChanges(edit::ChangeSet& changes) const override
    {
        for (const auto& [scene, track] : places_)
            changes.add(slots::trackChange(edit::Structure::Scene, scene, track));
    }
    std::size_t sizeBytes() const override
    {
        return sizeof(*this) + places_.capacity() * sizeof(Place) + edit::heapBytes(audio_);
    }

private:
    std::vector<Place> places_;
    model::FreezeAudio audio_;
};

class RecordState final : public edit::Command
{
public:
    RecordState(int scene, int track, std::string id)
        : Command(edit::CommandKind::Other), scene_(scene), track_(track), id_(std::move(id))
    {
    }
    std::string_view label() const override { return "PLUG-IN STATE"; }
    void apply(model::Project& p) override
    {
        p.scenes[static_cast<std::size_t>(scene_)].tracks[static_cast<std::size_t>(track_)].plugin.state = id_;
    }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; } // no undo step
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange{
            edit::Structure::PluginState, base::Scope::ofTrack(base::SceneIndex{scene_}, base::TrackIndex{track_}), {}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this) + id_.capacity(); }

private:
    int scene_, track_;
    std::string id_;
};

class FollowPadMap final : public edit::Command
{
public:
    FollowPadMap(int scene, int track, model::MidiScale map)
        : Command(edit::CommandKind::Other), slot_(midiScaleValue(scene, track)), map_(std::move(map))
    {
    }
    std::string_view label() const override { return "DRUM MAP"; }
    void apply(model::Project& p) override { slot_.get(p, slot_.where) = map_; }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; } // no undo step
    void collectChanges(edit::ChangeSet& c) const override { c.add(slot_.where); }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    edit::ExchangeSlot<model::MidiScale> slot_;
    model::MidiScale map_;
};
} // namespace

std::unique_ptr<edit::Command> setFrozenLoop(int scene, int track, std::optional<model::FrozenLoop> clip)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return {};
    return std::make_unique<SetFrozenLoop>(scene, track, std::move(clip), false);
}

std::unique_ptr<edit::Command> detachMissingLoop(const model::Project& p, int scene, int track)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return {};
    const auto& t = p.scenes[scene].tracks[track];
    if (! t.isFrozen() || t.plugin.frozen->audio.file)
        return {};
    return std::make_unique<SetFrozenLoop>(scene, track, std::nullopt, true);
}

std::unique_ptr<edit::Command> relinkMissingLoop(const model::Project& p, int scene, int track,
                                                 model::FreezeAudio audio)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks || ! audio.file)
        return {};
    const auto lacks = [&](const model::Track& t)
    { return t.isFrozen() && ! t.plugin.frozen->audio.file && t.plugin.frozen->audio.id == audio.id; };
    if (! lacks(p.scenes[scene].tracks[track]))
        return {};
    // Every track that names the recording (a paste of a frozen track shares it) lacks the same working copy.
    std::vector<RelinkLoop::Place> places;
    for (int s = 0; s < base::kScenes; ++s)
        for (int t = 0; t < base::kTracks; ++t)
            if (lacks(p.scenes[s].tracks[t]))
                places.push_back({s, t});
    return std::make_unique<RelinkLoop>(std::move(places), std::move(audio));
}

bool recordPluginState(edit::CommandBus& bus, int scene, int track, const std::string& stateId)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return false;
    if (bus.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin.state ==
        stateId)
        return false;
    bus.execute(std::make_unique<RecordState>(scene, track, stateId));
    bus.markModified({}); // dirty without an undo step (the chunk itself came with the change)
    return true;
}

bool setTrackPlugin(edit::CommandBus& bus, int scene, int track, const std::string& id, const std::string& name,
                    const model::MidiScale* given)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return false;
    const auto& target = bus.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    const auto& now = target.plugin;
    if (now.frozen || now.id == id)
        return false;
    model::PluginInstrument next;
    next.id = id;
    next.name = id.empty() ? std::string{} : name;
    const edit::ExchangeSlot<model::PluginInstrument> slot{
        [](model::Project& p, const edit::StructuralChange& w) noexcept -> model::PluginInstrument&
        { return slots::trackOf(p, w).plugin; }, slots::trackChange(edit::Structure::PluginState, scene, track)};
    auto select = edit::makeSetValue("SELECT PLUGIN", slot, std::move(next), edit::Coalesce::No);
    // Give each SCALE pad one drum regardless of the track's chord or strum. A scale the player changed stays.
    const bool give = id == kFoundryId && target.midiScale == model::MidiScale {};
    const bool take = (now.id == kFoundryId && model::drums::isFoundryPadMap(target.midiScale)) ||
                      (given != nullptr && target.midiScale == *given && target.midiScale != model::MidiScale {});
    if (give || take)
    {
        auto group = std::make_unique<edit::CommandGroup>("SELECT PLUGIN");
        group->add(std::move(select));
        group->add(edit::makeSetValue("DRUM MAP", midiScaleValue(scene, track),
                                      id == kFoundryId ? model::drums::foundryPadMap() : model::MidiScale {}, edit::Coalesce::No));
        return bus.execute(std::move(group));
    }
    return bus.execute(std::move(select));
}

bool givePadMap(edit::CommandBus& bus, int scene, int track, const model::MidiScale& map)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return false;
    const model::MidiScale untouched;
    if (map == untouched || bus.project().scenes[scene].tracks[track].midiScale != untouched)
        return false;
    return bus.execute(edit::makeSetValue("DRUM MAP", midiScaleValue(scene, track), map, edit::Coalesce::No));
}

bool followPadMap(edit::CommandBus& bus, int scene, int track, const model::MidiScale& was,
                  const model::MidiScale& now)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return false;
    if (was == model::MidiScale {} || was == now || bus.project().scenes[scene].tracks[track].midiScale != was)
        return false;
    bus.execute(std::make_unique<FollowPadMap>(scene, track, now));
    bus.markModified({}); // dirty without an undo step (the change came from the plug-in)
    return true;
}

bool turnPadMapOn(edit::CommandBus& bus, int scene, int track, const model::MidiScale& map)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return false;
    const model::MidiScale untouched;
    if (map == untouched || bus.project().scenes[scene].tracks[track].midiScale != untouched)
        return false;
    bus.execute(std::make_unique<FollowPadMap>(scene, track, map));
    bus.markModified({});
    return true;
}

std::unique_ptr<edit::Command> chooseDrumMap(const model::Project& project, int scene, int track)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return nullptr;
    const auto& target = project.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    auto scale = target.midiScale;
    if (! isFoundry(target) || scale.drumNotes != model::scales::kDefaultDrumNotes || ! scale.drumMapName.empty())
        return nullptr;
    model::drums::setFoundryPads(scale);
    return edit::makeSetValue("SCALE", midiScaleValue(scene, track), std::move(scale), edit::Coalesce::No);
}

bool setHomePin(edit::CommandBus& bus, int scene, int track, int knob, std::string key)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks || knob < 0 || knob > 1)
        return false;
    const auto& t = bus.project().scenes[scene].tracks[track];
    if (t.type != model::TrackType::Plugin || t.plugin.id.empty() || t.isFrozen())
        return false;
    auto pins = t.plugin.homePins;
    if (pins[knob] == key || (! key.empty() && pins[1 - knob] == key))
        return false;
    pins[knob] = std::move(key);
    using Pins = decltype(pins);
    const edit::ExchangeSlot<Pins> slot{
        [](model::Project& p, const edit::StructuralChange& w) noexcept -> Pins&
        { return slots::trackOf(p, w).plugin.homePins; }, slots::trackChange(edit::Structure::PluginHome, scene, track)};
    return bus.execute(edit::makeSetValue("PLUGIN HOME KNOB", slot, std::move(pins), edit::Coalesce::No));
}

bool setTrackPreset(edit::CommandBus& bus, int scene, int track, const std::string& stateId,
                    const std::string& presetRef, std::string_view label, const model::PresetMark* mark)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return false;
    const auto& now =
        bus.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin;
    if (now.frozen || now.id.empty() ||
        (now.state == stateId && now.preset == presetRef && (mark == nullptr || now.mark == *mark)))
        return false;
    model::PluginInstrument next = now;
    next.state = stateId;
    next.preset = presetRef;
    if (mark != nullptr)
        next.mark = *mark;
    const edit::ExchangeSlot<model::PluginInstrument> slot{
        [](model::Project& p, const edit::StructuralChange& w) noexcept -> model::PluginInstrument&
        { return slots::trackOf(p, w).plugin; }, slots::trackChange(edit::Structure::PluginState, scene, track)};
    bus.execute(edit::makeSetValue(label, slot, std::move(next), edit::Coalesce::No));
    return true;
}

bool setTrackPresetMark(edit::CommandBus& bus, int scene, int track, const model::PresetMark& mark,
                        std::string_view label)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return false;
    const auto& now =
        bus.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin;
    return setTrackPreset(bus, scene, track, now.state, now.preset, label, &mark);
}
} // namespace domain::plugins
