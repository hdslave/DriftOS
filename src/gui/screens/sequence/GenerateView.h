// The GENERATE screen's live model (view "generate"): the selected track's Euclidean cell, all four Zularic parts,
// the clocked Wogglebug chaos trace, and the interaction with the underlying step sequencer. Populated by app::track
// using engine::seq::woggleAt / decide, before live LFO modulation. Plain data only (UID-201).
#pragma once

#include "base/Limits.h"
#include "base/StepMask.h"

#include <array>
#include <string_view>
#include <cstdint>

namespace gui::screens
{
// "generate.controls" is also available during input dispatch, between draws. Reading it never
// evaluates the rhythm, scans step locks or advances the Woggle scope.
struct GenerateControls
{
    std::uint64_t projectGeneration = 0;

    // Settings
    int performance = 0;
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
    int slideDepth = 100;
    int accentDepth = 100;
    int kit = 0; // saved role selector, 1 follows the sample
    std::string_view roleName{}; // resolved role, empty for the manual cell
    int linked = 0;
    bool enabled = false;
    bool frozen = false; // this pattern plays the take printed by MIDI FX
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
    // WOGGLE's patch: its destinations, the value that feeds them, and how SLIDE lands
    bool groove = false; // accent and time the cell without moving its hits
    bool toHits = true;
    bool toRotate = true;
    bool toSlide = false;
    int input = 0; // 0 WOGGLED, 1 STEPPED (seq.gen.input)
    int slide = 0; // 0 GRID, 1 FREE (seq.gen.slide)
    int drift = 0; // 0..100: how far the woggle's voltage moves each step's timing (seq.gen.drift)
    int clock = 0;     // 0 SYNC (RATE), 1 FREE (FREE RATE) (seq.gen.clock)
    int freeRate = 10; // index into model::kGenFreeHz (seq.gen.freeRate)

    bool hasZularic() const noexcept { return kit != 0 || cell != 0 || part != 0; }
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
    std::array<bool, base::kTracks> muted{}, enabled{};
    std::array<int, base::kTracks> chance{};
};

struct GenerateView : GenerateControls
{
    static constexpr int kMaxWheelSteps = 32;
    static constexpr int kTraceSamples = 64;

    // Live Wogglebug state at current transport clock
    int liveRotate = 0;
    int hitDelta = 0;
    int rotDelta = 0;
    int liveSlide = 0; // 1/48 step a hit starting now would slide (whole steps on GRID)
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
