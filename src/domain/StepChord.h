// A step's notes as notes of their own (the piano roll, the recorder): what each plays, read out of the step's trigger
// and locks and written back into them. A step holds up to eight notes of different pitches; NOTE is one of them and
// NOTE2–8 lie as offsets around it. The step's VELOCITY and LENGTH are its loudest and its longest note's, its OFF SET
// is where its first note starts, and a note that differs holds its own (model::kNoteVelSlots, kNoteLenSlots,
// kNoteDelaySlots). Message thread only.
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstddef>
#include <optional>

namespace model
{
struct Pattern;
struct Track;
} // namespace model

namespace domain
{
inline constexpr int kRollTicksPerStep = 120; // 480 to the quarter note
// Notes' starts are kept to half a tick: the roll edits one tick, over an OFF SET of odd 1/48 steps.
inline constexpr int kStartGrain = 2 * kRollTicksPerStep;

// A step's notes as they sound, by NOTE slot (0 = silent). A velocity keeps its fraction, so a chord keeps its balance
// through a long drag.
struct StepLevels
{
    std::array<double, base::kMidiNotesPerStep> velocity {}, length {};
};
StepLevels levelsOf(const model::Pattern&, const model::Track&, int track, int step) noexcept;
// The step's VELOCITY and LENGTH become its loudest and its longest note's; the other notes hold their own.
void storeLevels(model::Pattern&, const model::Track&, int track, int step, const StepLevels&);
double storedLength(const model::Pattern&, const model::Track&, int track, int step) noexcept;
// Everything one note of a step holds for itself.
void clearOwnValues(model::Pattern&, int step, int track, std::size_t slot);

// Where a note was played before QUANTIZE moved it: 1/16 notes after the grid point of the step `step` steps away.
struct Take
{
    int step = 0;
    double at = 0.0;
    friend bool operator== (const Take&, const Take&) = default;
};
struct ChordNote
{
    int pitch = 60, slot = 0;            // slot: 0 = NOTE, 1–7 = NOTE2–8; −1 = a new note, any free slot
    double at = 0.0;                     // its start in 1/16 notes after the step's grid point (OFF SET and its own delay)
    double velocity = 100.0, length = 1; // 1–127, its fraction kept; steps
    std::optional<Take> take {};
};
struct StepChord
{
    std::array<ChordNote, base::kMidiNotesPerStep> notes {};
    int count = 0;

    const ChordNote* find(int pitch) const noexcept;
    const ChordNote* bySlot(int slot) const noexcept;
    ChordNote* bySlot(int slot) noexcept;
    void remove(int pitch) noexcept;
    bool add(const ChordNote&) noexcept; // false: full, or the pitch is there
};
// trackOffset: the track's OFF SET (1/48), which a step without one of its own plays at.
int playedOffset(const model::Pattern&, int track, int step, int trackOffset) noexcept; // the step's, −47…47
StepChord chordOf(const model::Pattern&, const model::Track&, int track, int step, int trackOffset) noexcept;
bool opensLoop(const model::Pattern&, int track, int step) noexcept; // it is the first step of the track's loop
// Writes the notes over those the (triggered) step had; its trigger type, retrigger and other locks stay. False, and
// the pattern unchanged, when no note can be the step's NOTE (0–119).
bool storeChord(model::Pattern&, const model::Track&, int track, int step, const StepChord&, int trackOffset);
} // namespace domain
