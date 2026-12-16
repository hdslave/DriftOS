// TREMOLO and AUTO PAN — ported from tristantinus's SP-16 APP (its own designs): one LFO, a sine that SHAPE morphs
// into a square, driving the level (TREMOLO) or the stereo position (AUTO PAN). FX1/FX2 (the track inserts only, as in
// the SP-16 APP).
//
//   LFO       RATE on the modlfo law (0.05 … 20 Hz free, or 8 BAR … 1/16 with SYNC); the phase advances per 32 frames
//             and each channel's gain glides linearly to its new target over those 32 frames (no zipper)
//   TREMOLO   g = 1 − DEPTH·(1 + w)/2 per channel, w = the wave at the LFO phase (L) and at the phase + PHASE/2 cycle
//             (R: PHASE 100 puts R half a cycle behind, a stereo tremolo)
//   AUTO PAN  equal power: gL = √(max(0, (1 − DEPTH·w)/2))·√2, gR the same with −w (unity at the centre, +3 dB on the
//             side it swings to). The max(0, ·) keeps √ of a value a hair below 0 from giving NaN at DEPTH 100 (a fix
//             the original made after hardware tests); the wave is also held to −1 … 1 (dsp::modlfo::wave)
//   wet       the gained input; WetOnly (no MIX: DEPTH is the amount)
//
// Knobs k: TREMOLO 0 RATE, 1 DEPTH, 2 SHAPE, 3 PHASE; AUTO PAN 0 RATE, 1 DEPTH, 2 SHAPE. Option 0 = SYNC. reset()
// (activation) and kClearState restart the LFO at phase 0 with unity gains; retrigger() restarts it at the next block.
// Zero in gives exactly zero out.
#pragma once

#include "base/Limits.h"
#include "dsp/kernels/modlfo_kernels.h"
#include "fx/EffectBase.h"

namespace fx
{
class LfoGain : public EffectBase
{
public:
    enum Option : int
    {
        kOptSync = 0
    };

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override; // kOptSync, kRetrigger, kClearState
    void process(float* left, float* right, const ProcessContext&) noexcept override;
    void retrigger() noexcept override { retrig_ = true; }
    void advance(std::int64_t frames) noexcept override; // FX sleep: the LFO moves on as if it had run

    float lfoHz() const noexcept { return hz_; }
    float phase() const noexcept { return ph_; }

protected:
    LfoGain(bool pan, float rateDefault) noexcept : pan_(pan) { v_[0] = rateDefault; }

private:
    void clearState() noexcept;
    void gainsAt(float depth, float shape, float spread, float& gl, float& gr) const noexcept; // at ph_

    const bool pan_;
    double fs_ = 44100.0;
    // RATE (set by the constructor), DEPTH 100, SHAPE 0, PHASE 0
    float v_[base::kKnobs] = {0.5f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    bool sync_ = false, dirty_ = true, retrig_ = false;
    float bpm_ = 120.0f, hz_ = 1.0f, ph_ = 0.0f;
    dsp::modlfo::Ramp gL_, gR_;
};

class Tremolo final : public LfoGain
{
public:
    Tremolo() noexcept : LfoGain(false, 0.6f) {} // RATE 60 = 1.82 Hz (the original's default)
};

class AutoPan final : public LfoGain
{
public:
    AutoPan() noexcept : LfoGain(true, 0.5f) {} // RATE 50 = 1 Hz
};
} // namespace fx
