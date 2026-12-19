// SPDX-License-Identifier: GPL-3.0-only
// 2000 MODE's amp-envelope law (docs/2000-mode.md), shared by the engine (engine/mod/Mode2000AmpEnvelope, which plays
// it frame by frame) and the screens (AMP ENVELOPE's graph and captions, the TRACK MENU thumbnail), so a screen shows
// the envelope the engine plays. The setup (plan()) is a port of VMPC2000XL's Mpc2000XlAmpEnvelope (izzyreal/mpc
// e1cb01f1b61730514da4286c516e71211e5ca313, src/main/engine/Mpc2000XlAmpEnvelope.cpp; Copyright Izmar and the
// VMPC2000XL contributors). This header and Mode2000Envelope.cpp are GPL-3.0-only (licenses/VMPC2000XL-LICENSE.txt),
// combined with the AGPL-3.0-only application under GPLv3 / AGPLv3 section 13 (THIRD_PARTY.md). It is the one part of
// DriftOS taken from a model of another instrument's firmware, by the owner's decision (CONTRIBUTING.md). The model, in
// VMPC's units, and what DriftOS changed: engine/mod/Mode2000AmpEnvelope.h.
// Modified for DriftOS, 2026-12-15 to 2026-12-19 (ported to C++ real-time code; the changes are listed in
// engine/mod/Mode2000AmpEnvelope.h).
#pragma once

#include "model/EnvTime.h"

#include <cstdint>

namespace model::ampenv2000
{
inline constexpr int kMaxMs = 5000;               // ATTACK / DECAY 100 (the manuals: "0 and 5000msec")
inline constexpr int kFullScaleTarget = 0x3fff;   // the level at velocity 127
inline constexpr int kUnityPitch = 0x1000;        // a pitch step of 1
inline constexpr int kNoTick = 0xffff;            // no timer: a loop's END decays only after the release
inline constexpr int kHardwareRate = 44100;       // the instrument's frames
inline constexpr int kTickFrames = 441;           // its 10 ms timers, in those frames
inline constexpr int kShutdownLinearFrames = 3;   // the shutdown: 1 → 0.16 in 3 frames,
inline constexpr int kShutdownTailFrames = 1059;  // then 0.16 · 10^(−5 t / 1059) until t = 1059

// What a SAMPLE track knows of a note when it starts: its length to the region's end in hardware frames (−1: none
// known, a loop or a stretch mode, played as a loop) and its pitch step (kUnityPitch = unity).
struct Note
{
    std::int32_t frames44 = -1;
    std::int32_t pitchStep = kUnityPitch;
};

struct Setup
{
    int attackMs = 0, decayMs = 0;
    int holdMs = -1;           // −1: END (HOLD INFINITY); ≥ 0: START, the decay from max(attack, hold) (the knob: 0)
    int velocity = 127;        // 1–127
    int velocityToAttack = 0; // 0–100
    int velocityToLevel = 100; // 0–100 (0: every velocity at full level)
    int soundLevel = 100;
    Note note {};
};

// The note's envelope as the setup leaves it (VMPC's configure()): levels in eighths of a step, rates in eighths per
// hardware frame, timers in 10 ms ticks from the note's start.
struct Plan
{
    Setup in {};      // clamped
    int target = 0;   // the level: 0x3fff at velocity 127; 0: a silent note
    int attackRate = 0, decayRate = 0;
    int attackMs = 0, decayMs = 0;
    int playableMs = 0; // a one-shot's length at its pitch less 30 ms (INT_MAX: a loop); ≤ 0: nothing left, silent
    int transitionTicks = 0, forcedStopTicks = 0; // the decay's start and the forced stop (kNoTick: none)
    bool silent() const noexcept { return target <= 0 || playableMs <= 0; }
};

Plan plan(const Setup&) noexcept;

int userCurveMs(int value) noexcept; // VMPC's 0–100 → ms: (v² + 1) / 2
int rateForMs(int target, int pitchStep, int ms) noexcept; // ms > 0 (plan() never asks for 0)
int durationMs(int target, int rate) noexcept;              // rate > 0 (plan()'s rates are at least 1)

// A note's pitch step from its pitch in cents (round(2^(cents / 1200) · 0x1000), 1–0xffff) and a region's length in
// hardware frames from its length at the sample's rate (0 or less: the engine's 44.1 kHz).
std::int32_t pitchStep(float cents) noexcept;
std::int32_t pitchStepForRate(double rate) noexcept;
std::int32_t frames44(std::int64_t frames, double sampleRate) noexcept;
// The 2000's 30 ms rule: a one-shot with 30 ms or less of its sample to play (at its pitch: plan()'s playableMs ≤ 0)
// plays nothing. A loop (frames44 < 0) is never too short. The screens mark such regions and slices with it.
bool tooShort(const Note&) noexcept;

// DriftOS's AMP ENVELOPE knobs in 2000 MODE, as the 2000's own parameters (the owner's choice, 2026-12-16). ATTACK and
// RELEASE are its ATTACK and DECAY, 0–100, spread over the knob's travel: display index 0–127 is round(index · 100 /
// 127), RELEASE INFINITY is 100. HOLD is its DECAY MODE: INFINITY is END, any other value START. DriftOS's time law,
// SYNC and a stock project's timing do not apply.
int knobValue(ampenv::EnvStage, std::uint8_t index) noexcept; // ATTACK / RELEASE 0–100 (HOLD: 0)
// The setup's time of a knob: ATTACK and RELEASE in ms through the 2000's curve (userCurveMs of knobValue: 0–5000);
// HOLD −1 (END) or 0 (START: the decay from the attack's end, VMPC's START).
int stageMs(ampenv::EnvStage, std::uint8_t index) noexcept;

// A held note from level 0 at the hardware rate, as Mode2000AmpEnvelope plays it (no release): its level, 0–1 of the
// full scale, once `frames` frames of it have played (0: 0; n: the gain of its frame n − 1). The attack ramp, the decay
// from its timer, the forced stop's shutdown, then 0.
double levelAfter(const Plan&, std::int64_t frames) noexcept;
// Where a held note's stages meet, in frame counts from its start (levelAfter's): the attack's end (its top, or the
// decay's start or forced stop that cuts it), the decay's start (the forced stop's, if that comes first) and where the
// level stops falling (the decay's end or the forced stop). −1: none (a loop's END has no decay before the release; a
// silent note has none of them).
struct Stages
{
    std::int64_t attackEnd = -1, decayStart = -1, decayEnd = -1;
};
Stages stages(const Plan&) noexcept;
// The frame counts where levelAfter's line bends, in order: the attack's top, the decay's start and end, the forced
// stop, the shutdown's first frame, its knee and its end (those the note reaches). Between two of them the level is a
// straight line, but for the shutdown's tail (the last two). A silent note has none; a loop's END only the attack's
// top.
inline constexpr int kMaxCorners = 7;
int corners(const Plan&, std::int64_t (&frames)[kMaxCorners]) noexcept;
// Where a one-shot's sample ends at its pitch, in hardware frames from the note's start (−1: a loop).
std::int64_t sampleEndFrames(const Plan&) noexcept;
// The shutdown's multiplier `frames` hardware frames after it began (1 at 0, 0 from kShutdownLinearFrames +
// kShutdownTailFrames on).
double shutdownGain(double frames) noexcept;

// Caption text of a time in ms: "0 ms", "132 ms", "1.25 s", "12.5 s" (snprintf semantics; no allocation).
int formatMs(int ms, char* buf, int bufSize) noexcept;
} // namespace model::ampenv2000
