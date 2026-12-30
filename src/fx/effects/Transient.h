// TRANSIENT — ported from tristantinus's SP-16 APP (its own design): a level-independent transient shaper for drums.
// A live CLIP switch blends the two curves over one block. The first hit after reset uses the selected curve.
//
//   detector  one stereo-linked peak max(|L|, |R|), held for 12 ms (a steady tone or noise reads flat), then the short
//             release; it feeds three one-pole envelopes: e1 fast attack / short release, e2 slow attack / short
//             release, e3 fast attack / long release
//   amounts   attack = dB(e1/e2) ≥ 0 while the level rises (the onset), sustain = dB(e3/e1) ≥ 0 while it falls (the
//             body); gain dB = ATTACK·attack + 1.5·SUSTAIN·sustain, held to ±24 dB, computed every 8 frames and ramped
//             linearly in between. Ratios of envelopes: no threshold, the same at every level
//   SPEED     slow attack Ts = 30 ms·10^(−SPEED) (30 … 3 ms), short release 2·Ts + 5 ms, long release 8× that
//   output    OUTPUT GAIN ±15 dB (ramped), then CLIP (option): a rational soft clip, |y| ≤ 1
//   wet       the shaped signal; the shell crossfades dry and wet by MIX (CrossfadeK5). The original mixed inside the
//             effect, before CLIP; here CLIP shapes the wet signal only (the same at MIX 100, the default)
//
// Knobs k: 0 ATTACK (−100 … +100), 1 SUSTAIN (−100 … +100), 2 SPEED, 3 OUTPUT GAIN, 4 unused, 5 MIX (the shell's).
// Option 0 = CLIP ("fx.transient.type1": the model keeps it in its type1 field). At ATTACK 0, SUSTAIN 0, OUTPUT 0 dB,
// steady CLIP OFF the gain stages are skipped: the wet signal is the input bit for bit. Idle: a zero block once the envelopes
// have died leaves exact zeros.
#pragma once

#include "base/Limits.h"
#include "dsp/kernels/strip_kernels.h"
#include "fx/EffectBase.h"

namespace fx
{
class Transient final : public EffectBase
{
public:
    enum Option : int
    {
        kOptClip = 0
    };

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override; // kOptClip, kClearState
    void process(float* left, float* right, const ProcessContext&) noexcept override;

    float envFast() const noexcept { return e1_; }
    float gain() const noexcept { return g_; }

private:
    void clearState() noexcept;
    void times() noexcept;
    float outTarget() const noexcept;
    static float soft(float x) noexcept;

    float fs_ = 44100.0f;
    // ATTACK 0, SUSTAIN 0, SPEED 50, OUTPUT 0 dB, —, MIX 100
    float v_[base::kKnobs] = {0.5f, 0.5f, 0.5f, 0.5f, 0.0f, 1.0f};
    bool clip_ = false, renderedClip_ = false, live_ = false;
    float e1_ = 0.0f, e2_ = 0.0f, e3_ = 0.0f, pk_ = 0.0f, g_ = 1.0f;
    int hold_ = 0, holdN_ = 529;
    float aFast_ = 0.0f, aSlow_ = 0.0f, rShort_ = 0.0f, rLong_ = 0.0f;
    dsp::strip::GainRamp out_;
};
} // namespace fx
