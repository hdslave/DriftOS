// The piano roll's edits of notes (sequence/Commands.md, ROLL). A step's notes can each start at a time of their own
// (StepChord.h), so a note moves alone: within its step's reach it stays in the step, further on it goes to the step it
// then starts on. A whole chord (kWholeChord) moves as one, to a step that all its notes reach.
//
// A note goes to
//   - a step without a trigger, with a copy of its old step's trigger and locks: it sounds as it did (locks left on an
//     unlit step, which play nothing, give way)
//   - a step whose trigger and locks are those of its old one, as one more note of the chord (eight at most, no pitch
//     twice). STRUM is the chord's, and the note plays with it
// and to no other step: what plays there is never replaced, and the note stays where it was. A whole chord goes to a
// step without notes only: with another chord's it would be one chord from then on. The last note that can be a step's
// NOTE (0–119) does not leave higher ones behind.
//
// Every edit is one undo step; the turns of one knob join into one. Message thread only.
#pragma once

#include "base/StepMask.h"
#include "domain/StepEdits.h"

namespace domain
{
struct RollPlace // a note of the roll: its pattern step (0-based) and chord slot (0 = NOTE)
{
    int step = 0, slot = 0; // slot kWholeChord: all of the step's
};

struct QuantizeResult
{
    int moved = 0; // notes that start at another time now
    int kept = 0;  // notes that could not go where they belong: another step's trigger or locks are there
};

inline constexpr int kOriginalTiming = 0;
// QUANTIZE: each note that sounds on `steps` goes to the nearest line of `gridTicks` (480 to the quarter note), the
// later of two as near. The lines start with the track's loop and keep their note value at every RATE; past the loop's
// end is its start. swingPercent −50…+50 moves every odd line by swing% × grid / 2. A note remembers where it was
// played (model::StepLock::takeAt), and another QUANTIZE starts from there. kOriginalTiming brings the notes back to
// it.
QuantizeResult quantizeNotes(edit::CommandBus&, TrackPattern, base::StepMask steps, int gridTicks, int swingPercent,
                             int maxSteps = base::kStepsPerPattern);

// SHIFT: the note by whole steps, or by ticks (480 to the quarter note). False: nothing moved (the end of the
// pattern, another step's trigger or locks in the way, or a chord's note that would start before the loop's top).
bool moveNoteSteps(edit::CommandBus&, TrackPattern, RollPlace note, int steps, int maxSteps = base::kStepsPerPattern);
bool moveNoteTicks(edit::CommandBus&, TrackPattern, RollPlace note, int ticks, int maxSteps = base::kStepsPerPattern);

// NOTE: the note by semitones; the step's other notes keep their pitches, and it steps over those. A whole chord goes
// as far as all its notes have room.
bool moveNotePitch(edit::CommandBus&, TrackPattern, RollPlace note, int semitones);
// Every note of the track in the pattern as it plays, by the same interval: as far as all of them have room.
bool transposeNotes(edit::CommandBus&, TrackPattern, int semitones, int maxSteps = base::kStepsPerPattern);
} // namespace domain
