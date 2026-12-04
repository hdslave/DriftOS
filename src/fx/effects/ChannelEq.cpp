// CHANNEL EQ — see ChannelEq.h. Ported from tristantinus's SP-16 APP.
#include "fx/effects/ChannelEq.h"

#include "dsp/kernels/chorus_params.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <cmath>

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
float logValue(double v) noexcept { return static_cast<float>(std::log2(v)); }
} // namespace

double ChannelEq::loCutHz(float v) noexcept // step 0 = OFF; 1 … 100 → 20 … 600 Hz (continuous between steps)
{
    if (! lowCutOn(v))
        return 0.0;
    const double s = std::max(1.0, 100.0 * static_cast<double>(unit(v)));
    return 20.0 * std::pow(30.0, (s - 1.0) / 99.0);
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
    return highCutOn(v) ? 1000.0 * std::pow(20.0, std::min(1.0, 100.0 * static_cast<double>(unit(v)) / 99.0)) : 0.0;
}
double ChannelEq::lowShelfHz(float v) noexcept { return 25.0 * std::pow(16.0, static_cast<double>(unit(v))); }
double ChannelEq::midQ(float v) noexcept { return 0.1 * std::pow(100.0, static_cast<double>(unit(v))); }
double ChannelEq::highShelfHz(float v) noexcept { return 1000.0 * std::pow(16.0, static_cast<double>(unit(v))); }

void ChannelEq::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    clearState();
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
    frequency_[0].snap(logValue(std::max(20.0, loCutHz(v_[0]))));
    frequency_[1].snap(logValue(lowShelfHz(v_[7])));
    frequency_[2].snap(logValue(midHz(v_[2])));
    frequency_[3].snap(logValue(highShelfHz(v_[9])));
    const double highCut = hiCutHz(v_[base::kKnobs]);
    frequency_[4].snap(logValue(highCut > 0.0 ? highCut : 20000.0));
    midQ_.snap(logValue(midQ(v_[8])));
    const float out = gainDb(v_[5]);
    out_.snap(out == 0.0f ? 1.0f : dsp::strip::dbToGain(out));
    design();
}

void ChannelEq::reset() noexcept
{
    clearState();
}

void ChannelEq::setParam(int index, float value01) noexcept
{
    if (index < 0 || index >= kParamCount || v_[index] == value01)
        return;
    v_[index] = value01;
    switch (index)
    {
    case 0:
        frequency_[0].target = logValue(std::max(20.0, loCutHz(value01))); // OFF ↔ on switches at once, the frequency glides
        break;
    case 1:
        gain_[0].target = gainDb(value01);
        break;
    case 2:
        frequency_[2].target = logValue(midHz(value01));
        break;
    case 3:
        gain_[1].target = gainDb(value01);
        break;
    case 4:
        gain_[2].target = gainDb(value01);
        break;
    case 5:
    {
        const float out = gainDb(value01);
        out_.target = out == 0.0f ? 1.0f : dsp::strip::dbToGain(out);
        break;
    }
    case 6:
    {
        const double hz = hiCutHz(value01);
        frequency_[4].target = logValue(hz > 0.0 ? hz : 20000.0);
        break;
    }
    case 7:
        frequency_[1].target = logValue(lowShelfHz(value01));
        break;
    case 8:
        midQ_.target = logValue(midQ(value01));
        break;
    case 9:
        frequency_[3].target = logValue(highShelfHz(value01));
        break;
    }
}

void ChannelEq::setOption(int which, int value) noexcept
{
    if (which == kClearState && value != 0)
        clearState();
}

void ChannelEq::designCut(int stage, bool on, dsp::strip::Svf::Shape shape, float logHz) noexcept
{
    auto& cut = band_[stage];
    if (on)
        cut.design(shape, fs_, std::exp2(static_cast<double>(logHz)), 0.7071, 0.0);
    if (on != cut.on)
        cut.clear();
    cut.on = on;
}

// Asked every sub-block; each switch takes a library rounding, so it is kept per knob value.
bool ChannelEq::cutsChanged() const noexcept
{
    return loCutOn_.get(v_[0], lowCutOn) != band_[0].on || hiCutOn_.get(v_[base::kKnobs], highCutOn) != band_[4].on;
}

void ChannelEq::design() noexcept
{
    designCut(0, loCutOn_.get(v_[0], lowCutOn), dsp::strip::Svf::HighPass, frequency_[0].cur);
    designCut(4, hiCutOn_.get(v_[base::kKnobs], highCutOn), dsp::strip::Svf::LowPass, frequency_[4].cur);
    static constexpr dsp::strip::Svf::Shape kShape[3] = {dsp::strip::Svf::LowShelf, dsp::strip::Svf::Bell,
                                                         dsp::strip::Svf::HighShelf};
    for (int b = 0; b < 3; ++b)
    {
        auto& f = band_[b + 1];
        const bool on = gain_[b].cur != 0.0f; // exactly 0 dB = skipped (bit-exact)
        if (on)
            f.design(kShape[b], fs_, std::exp2(static_cast<double>(frequency_[b + 1].cur)),
                     b == 1 ? std::exp2(static_cast<double>(midQ_.cur)) : 0.7071, static_cast<double>(gain_[b].cur));
        if (on != f.on)
            f.clear();
        f.on = on;
    }
}

bool ChannelEq::idleTail() noexcept
{
    float m = 0.0f;
    for (const auto& b : band_)
        if (b.on)
            m = std::max(m, b.stateMax());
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
    if (moved || cutsChanged())
        design();
    return true;
}

template <bool Vector> void ChannelEq::run(float* left, float* right) noexcept
{
    using dsp::strip::Svf;
    constexpr int n = base::kBlockFrames;
    if (dsp::strip::silent(left, right, n) && idleTail())
        return; // idle: zeros in, zeros out
    for (int s = 0; s < n; s += dsp::strip::kSub)
    {
        bool changed = false;
        for (auto& g : gain_)
            changed = g.step() || changed;
        for (auto& f : frequency_)
            changed = f.step() || changed;
        changed = midQ_.step() || changed;
        if (changed || cutsChanged())
            design();
        Svf* active[kStages]; // the stages that are on, in their order
        int count = 0;
        for (auto& b : band_)
            if (b.on)
                active[count++] = &b;
        if (Vector)
            Svf::cascade(active, count, left + s, right + s, dsp::strip::kSub);
        else
            Svf::cascadeScalar(active, count, left + s, right + s, dsp::strip::kSub);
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
