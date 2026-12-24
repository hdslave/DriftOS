// SEQUENCE edits of one track's steps (sequence/Commands.md; v1 core/commands/perf/ShiftSteps,
// core/commands/sequencer clearTriggers / quantizeOffsets, ui/input/steps StepController). Each edit is one undo step
// on the CommandBus: the pattern is rewritten as a whole (edit::SetValue<Pattern>, exact undo), consecutive SHIFT
// detents of one pattern coalesce into one step (SEQ-036, EDT-U2), CLEAR and QUANTIZE never coalesce.
//
//   shiftSteps      rotates the track's cells by `detents` steps inside SHIFT AREA (BAR b = steps 16b … 16b + 15
//                   clipped to the pattern length, ALL = the whole pattern), circularly; the track's step locks
//                   travel with their cells
//   clearTriggers   the masked steps of a bar lose their trigger and their locks (v1 clearCell)
//   quantizeOffsets the masked steps' micro timing (the cell's OFF SET and an OFF SET lock) back to the grid
//   toggleStep      a step key in STEP entry: an empty step gets a trigger of the entry type, a set one is cleared
//   setStepPitches  steps take the pitches of SCALE pads, stored as REC stores the same pads
//
// Steps are 0-based pattern steps; masks are per bar (bit n = step n of the bar). Message thread only.
#pragma once

#include "base/Limits.h"
#include "base/StepMask.h"

#include "base/Types.h"
#include "model/Enums.h"
#include "params/ParamSpec.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace engine::seq
{
struct GenPosition;
}

namespace edit
{
class Command;
class CommandBus;
struct StepAt;
}

namespace model
{
struct Project;
struct Pattern;
struct StepLock;
struct Track;
}

