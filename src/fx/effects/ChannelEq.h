// CHANNEL EQ — ported from tristantinus's SP-16 APP (its own design): a console channel-strip EQ. FX1/FX2 (the
// track inserts only, as in the SP-16 APP).
//
//   LO CUT    OFF, or a 12 dB/oct high-pass at 20·30^((s − 1)/99) Hz for steps s 1 … 100 (20 … 600 Hz)
//   LOW       a shelf at 100 Hz, ±15 dB
//   MID       a bell at MID FREQ 100·100^v Hz (100 Hz … 10 kHz), Q 1.0, ±15 dB
//   HIGH      a shelf at 8 kHz, ±15 dB
//   OUTPUT    OUTPUT GAIN ±15 dB, ramped over the block
// SHIFT adds HI CUT (1–20 kHz or OFF), LO FREQ (25–400 Hz), MID Q (0.1–10), and HI FREQ (1–16 kHz).
// Filter gains, frequencies, and Q glide every 16 frames. Inactive cuts and flat bands are skipped.
#pragma once

#include "base/NearMath.h"
#include "base/Limits.h"
#include "dsp/kernels/strip_kernels.h"
#include "fx/EffectBase.h"

namespace fx
{
class ChannelEq final : public EffectBase
{
public:
    void prepare(double sampleRate, int maxBlock) override;
    // Mixer strips move only the three gains. Prepare the fixed tuning on the message thread.
    void prepareFixedBands(double sampleRate, int maxBlock);
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override; // kClearState
    void process(float* left, float* right, const ProcessContext&) noexcept override;
    // The reference: every stage one after the other with the scalar kernels. process() runs the stages two at a time
    // with the vector ones and gives the same bits (tests/unit/fx/test_fx_channeleq.cpp).
    void processScalar(float* left, float* right) noexcept;

    const dsp::strip::Svf& stage(int i) const noexcept { return band_[i]; } // 0 LO CUT, 1 LOW, 2 MID, 3 HIGH, 4 HI CUT

    // The settings' frequencies and gains (also the visual's): LO CUT in Hz (0 = OFF), MID FREQ in Hz, gains in dB.
    static double loCutHz(float v) noexcept;
    static double midHz(float v) noexcept;
    static double hiCutHz(float v) noexcept;
    static double lowShelfHz(float v) noexcept;
    static double midQ(float v) noexcept;
    static double highShelfHz(float v) noexcept;
    static float gainDb(float v) noexcept;

private:
    void clearState() noexcept;
    void design(unsigned mask = 0x1fu, bool snap = false) noexcept;
    bool idleTail() noexcept;
    void designCut(int stage, bool on, dsp::strip::Svf::Shape shape, bool snap) noexcept;
    unsigned changedCuts() const noexcept;
    bool settled() const noexcept;
    template <bool Vector> void run(float* left, float* right) noexcept;

    double fs_ = 44100.0;
    double warped_[3] {}, fixedMidQ_ = 0; // zero Q selects the fully variable EQ
    static constexpr int kParamCount = 10;
    float v_[kParamCount] = {0.0f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 1.0f, 0.5f, 0.5f, 0.75f};
    static constexpr int kStages = 5; // LO CUT, LOW, MID, HIGH, HI CUT
    dsp::strip::Svf band_[kStages];
    float cutMix_[2]{}; // LO/HI cut fade over one engine block, only at on/off boundaries
    dsp::strip::Glide gain_[3], frequency_[5], midQ_; // frequency in log2 Hz, Q in log2 Q
    dsp::strip::GainRamp out_;
    dsp::strip::EqDesign design_[3];
    mutable base::Memo<float, bool> loCutOn_, hiCutOn_; // LO CUT's and HI CUT's on / off for the knob's value
    bool filtersSettled_ = false; // valid until the next filter edit
};
} // namespace fx
