// AUTO WAH — see AutoWah.h. Ported from tristantinus's SP-16 APP.
#include "fx/effects/AutoWah.h"

#include "dsp/kernels/modlfo_kernels.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <algorithm>
#include <cmath>

namespace fx
{
namespace
{
using dsp::modlfo::kCtl;
constexpr float kPi = 3.14159265358979f;
constexpr float kAntiDenormal = 1.0e-18f; // an inaudible constant inside the recursion (cheaper than flushing)
constexpr float kQuietState = 1.0e-9f;
constexpr float kStableMargin = 0.9f;

float unit(float x) noexcept
{
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}
bool allZero(const float* l, const float* r) noexcept
{
    for (int i = 0; i < base::kBlockFrames; ++i)
        if (l[i] != 0.0f || r[i] != 0.0f)
            return false;
    return true;
}
} // namespace

void AutoWah::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    const double fs = sampleRate;
    atk_ = static_cast<float>(1.0 - std::exp(-1.0 / (0.003 * fs)));
    rel_ = static_cast<float>(1.0 - std::exp(-1.0 / (0.15 * fs)));
    fMax_ = static_cast<float>(0.24 * fs);
    invFs_ = 1.0f / static_cast<float>(fs);
    dirty_ = true;
    clearState();
}

void AutoWah::clearState() noexcept
{
    env_ = b1l_ = b2l_ = b1r_ = b2r_ = 0.0f;
    lastF_ = lastG_ = 0.0f;
    quiet_ = true; // the state is exactly zero: already on the idle fixed point
    gValid_ = false;
}

void AutoWah::reset() noexcept
{
    clearState();
}

void AutoWah::setParam(int index, float value01) noexcept
{
    if (index < 0 || index >= base::kKnobs)
        return;
    if ((index < 4) && v_[index] != value01)
        dirty_ = true;
    v_[index] = value01;
}

void AutoWah::setOption(int which, int value) noexcept
{
    if (which == kClearState && value != 0)
        clearState();
}

void AutoWah::derive() noexcept
{
    sens_ = static_cast<float>(std::pow(10.0, static_cast<double>(unit(v_[0])) * 36.0 / 20.0)); // 0 … +36 dB
    fLo_ = static_cast<float>(100.0 * std::pow(10.0, static_cast<double>(unit(v_[1]))));        // 100 Hz … 1 kHz
    range_ = unit(v_[2]) * 5.0f;                                                                // octaves
    const float q = 0.7f + 9.3f * unit(v_[3]);
    damp_ = 1.0f / q;
    gMax_ = kStableMargin * (std::sqrt(damp_ * damp_ + 4.0f) - damp_); // the root of g² + 2·g·damp = 4
    gValid_ = false;
    dirty_ = false;
}

void AutoWah::process(float* left, float* right, const ProcessContext&) noexcept
{
    if (dirty_)
        derive();
    const bool zero = allZero(left, right);
    const bool skip = quiet_ && zero;
    for (int s = 0; s < base::kBlockFrames; s += kCtl)
    {
        float pk = 0.0f;
        for (int i = s; i < s + kCtl; ++i)
            pk = std::max(pk, std::max(std::fabs(left[i]), std::fabs(right[i])));
        env_ += (pk > env_ ? atk_ : rel_) * static_cast<float>(kCtl) * (pk - env_);
        env_ = env_ < 0.0f ? 0.0f : (env_ > 4.0f ? 4.0f : env_);
        if (skip)
            continue; // the follower keeps falling; the buffers stay the zeros they are
        const float sweep = range_ * unit(env_ * sens_);
        const float f = std::min(sweep == 0.0f ? fLo_ : fLo_ * std::exp2(sweep), fMax_);
        float g;
        if (gValid_ && f == lastF_)
            g = lastG_;
        else
        {
            g = std::min(2.0f * std::sin(kPi * f * invFs_), gMax_);
            lastF_ = f;
            lastG_ = g;
            gValid_ = true;
        }
        float b1l = b1l_, b2l = b2l_, b1r = b1r_, b2r = b2r_;
        const float d = damp_;
        for (int i = s; i < s + kCtl; ++i)
        {
            const float hl = left[i] - b2l - d * b1l;
            b1l += g * hl + kAntiDenormal;
            b2l += g * b1l;
            const float hr = right[i] - b2r - d * b1r;
            b1r += g * hr + kAntiDenormal;
            b2r += g * b1r;
            left[i] = b1l;
            right[i] = b1r;
        }
        b1l_ = b1l;
        b2l_ = b2l;
        b1r_ = b1r;
        b2r_ = b2r;
    }
    if (! skip)
    {
        const float m =
            std::max(std::max(std::fabs(b1l_), std::fabs(b2l_)), std::max(std::fabs(b1r_), std::fabs(b2r_)));
        quiet_ = zero && m < kQuietState;
        if (quiet_) // on the idle fixed point: the next zero block skips
            b1l_ = b2l_ = b1r_ = b2r_ = 0.0f;
    }
}
} // namespace fx

const fx::EffectDescriptor fx::effects::kAutoWahEffect{
    .id = "autowah",
    .name = "AUTO WAH",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.autowah.sens", "fx.autowah.freq", "fx.autowah.range", "fx.autowah.resonance", "", "fx.autowah.mix"},
    .options = {},
    .visual = "filterCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::AutoWah>,
    .featureFlag = {}};
