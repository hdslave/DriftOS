// MIDI FX edits (ported from tristantinus's SP-16 APP, its own design): a MIDI, AS-1 or PLUGIN track's three MIDI FX
// slots (model::Track::midiFx, params/MidiFx.h) and a pattern's MIDI FX OFF per track (model::Pattern::midiFxOff).
// Every edit is one undo step: an edit::SetValue of the whole slot, reported as Structure::Effect (the engine rebuilds
// the scene's image, and with it the track's chain), or of the pattern's MIDI FX OFF row, reported as
// Structure::Pattern. Knob turns of one slot coalesce within the bus's window.
//
//   setType      the slot takes another effect with that effect's defaults (NONE = 0 empties it); its BYPASS goes off
//   setValue     value k of the slot's effect, clamped to its range
//   setBypass    the slot's BYPASS (the effect keeps its values; the notes pass it by)
//   setPatternOff the pattern plays the track's steps without its MIDI FX (pads and MIDI IN still go through them)
//
// A null command: nothing changes (or out of range). Scenes, tracks, patterns and slots 0-based. Message thread only.
#pragma once

#include "model/Enums.h"

#include <memory>

namespace edit
{
class Command;
}

namespace model
{
struct Project;
}

namespace domain::midifx
{
// The track types whose notes MIDI FX take: MIDI, AS-1 and PLUGIN.
bool takesMidiFx(model::TrackType) noexcept;

std::unique_ptr<edit::Command> setType(const model::Project&, int scene, int track, int slot, int type);
std::unique_ptr<edit::Command> setValue(const model::Project&, int scene, int track, int slot, int k, int value);
std::unique_ptr<edit::Command> setBypass(const model::Project&, int scene, int track, int slot, bool bypass);
std::unique_ptr<edit::Command> setPatternOff(const model::Project&, int scene, int pattern, int track, bool off);
} // namespace domain::midifx
