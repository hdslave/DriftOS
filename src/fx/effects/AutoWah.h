// AUTO WAH — ported from tristantinus's SP-16 APP (its own design): an envelope follower sweeping a resonant
// band-pass. FX1/FX2 (the track inserts only, as in the SP-16 APP).
//
//   follower  the peak of max(|L|, |R|) over each 32-frame sub-block; attack 3 ms, release 150 ms (one-pole, scaled
//             by the sub-block), held to 0 … 4
//   sweep     f = FREQUENCY·2^(RANGE·min(1, env·SENS)), FREQUENCY 100·10^v Hz (100 Hz … 1 kHz), RANGE 0 … 5 octaves,
//             SENS 0 … +36 dB; f ≤ 0.24·fs
//   filter    Chamberlin state-variable, band output, Q = 0.7 + 9.3·RESONANCE (damping 1/Q), stereo, coefficient
//             g = 2·sin(π·f/fs) per sub-block. Ours: g is also held to 90 % of the filter's stability limit
//             g² + 2·g/Q < 4. The original's 0.24·fs ceiling alone lets the filter diverge at low RESONANCE (Q ≤ 1)
//             once a loud input drives a high FREQUENCY and RANGE to the top of the sweep.
//   wet       the band-pass output; the shell crossfades dry and wet by MIX (CrossfadeK5)
//
// Knobs k: 0 SENS, 1 FREQUENCY, 2 RANGE, 3 RESONANCE, 4 unused, 5 MIX (the shell's). No options.
// Idle: a zero input block while the filter state is below 1e-9 skips the filter and leaves exact zeros (the follower
// keeps falling, so a sound after the silence starts where it would have). reset() and kClearState zero everything.
#pragma once

#include "base/Limits.h"
#include "fx/EffectBase.h"

namespace fx
{
class AutoWah final : public EffectBase
{
public:
    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override; // kClearState
    void process(float* left, float* right, const ProcessContext&) noexcept override;

    float envelope() const noexcept { return env_; }
    float lastCutoffHz() const noexcept { return lastF_; }
    float lastCoefficient() const noexcept { return lastG_; }

private:
    void clearState() noexcept;
    void derive() noexcept;

    double fs_ = 44100.0;
    float v_[base::kKnobs] = {0.5f, 0.3f, 0.7f, 0.5f, 0.0f, 1.0f}; // the original's defaults
    bool dirty_ = true;
    // derived (when a knob changed)
    float sens_ = 1.0f, fLo_ = 200.0f, range_ = 3.5f, damp_ = 1.0f, gMax_ = 1.0f;
    float atk_ = 0.0f, rel_ = 0.0f, fMax_ = 10584.0f, invFs_ = 1.0f / 44100.0f;
    // state
    float env_ = 0.0f, b1l_ = 0.0f, b2l_ = 0.0f, b1r_ = 0.0f, b2r_ = 0.0f, lastF_ = 0.0f, lastG_ = 0.0f;
    bool quiet_ = true, gValid_ = false;
};
} // namespace fx
