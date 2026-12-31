// CHANNEL EQ — see ChannelEq.h. Ported from tristantinus's SP-16 APP.
#include "fx/effects/ChannelEq.h"

#include "dsp/kernels/chorus_params.h"
#include "dsp/Vec.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"
#include "fx/effects/EqGain.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace fx
{
namespace
{
float unit(float x) noexcept
{
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}
bool lowCutOn(float v) noexcept { return dsp::mod::rintIdx(0, 101, unit(v)) > 0; }
bool highCutOn(float v) noexcept { return dsp::mod::rintIdx(0, 101, unit(v)) < 100; }
double lowCutPosition(float v) noexcept
{
    return (std::max(1.0, 100.0 * static_cast<double>(unit(v))) - 1.0) / 99.0;
}
double highCutPosition(float v) noexcept
{
    return std::min(1.0, 100.0 * static_cast<double>(unit(v)) / 99.0);
}
float logValue(double v) noexcept { return static_cast<float>(std::log2(v)); }
} // namespace

double ChannelEq::loCutHz(float v) noexcept // step 0 = OFF; 1 … 100 → 20 … 600 Hz (continuous between steps)
{
    if (! lowCutOn(v))
        return 0.0;
    return 20.0 * std::pow(30.0, lowCutPosition(v));
}
double ChannelEq::midHz(float v) noexcept
{
    return 100.0 * std::pow(100.0, static_cast<double>(unit(v)));
}
float ChannelEq::gainDb(float v) noexcept // −15 … +15 dB; the centre is exactly 0
{
    return -15.0f + 30.0f * unit(v);
}

double ChannelEq::hiCutHz(float v) noexcept
{
    return highCutOn(v) ? 1000.0 * std::pow(20.0, highCutPosition(v)) : 0.0;
}
double ChannelEq::lowShelfHz(float v) noexcept { return 25.0 * std::pow(16.0, static_cast<double>(unit(v))); }
double ChannelEq::midQ(float v) noexcept { return 0.1 * std::pow(100.0, static_cast<double>(unit(v))); }
double ChannelEq::highShelfHz(float v) noexcept { return 1000.0 * std::pow(16.0, static_cast<double>(unit(v))); }

void ChannelEq::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    for (auto& cache : design_)
        cache = {};
    fixedMidQ_ = 0;
    clearState();
}

void ChannelEq::prepareFixedBands(double sampleRate, int maxBlock)
{
    prepare(sampleRate, maxBlock);
    // Match Svf::design, including the log-frequency rounding in clearState().
    for (int i = 0; i < 3; ++i)
    {
        const double hz = std::exp2(static_cast<double>(frequency_[i + 1].cur));
        warped_[i] = std::tan(std::numbers::pi * std::min(std::max(hz, 10.0), 0.45 * fs_) / fs_);
    }
    fixedMidQ_ = std::exp2(static_cast<double>(midQ_.cur));
}

void ChannelEq::clearState() noexcept
{
    for (auto& b : band_)
    {
        b.clear();
        b.on = false;
    }
    gain_[0].snap(gainDb(v_[1]));
    gain_[1].snap(gainDb(v_[3]));
    gain_[2].snap(gainDb(v_[4]));
    if (fixedMidQ_ > 0)
    {
        design(0x1fu, true);
        filtersSettled_ = true;
        return;
    }
    frequency_[0].snap(logValue(std::max(20.0, loCutHz(v_[0]))));
    frequency_[1].snap(logValue(lowShelfHz(v_[7])));
    frequency_[2].snap(logValue(midHz(v_[2])));
    frequency_[3].snap(logValue(highShelfHz(v_[9])));
    const double highCut = hiCutHz(v_[base::kKnobs]);
    frequency_[4].snap(logValue(highCut > 0.0 ? highCut : 20000.0));
    midQ_.snap(logValue(midQ(v_[8])));
    const float out = gainDb(v_[5]);
    out_.snap(out == 0.0f ? 1.0f : dsp::strip::dbToGain(out));
    design(0x1fu, true);
    filtersSettled_ = true;
}

void ChannelEq::reset() noexcept
{
    clearState();
}

