// Linked stereo dynamic EQ. Four independent detectors listen to the dry input.
// The corresponding audio filters run in series. No oversampling or lookahead.
#pragma once

#include "base/DynamicEq.h"
#include "dsp/kernels/strip_kernels.h"
#include "fx/EffectBase.h"

namespace fx
{
class DynamicEq final : public EffectBase
{
public:
    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int k, float v) noexcept override;
    void restoreParams(std::span<const float> values) noexcept override;
    void setOption(int which, int value) noexcept override;
    void process(float* left, float* right, const ProcessContext&) noexcept override;
    float telemetry(int which) const noexcept override;
    bool needsSilentInput(const ProcessContext&) const noexcept override;
    bool needsQuietInput(float level, const ProcessContext&) const noexcept override;

private:
    struct Band
    {
        struct KeyCoefficients
        {
            float a1, a2, a3, m1, m2;
        } key{};
        dsp::strip::Svf audio{};
        dsp::strip::Svf::Mix start{};
        dsp::strip::Glide frequency{}, q{}, gain{};
        int mode = base::deq::Above, shape = base::deq::Bell, currentShape = base::deq::Bell;
        float range = 0, threshold = -24, slope = 0, attack = 0, release = 0;
        double change = 0, target = 0;
        float level = -120, designedDb = 0, peak = 0, windowPeak = 0;
        int hold = 0, holdTime = 0;
        bool dirty = true, retune = true;
        double warped = 0, shelfK = 0;

        void tuneFrequency(double fs) noexcept;
        void tuneKey() noexcept;
        void detect(float sample, bool refresh) noexcept;
        float targetDb() const noexcept;
        void update() noexcept;
    };
    void setControl(Band& b, int k, int control, float v) noexcept;
    static constexpr int kWindows = base::kBlockFrames / dsp::strip::kSub;
    // Stereo history stays with its band across changes in detector pairing.
    struct KeyState
    {
        base::simd::F32x2 c1{}, c2{};
    };
    std::array<KeyState, base::deq::kBands> states_{};
    using Peaks = float[kWindows][base::deq::kBands];
    template <bool Bell> void detectFourKeys(const float* stereo, int windows, Peaks& peaks) noexcept;
    void detectKeys(const float* stereo, int windows, Peaks& peaks) noexcept;
    struct Times { float attack, release, normalized; };
    float coefficient(float v, bool attack) const noexcept;
    const Times* times_ = nullptr;
    bool keysSettled_ = false;
    // FX-056 replays all controls on every activation. Reset keeps the decoded
    // targets, so an identical value needs no further conversion at this rate.
    std::array<float, base::kEffectKnobs> applied_{};
    double fs_ = base::kEngineRate;
    std::array<Band, base::deq::kBands> bands_{};
    dsp::strip::GainRamp output_{};
};
} // namespace fx
