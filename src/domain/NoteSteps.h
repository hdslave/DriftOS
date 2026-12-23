// The piano roll's notes of one step (SEQUENCE ROLL): what a note track's trigger sounds, as the engine sends it
// (engine/midi_rt/MidiOutGen.cpp pitchesOf, stored pitches: semitones 0, no transpose). Stored here once, so the
// SEQUENCE fill and the roll's edits agree on what sounds. Message thread only (reads the document).
#pragma once

#include "base/Limits.h"
#include "model/Enums.h"

#include <array>

namespace model
{
struct MidiTrack;
struct Pattern;
struct Track;
} // namespace model

namespace domain
{
// These locks describe the notes of a sequencer step. Automation must leave them intact.
constexpr bool stepNoteLock(model::LockSlot slot) noexcept
{
    return model::noteSlot(slot) || slot == model::LockSlot::MidiVelocity || slot == model::LockSlot::MidiLength;
}

// One sounding key of a step: its MIDI pitch and chord slot (0 = the root).
struct StepNote
{
    int pitch = 60, slot = 0;
};
// The step's sounding keys in slot order (an AS-1 track with the AS-1 synth preset: the root only), empty when the step plays nothing (no FULL / HALF
// trigger, a MidiVelocity lock of 0 on a MIDI / AS-1 track). `out` takes up to kMidiNotesPerStep; returns the count.
int stepNotes(const model::Pattern&, const model::MidiTrack&, model::TrackType, int track, int step,
              std::array<StepNote, base::kMidiNotesPerStep>& out) noexcept;
// The NOTE that replays a key or a SCALE pad as it was heard (EngineEvent::semitones): the track's NOTE + its
// semitones, less the TRANSPOSE that playback adds to steps only (ownTranspose: the track's plug-in adds it itself, to
// live notes too, so nothing comes off).
int recordedPitch(const model::Track&, int semitones, bool ownTranspose) noexcept;
// The step's sounding velocity, 0 when it plays nothing. MIDI / AS-1: the MidiVelocity lock, the track's MIDI
// VELOCITY, the cell's. PLUGIN: the cell's, or 127 with TRACK SETTING VELOCITY OFF (no MidiVelocity lock applies).
// slot (a StepNote's): that note's own velocity, its share of the step's (model::kNoteVelSlots).
int stepNoteVelocity(const model::Pattern&, const model::Track&, int track, int step, int slot = -1) noexcept;
// The step's gate in ticks (120 = one step) from the MidiLength lock or the track's LENGTH, ≥ 1. slot: that note's own,
// never longer than the step's (model::kNoteLenSlots).
int stepNoteLengthTicks(const model::Pattern&, const model::MidiTrack&, int track, int step, int slot = -1) noexcept;
} // namespace domain
