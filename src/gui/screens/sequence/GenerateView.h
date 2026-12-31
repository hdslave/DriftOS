// The GENERATE screen's live model (view "generate"): the selected track's Euclidean cell, all four Zularic parts,
// the clocked Wogglebug chaos trace, and the interaction with the underlying step sequencer. Populated by app::track
// using engine::seq::woggleAt / decide, before live LFO modulation. Plain data only (UID-201).
#pragma once

#include "base/Limits.h"
#include "base/StepMask.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace gui::screens
{
// "generate.controls" is also available during input dispatch, between draws. Reading it never evaluates the rhythm or
// advances the Woggle scope. It scans the pattern's steps only while a track has MY PARTS on.
struct GenerateControls
{
    std::uint64_t projectGeneration = 0;

    // Settings
    int performance = 0;
    std::uint32_t performancesEnded = 0; // another value: the gestures sent before are over
    bool barReady = false;
    int currentBar = 0;
    bool kitCell = false;
    bool fixed = false;
    int activity = 50;
    int pocket = 0;
    int maxCount = 4;
    int response = 100;
    int listen = 0;
    int relation = 0;
    int phrase = 0;
    int balance = 50;
    int pins = 0;
    int rests = 0;
    int hitDepth = 100;
    int turnDepth = 100;
    int velDepth = 100; // VEL: velocity accents, scaled by WOGGLE
    int feel = 0;       // GROOVE: role accents and timing (seq.gen.feel)
    int style = 0;      // KIT STYLE: model::kGenStyles, heard while GROOVE is up (seq.gen.style)
    // The style's beats: BEAT, MORPH TO, how far between the two, and AUTO MORPH (model::kGenTravels). The named beats
    // come first, then the kit seeds.
    static constexpr int kBeats = 6, kSeeds = 32, kBeatPicks = kBeats + kSeeds;
    struct Beat
    {
        std::string_view name{};           // static text
        std::uint16_t kick = 0, snare = 0; // what it lays down, bit i = step i of the bar
    };
    int beat = 0, nextBeat = 1, morph = 0, travel = 0;
    int morphNow = 0;                 // where the kit is now: `morph`, or AUTO MORPH's place in its journey
    std::array<Beat, kBeats> beats{}; // empty in ORIGINAL, which has none
    std::array<Beat, 2> ends{};       // what BEAT and MORPH TO play, named or a seed
    bool mine = false;                // MY PARTS (seq.gen.mine)
    bool keeps = false;               // this track plays the steps written on it, as its part
    int partsAround = 0;              // the tracks whose steps the kit fits around
    std::string_view section{};       // the part of the kit THIS PART changes
    bool phraseReact = false;         // the phrase was edited where REACT can play it (seq.gen.phraseReact)
    bool single = false;              // GROOVE keeps this voice's hits single: FUNKY ROLL does nothing on it
    // DRUM MACHINE: the track plays its whole kit, each drum on a note of its own. The ring, the steps and the rhythm
    // are the selected drum's.
    static constexpr int kDrums = 8, kPerc = 6; // PERC is the drum MY RHYTHM gives the library's rhythm to
    bool drumsFit = false;                      // the track can: it sends its notes to one instrument
    bool drums = false;
    int drum = 0;      // the selected one
    int drumsOff = 0;  // bit d: drum d rests
    int drumNote = -1; // the selected drum's note, -1 = the instrument has none
    std::string_view drumName{};
    bool drumRests() const noexcept { return drums && (drumNote < 0 || (drumsOff >> drum & 1) != 0); }
    bool roled() const noexcept { return kit != 0 || drums; } // the rhythm comes from a part in the kit
    int kit = 0; // saved role selector, 1 follows the sample
    std::string_view roleName{}; // resolved role, empty for the manual cell
    // NOTES: the kit's BASS, LEAD, CHORDS and TECHNO, the last of the roles.
    static constexpr int kBass = 10, kLead = 11, kChords = 12, kTechno = 13;
    bool melodic() const noexcept { return kit >= kBass; }
    bool sampled = false; // a SAMPLE track: SAMPLE NOTE counts
    bool oneNote = false; // it plays one note at a time: CHORDS are their roots
    int linked = 0;
    bool enabled = false;
    std::string_view ownPattern{}; // the track's plug-in, while it plays its own pattern and not the track's notes
    bool frozen = false; // this pattern plays the take printed by MIDI FX
    bool clip = false;   // the track plays a frozen clip in place of its notes
    int hits = 4;
    int length = 16;          // 0 = LOOP
    int effectiveLength = 16; // resolved 1..128
    int rotate = 0;
    int part = 0;    // 0 BODY, 1 ECHO, 2 GHOST, 3 HALF
    int woggle = 0; // 0..100
    int rate = 3;    // 0..5 (1/16, 1/8, 1/4, 1 BAR, 2 BARS, 4 BARS)
    int smooth = 35; // 0..100
    int disturb = 30;
    int burst = 0; // displayed FUNKY ROLL amount, or the previous amount on an older project
    bool legacyBurst = false;
    int route = 0; // 0 PLAY, 1 GATE, 2 ADD
    int seed = 0;  // 0 = LINK, 1..16
    int cell = 0;  // 0 EUCLID, then the rhythms, then RANDOM (seq.gen.cell)
    std::string_view cellName = "EUCLID"; // static text
    // WOGGLE's patch: its destinations (HITS, ROTATE, VEL) and the value that feeds them
    bool groove = false; // accent and time the cell without moving its hits
    bool toHits = true;
    bool toRotate = true;
    bool toVel = true;
    int input = 0; // 0 WOGGLED, 1 STEPPED (seq.gen.input)
    int drift = 0; // 0..100: how far the woggle's voltage moves each step's timing (seq.gen.drift)
    int clock = 0;     // 0 SYNC (RATE), 1 FREE (FREE RATE) (seq.gen.clock)
    int freeRate = 10; // index into model::kGenFreeHz (seq.gen.freeRate)

    bool turns = false; // GROOVE's kit figure changes from bar to bar over its four-bar phrase

    // FIXED repeats one bar. An older project's phrase waits in REACT until it is edited; four BODY bars are the cell.
    bool phraseLive() const noexcept { return ! groove || (! fixed && (phraseReact || phrase == 0)); }
    bool hasWoggle() const noexcept { return woggle != 0 || burst != 0 || drift != 0; }
    bool fixedRhythm() const noexcept { return ! roleName.empty() || (cell != 0 && cellName != "RANDOM"); }

    int liveHits = 4; // the fixed hit count for presets, modulated in the full preview
    int patternLength = base::kStepsPerBar;
    int loopStart = 0;
    int loopLength = base::kStepsPerBar;
    bool editable(int step) const noexcept
    {
        return step >= loopStart && step < loopStart + loopLength && step < patternLength;
    }
};

struct GenerateKitView
{
    bool played = false;
    std::array<std::uint16_t, base::kTracks> notes{}, rolls{};
    std::array<std::string_view, base::kTracks> names{};
    std::array<bool, base::kTracks> muted{}, enabled{}, keeps{};
    std::array<bool, base::kTracks> drums{}; // DRUM MACHINE: the row is a whole kit
    std::array<int, base::kTracks> chance{};
};

// "generate.drums": KIT's tiles on a DRUM MACHINE track, over the bar on show.
struct GenerateDrumsView
{
    struct Drum
    {
        std::string_view name;  // static text
        std::string_view sound; // what the instrument calls the note
        int note = -1;
        std::uint16_t notes = 0, rolls = 0; // bit i = step i of the bar
    };
    std::array<Drum, GenerateControls::kDrums> drums{};
    std::string_view plugin{}; // the instrument, empty = MIDI on `channel`
    int channel = 1;
};

// "generate.notes": NOTES on a BASS, LEAD, CHORDS or TECHNO track: the kit's four chords, and what the track plays in
// the bar on show.
struct GenerateNotesView
{
    static constexpr int kPhraseBars = 4;
    struct Note
    {
        float start = 0, length = 1; // in steps of the bar
        int key = 0;                 // a MIDI note
    };
    std::array<std::array<char, 12>, kPhraseBars> chords{}; // their names
    int bar = 0;                                            // the one over the bar on show
    int playing = -1;                                       // the one that plays now
    bool noted = true;                                      // false: a track whose steps play no notes (DECK, THRU)
    std::array<Note, std::size_t{base::kStepsPerBar} * base::kMidiNotesPerStep> notes{};
    int count = 0;
    int root = 0;            // the pitch class of the chord on show
    std::uint16_t tones = 0; // bit p: pitch class p is in it
};

struct GenerateView : GenerateControls
{
    static constexpr int kMaxWheelSteps = 32;
    static constexpr int kTraceSamples = 64;

    // Live Wogglebug state at current transport clock
    int liveRotate = 0;
    int hitDelta = 0;
    int rotDelta = 0;
    static constexpr int kDriftUnits = 960; // engine::seq::kGenDriftUnits
    int liveDrift = 0; // DRIFT of a step playing now, in 1/kDriftUnits step
    int liveVelocity = 100;
    int liveStepped = 0; // -1000..1000
    int liveWoggled = 0; // -1000..1000
    int liveBurst = 0;   // 0 or 2..8

    // Clocked Wogglebug scope across `traceWindowSteps` 16th-note steps
    int traceWindowSteps = 32;
    float tracePlayX = -1.0f; // 0..1 while playing, < 0 stopped
    std::array<std::int16_t, kTraceSamples> traceStepped {};
    std::array<std::int16_t, kTraceSamples> traceWoggled {};
    std::array<std::uint8_t, kTraceSamples> traceBurst {};
    std::array<std::uint8_t, kTraceSamples> traceTick {};
    std::array<std::int16_t, kTraceSamples> traceDrift {}; // DRIFT's voltage (-1000..1000), filled while DRIFT is up

    // Euclidean ring & Zularic 4-part family (up to 32 steps)
    int wheelSteps = 16;      // 1..32
    int wheelPlayIndex = -1;  // 0..wheelSteps-1 while playing, -1 stopped
    std::array<std::uint32_t, 4> partMasks {}; // bit i = live hit for BODY/ECHO/GHOST/HALF
    std::uint32_t basePartMask = 0;            // un-woggled hit mask for the active part
    std::uint32_t wheelStored = 0;             // bit i = stored trigger on wheel step i
    std::uint32_t wheelOut = 0;                // bit i = routed output plays on wheel step i
    std::uint32_t wheelGated = 0;              // bit i = stored trigger silenced by GATE
    std::array<std::uint8_t, kMaxWheelSteps> wheelVel {};
    std::array<std::uint8_t, kMaxWheelSteps> wheelBurst {};

    // Pattern-wide step-sequencer interaction (for the bottom 16-step bar strip)
    int playStep = 0; // 1..128 while playing, 0 stopped
    base::StepMask stored {};
    base::StepMask added {}; // WRITE STEPS adds a note or promotes a PARAM step
    base::StepMask param {}; // stored lock-only triggers
    base::StepMask output {};
    bool preStepLfo = false;
    bool kitPeers = false, kitVaries = false; // accompaniment can respond to the other tracks
    bool variesByStep = false; // probability or conditions can skip a voice
    bool canRoll = false; // at least one eligible generated note
    int rollCount = 0; // generated rolls in this loop after routing and lock precedence
    std::string_view outputLabel() const noexcept
    {
        return ! enabled ? "PREVIEW" : preStepLfo ? "PRE LFO" : "OUT";
    }
    base::StepMask gated {};
    std::array<std::uint8_t, base::kStepsPerPattern> stepVel {};
    std::array<std::int16_t, base::kStepsPerPattern> stepTiming {}; // generator timing, in kDriftUnits
    std::array<std::uint8_t, base::kStepsPerPattern> stepBurst {};
};
} // namespace gui::screens
