// SPDX-License-Identifier: GPL-3.0-only
// 2000 MODE's amp envelope (docs/2000-mode.md): a port of VMPC2000XL's Mpc2000XlAmpEnvelope. It is the one part of
// DriftOS taken from a model of another instrument's firmware, by the owner's decision (CONTRIBUTING.md).
// Modified for DriftOS, 2026-12-15 to 2026-12-19 (ported to C++ real-time code; the changes are listed below).
//
// Source: izzyreal/mpc at e1cb01f1b61730514da4286c516e71211e5ca313, src/main/engine/Mpc2000XlAmpEnvelope.{hpp,cpp}.
// VMPC says it "models the MPC2000XL OS 1.20 envelope setup and firmware-side timing"; its commit 04796bb4 names
// its author's recordings, the firmware and MAME as the sources. Copyright Izmar and the VMPC2000XL contributors.
// This header and Mode2000AmpEnvelope.cpp are GPL-3.0-only (licenses/VMPC2000XL-LICENSE.txt), combined with the
// AGPL-3.0-only application under GPLv3 / AGPLv3 section 13 (THIRD_PARTY.md).
//
// The model, in VMPC's units (times in ms; levels in eighths of a 0x3fff full scale; a hardware frame is 1/44100 s):
//   target    the note's level: (12700 + (velocity − 127) · VELO>LEVEL) / 100, × SOUND LEVEL (100) · 2^16 / 50801;
//             0x3fff at velocity 127
//   attack    a linear ramp from 0 at target · pitchStep / (0x57db · ms) eighths a frame (ms 0: target a frame, so
//             8 frames)
//   decay     a linear ramp to 0 at the same law of its ms (ms 0: 0x7fff a frame). Rates are whole numbers, so long
//             times collapse onto a few lengths: at full level every time from about 2 s up lasts 2.98 s
//   pitch     the rates scale with the note's pitch step (0x1000 = unity): a note tuned up runs its envelope faster
//   playable  a one-shot's length in ms at its pitch, less 30 ms of the sample (none left: the note is silent). A decay
//             longer than that drops the attack; attack + decay longer than that shortens the attack (and, as VMPC
//             has it, sets the decay rate from the shortened attack's length)
//   END       the decay starts so that it ends at the playable end; on a looping sample only after the note's release
//   START     the decay starts when the attack ends
//   timers    the decay start and the forced stop fall on 10 ms ticks counted from the note's start
//   shutdown  at the forced stop, and at the release of a one-shot or a START note: 1 → 0.16 in 3 frames, then
//             0.16 · 10^(−5 t / 1059) until t = 1059 (a curve VMPC measured; the instrument's own is not known)
//
// DriftOS's changes: no exceptions (inputs clamped) and no libm per frame (the shutdown curve is a table, see
// shutdownCurve()). The times arrive in ms: DriftOS's ATTACK and RELEASE knobs are the 2000's 0–100 ATTACK and DECAY,
// through VMPC's user curve (model/Mode2000Envelope.h stageMs); HOLD is the DECAY MODE, INFINITY END and finite START
// (holdMs 0: the decay from the attack's end; the model still takes a later start). VELO>ATTACK adds time at lower
// velocities. VELO>START stays at 0. A restart on
// the sounding sample (HALF, a ratchet's repeat with RETRIGGER off, a live loop's pass) continues from its level
// instead of 0. A timer on tick 0xffff (VMPC's "no timer") fires a tick later; one past 2^30 frames never fires.
#pragma once

#include "model/Mode2000Envelope.h"

#include <array>
#include <cstdint>

namespace engine::mod
{
// What the SAMPLE track knows of a note when it starts (SampleInstrument): its length and pitch step
// (model/Mode2000Envelope.h, the law this class plays and the screens draw).
using Mode2000Note = model::ampenv2000::Note;

class Mode2000AmpEnvelope
{
public:
    static constexpr int kMaxMs = model::ampenv2000::kMaxMs;
    static constexpr int kFullScaleTarget = model::ampenv2000::kFullScaleTarget;
    static constexpr int kShutdownCurveFrames = 2400; // ≥ the curve's length at rates up to 99 kHz

    struct Parameters
    {
        int attackMs = 0, decayMs = 0;
        int holdMs = -1;            // −1: END (DriftOS HOLD = INFINITY); ≥ 0: START, the decay from max(attack, hold)
        int velocity = 127;         // 1–127
        int velocityToAttack = 0; // 0–100
        int velocityToLevel = 100;  // 0–100 (0: every velocity at full level)
        int soundLevel = 100;
        Mode2000Note note {};
        int startEighths = 0;       // the level the attack starts from (0 for a new note)
    };

    enum class Stage : std::uint8_t
    {
        Attack,
        Decay,
        Shutdown,
        Complete
    };

