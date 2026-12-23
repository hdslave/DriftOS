#include "fx/effects/ParamEq.h"

#include "base/Limits.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <algorithm>
#include <cmath>

namespace fx
{
double ParamEq::frequency(float value) noexcept { return 20.0 * std::pow(1000.0, std::clamp(value, 0.0f, 1.0f)); }
float ParamEq::gainDb(float value) noexcept { return -15.0f + 30.0f * std::clamp(value, 0.0f, 1.0f); }
float ParamEq::q(float value) noexcept { return 0.1f + 9.9f * std::clamp(value, 0.0f, 1.0f); }

void ParamEq::prepare(double sampleRate, int)
{
    sampleRate_ = sampleRate;
    for (int b = 0; b < kBands; ++b)
    {
        auto& band = bands_[static_cast<std::size_t>(b)];
        band.frequency.target = static_cast<float>(std::log2(frequency(kFrequencyDefaults[static_cast<std::size_t>(b)])));
        band.gain.target = 0;
        band.q.target = q(kQDefaults[static_cast<std::size_t>(b)]);
    }
    reset();
}

void ParamEq::reset() noexcept
{
    for (int b = 0; b < kBands; ++b)
    {
        auto& band = bands_[static_cast<std::size_t>(b)];
        band.filter.clear();
        band.frequency.snap(band.frequency.target);
        band.gain.snap(band.gain.target);
        band.q.snap(band.q.target);
        design(b);
    }
}

void ParamEq::setParam(int index, float value01) noexcept
{
    if (index < 0 || index >= kBands * kParamsPerBand)
        return;
    auto& band = bands_[static_cast<std::size_t>(index / kParamsPerBand)];
    switch (index % kParamsPerBand)
    {
    case 0: band.frequency.target = static_cast<float>(std::log2(frequency(value01))); break;
    case 1: band.gain.target = gainDb(value01); break;
    case 2: band.q.target = q(value01); break;
    }
}

void ParamEq::setOption(int which, int value) noexcept
{
    if (which == kClearState && value != 0)
        reset();
}

void ParamEq::design(int index) noexcept
{
    using dsp::strip::Svf;
    constexpr Svf::Shape shapes[] = {Svf::LowShelf, Svf::Bell, Svf::Bell, Svf::HighShelf};
    auto& band = bands_[static_cast<std::size_t>(index)];
    const auto shape = shapes[index];
    const bool on = band.gain.cur != 0.0f;
    if (on)
        band.filter.design(shape, sampleRate_, std::exp2(static_cast<double>(band.frequency.cur)),
                           shape == Svf::Bell ? static_cast<double>(band.q.cur) : static_cast<double>(std::min(band.q.cur, 2.0f)),
                           static_cast<double>(band.gain.cur));
    if (on != band.filter.on)
        band.filter.clear();
    band.filter.on = on;
}

bool ParamEq::idleTail() noexcept
{
    for (const auto& band : bands_)
        if (band.filter.on && band.filter.stateMax() > 1.0e-9f)
            return false;
    for (int b = 0; b < kBands; ++b)
    {
        auto& band = bands_[static_cast<std::size_t>(b)];
        band.filter.clear();
        if (band.frequency.moving() || band.gain.moving() || band.q.moving())
        {
            band.frequency.snap(band.frequency.target);
            band.gain.snap(band.gain.target);
            band.q.snap(band.q.target);
            design(b);
        }
    }
    return true;
}

template <bool Vector> void ParamEq::run(float* left, float* right) noexcept
{
    using dsp::strip::Svf;
    constexpr int frames = base::kBlockFrames;
    if (dsp::strip::silent(left, right, frames) && idleTail())
        return;
    if (Vector && std::ranges::none_of(bands_, [](const Band& b)
                                       { return b.frequency.moving() || b.gain.moving() || b.q.moving(); }))
    {
        Svf* active[kBands];
        int count = 0;
        for (auto& band : bands_)
            if (band.filter.on)
                active[count++] = &band.filter;
        Svf::cascadeBlock(active, count, left, right);
        return;
    }
    for (int s = 0; s < frames; s += dsp::strip::kSub)
    {
        // The bands' glides and designs first (they do not read the signal), then the bands that are on, in order.
        Svf* active[kBands];
        int count = 0;
        for (int b = 0; b < kBands; ++b)
        {
            auto& band = bands_[static_cast<std::size_t>(b)];
            bool changed = band.frequency.step();
            changed |= band.gain.step();
            changed |= band.q.step();
            if (changed)
                design(b);
            if (band.filter.on)
                active[count++] = &band.filter;
        }
        if (Vector)
            Svf::cascade(active, count, left + s, right + s, dsp::strip::kSub);
        else
            Svf::cascadeScalar(active, count, left + s, right + s, dsp::strip::kSub);
    }
}

void ParamEq::process(float* left, float* right, const ProcessContext&) noexcept
{
    run<true>(left, right);
}

void ParamEq::processScalar(float* left, float* right) noexcept
{
    run<false>(left, right);
}
} // namespace fx

const fx::EffectDescriptor fx::effects::kParamEqEffect{
    .id = "parameq",
    .name = "PARAM EQ",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.parameq.b1freq", "fx.parameq.b1gain", "fx.parameq.b1q",
               "fx.parameq.b2freq", "fx.parameq.b2gain", "fx.parameq.b2q",
               "fx.parameq.b3freq", "fx.parameq.b3gain", "fx.parameq.b3q",
               "fx.parameq.b4freq", "fx.parameq.b4gain", "fx.parameq.b4q"},
    .options = {},
    .visual = "eqCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::WetOnly),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::ParamEq>,
    .featureFlag = {}};
