// EXTERNAL MIDI: one track type on the screens, two in the model and in every saved project.
//   TrackType::Midi   Generic MIDI with AUDIO IN off: a stock MIDI track.
//   TrackType::As1    every other SYNTH PRESET (an empty key is the stock TORAIZ AS-1), and any track that plays AUDIO IN.
// Both stay as they are in files, so stock projects, their sidecars and older versions read them as before. A track is
// moved from the first to the second when it needs to be, in the same undo step as the edit that needs it, and keeps
// its notes, controllers and motion lanes. Message thread only (reads the document).
#pragma once

#include "model/Track.h"

#include <memory>
#include <string_view>

namespace edit
{
class Command;
} // namespace edit
namespace model
{
struct Project;
} // namespace model

namespace domain::externalMidi
{
// The SYNTH PRESET a track of this type plays with. A TrackType::Midi track is Generic MIDI whatever its stored key says.
std::string_view preset(const model::Track&) noexcept;
// AUDIO IN as the track plays it (model/InputCodes.h kSynthInput*): OFF on a TrackType::Midi track.
int audioIn(const model::Track&) noexcept;

// TRACK TYPE picked on a screen: scenes::changeTrackType, plus what EXTERNAL MIDI keeps. Entering it is Generic MIDI
// with the track's controllers untouched, or the preset the track had when it last was one. Null = nothing to change:
// the track is of that type, or is an EXTERNAL MIDI track already. `dropped` = the motion lanes that went.
std::unique_ptr<edit::Command> changeType(const model::Project&, int scene, int track, model::TrackType, int& dropped,
                                          int* devices = nullptr);
// AUDIO IN set on an EXTERNAL MIDI track. Null = no change.
std::unique_ptr<edit::Command> setAudioIn(const model::Project&, int scene, int track, int mode);
// SYNTH PRESET: `next` holds the new key and its controllers. Null = not an EXTERNAL MIDI track.
std::unique_ptr<edit::Command> setPreset(const model::Project&, int scene, int track, model::MidiTrack next);
} // namespace domain::externalMidi
