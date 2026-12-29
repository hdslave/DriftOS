// Enumerations of the model (plan §4.1). Stored by number in the native format: append values, never renumber.
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>

namespace model
{
// Track types (plan §10.1). Stock: (Sample, −1), (Thru, −1), (Midi, 0), (Midi, 1) = AS-1; PLUGIN is ours (CLAP).
// DECK too: a song streamed from its file, with live controls and sequenced hot cues.
enum class TrackType : std::uint8_t { Sample, Thru, Midi, As1, Plugin, Deck };
// The screens show both as one type, EXTERNAL MIDI (domain/ExternalMidi.h).
constexpr bool isExternalMidi(TrackType type) noexcept { return type == TrackType::Midi || type == TrackType::As1; }
// Whether steps take pitches and chords. A DECK step recalls a hot cue instead.
constexpr bool playsSteps(TrackType type) noexcept { return type != TrackType::Thru && type != TrackType::Deck; }
// On a DECK's MIDI input channel, the sixteen drum-pad keys recall its hot cues.
inline constexpr int kFirstDeckCue = 36;
constexpr bool isDeckCueKey(int key) noexcept { return key >= kFirstDeckCue && key < kFirstDeckCue + base::kPads; }
// Pad hits (M p.18, p.38); Toggle is freesp16's E11 (latch on, latch off). Steps always play one shot.
enum class TriggerMode : std::uint8_t { OneShot, Gate, Toggle };
enum class MuteMode : std::uint8_t { Sound, Steps };            // freesp16: MUTE silences the sound or the steps
// GRAIN plays the sample as a cloud of short windowed grains (engine/voice/grain/GrainCloud.h); WAVE plays its region
// as a wavetable (engine/voice/wave/WaveTable.h).
enum class StretchMode : std::uint8_t { Off, Resample, MasterTempo, Grain, Wave, TwoBand };
// TWO BAND fixes the engine for this track. MASTER TEMPO uses the machine preference.
constexpr bool usesMasterTempo(StretchMode mode) noexcept
{
    return mode == StretchMode::MasterTempo || mode == StretchMode::TwoBand;
}
inline constexpr int kGrainKnobs = 6; // TIME STRETCH GRAIN's knobs (PLAYBACK's SHIFT layer; Playback::grain)
inline constexpr int kWaveKnobs = 6;  // TIME STRETCH WAVE's knobs (PLAYBACK's SHIFT layer; Playback::wave)
enum class EnvelopeCurve : std::uint8_t { Linear, Curve };
enum class EffectType : std::uint8_t
{
    Off,
    Chorus,
    Flanger,
    Phaser,
    ParametricEq2,
    MultiModeFilter,
    InsertDelay,
    SendDelay,
    Reverb,
    LoFi,
    Distortion,
    Compressor,
    Ducker,
    VintagePitch, // ours (no stock counterpart)
    Plugin,       // a hosted CLAP effect (EffectSlot::plugin; freesp16 PR #16)
    RingMod, // RingMod … ParametricEqFour: tristantinus's SP-16 APP effects (no stock counterpart: the export writes
             // Off)
    Tremolo,
    AutoPan,
    AutoWah,
    Limiter,
    ChannelEq,
    Transient,
    TapeEcho,
    ParametricEqFour,
    AnalogFilterControl,
    PlateReverb, // tristantinus's SP-16 APP plate (no stock counterpart: the export writes Off)
    StereoImager,
    FreqShifter,
    Resonator,
    PingPong, // App extension, appended to preserve released effect IDs.
    ReverseReverb,
    TranceGate,
    DynamicEq,
};
enum class LfoShape : std::uint8_t { Sine, Triangle, SawUp, SawDown, Square, Random, Pulse25, Pulse12 };
enum class LfoTriggerMode : std::uint8_t { Free, Retrigger, OneShot };
enum class LfoTriggerOn : std::uint8_t { Pad, Step, Both };
// A step's trigger (SEQ-011; stock flags 15 / 11 / 8): Param = a step that only carries locks.
enum class Trig : std::uint8_t { Off, Full, Half, Param };
// A lock's value change to the next step (SEQ-021), and its end mode in the UI (after tristantinus's SP-16 APP):
// Revert = STEP (this step only), Hold = LATCH (until the next lock of the slot, a transport start or stop, or another
// pattern or scene), Ring = RING (insert knobs only: the live input returns at the next note while the effect's tail
// keeps ringing with the locked values; elsewhere it plays as STEP). Glide plays as Hold (no UI sets it).
enum class LockChange : std::uint8_t { Revert, Hold, Glide, Ring };
// PAD QUANTIZE (the record QUANTIZE of BPM/QUANTIZE) also holds the sub-step grids it lists, appended: 1/32, 1/16T,
// 1/8T and 1/8. PATTERN QUANTIZE and REC QUANTIZE use the first five.
enum class QuantizeUnit : std::uint8_t
{
    Off,
    Step,
    Beat,
    Bar,
    Pattern,
    ThirtySecond,
    SixteenthTriplet,
    EighthTriplet,
    Eighth,
};
enum class FxMode : std::uint8_t { Both, Send, Master };
enum class AssignMode : std::uint8_t { MasterPlus6, EightChannel }; // M + 6CH / 8CH
enum class OutputAssign : std::uint8_t
{
    Master,
    Out12,
    Out34,
    Out56,
    Out78,
    Mono1,
    Mono2,
    Mono3,
    Mono4,
    Mono5,
    Mono6,
    Mono7,
    Mono8,
};
// USB OUT (our addition): the track plays on a direct output 1–8 instead of its OUT ASSIGN — the external interface's
// channels by default (app/AudioHost patches them). The OutputAssign layout without Master (1 pair 1-2 … 4 pair 7-8,
// 5 channel 1 … 12 channel 8, mono = (L + R) / 2).
enum class DirectOut : std::uint8_t
{
    Off,
    Pair12,
    Pair34,
    Pair56,
    Pair78,
    Ch1,
    Ch2,
    Ch3,
    Ch4,
    Ch5,
    Ch6,
    Ch7,
    Ch8,
};
enum class AfsRouteMode : std::uint8_t { Off, Pre, Post, Master };

// What a step lock locks (plan §4.1, Appendix B). One space for every track type: the importer maps the stock slot
// numbers per track kind (sample: v1's 23 slots; MIDI/AS-1: NOTE…CC2 P6). Stored by number: append only.
enum class LockSlot : std::uint8_t
{
    Volume,
    Start,
    LoopStart,
    Length,
    Pitch,
    Pan,
    SendAmount,
    Stretch,
    Loop,
    TriggerMode,
    Mute,
    Velocity,
    Attack,
    Hold,
    Release,
    Offset,
    RetriggerCount,
    RetriggerSpeed,
    LfoSpeed,
    LfoDepth,
    LfoPhase,
    Reverse,
    Slice,
    Fx1P1,
    Fx1P2,
    Fx1P3,
    Fx1P4,
    Fx1P5,
    Fx1P6,
    Fx2P1,
    Fx2P2,
    Fx2P3,
    Fx2P4,
    Fx2P5,
    Fx2P6,
    MidiNote,
    Note2,
    Note3,
    Note4,
    MidiVelocity,
    MidiLength,
    PitchBend,
    Aftertouch,
    Cc1P3,
    Cc1P4,
    Cc1P5,
    Cc1P6,
    Cc2P1,
    Cc2P2,
    Cc2P3,
    Cc2P4,
    Cc2P5,
    Cc2P6,
    Fx3P1,
    Fx3P2,
    Fx3P3,
    Fx3P4,
    Fx3P5,
    Fx3P6,
    AmpDecay,
    AmpSustain,
    GrainJitter, // the GRAIN knobs (playback.grain.*): slot 64 and up need LockSet's second mask word
    GrainSpeed,
    GrainSize,
    GrainDensity,
    GrainSpray,
    GrainSpread,
    WavePosition, // the WAVE knobs but FRAME SIZE (playback.wave.*; FRAME SIZE rebuilds the table: no lock)
    WaveScan,
    WaveMorph,
    WaveDetune,
    WaveTone,
    Probability, // the step's chance to play, 0–100 % (a lock only; the track's default is seq.probability)
    Fx4P1, Fx4P2, Fx4P3, Fx4P4, Fx4P5, Fx4P6,
    Fx5P1, Fx5P2, Fx5P3, Fx5P4, Fx5P5, Fx5P6,
    Fx6P1, Fx6P2, Fx6P3, Fx6P4, Fx6P5, Fx6P6,
    Condition, // pattern pass, independent of probability
    Note5, Note6, Note7, Note8, Strum,
    // A chord note's own velocity and length (kNoteVelSlots, kNoteLenSlots; NOTE's first). Locks only.
    // MidiBankMsb … MidiProgram: the patch a MIDI / AS-1 track's step selects. Then a chord note's own start
    // (kNoteDelaySlots). Files store a slot as its number: append only.
    NoteVel1, NoteVel2, NoteVel3, NoteVel4, NoteVel5, NoteVel6, NoteVel7, NoteVel8,
    NoteLen1, NoteLen2, NoteLen3, NoteLen4, NoteLen5, NoteLen6, NoteLen7, NoteLen8,
    MidiBankMsb, MidiBankLsb, MidiProgram,
    NoteDelay1, NoteDelay2, NoteDelay3, NoteDelay4, NoteDelay5, NoteDelay6, NoteDelay7, NoteDelay8,
    Count_
};
inline constexpr int kLockSlotCount = static_cast<int>(LockSlot::Count_);

inline constexpr std::array<LockSlot, base::kMidiNotesPerStep> kNoteSlots {
    LockSlot::MidiNote, LockSlot::Note2, LockSlot::Note3, LockSlot::Note4,
    LockSlot::Note5, LockSlot::Note6, LockSlot::Note7, LockSlot::Note8};
// What the note of the same place in kNoteSlots plays instead of the step's values; no lock = as the step. A note may
// only be softer or shorter: the step's VELOCITY is its loudest note's, its LENGTH its longest note's.
//   kNoteVelSlots   a share of the step's velocity (0–1), so accents and repeats keep the chord's balance
//   kNoteLenSlots   steps, no longer than the step's LENGTH, kShortestNote at least
//   kNoteDelaySlots how much later than the step (with its OFF SET) the note starts, in 1/16 notes at every RATE
inline constexpr std::array<LockSlot, base::kMidiNotesPerStep> kNoteVelSlots {
    LockSlot::NoteVel1, LockSlot::NoteVel2, LockSlot::NoteVel3, LockSlot::NoteVel4,
    LockSlot::NoteVel5, LockSlot::NoteVel6, LockSlot::NoteVel7, LockSlot::NoteVel8};
inline constexpr std::array<LockSlot, base::kMidiNotesPerStep> kNoteLenSlots {
    LockSlot::NoteLen1, LockSlot::NoteLen2, LockSlot::NoteLen3, LockSlot::NoteLen4,
    LockSlot::NoteLen5, LockSlot::NoteLen6, LockSlot::NoteLen7, LockSlot::NoteLen8};
inline constexpr std::array<LockSlot, base::kMidiNotesPerStep> kNoteDelaySlots {
    LockSlot::NoteDelay1, LockSlot::NoteDelay2, LockSlot::NoteDelay3, LockSlot::NoteDelay4,
    LockSlot::NoteDelay5, LockSlot::NoteDelay6, LockSlot::NoteDelay7, LockSlot::NoteDelay8};
// The shortest gate a step or a note of it holds, in steps: a tick of the piano roll. A track's LENGTH and the knobs
// go down to a quarter step; a take can be shorter.
inline constexpr double kShortestNote = 1.0 / 120.0;
constexpr bool ownNoteSlot(LockSlot s) noexcept
{
    return (s >= LockSlot::NoteVel1 && s <= LockSlot::NoteLen8) ||
           (s >= LockSlot::NoteDelay1 && s <= LockSlot::NoteDelay8);
}
constexpr bool programSlot(LockSlot s) noexcept { return s >= LockSlot::MidiBankMsb && s <= LockSlot::MidiProgram; }
constexpr int ownVelocity(int step, float share) noexcept // 1–127, the same in the engine and on the screens
{
    const int v = static_cast<int>(static_cast<float>(step) * share + 0.5f);
    return v < 1 ? 1 : (v > 127 ? 127 : v); // lint-ok: the MIDI velocity range
}
constexpr bool noteSlot(LockSlot s) noexcept
{
    return (s >= LockSlot::MidiNote && s <= LockSlot::Note4) || (s >= LockSlot::Note5 && s <= LockSlot::Strum) ||
           ownNoteSlot(s);
}
inline constexpr int kStrumStepMs = 5, kMaxStrum = 200 / kStrumStepMs;

constexpr LockSlot fxLockSlot(int unit, int knob) noexcept
{
    constexpr LockSlot first[] = {LockSlot::Fx1P1, LockSlot::Fx2P1, LockSlot::Fx3P1,
                                  LockSlot::Fx4P1, LockSlot::Fx5P1, LockSlot::Fx6P1};
    return static_cast<LockSlot>(static_cast<int>(first[unit]) + knob);
}

constexpr int fxLockUnit(LockSlot slot) noexcept
{
    for (int unit = 0; unit < base::kInsertsPerTrack; ++unit)
        if (slot >= fxLockSlot(unit, 0) && slot <= fxLockSlot(unit, base::kKnobs - 1))
            return unit;
    return -1;
}

// POLYMETER (ported from tristantinus's SP-16 APP, its own design; model::Pattern::loops): the grid a track steps on
// (RATE, 1/32 … 1/4 note) and when the tracks with a loop of their own start it again (RESET: never, at every pass of
// the pattern, or every 1–16 bars of the pattern's run).
enum class TrackRate : std::uint8_t { ThirtySecond, SixteenthTriplet, Sixteenth, EighthTriplet, Eighth, Quarter };
enum class TrackDirection : std::uint8_t { Forward, Reverse, Pendulum, PingPong };
enum class PhaseReset : std::uint8_t { Free, Pattern, Bar1, Bars2, Bars4, Bars8, Bars16 };

// FOLLOW ACTIONS (ported from tristantinus's SP-16 APP, its own design; model/FollowRule.h): what a pattern, a track's
// pattern or a scene does after it has played COUNT times.
enum class FollowAction : std::uint8_t { Off, Next, Prev, First, Last, Random, Other, Goto, Stop };

// Pad, track and scene colours index a palette of this many (RED … ROSE; the UI shows #01 … #16).
inline constexpr int kPaletteColours = 16; // lint-ok: the palette's size, not the track count
} // namespace model