namespace domain
{
// Where the edits apply: a track of a pattern of a scene (0-based).
struct TrackPattern
{
    int scene = 0, pattern = 0, track = 0;
};

// The steps a SHIFT rotates for a pattern of `length` steps: [first, first + count) (count 0 = nothing; bar −1 = ALL).
struct StepRange
{
    int first = 0, count = 0;
};
StepRange shiftRange(int length, int bar) noexcept;

// The pattern steps of `bar` (0–7) selected by `mask` (bit n = step n of the bar).
base::StepMask barSteps(int bar, std::uint32_t mask) noexcept;

// Triggers (non-empty cells) of the track among the pattern steps in `steps` (bit s = step s).
int countTriggers(const model::Pattern&, int track, base::StepMask steps) noexcept;

// False when nothing changed (no command was executed). maxSteps: BAR MODE's longest pattern (model/BarMode.h): ALL
// rotates the steps that play.
bool shiftSteps(edit::CommandBus&, TrackPattern, int bar, int detents, int maxSteps = base::kStepsPerPattern);
// The number of steps cleared / quantized.
int clearTriggers(edit::CommandBus&, TrackPattern, base::StepMask steps);
int quantizeOffsets(edit::CommandBus&, TrackPattern, base::StepMask steps);
// Independent events use 480 ticks per quarter. Zero restores their original timing.
struct RollTiming;
bool editRollTiming(edit::CommandBus&, TrackPattern, RollTiming&, int span, base::StepMask,
                    int gridTicks, int swingPercent, int& skipped);
// ROLL QUANTIZE (the note track's dialog): each triggered step moves to the nearest line of `grid` within its OFF SET
// range, the later of two as near. `grid` counts 1/48 of a 1/16 step: 48 = 1/16, 24 = 1/32, 32 = 1/16T. Its lines
// start with the track's loop and keep their note value at every RATE, so straight sixteenths on 1/16T become a
// shuffle. swingPercent −50…+50 moves every odd line later (+) or earlier (−) by swing% × grid / 2. A moved step's
// OFF SET lock is dropped and the new offset lives in its cell. Returns the steps moved (0 = no undo step).
int quantizeNoteStarts(edit::CommandBus&, TrackPattern, base::StepMask steps, int grid, int swingPercent);
// Slice index selected by a valid slice lock on a playing FULL step, or -1.
int sequencedSlice(const model::Pattern&, const model::StepLock&, int sliceCount) noexcept;
// Replace only existing slice numbers. All replacements in a bar share one undo step.
int randomizeSlices(edit::CommandBus&, TrackPattern, base::StepMask steps, int sliceCount);
// Give steps of a SAMPLE track a slice (0-based), as one undo step. Each becomes a FULL trigger if it is not one: an
// unlit step starts fresh, any other keeps its velocity, timing and other locks. Steps past the pattern's length are
// left alone. Returns the steps changed.
int setStepSlice(edit::CommandBus&, TrackPattern, base::StepMask steps, int slice);
// Replace one cell and its locks as a single edit, including any locks on a previously unlit step.
bool replaceStepTrigger(edit::CommandBus&, TrackPattern, int step, model::Trig);

// The pitches of SCALE pads on a track, in the order the pads were hit: semitones above the track's own pitch, as the
// engine's note carries them.
struct PadPitches
{
    std::array<int, base::kPads> semitones {};
    std::size_t count = 0;
    bool ownTranspose = false; // the track's plug-in adds TRANSPOSE to the pads as to the steps (recordedPitch)
    void add(int pitch) noexcept
    {
        if (count < semitones.size())
            semitones[count++] = pitch;
    }
};
// What SCALE pad `pad` (0–15) plays on the track (SET SCALE, engine::notes::scalePadSemitones). None: a DRUM MAP pad
// that is OFF, or a track whose steps hold no pitch (THRU, a frozen plug-in).
std::optional<int> scalePadSemitones(const model::Track&, int pad) noexcept;
// Put the pads' pitches on steps, as one undo step, stored as REC stores the same pads: on a MIDI or PLUGIN track the
// pads are the step's chord, an AS-1 or SAMPLE track keeps the last one. An unlit step starts fresh with an `entry`
// trigger (FULL or HALF), a PARAM step becomes one, any other keeps its trigger, velocity, timing and other locks. A
// Foundry step in `overdub` keeps its drums and gets the pads' as well. The pads' notes play at the step's velocity and
// LENGTH. Steps past the pattern's length are left alone. Returns the steps changed (0 also when no step can hold the
// pitch).
int setStepPitches(edit::CommandBus&, TrackPattern, base::StepMask steps, const PadPitches&, model::Trig entry,
                   base::StepMask overdub = {});
// STEP entry (v1 StepController): true when a trigger was set, false when one was cleared. A new FULL or HALF trigger
// takes `pitches`.
bool toggleStep(edit::CommandBus&, TrackPattern, int step, model::Trig entry, const PadPitches& pitches = {});

// ROLL (sequence/Commands.md; the piano roll's edits of a note track's steps, NoteSteps.h): each edit is one undo
// step on the CommandBus. Steps are 0-based pattern steps; slots are chord slots (0 = the root).
// moveStep: the trigger and its locks move from one step to another (false: the target holds a trigger already; the
// target's own locks give way to the moved ones).
// Consecutive moves of one pattern coalesce into one step, as SHIFT detents do.
// addStepNote: pitch 0–127 sounds on the step (an empty or PARAM step gets a trigger of the entry type and a NOTE
// lock, a silenced trigger the NOTE lock, and the step loses any NOTE2–8 lock and a MidiVelocity lock of 0; a sounding
// step takes the pitch as a chord member when a slot is free — false when the step is full, the pitch already sounds
// there, or the track plays the AS-1 profile with a note already).
// removeStepNote: the slot's note stops sounding (a chord member takes a NOTE lock of 0 = OFF, the root of an
// otherwise silent step clears the step's trigger and locks — false for the root of a sounding chord: clear the
// step instead).
bool moveStep(edit::CommandBus&, TrackPattern, int from, int to);
bool addStepNote(edit::CommandBus&, TrackPattern, int step, int pitch, model::Trig entry);
bool addRollEvent(edit::CommandBus&, TrackPattern, int step, int pitch, model::Trig entry);
bool editNoteEvent(edit::CommandBus&, TrackPattern, int slot, int field, int value);
bool removeStepNote(edit::CommandBus&, TrackPattern, int step, int slot);
// One sounding note's own velocity (1–127) or length (0.25–64 steps); the others keep what they sound with. The step's
// VELOCITY and LENGTH become its loudest and its longest note's (model::kNoteVelSlots), so on a step of one note they
// are the note's. Velocity with slot −1: the whole chord, its balance kept. The changes of one knob turn or drag are
// one undo step. False when nothing changed: the slot is silent, or every note of the track plays at 127 (a PLUGIN
// track with TRACK SETTING VELOCITY OFF).
bool setNoteVelocity(edit::CommandBus&, TrackPattern, int step, int slot, int velocity);
bool setNoteLength(edit::CommandBus&, TrackPattern, int step, int slot, double steps);
// LENGTH set on a step by hand: adds the edits that move the notes with a length of their own as far as the step's
// LENGTH goes (0.25–64 steps), so a chord keeps its shape. None for a step whose notes are equal.
void moveNoteLengths(const model::Project&, const edit::StepAt&, double length,
                     std::vector<std::unique_ptr<edit::Command>>& edits);

// MOTION (motion/Commands.md): one step's lock of a slot, a slot's every lock, or every lock of the track (no slot)
// in the pattern. These operations and lockedSlots skip sequencer note data. Returns the number removed.
int clearLocks(edit::CommandBus&, TrackPattern, int slot, int step = -1);
int clearAllLocks(edit::CommandBus&, TrackPattern);
// Bit s = lock slot s holds a lock of the track on a step < length (as BAR MODE plays it); steps: bit n = step n holds
// one; high: bit s − 64 = slot s (64–127, the GRAIN knobs) holds one.
std::uint64_t lockedSlots(const model::Pattern&, int track, base::StepMask* steps = nullptr,
                          std::uint64_t* high = nullptr, int maxSteps = base::kStepsPerPattern) noexcept;

// POLYMETER (model::TrackLoops; ported from tristantinus's SP-16 APP): the track's loop [start, start + length) in the
// pattern (0-based; the whole pattern is stored as length 0, so it keeps following the pattern's LENGTH), its RATE,
// and the pattern's RESET. Knob turns of one pattern coalesce into one undo step. False when nothing changed.
bool setTrackLoop(edit::CommandBus&, TrackPattern, int start, int length, int maxSteps = base::kStepsPerPattern);
bool setTrackRate(edit::CommandBus&, TrackPattern, model::TrackRate);
bool setLoopReset(edit::CommandBus&, TrackPattern, model::PhaseReset);
// The stored loop a request becomes (the pure rule of setTrackLoop): start 0–127, length 1–128 within the pattern; the
// whole pattern as it plays (BAR MODE's maxSteps) → {0, 0}.
void storeLoop(model::Pattern&, int track, int start, int length, int maxSteps = base::kStepsPerPattern) noexcept;

// WRITE STEPS captures the audible cycle within BAR MODE and the track loop, in its own undo step.
// Steps the cell silences lose their locks. A retained step keeps its own locks, even on a newly voiced hit.
int writeGenerative(edit::CommandBus&, TrackPattern, const engine::seq::GenPosition&,
                    int maxSteps = base::kStepsPerPattern, double liveBpm = 0.0);

// The pure rewrites the commands apply (tests, previews).
void rotateTrack(model::Pattern&, int track, StepRange, int detents) noexcept;
int clearSteps(model::Pattern&, int track, base::StepMask steps);
int zeroOffsets(model::Pattern&, int track, base::StepMask steps);
int snapNoteOffsets(model::Pattern&, int track, base::StepMask steps, int grid, int swingPercent);

// Edits that belong to a generator's GROOVE, for the caller to run as one undo step.
struct GenerateEdit
{
    base::Scope track;
    params::ParamId id{};
    int value = 0;
};
// What the first edit of an untouched generator brings: the groove, style, beats and rolls of the kit already playing
// in the scene, and its MY PARTS. Empty without one, and once the generator has been used: it then plays ORIGINAL,
// without GROOVE.
std::vector<GenerateEdit> firstGenerateEdits(const model::Project&, base::Scope track);
// KIT STYLE belongs to the whole kit: every generating track of the scene takes it, and so does one whose generator is
// off but has a style. GROOVE and a few rolls come on where GROOVE was off on the selected track, and on all of them
// when none of them had any, with MY PARTS. ORIGINAL takes away what is still as it came on.
std::vector<GenerateEdit> kitStyleEdits(const model::Project&, base::Scope track, int style);
// So do BEAT, MORPH TO, MORPH, AUTO MORPH and MY PARTS. `part`: only the selected track's own part of the kit (the
// kick; snare and clap; the hats; shaker, percussion and toms).
struct KitBeatEdits
{
    std::vector<GenerateEdit> first; // what has to change before it: GROOVE comes up, AUTO MORPH hands over to MORPH
    std::vector<GenerateEdit> kit;   // the value, the same tracks each time, so a turn of the knob is one undo step
};
bool isKitBeat(params::ParamId) noexcept;
std::string_view kitSectionName(const model::Project&, const model::Track&) noexcept; // the part `part` changes
KitBeatEdits kitBeatEdits(const model::Project&, base::Scope track, params::ParamId, int value, bool part);
} // namespace domain