    // The shutdown multiplier per output frame since the shutdown began, for an output rate. Message thread (libm).
    // Returns the number of frames up to and including the first 0.
    static int shutdownCurve(double outputRate, std::array<float, kShutdownCurveFrames>& curve) noexcept;

    void configure(const Parameters&, double outputRate) noexcept;
    // One output frame's gain (0–1 of the full scale). `curve` / `curveFrames`: shutdownCurve()'s table.
    float next(const float* curve, int curveFrames) noexcept;
    // `n` frames of next(), bit for bit. At the hardware's rate (DriftOS's engine rate) the level moves by whole
    // rates and the 10 ms checks fall on known frames, so the runs between them are filled at once (a constant, or
    // an integer ramp with no 64-bit work); the shutdown is one run of its table; at other rates, and on the frames
    // of the checks, frame by frame. `by` scales every frame last.
    void render(float* out, int n, const float* curve, int curveFrames, float by = 1.0f) noexcept
    {
        run<true>(out, n, curve, curveFrames, by);
    }
    // `n` frames of next() with nothing written (BYPASS: the envelope keeps time underneath).
    void skip(int n, const float* curve, int curveFrames) noexcept { run<false>(nullptr, n, curve, curveFrames, 1.0f); }
    // Whether the next `n` frames all return heldGain(): the level sits at its stage's end (an attack at its target,
    // a decay at 0) and no 10 ms check falls in them, at the hardware's rate. holdFor(n) then stands for render(n).
    bool holdsFor(int n) const noexcept;
    float heldGain() const noexcept { return static_cast<float>(levelEighths_) / kScale; }
    void holdFor(int n) noexcept { addElapsed(n); }
    void startRelease() noexcept; // the note's release (DriftOS: a GATE note's pad up)

    Stage stage() const noexcept { return stage_; }
    bool complete() const noexcept { return stage_ == Stage::Complete; }
    bool atTarget() const noexcept { return stage_ == Stage::Attack && levelEighths_ >= std::int64_t {target_} * 8; }
    double level() const noexcept { return static_cast<double>(levelEighths_) / (kFullScaleTarget * 8.0); }

    int target() const noexcept { return target_; }
    int attackRate() const noexcept { return attackRate_; }
    int decayRate() const noexcept { return decayRate_; }
    int attackMs() const noexcept { return attackDuration_; }
    int decayMs() const noexcept { return decayDuration_; }
    int playableMs() const noexcept { return playable_; }
    int transitionTicks() const noexcept { return transitionTicks_; }
    int forcedStopTicks() const noexcept { return forcedStopTicks_; }

    static int userCurveMs(int value) noexcept { return model::ampenv2000::userCurveMs(value); }
    static int rampFrames(int distance, int rate) noexcept { return (distance * 8 + rate - 1) / rate; }

private:
    static constexpr int kNoTick = model::ampenv2000::kNoTick;
    static constexpr float kScale = kFullScaleTarget * 8; // the gain of a level in eighths, as next() divides
    // elapsedQ32_ stops here (2^30 hardware frames: a note held about 6.8 hours), so a timer past it never fires
    // (tickQ32 saturates for those).
    static constexpr std::int64_t kElapsedCap = std::int64_t {1} << 62;
    static constexpr int kFirstUnreachableTick = (1 << 30) / 441 + 1; // its frame is past 2^30

    template <bool Write> void run(float* out, int n, const float* curve, int curveFrames, float by) noexcept;

    void beginDecay() noexcept;
    void beginShutdown() noexcept;
    void advance() noexcept;
    void addElapsed(std::int64_t frames) noexcept;
    int framesToNextCheck() const noexcept; // render(): frames before a check can change the stage (0: this one)
    static std::int64_t tickQ32(int ticks) noexcept
    {
        if (ticks >= kFirstUnreachableTick)
            return INT64_MAX; // never reached (and ticks · 441 · 2^32 would overflow from about 4.87 million)
        return static_cast<std::int64_t>(ticks) * 441 * (std::int64_t {1} << 32); // 10 ms of hardware frames
    }

    Parameters p_ {};
    // The setup the plan below was worked out for, as asked: a track's next note with the same one keeps the plan. Its
    // timers are kept apart, because a release moves the note's own.
    Parameters asked_ {};
    double askedRate_ = 0.0;
    bool planned_ = false;
    int plannedTransition_ = 0, plannedStop_ = 0;
    Stage stage_ = Stage::Complete;
    int target_ = 0, attackRate_ = 0, decayRate_ = 0, attackDuration_ = 0, decayDuration_ = 0, playable_ = 0;
    int transitionTicks_ = 0, forcedStopTicks_ = 0, currentRate_ = 0;
    int shutdownFrame_ = 0, shutdownStartEighths_ = 0;
    std::int64_t levelEighths_ = 0, remainderQ32_ = 0, elapsedQ32_ = 0;
    std::int64_t hardwarePerOutputQ32_ = std::int64_t {1} << 32;
};
} // namespace engine::mod
