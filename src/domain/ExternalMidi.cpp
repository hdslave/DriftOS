#include "domain/ExternalMidi.h"

#include "domain/ModelSlots.h"
#include "domain/SceneOps.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "model/Project.h"

#include <utility>

namespace domain::externalMidi
{
namespace
{
using model::TrackType;

const model::Track* find(const model::Project& p, int scene, int track) noexcept
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return nullptr;
    return &p.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
}

std::unique_ptr<edit::Command> param(params::ParamId id, int scene, int track, double value,
                                     edit::Coalesce coalesce = edit::Coalesce::No)
{
    return std::make_unique<edit::SetParam>(
        id, base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track}), value, coalesce);
}

std::unique_ptr<edit::Command> controls(int scene, int track, model::MidiTrack next)
{
    return edit::makeSetValue("SYNTH PRESET", domain::midiControlsValue(scene, track), std::move(next),
                              edit::Coalesce::No);
}

std::unique_ptr<edit::Command> controls(int scene, int track, const model::MidiTrack& now, std::string_view key)
{
    auto next = now;
    next.synthPreset = key;
    return controls(scene, track, std::move(next));
}
} // namespace

std::string_view preset(const model::Track& t) noexcept
{
    if (t.type == TrackType::Midi)
        return model::kGenericSynthPreset;
    return model::isAs1SynthPreset(t.midi.synthPreset) ? model::kAs1SynthPreset : std::string_view(t.midi.synthPreset);
}

int audioIn(const model::Track& t) noexcept
{
    return t.type == TrackType::As1 ? t.synthInput : 0;
}

std::unique_ptr<edit::Command> changeType(const model::Project& p, int scene, int track, TrackType type, int& dropped,
                                          int* devices)
{
    dropped = 0;
    const auto* now = find(p, scene, track);
    if (now == nullptr || now->type == type)
        return {};
    const bool was = model::isExternalMidi(now->type);
    if (model::isExternalMidi(type))
    {
        if (was)
            return {};
        type = now->midi.synthPreset.empty() ? TrackType::Midi : TrackType::As1;
    }
    auto change = scenes::changeTrackType(p, scene, track, static_cast<double>(type), dropped, devices);
    if (! change)
        change = param(params::ParamId::TrackType, scene, track, static_cast<double>(type), edit::Coalesce::Yes);
    // Leaving: the key says what the track comes back as. The stock AS-1's is empty in a stock project, and a
    // TrackType::Midi track may hold a key it does not play.
    const auto key = now->type == TrackType::Midi ? std::string_view {} : preset(*now);
    if (! was || now->midi.synthPreset == key)
        return change;
    auto group = std::make_unique<edit::CommandGroup>("TRACK TYPE");
    group->add(std::move(change));
    group->add(controls(scene, track, now->midi, key));
    return group;
}

std::unique_ptr<edit::Command> setAudioIn(const model::Project& p, int scene, int track, int mode)
{
    const auto* now = find(p, scene, track);
    if (now == nullptr || ! model::isExternalMidi(now->type) || audioIn(*now) == mode)
        return {};
    if (now->type == TrackType::As1)
        return param(params::ParamId::TrackSynthInput, scene, track, mode, edit::Coalesce::Yes);
    auto group = std::make_unique<edit::CommandGroup>("AUDIO IN");
    group->add(param(params::ParamId::TrackType, scene, track, static_cast<double>(TrackType::As1)));
    group->add(controls(scene, track, now->midi, model::kGenericSynthPreset));
    group->add(param(params::ParamId::TrackSynthInput, scene, track, mode));
    return group;
}

std::unique_ptr<edit::Command> setPreset(const model::Project& p, int scene, int track, model::MidiTrack next)
{
    const auto* now = find(p, scene, track);
    if (now == nullptr || ! model::isExternalMidi(now->type))
        return {};
    auto change = controls(scene, track, std::move(next));
    if (now->type == TrackType::As1)
        return change;
    auto group = std::make_unique<edit::CommandGroup>("SYNTH PRESET");
    group->add(param(params::ParamId::TrackType, scene, track, static_cast<double>(TrackType::As1)));
    group->add(std::move(change));
    if (now->synthInput != 0) // stored, not played until now
        group->add(param(params::ParamId::TrackSynthInput, scene, track, 0));
    return group;
}
} // namespace domain::externalMidi