void ChannelEq::setParam(int index, float value01) noexcept
{
    if (index < 0 || index >= kParamCount || v_[index] == value01)
        return;
    using dsp::strip::EqDesign;
    v_[index] = value01;
    if (index != 1 && index != 3 && index != 4)
        fixedMidQ_ = 0; // a change of tuning, cuts or output resumes the normal variable path
    if (index == 5) // OUTPUT has its own gain ramp
    {
        const float out = gainDb(value01);
        out_.target = out == 0.0f ? 1.0f : dsp::strip::dbToGain(out);
        return;
    }
    filtersSettled_ = false;
    switch (index)
    {
    case 0:
        frequency_[0].target = EqDesign::logTarget(20.0, 30.0, lowCutPosition(value01));
        break;
    case 1:
        gain_[0].target = gainDb(value01);
        break;
    case 2:
        frequency_[2].target = EqDesign::logTarget(100.0, 100.0, static_cast<double>(unit(value01)));
        break;
    case 3:
        gain_[1].target = gainDb(value01);
        break;
    case 4:
        gain_[2].target = gainDb(value01);
        break;
    case 6:
        frequency_[4].target = EqDesign::logTarget(1000.0, 20.0, highCutPosition(value01));
        break;
    case 7:
        frequency_[1].target = EqDesign::logTarget(25.0, 16.0, static_cast<double>(unit(value01)));
        break;
    case 8:
        midQ_.target = EqDesign::logTarget(0.1, 100.0, static_cast<double>(unit(value01)));
        break;
    case 9:
        frequency_[3].target = EqDesign::logTarget(1000.0, 16.0, static_cast<double>(unit(value01)));
        break;
    }
}

void ChannelEq::setOption(int which, int value) noexcept
{
    if (which == kClearState && value != 0)
        clearState();
}

void ChannelEq::designCut(int stage, bool on, dsp::strip::Svf::Shape shape, bool snap) noexcept
{
    auto& cut = band_[stage];
    float& mix = cutMix_[stage == 0 ? 0 : 1];
    if (on)
    {
        cut.designWarped(shape, dsp::strip::EqDesign::frequencyWarp(fs_, frequency_[stage]), 0.7071, 1.0);
        if (! cut.on && mix == 0.0f)
            cut.clear();
    }
    if (snap)
    {
        mix = on ? 1.0f : 0.0f;
        if (! on)
            cut.clear();
    }
    cut.on = on;
}

// The cuts' on/off state is cached per knob value, not recalculated every sub-block.
unsigned ChannelEq::changedCuts() const noexcept
{
    return (loCutOn_.get(v_[0], lowCutOn) != band_[0].on ? 1u : 0u) |
           (hiCutOn_.get(v_[base::kKnobs], highCutOn) != band_[4].on ? 1u << 4 : 0u);
}

void ChannelEq::design(unsigned mask, bool snap) noexcept
{
    if ((mask & 1u) != 0)
        designCut(0, loCutOn_.get(v_[0], lowCutOn), dsp::strip::Svf::HighPass, snap);
    if ((mask & (1u << 4)) != 0)
        designCut(4, hiCutOn_.get(v_[base::kKnobs], highCutOn), dsp::strip::Svf::LowPass, snap);
    static constexpr dsp::strip::Svf::Shape kShape[3] = {dsp::strip::Svf::LowShelf, dsp::strip::Svf::Bell,
                                                         dsp::strip::Svf::HighShelf};
    for (int b = 0; b < 3; ++b)
    {
        if ((mask & (1u << (b + 1))) == 0)
            continue;
        auto& f = band_[b + 1];
        const bool on = gain_[b].cur != 0.0f; // exactly 0 dB = skipped (bit-exact)
        if (on && fixedMidQ_ > 0 && std::abs(gain_[b].cur) <= 15.0f)
            f.designWarped(kShape[b], warped_[b], b == 1 ? fixedMidQ_ : 0.7071, eq::designGain(gain_[b].cur));
        else if (on)
            design_[b].apply(f, kShape[b], fs_, frequency_[b + 1],
                             b == 1 ? std::exp2(static_cast<double>(midQ_.cur)) : 0.7071, gain_[b]);
        if (on != f.on)
            f.clear();
        f.on = on;
    }
}

bool ChannelEq::idleTail() noexcept
{
    float m = 0.0f;
    for (int i = 0; i < kStages; ++i)
        if (band_[i].on || (i == 0 && cutMix_[0] != 0.0f) || (i == 4 && cutMix_[1] != 0.0f))
            m = std::max(m, band_[i].stateMax());
    if (m > 1.0e-9f)
        return false;
    for (auto& b : band_)
        b.clear();
    bool moved = false; // nothing sounds: settle the glides now
    for (auto& g : gain_)
    {
        moved = moved || g.moving();
        g.snap(g.target);
    }
    for (auto& f : frequency_)
    {
        moved = moved || f.moving();
        f.snap(f.target);
    }
    moved = moved || midQ_.moving();
    midQ_.snap(midQ_.target);
    out_.snap(out_.target);
    if (moved || changedCuts() != 0 || cutMix_[0] != (band_[0].on ? 1.0f : 0.0f) ||
        cutMix_[1] != (band_[4].on ? 1.0f : 0.0f))
        design(0x1fu, true);
    return true;
}

