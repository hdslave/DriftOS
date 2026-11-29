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
} // namespace

double ChannelEq::loCutHz(float v) noexcept // step 0 = OFF; 1 … 100 → 20 … 600 Hz (continuous between steps)
{
    if (dsp::mod::rintIdx(0, 101, unit(v)) == 0)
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

float ChannelEq::loCutLog() const noexcept
{
    const double hz = loCutHz(v_[0]);
    return static_cast<float>(std::log2(hz > 0.0 ? hz : 20.0));
}
float ChannelEq::midLog() const noexcept
{
    return static_cast<float>(std::log2(midHz(v_[2])));
}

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
    mid_.snap(midLog());
    cut_.snap(loCutLog());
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
    if (index < 0 || index >= base::kKnobs || v_[index] == value01)
        return;
    v_[index] = value01;
    switch (index)
    {
    case 0:
        cut_.target = loCutLog(); // OFF ↔ on switches at once, the frequency glides
        break;
    case 1:
        gain_[0].target = gainDb(value01);
        break;
    case 2:
        mid_.target = midLog();
        break;
    case 3:
        gain_[1].target = gainDb(value01);
        break;
    case 4:
        gain_[2].target = gainDb(value01);
        break;
    default:
    {
        const float out = gainDb(value01);
        out_.target = out == 0.0f ? 1.0f : dsp::strip::dbToGain(out);
        break;
    }
    }
}

void ChannelEq::setOption(int which, int value) noexcept
{
    if (which == kClearState && value != 0)
        clearState();
}

void ChannelEq::design() noexcept
{
    const bool cut = loCutHz(v_[0]) > 0.0;
    if (cut)
        band_[0].design(dsp::strip::Svf::HighPass, fs_, std::exp2(static_cast<double>(cut_.cur)), 0.7071, 0.0);
    if (cut != band_[0].on)
        band_[0].clear();
    band_[0].on = cutOn_ = cut;
    static constexpr dsp::strip::Svf::Shape kShape[3] = {dsp::strip::Svf::LowShelf, dsp::strip::Svf::Bell,
                                                         dsp::strip::Svf::HighShelf};
    const double hz[3] = {kLowShelfHz, std::exp2(static_cast<double>(mid_.cur)), kHighShelfHz};
    for (int b = 0; b < 3; ++b)
    {
        auto& f = band_[b + 1];
        const bool on = gain_[b].cur != 0.0f; // exactly 0 dB = skipped (bit-exact)
        if (on)
            f.design(kShape[b], fs_, hz[b], b == 1 ? kMidQ : 0.7071, static_cast<double>(gain_[b].cur));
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
    moved = moved || mid_.moving() || cut_.moving();
    mid_.snap(mid_.target);
    cut_.snap(cut_.target);
    out_.snap(out_.target);
    if (moved || cutOn_ != (loCutHz(v_[0]) > 0.0))
        design();
    return true;
}

void ChannelEq::process(float* left, float* right, const ProcessContext&) noexcept
{
    constexpr int n = base::kBlockFrames;
    if (dsp::strip::silent(left, right, n) && idleTail())
        return; // idle: zeros in, zeros out
    for (int s = 0; s < n; s += dsp::strip::kSub)
    {
        bool changed = false;
        for (auto& g : gain_)
            changed = g.step() || changed;
        changed = mid_.step() || changed;
        changed = cut_.step() || changed;
        if (changed || cutOn_ != (loCutHz(v_[0]) > 0.0))
            design();
        for (auto& b : band_)
            if (b.on)
                b.process(left + s, right + s, dsp::strip::kSub);
    }
    out_.apply(left, right, n);
}
} // namespace fx

const fx::EffectDescriptor fx::effects::kChannelEqEffect{
    .id = "channeleq",
    .name = "CHANNEL EQ",
    .slots = static_cast<std::uint8_t>(fx::SlotKind::Insert),
    .params = {"fx.channeleq.locut", "fx.channeleq.low", "fx.channeleq.midfreq", "fx.channeleq.mid",
               "fx.channeleq.high", "fx.channeleq.output"},
    .options = {},
    .visual = "eqCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::WetOnly),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::ChannelEq>,
    .featureFlag = {}};
