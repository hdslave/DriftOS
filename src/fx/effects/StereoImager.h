// Stereo Imager ("imager"): the stereo picture of a track, a bus or the mix, in mid/side. The app's own design (no
// stock counterpart); a mastering tool that also widens a mono sample.
//
//   M = (L + R)/2, S = (L − R)/2
//   SPACE      S += space · 0.7 · HPF300(M delayed 13.7 ms)   complementary pseudo-stereo (Lauridsen): what is added
//                                                            to the left is taken from the right, so the mono sum
//                                                            never changes; the high-pass keeps the bass centred
//   MONO BASS  S → two 2nd-order Butterworth high-passes      (24 dB/oct, Linkwitz–Riley) the side below the
//                                                            frequency is removed: the low end in mono
//   AIR        S → high shelf at 7 kHz, 0 … +12 dB           the top of the side only: width you hear as "air"
//   WIDTH      S × width                                     0 % mono, 100 % as it was, 200 % the side doubled
//   BALANCE    L × min(1, 1 − b), R × min(1, 1 + b)
//   L = M + S, R = M − S; the shell crossfades with the input (MIX, CrossfadeK5)
//
// The mid never passes a filter, so the mono sum of the output is the input's at any WIDTH, AIR and MONO BASS
// (SPACE included: it adds to the side only).
//
// Knobs (descriptor page order = internal index k):
//   k0 WIDTH     0 … 200 %                       k3 AIR      0 … +12 dB (0.5 dB steps)
//   k1 SPACE     0 … 100 %                       k4 BALANCE  −100 … +100 (L … R)
//   k2 MONO BASS OFF, 20 … 400 Hz (log)          k5 MIX      the shell's
// WIDTH, SPACE and BALANCE ramp over a block when they change (no zipper noise); filter coefficient changes and bypass transitions also ramp across one block.
//
// Real time: no allocation after prepare (the 13.7 ms mid ring, ≈ 2.6 KB at 44.1 kHz), no libm per sample; the
// matrix, the gains and the ring run four samples per base::simd::F32x4, the three side biquads and the one-pole per
// sample. Budget 6k A9 cycles per block (tests/bench/bench_fx.cpp).
#pragma once

#include "base/Limits.h"
#include "dsp/Filters.h"
#include "dsp/kernels/reverb_kernels.h"
#include "fx/EffectBase.h"

namespace fx
{
class StereoImager final : public EffectBase
{
public:
    static constexpr float kSpaceMs = 13.7f;
    static constexpr float kSpaceGain = 0.7f;
    static constexpr float kSpaceHpHz = 300.0f;
    static constexpr float kAirHz = 7000.0f;

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override; // kClearState
    void process(float* left, float* right, const ProcessContext&) noexcept override;

    // The laws (the knob texts and the tests).
    static float widthPct(float v) noexcept;   // 0 … 200
    static float spacePct(float v) noexcept;   // 0 … 100
    static float monoBassHz(float v) noexcept; // 0 = OFF, else 20 … 400
    static float airDb(float v) noexcept;      // 0 … 12
    static int balance(float v) noexcept;      // −100 … 100

private:
    struct Biquad // transposed direct form II, one channel (the side)
    {
        float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        dsp::BiquadCoefs target{};
        bool moving = false;
        void set(const dsp::BiquadCoefs& c, bool snap) noexcept;
        float tick(float x) noexcept;
        void run(float* x, int n) noexcept;
    };
    void targets(bool snap) noexcept;
    void clearState() noexcept;

    double fs_ = 44100.0;
    float v_[base::kKnobs]{0.5f, 0.0f, 0.0f, 0.0f, 0.5f, 1.0f};
    float lastV_[5]{-1.0f, -1.0f, -1.0f, -1.0f, -1.0f};
    // ramped gains: current → target over a block
    float width_ = 1.0f, widthTgt_ = 1.0f, space_ = 0.0f, spaceTgt_ = 0.0f;
    float gl_ = 1.0f, glTgt_ = 1.0f, gr_ = 1.0f, grTgt_ = 1.0f;
    bool mono_ = false, air_ = false, monoWas_ = false, airWas_ = false;
    Biquad hp1_, hp2_, shelf_;
    float spaceA_ = 0.0f, spaceX_ = 0.0f, spaceY_ = 0.0f; // the SPACE high-pass (one-pole) and its state
    int spaceDelay_ = 604;
    dsp::reverb::Ring ring_; // the mid, for SPACE
    alignas(16) float m_[base::kBlockFrames]{}, s_[base::kBlockFrames]{}, d_[base::kBlockFrames]{};
};
} // namespace fx
