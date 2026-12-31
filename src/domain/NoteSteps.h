// The piano roll's notes of one step (SEQUENCE ROLL): what a note track's trigger sounds, as the engine sends it
// (engine/midi_rt/MidiOutGen.cpp pitchesOf, stored pitches: semitones 0, no transpose). Stored here once, so the
// SEQUENCE fill and the roll's edits agree on what sounds. Also the other way round: how a step stores the notes that
// were played live, for REC (Recorder) and for SCALE pads put on steps (StepEdits setStepPitches). Message thread only
// (reads the document).
#pragma once

#include "base/Limits.h"
#include "base/Types.h"
#include "model/Enums.h"

#include <array>
#include <functional>
#include <optional>
#include <span>

namespace model
{
struct MidiTrack;
struct Pattern;
struct Project;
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
// An AS-1 track with the AS-1 synth preset plays NOTE alone, unless STRUM makes the step an arpeggio.
bool oneVoice(const model::Pattern&, const model::MidiTrack&, model::TrackType, int track, int step) noexcept;
// The step's sounding keys in slot order (oneVoice: the root only), empty when the step plays nothing (no FULL / HALF
// trigger, a MidiVelocity lock of 0 on a MIDI / AS-1 track). `out` takes up to kMidiNotesPerStep; returns the count.
int stepNotes(const model::Pattern&, const model::MidiTrack&, model::TrackType, int track, int step,
              std::array<StepNote, base::kMidiNotesPerStep>& out) noexcept;
// The stepNotes a PLUGIN step keeps when pads add to it, moved by its PITCH, which a pad's notes take off the step. One
// that no NOTE can hold is left out.
int keptNotes(const model::Pattern&, const model::Track&, int track, int step,
              std::array<StepNote, base::kMidiNotesPerStep>& out) noexcept;
// Whether the plug-in of a track says that `held`, a note on a step from before, stays there with `played`, a new one
// (sixteen/steps.h `keeps`). Both as the step stores them.
using NoteKeeper = std::function<bool(int scene, int track, int played, int held)>;
// The same for any track. Without a keeper Foundry's drums stay and other notes make room.
bool noteStays(const NoteKeeper&, const model::Track&, int scene, int track, int played, int held);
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
// recordedPitch, or none when a step cannot hold it as its NOTE (0–119): the step would play another note.
std::optional<int> stepKeyOf(const model::Track&, int semitones, bool ownTranspose);
// The PITCH with which a SAMPLE step replays a pad heard `semitones` above the track's PITCH (−24…+24), less the
// TRANSPOSE that playback adds to steps only. A step's own notes (`ofStep`) already had it.
double stepPitchOf(const model::Project&, base::Scope track, int semitones, bool ofStep = false);

// NOTE, STRUM and NOTE2–8 of a step that replays `keys` (1–8 different stepKeyOf notes, any order): NOTE = the lowest,
// NOTE2–8 = the others above it (0 = OFF); an AS-1 track has no NOTE2–8. No value = the step leaves it to the track:
// one SCALE pad alone (`pads`) sounded the track's own NOTE2–8 on top of its note, but a DRUM MAP pad sounded its drum
// alone and a MIDI IN key its note alone.
struct NoteLock
{
    model::LockSlot slot {};
    std::optional<double> value;
};
struct NoteLocks
{
    std::array<NoteLock, base::kMidiNotesPerStep + 1> locks {};
    std::size_t count = 0;
    const NoteLock* begin() const noexcept { return locks.data(); }
    const NoteLock* end() const noexcept { return locks.data() + count; }
};
NoteLocks stepNoteLocks(const model::Track&, std::span<const int> keys, bool pads) noexcept;
} // namespace domain
