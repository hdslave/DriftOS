// Four-band PARAMETRIC EQ, ported from tristantinus's SP-16 APP.
// The main page edits bands 1–2. SHIFT edits bands 3–4. Each band has frequency, gain and Q.
#pragma once

#include "dsp/kernels/strip_kernels.h"
#include "fx/EffectBase.h"

#include <array>

namespace fx
{
class ParamEq final : public EffectBase
{
public:
    static constexpr int kBands = 4;
    static constexpr int kParamsPerBand = 3;
    static constexpr std::array<float, kBands> kFrequencyDefaults{0.233f, 0.466f, 0.667f, 0.867f};
    static constexpr std::array<float, kBands> kQDefaults{6.0f / 99, 9.0f / 99, 9.0f / 99, 6.0f / 99};

    static double frequency(float value) noexcept;
    static float gainDb(float value) noexcept;
    static float q(float value) noexcept;

    void prepare(double sampleRate, int maxBlock) override;
    void reset() noexcept override;
    void setParam(int index, float value01) noexcept override;
    void setOption(int which, int value) noexcept override;
    void process(float* left, float* right, const ProcessContext&) noexcept override;
    // The reference: every band one after the other with the scalar kernel. process() runs the bands two at a time
    // with the vector ones and gives the same bits (tests/unit/fx/test_fx_channeleq.cpp).
    void processScalar(float* left, float* right) noexcept;

private:
    struct Band
    {
        dsp::strip::Svf filter {};
        dsp::strip::Glide frequency {}, gain {}, q {};
    };

    void design(int index) noexcept;
    bool idleTail() noexcept;
    template <bool Vector> void run(float* left, float* right) noexcept;

    double sampleRate_ = 44100.0;
    std::array<Band, kBands> bands_ {};
    std::array<dsp::strip::EqDesign, kBands> design_ {};
    bool filtersSettled_ = false; // valid until the next filter edit
};
} // namespace fx
