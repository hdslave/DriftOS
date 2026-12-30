// Stereo Imager — see StereoImager.h.
#include "fx/effects/StereoImager.h"

#include "dsp/kernels/delay_kernels.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <cmath>

namespace fx
{
namespace
{
constexpr int kN = base::kBlockFrames;
static_assert(kN % 4 == 0);
using F = base::simd::F32x4;
using dsp::delay::rintIdx;
} // namespace

// ---------------------------------------------------------------------------------------------------- laws

float StereoImager::widthPct(float v) noexcept
{
    return static_cast<float>(rintIdx(0, 201, v));
}
float StereoImager::spacePct(float v) noexcept
{
    return static_cast<float>(rintIdx(0, 101, v));
}
float StereoImager::monoBassHz(float v) noexcept
{
    const int i = rintIdx(0, 101, v);
    return i == 0 ? 0.0f : static_cast<float>(20.0 * std::pow(20.0, static_cast<double>(i - 1) / 99.0));
}
float StereoImager::airDb(float v) noexcept
{
    return 0.5f * static_cast<float>(rintIdx(0, 25, v));
}
int StereoImager::balance(float v) noexcept
{
    return rintIdx(-100, 101, v);
}

// ---------------------------------------------------------------------------------------------------- filters

void StereoImager::Biquad::set(const dsp::BiquadCoefs& c, bool snap) noexcept
{
    target = c;
    if (snap)
    {
        b0 = c.b0;
        b1 = c.b1;
        b2 = c.b2;
        a1 = c.a1;
        a2 = c.a2;
        moving = false;
    }
    else
        moving = b0 != c.b0 || b1 != c.b1 || b2 != c.b2 || a1 != c.a1 || a2 != c.a2;
}

inline float StereoImager::Biquad::tick(float x) noexcept
{
    const float y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
}

void StereoImager::Biquad::run(float* APP_RESTRICT x, int n) noexcept
{
    // Interpolate only on a cutoff/shelf edit. Both stable denominator
    // endpoints lie in the convex second-order stability region.
    if (moving)
    {
        const float inv = 1.0f / static_cast<float>(n);
        const float d0 = (target.b0 - b0) * inv, d1 = (target.b1 - b1) * inv, d2 = (target.b2 - b2) * inv;
        const float e1 = (target.a1 - a1) * inv, e2 = (target.a2 - a2) * inv;
        for (int i = 0; i < n; ++i)
        {
            x[i] = tick(x[i]);
            b0 += d0; b1 += d1; b2 += d2; a1 += e1; a2 += e2;
        }
        set(target, true);
    }
    else
        for (int i = 0; i < n; ++i)
            x[i] = tick(x[i]);
}

// ---------------------------------------------------------------------------------------------------- set-up

void StereoImager::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    spaceDelay_ = static_cast<int>(std::lround(static_cast<double>(kSpaceMs) * sampleRate / 1000.0));
    ring_.prepare(spaceDelay_ + kN);
    spaceA_ = static_cast<float>(1.0 / (1.0 + 2.0 * dsp::delay::kPi * static_cast<double>(kSpaceHpHz) / sampleRate));
    reset();
}

void StereoImager::clearState() noexcept
{
    ring_.clear();
    hp1_.z1 = hp1_.z2 = hp2_.z1 = hp2_.z2 = shelf_.z1 = shelf_.z2 = 0.0f;
    spaceX_ = spaceY_ = 0.0f;
}

void StereoImager::reset() noexcept
{
    for (auto& v : lastV_)
        v = -1.0f;
    targets(true);
    clearState();
}

void StereoImager::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < base::kKnobs)
        v_[index] = value01;
}

void StereoImager::setOption(int which, int value) noexcept
{
    if (which == kClearState && value != 0)
        clearState();
}

void StereoImager::targets(bool snap) noexcept // control rate: only what changed
{
    if (v_[0] != lastV_[0])
    {
        lastV_[0] = v_[0];
        widthTgt_ = widthPct(v_[0]) / 100.0f;
    }
    if (v_[1] != lastV_[1])
    {
        lastV_[1] = v_[1];
        spaceTgt_ = spacePct(v_[1]) / 100.0f * kSpaceGain;
    }
    if (v_[2] != lastV_[2])
    {
        lastV_[2] = v_[2];
        const float hz = monoBassHz(v_[2]);
        mono_ = hz > 0.0f;
        if (mono_)
        {
            const auto c =
                dsp::BiquadCoefs::design(dsp::BiquadCoefs::Type::HighPass, fs_, static_cast<double>(hz), 0.70710678);
            if (! monoWas_)
                hp1_.z1 = hp1_.z2 = hp2_.z1 = hp2_.z2 = 0.0f;
            hp1_.set(c, snap || ! monoWas_);
            hp2_.set(c, snap || ! monoWas_);
        }
    }
    if (v_[3] != lastV_[3])
    {
        lastV_[3] = v_[3];
        const float db = airDb(v_[3]);
        air_ = db > 0.0f;
        if (air_)
        {
            if (! airWas_)
                shelf_.z1 = shelf_.z2 = 0.0f;
            shelf_.set(dsp::BiquadCoefs::design(dsp::BiquadCoefs::Type::HighShelf, fs_, static_cast<double>(kAirHz),
                                                0.70710678, static_cast<double>(db)), snap || ! airWas_);
        }
    }
    if (v_[4] != lastV_[4])
    {
        lastV_[4] = v_[4];
        const float b = static_cast<float>(balance(v_[4])) / 100.0f;
        glTgt_ = b > 0.0f ? 1.0f - b : 1.0f;
        grTgt_ = b < 0.0f ? 1.0f + b : 1.0f;
    }
    if (snap)
    {
        width_ = widthTgt_;
        space_ = spaceTgt_;
        gl_ = glTgt_;
        gr_ = grTgt_;
        monoWas_ = mono_;
        airWas_ = air_;
    }
}

