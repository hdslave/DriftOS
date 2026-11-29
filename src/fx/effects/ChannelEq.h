// CHANNEL EQ — ported from tristantinus's SP-16 APP (its own design): a console channel-strip EQ. FX1/FX2 (the
// track inserts only, as in the SP-16 APP).
//
//   LO CUT    OFF, or a 12 dB/oct high-pass at 20·30^((s − 1)/99) Hz for steps s 1 … 100 (20 … 600 Hz)
//   LOW       a shelf at 100 Hz, ±15 dB
//   MID       a bell at MID FREQ 100·100^v Hz (100 Hz … 10 kHz), Q 1.0, ±15 dB
//   HIGH      a shelf at 8 kHz, ±15 dB
//   OUTPUT    OUTPUT GAIN ±15 dB, ramped over the block
//   filters   the dsp::strip::Svf (Simper trapezoidal SVF), one coefficient set for both channels; gains, MID FREQ and
//   the
//             LO CUT frequency glide per 16-frame sub-block (no zipper). A band at exactly 0 dB, or LO CUT at OFF, is
//             skipped: flat is bit-exact pass-through
//   wet       the equalised signal; WetOnly (no MIX)
//
// The original has a SHIFT layer on a second knob page: HI CUT, LO FREQ, MID Q and HI FREQ. hdslaveOS effects have
// one six-knob page, so those four stay at the original's defaults here (HI CUT OFF, 100 Hz, Q 1.0, 8 kHz).
//
// Knobs k: 0 LO CUT, 1 LOW GAIN, 2 MID FREQ, 3 MID GAIN, 4 HI GAIN, 5 OUTPUT GAIN. No options. Idle: a zero block
// once every filter state is below 1e-9 leaves exact zeros and settles the glides.
#pragma once

#include "base/Limits.h"
#include "dsp/kernels/strip_kernels.h"
#include "fx/EffectBase.h"

namespace fx
{
class ChannelEq final : public EffectBase
{
public:
    static constexpr double kLowShelfHz = 100.0, kMidQ = 1.0, kHighShelfHz = 8000.0; // the original's SHIFT defaults

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override; // kClearState
    void process(float* left, float* right, const ProcessContext&) noexcept override;

    const dsp::strip::Svf& stage(int i) const noexcept { return band_[i]; } // 0 LO CUT, 1 LOW, 2 MID, 3 HIGH

    // The settings' frequencies and gains (also the visual's): LO CUT in Hz (0 = OFF), MID FREQ in Hz, gains in dB.
    static double loCutHz(float v) noexcept;
    static double midHz(float v) noexcept;
    static float gainDb(float v) noexcept;

private:
    void clearState() noexcept;
    void design() noexcept;
    bool idleTail() noexcept;
    float loCutLog() const noexcept;
    float midLog() const noexcept;

    double fs_ = 44100.0;
    float v_[base::kKnobs] = {0.0f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f}; // LO CUT OFF, every gain 0 dB, MID FREQ 1 kHz
    dsp::strip::Svf band_[4];
    dsp::strip::Glide gain_[3], mid_, cut_; // gains LOW MID HIGH (dB), MID FREQ and LO CUT (log2 Hz)
    bool cutOn_ = false;
    dsp::strip::GainRamp out_;
};
} // namespace fx