// No knob moves a filter during this block, and neither cut is fading in or out.
bool ChannelEq::settled() const noexcept
{
    const auto moves = [](const dsp::strip::Glide& g) { return g.moving(); };
    return ! std::ranges::any_of(gain_, moves) && ! std::ranges::any_of(frequency_, moves) && ! midQ_.moving() &&
           changedCuts() == 0 && cutMix_[0] == (band_[0].on ? 1.0f : 0.0f) && cutMix_[1] == (band_[4].on ? 1.0f : 0.0f);
}

template <bool Vector> void ChannelEq::run(float* left, float* right) noexcept
{
    using dsp::strip::Svf;
    constexpr int n = base::kBlockFrames;
    if (dsp::vec::silent(left, right, n) && idleTail())
        return; // idle: zeros in, zeros out
    if (Vector && (filtersSettled_ || settled()))
    {
        filtersSettled_ = true;
        Svf* active[kStages];
        int count = 0;
        for (auto& b : band_)
            if (b.on)
                active[count++] = &b;
        Svf::cascadeBlock(active, count, left, right);
        out_.apply(left, right, n);
        return;
    }
    for (int s = 0; s < n; s += dsp::strip::kSub)
    {
        unsigned blend = 0;
        for (int i = 0; i < 3; ++i)
            if (gain_[i].step())
                blend |= 1u << (i + 1);
        if (midQ_.step())
            blend |= 1u << 2;
        unsigned changed = changedCuts();
        for (int i = 0; i < kStages; ++i)
            if (frequency_[i].step())
                changed |= 1u << i;
        if ((changed & ~blend) != 0)
            design(changed & ~blend); // blended stages are redesigned in order below
        const bool fading = cutMix_[0] != (band_[0].on ? 1.0f : 0.0f) ||
                            cutMix_[1] != (band_[4].on ? 1.0f : 0.0f);
        if (fading || blend != 0)
        {
            // Only a transitioning sub-block leaves the paired SIMD cascade.
            // Preserve the old filter tail and move the blend continuously.
            float* l = left + s;
            float* r = right + s;
            constexpr int sub = dsp::strip::kSub;
            for (int stage = 0; stage < kStages; ++stage)
            {
                auto& band = band_[stage];
                if ((blend & (1u << stage)) != 0)
                {
                    const Svf before = band;
                    design(1u << stage);
                    dsp::strip::EqDesign::transition<Vector>(before, band, l, r);
                    continue;
                }
                const int cut = stage == 0 ? 0 : (stage == 4 ? 1 : -1);
                const float target = band.on ? 1.0f : 0.0f;
                if (cut >= 0 && cutMix_[cut] != target)
                {
                    float dryL[sub], dryR[sub];
                    for (int i = 0; i < sub; ++i)
                    {
                        dryL[i] = l[i];
                        dryR[i] = r[i];
                    }
                    if (Vector)
                        band.process(l, r, sub);
                    else
                        band.processScalar(l, r, sub);
                    float mix = cutMix_[cut];
                    const float step = (target > mix ? 1.0f : -1.0f) / static_cast<float>(n);
                    for (int i = 0; i < sub; ++i)
                    {
                        l[i] = dryL[i] + (l[i] - dryL[i]) * mix;
                        r[i] = dryR[i] + (r[i] - dryR[i]) * mix;
                        mix = std::clamp(mix + step, 0.0f, 1.0f);
                    }
                    cutMix_[cut] = mix;
                    if (mix == 0.0f)
                        band.clear();
                }
                else if (band.on)
                {
                    if (Vector)
                        band.process(l, r, sub);
                    else
                        band.processScalar(l, r, sub);
                }
            }
        }
        else
        {
            Svf* active[kStages]; // settled stages use the existing exact SIMD/scalar path
            int count = 0;
            for (auto& b : band_)
                if (b.on)
                    active[count++] = &b;
            if (Vector)
                Svf::cascade(active, count, left + s, right + s, dsp::strip::kSub);
            else
                Svf::cascadeScalar(active, count, left + s, right + s, dsp::strip::kSub);
        }
    }
    if (Vector)
        out_.apply(left, right, n);
    else
        out_.applyScalar(left, right, n);
}

void ChannelEq::process(float* left, float* right, const ProcessContext&) noexcept
{
    run<true>(left, right);
}

void ChannelEq::processScalar(float* left, float* right) noexcept
{
    run<false>(left, right);
}
} // namespace fx

const fx::EffectDescriptor fx::effects::kChannelEqEffect{
    .id = "channeleq",
    .name = "CHANNEL EQ",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.channeleq.locut", "fx.channeleq.low", "fx.channeleq.midfreq", "fx.channeleq.mid",
               "fx.channeleq.high", "fx.channeleq.output", "fx.channeleq.hicut", "fx.channeleq.lofreq",
               "fx.channeleq.midq", "fx.channeleq.hifreq"},
    .options = {},
    .visual = "eqCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::WetOnly),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::ChannelEq>,
    .featureFlag = {}};