// ---------------------------------------------------------------------------------------------------- audio

void StereoImager::process(float* left, float* right, const ProcessContext&) noexcept
{
    targets(false);
    const F half = F::splat(0.5f);
    for (int i = 0; i < kN; i += 4) // mid / side
    {
        const F l = F::load(left + i), r = F::load(right + i);
        ((l + r) * half).store(m_ + i);
        ((l - r) * half).store(s_ + i);
    }

    // SPACE: the mid 13.7 ms ago, high-passed (one-pole), into the side (the ring always runs: no jump when turned on)
    ring_.readInt(spaceDelay_, d_, kN);
    ring_.write(m_, kN);
    const float inv = 1.0f / static_cast<float>(kN);
    const float space0 = space_, dSpace = (spaceTgt_ - space_) * inv;
    space_ = spaceTgt_;
    {
        const float a = spaceA_;
        float x1 = spaceX_, y = spaceY_;
        for (int i = 0; i < kN; ++i)
        {
            y = a * (y + d_[i] - x1);
            x1 = d_[i];
            d_[i] = y;
        }
        spaceX_ = x1;
        spaceY_ = y;
    }
    if (dSpace == 0.0f && space0 != 0.0f)
    {
        const F gain = F::splat(space0);
        for (int i = 0; i < kN; i += 4)
            (F::load(s_ + i) + F::load(d_ + i) * gain).store(s_ + i);
    }
    else if (dSpace != 0.0f)
    {
        const F ramp = F::set(0.0f, 1.0f, 2.0f, 3.0f) * dSpace;
        for (int i = 0; i < kN; i += 4)
        {
            const F g = F::splat(space0 + static_cast<float>(i) * dSpace) + ramp;
            (F::load(s_ + i) + F::load(d_ + i) * g).store(s_ + i);
        }
    }

    // MONO BASS, AIR (the side only)
    // Mono bass and AIR only touch the side; fade the filtered side against
    // its unfiltered copy at on/off boundaries. The existing scratch buffer
    // is free after SPACE, and settled bypass still does no filter work.
    const auto fadeSide = [&](bool on) noexcept {
        for (int i = 0; i < kN; ++i)
        {
            const float f = static_cast<float>(i) * inv;
            const float g = on ? f : 1.0f - f;
            s_[i] = d_[i] + (s_[i] - d_[i]) * g;
        }
    };
    // Fixed filters can run in sample order. Keep the side before each
    // crossfade, and retain the coefficient ramps when the knobs move.
    const bool fixedBass = !hp1_.moving && !hp2_.moving;
    const bool cascadeAir = mono_ && monoWas_ && fixedBass && air_ && airWas_ && !shelf_.moving;
    if (cascadeAir)
    {
        for (int i = 0; i < kN; ++i)
            s_[i] = shelf_.tick(hp2_.tick(hp1_.tick(s_[i])));
    }
    else if (mono_ || monoWas_)
    {
        if (mono_ != monoWas_)
            for (int i = 0; i < kN; ++i)
                d_[i] = s_[i];
        if (fixedBass)
        {
            for (int i = 0; i < kN; ++i)
                s_[i] = hp2_.tick(hp1_.tick(s_[i]));
        }
        else
        {
            hp1_.run(s_, kN);
            hp2_.run(s_, kN);
        }
        if (mono_ != monoWas_)
            fadeSide(mono_);
    }
    monoWas_ = mono_;
    if (!cascadeAir && (air_ || airWas_))
    {
        if (air_ != airWas_)
            for (int i = 0; i < kN; ++i)
                d_[i] = s_[i];
        shelf_.run(s_, kN);
        if (air_ != airWas_)
            fadeSide(air_);
    }
    airWas_ = air_;

    // WIDTH, BALANCE, back to left / right
    const float w0 = width_, dw = (widthTgt_ - width_) * inv;
    const float l0 = gl_, dl = (glTgt_ - gl_) * inv, r0 = gr_, dr = (grTgt_ - gr_) * inv;
    width_ = widthTgt_;
    gl_ = glTgt_;
    gr_ = grTgt_;
    if (dw == 0.0f && dl == 0.0f && dr == 0.0f)
    {
        const F w = F::splat(w0), gl = F::splat(l0), gr = F::splat(r0);
        for (int i = 0; i < kN; i += 4)
        {
            const F m = F::load(m_ + i), s = F::load(s_ + i) * w;
            ((m + s) * gl).store(left + i);
            ((m - s) * gr).store(right + i);
        }
        return;
    }
    const F step = F::set(0.0f, 1.0f, 2.0f, 3.0f);
    for (int i = 0; i < kN; i += 4)
    {
        const F t = F::splat(static_cast<float>(i)) + step;
        const F w = F::splat(w0) + t * dw, gl = F::splat(l0) + t * dl, gr = F::splat(r0) + t * dr;
        const F m = F::load(m_ + i), s = F::load(s_ + i) * w;
        ((m + s) * gl).store(left + i);
        ((m - s) * gr).store(right + i);
    }
}
} // namespace fx

// Registration: every slot kind; the input never faded, no wet high-pass (the mid is untouched), MIX = the shell's
// crossfade (dry 1 − v, wet v).
const fx::EffectDescriptor fx::effects::kStereoImagerEffect{
    .id = "imager",
    .name = "STEREO IMAGER",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.imager.width", "fx.imager.space", "fx.imager.monoBass", "fx.imager.air", "fx.imager.balance",
               "fx.imager.mix"},
    .options = {},
    .visual = "none",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::StereoImager>,
    .featureFlag = {}};
