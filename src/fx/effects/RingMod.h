// RING MOD — ported from tristantinus's SP-16 APP (its own design): the input multiplied by a sine carrier whose
// pitch an LFO can wobble. FX1/FX2 (the track inserts only, as in the SP-16 APP).
//
//   carrier   FREQUENCY 20·250^v Hz (20 Hz … 5 kHz), times 2^(2·DEPTH·sin(LFO)): DEPTH 100 wobbles ±2 octaves
//   LFO       RATE on the modlfo law (0.05 … 20 Hz free, or 8 BAR … 1/16 with SYNC), updated per 32 frames
//   wet       x·carrier per sample; the shell crossfades dry and wet by MIX (CrossfadeK5), as the original did inside
//             the effect
//
// Knobs k: 0 FREQUENCY, 1 DEPTH, 2 RATE, 3 and 4 unused, 5 MIX (the shell's). Option 0 = SYNC ("fx.ringmod.sync").
// reset() (activation) and kClearState restart the carrier and the LFO; retrigger() restarts them at the next block.
// The carrier starts at its peak (cosine phase), so a hit on the very first sample is heard (the original started at
// the sine's zero; a free-running carrier sounds the same either way). Zero in gives exactly zero out.
#pragma once

#include "base/Limits.h"
#include "fx/EffectBase.h"

namespace fx
{
class RingMod final : public EffectBase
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

    float carrierHz() const noexcept { return f0_; }
    float lfoHz() const noexcept { return lfoHz_; }

private:
    void clearState() noexcept;

    double fs_ = 44100.0;
    // the original's defaults: 316 Hz, no wobble, 0.55 Hz, wet
    float v_[base::kKnobs] = {0.5f, 0.0f, 0.4f, 0.0f, 0.0f, 1.0f};
    bool sync_ = false, dirty_ = true, retrig_ = false;
    float bpm_ = 120.0f;
    float ph_ = 0.25f, lph_ = 0.0f, f0_ = 316.2f, lfoHz_ = 0.55f;
    float carrier_[2049]; // sin over 0…π in 2048 steps (only the first half, 0…π/2, is read); built by prepare() (see RingMod.cpp)
};
} // namespace fx
