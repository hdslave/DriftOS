// What a PLUGIN track's plug-in state is in the project (model Track::plugin.state: the content id of the state blob
// in the bundle's plugins/ store, "" = the plug-in's defaults). The host writes it back after an autosave of the
// plug-in's state; that is not an edit of the user's, so it is no undo step — but the scene's chunk is dirty and the
// document unsaved, so the next save carries the new id. SELECT PLUGIN and a preset load are the user's: undo steps.
#pragma once

#include "model/DrumPads.h"
#include "model/Track.h"

#include <string>
#include <string_view>

namespace edit
{
class Command;
class CommandBus;
}
namespace model
{
struct Project;
}

namespace domain::plugins
{
using model::drums::isFoundry;
using model::drums::kFoundryId;
using model::drums::kFoundryPadRoot;

// Removing a playable print requires the host to wake the original instrument, including during undo/redo.
std::unique_ptr<edit::Command> setFrozenLoop(int scene, int track, std::optional<model::FrozenLoop> clip);
std::unique_ptr<edit::Command> detachMissingLoop(const model::Project&, int scene, int track);
// A frozen track whose recording had no working copy gets `audio` (the same recording, opened again from the bundle),
// and so does every other track that names it without one. No undo step: the project names the same recording. Null
// when the track has a working copy or names another one.
std::unique_ptr<edit::Command> relinkMissingLoop(const model::Project&, int scene, int track, model::FreezeAudio audio);
// False when (scene, track) is out of range or already holds `stateId`.
bool recordPluginState(edit::CommandBus& bus, int scene, int track, const std::string& stateId);
// SELECT PLUGIN: the track's plug-in in that scene (id "" = none), starting from the plug-in's defaults; one undo step.
// Foundry puts its drums on the SCALE pads of a track whose SET SCALE was never touched, and the next plug-in takes them
// away again if they are still as Foundry put them; so with `given`, the map the leaving plug-in's key names gave (null:
// none). False when (scene, track) is out of range or already holds `id`.
bool setTrackPlugin(edit::CommandBus& bus, int scene, int track, const std::string& id, const std::string& name,
                    const model::MidiScale* given = nullptr);
// The pads of a track whose SET SCALE was never touched get `map` (model::drums::namedPadMap), one undo step. False
// when the player has set a scale, or there is no map to give.
bool givePadMap(edit::CommandBus& bus, int scene, int track, const model::MidiScale& map);
// The plug-in named its keys anew: pads still as `was` gave them follow to `now`, without an undo step.
bool followPadMap(edit::CommandBus& bus, int scene, int track, const model::MidiScale& was,
                  const model::MidiScale& now);
// The player had the plug-in name its keys, which it did not do before: untouched pads go to `map`, without an undo step.
bool turnPadMapOn(edit::CommandBus& bus, int scene, int track, const model::MidiScale& map);
// DRUM MAP chosen on a Foundry track that has no map of its own yet: its drums, not the General MIDI ones. Null on any
// other track.
std::unique_ptr<edit::Command> chooseDrumMap(const model::Project&, int scene, int track);
// Pin a HOME encoder to a plug-in parameter, or pass an empty key to follow recent edits again.
bool setHomePin(edit::CommandBus& bus, int scene, int track, int knob, std::string key);
// PRESETS (app/PluginPresets): the track's plug-in got a preset, a user preset or INIT — the state it has now and
// the bundled preset it came from (Track::plugin.preset; "" = none), one undo step. Undo brings back the state the
// project named before: the host records the live state with recordPluginState just before. False when (scene,
// track) is out of range, holds no plug-in, or already names both. `label`: a literal.
// `mark`: the preset the screens name (model::PresetMark; null = kept).
bool setTrackPreset(edit::CommandBus& bus, int scene, int track, const std::string& stateId,
                    const std::string& presetRef, std::string_view label = "LOAD PRESET",
                    const model::PresetMark* mark = nullptr);
// The preset the track's plug-in names now (after SAVE PRESET or a rename), one undo step. False when unchanged or
// there is no plug-in.
bool setTrackPresetMark(edit::CommandBus& bus, int scene, int track, const model::PresetMark& mark,
                        std::string_view label = "SAVE PRESET");
} // namespace domain::plugins
