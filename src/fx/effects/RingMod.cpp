// RING MOD — see RingMod.h. Ported from tristantinus's SP-16 APP.
#include "fx/effects/RingMod.h"

#include "base/NearMath.h"

#include "dsp/kernels/modlfo_kernels.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <cmath>

namespace fx
{
using dsp::modlfo::kCtl;

namespace
{
// The carrier's sine, 2049 entries over a quarter cycle (4 KiB), built by prepare(): the quarter-wave fold and
// sign exactly as sinCycle folds, with linear interpolation between neighbours. The table is half a sine at
// float precision, so the interpolated carrier is within ~1e-7 of a true sine — strictly closer than the
// shared kit polynomial (|error| < 2e-4), at a few loads and flops per sample instead of ~12 multiplies.
// Only this carrier uses it; the LFOs keep sinCycle (wave()'s clamp contract stands).
constexpr int kCarrierN = 2048; // entries per quarter cycle
float carrierSin(const float (&table)[kCarrierN + 1], float x) noexcept // sin(2π·x), x in cycles
{
    x -= base::floorExact(x);
    float t = x < 0.5f ? x : x - 1.0f; // −0.5 … 0.5
    if (t > 0.25f)                     // fold to the quarter wave −0.25 … 0.25, as sinCycle does
        t = 0.5f - t;
    else if (t < -0.25f)
        t = -0.5f - t;
    const float s = t < 0.0f ? -1.0f : 1.0f;
    if (s < 0.0f)
        t = -t; // magnitude 0 … 0.25 → angle 0 … π/2
    const float u = t * (2.0f * static_cast<float>(kCarrierN)); // 0 … kCarrierN/2 over sin 0 … π
    const int i0 = u > 0.0f ? static_cast<int>(u) : 0;
    const float f = u - static_cast<float>(i0);
    const float a = table[i0], b = table[i0 + 1];
    return s * (a + (b - a) * f);
}
void buildCarrierTable(float (&table)[kCarrierN + 1]) noexcept // prepare() (message thread); never changes
{
    constexpr double kStep = 3.14159265358979323846 / static_cast<double>(kCarrierN);
    for (int i = 0; i <= kCarrierN; ++i)
        table[i] = static_cast<float>(std::sin(kStep * static_cast<double>(i)));
}
} // namespace

void RingMod::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    buildCarrierTable(carrier_);
    clearState();
}

void RingMod::clearState() noexcept
{
    ph_ = 0.25f;
    lph_ = 0.0f;
    bpm_ = 120.0f;
    retrig_ = false;
    dirty_ = true;
}

void RingMod::reset() noexcept
{
    clearState();
}

void RingMod::setParam(int index, float value01) noexcept
{
    if (index < 0 || index >= base::kKnobs)
        return;
    if ((index == 0 || index == 2) && v_[index] != value01)
        dirty_ = true;
    v_[index] = value01;
}

void RingMod::setOption(int which, int value) noexcept
{
    if (which == kOptSync)
    {
        sync_ = value != 0;
        dirty_ = true;
    }
    else if (which == kRetrigger && value != 0)
        retrigger();
    else if (which == kClearState && value != 0)
        clearState();
}

void RingMod::advance(std::int64_t frames) noexcept
{
    if (frames <= 0)
        return;
    if (dirty_) // a RATE / FREQUENCY change made while the slot slept (the tempo is the last one seen)
    {
        const float f = v_[0] < 0.0f ? 0.0f : (v_[0] > 1.0f ? 1.0f : v_[0]);
        f0_ = static_cast<float>(20.0 * std::pow(250.0, static_cast<double>(f)));
        lfoHz_ = dsp::modlfo::rateHz(v_[2], sync_, bpm_);
        dirty_ = false;
    }
    if (retrig_)
    {
        ph_ = 0.25f;
        lph_ = 0.0f;
        retrig_ = false;
    }
    const double fs = fs_, n = static_cast<double>(frames);
    auto wrap = [](double x) {
        const float v = static_cast<float>(x - std::floor(x));
        return v < 1.0f ? v : 0.0f;
    };
    lph_ = wrap(static_cast<double>(lph_) + static_cast<double>(lfoHz_) / fs * n);
    // The carrier at its centre frequency: exact with DEPTH 0; with the wobble its phase is only approximate.
    ph_ = wrap(static_cast<double>(ph_) + static_cast<double>(f0_) / fs * n);
}

void RingMod::process(float* left, float* right, const ProcessContext& ctx) noexcept
{
    const auto bpm = static_cast<float>(ctx.bpm);
    if (bpm > 1.0f && bpm != bpm_)
    {
        bpm_ = bpm;
        dirty_ = true;
    }
    if (dirty_)
    {
        const float f = v_[0] < 0.0f ? 0.0f : (v_[0] > 1.0f ? 1.0f : v_[0]);
        f0_ = static_cast<float>(20.0 * std::pow(250.0, static_cast<double>(f)));
        lfoHz_ = dsp::modlfo::rateHz(v_[2], sync_, bpm_);
        dirty_ = false;
    }
    if (retrig_)
    {
        ph_ = 0.25f;
        lph_ = 0.0f;
        retrig_ = false;
    }
    const float fs = static_cast<float>(fs_);
    const float baseInc = f0_ / fs;
    const float lInc = lfoHz_ / fs, wob = v_[1] < 0.0f ? 0.0f : (v_[1] > 1.0f ? 1.0f : v_[1]);
    for (int s = 0; s < base::kBlockFrames; s += kCtl)
    {
        lph_ += lInc * static_cast<float>(kCtl);
        lph_ -= base::floorExact(lph_);
        // ±2 octaves at DEPTH 100; skip exp2/sinCycle when DEPTH is 0 (exp2(0) == 1)
        const float inc = wob == 0.0f ? baseInc : f0_ * std::exp2(wob * 2.0f * dsp::modlfo::sinCycle(lph_)) / fs;
        float ph = ph_;
        for (int i = s; i < s + kCtl; ++i)
        {
            const float c = carrierSin(carrier_, ph);
            ph += inc;
            if (ph >= 1.0f)
                ph -= 1.0f;
            left[i] *= c;
            right[i] *= c;
        }
        ph_ = ph;
    }
}
} // namespace fx

namespace
{
constexpr std::string_view kRingModOptions[] = {"fx.ringmod.sync"};
} // namespace

const fx::EffectDescriptor fx::effects::kRingModEffect{
    .id = "ringmod",
    .name = "RING MOD",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.ringmod.freq", "fx.ringmod.depth", "fx.ringmod.rate", "", "", "fx.ringmod.mix"},
    .options = kRingModOptions,
    .visual = "lfoCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::RingMod>,
    .featureFlag = {}};
