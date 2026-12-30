// LIMITER — see Limiter.h. Ported from tristantinus's SP-16 APP.
#include "fx/effects/Limiter.h"

#include "dsp/kernels/dynamics_math.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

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
float dbToGain(double db) noexcept
{
    return dsp::dynamics::scaledPowF(1.0, 10.0, db / 20.0);
}

float reductionDb(float gain) noexcept
{
    if (gain >= 1.0f)
        return 0.0f;
    if (gain > 1.0e-6f)
    {
        const double db = dsp::dynamics::log2Normal(gain) * (20.0 * std::numbers::ln2 / std::numbers::ln10);
        if (dsp::dynamics::roundsSafely(db))
            return static_cast<float>(db);
    }
    return static_cast<float>(20.0 * std::log10(std::max(static_cast<double>(gain), 1.0e-6)));
}
} // namespace

void Limiter::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    la_ = std::max(1, static_cast<int>(sampleRate * 0.0015));
    int n = 1;
    while (n < la_ + 4)
        n <<= 1;
    lineL_.assign(static_cast<std::size_t>(n), 0.0f); // rt-ok: prepare(), message thread
    lineR_.assign(static_cast<std::size_t>(n), 0.0f); // rt-ok: prepare(), message thread
    invHold_.assign(static_cast<std::size_t>(la_) + 1, 1.0f); // rt-ok: prepare(), message thread
    for (int h = 1; h <= la_; ++h)
        invHold_[static_cast<std::size_t>(h)] = 1.0f / static_cast<float>(h); // index 0 unused (hold 0 clamps to 1)
    mask_ = n - 1;
    dirty_ = kAll;
    clearState();
}

void Limiter::clearState() noexcept
{
    std::fill(lineL_.begin(), lineL_.end(), 0.0f);
    std::fill(lineR_.begin(), lineR_.end(), 0.0f);
    w_ = 0;
    g_ = holdGain_ = 1.0f;
    hold_ = 0;
    zeroRun_ = 0;
    grDb_ = 0.0f;
}

void Limiter::reset() noexcept
{
    clearState();
    if (dirty_)
        derive();
    inCur_ = in_;
}

void Limiter::setParam(int index, float value01) noexcept
{
    if (index < 0 || index >= base::kKnobs)
        return;
    if ((index < 3) && v_[index] != value01)
        dirty_ |= static_cast<std::uint8_t>(1u << index);
    v_[index] = value01;
}

void Limiter::setOption(int which, int value) noexcept
{
    if (which == kClearState && value != 0)
        clearState();
}

void Limiter::derive() noexcept
{
    if (dirty_ & 1u)
        in_ = dbToGain(24.0 * static_cast<double>(unit(v_[0])));           // GAIN 0 … +24 dB
    if (dirty_ & 2u)
        ceil_ = dbToGain(-12.0 + 12.0 * static_cast<double>(unit(v_[1]))); // CEILING −12 … 0 dB
    if (dirty_ & 4u)
    {
        const double ms = 5.0 + 995.0 * static_cast<double>(unit(v_[2]));    // RELEASE 5 … 1000 ms
        rel_ = dsp::dynamics::expF(-1.0 / (ms * 0.001 * fs_));
    }
    dirty_ = 0;
}

float Limiter::telemetry(int which) const noexcept
{
    if (which != kTelGainReduction)
        return 0.0f;
    const float v = -grDb_ / kGrFullScaleDb;
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

void Limiter::process(float* left, float* right, const ProcessContext&) noexcept
{
    if (dirty_)
        derive();
    bool zero = true;
    for (int i = 0; i < base::kBlockFrames; ++i)
        if (left[i] != 0.0f || right[i] != 0.0f)
        {
            zero = false;
            break;
        }
    if (zero && zeroRun_ > la_ && hold_ == 0 && holdGain_ == 1.0f && g_ == 1.0f)
    {
        inCur_ = in_;
        grDb_ = 0.0f; // every sample would read a zero the line already holds: the output is the zeros it is
        return;
    }
    float in = inCur_;
    const float inStep = (in_ - in) / static_cast<float>(base::kBlockFrames);
    const float ceil = ceil_, rel = rel_;
    float g = g_, holdGain = holdGain_, gmin = 1.0f;
    int hold = hold_, w = w_;
    for (int i = 0; i < base::kBlockFrames; ++i)
    {
        const float xl = left[i] * in, xr = right[i] * in;
        if (inStep != 0.0f)
            in += inStep;
        const float pk = std::max(std::fabs(xl), std::fabs(xr));
        const float need = pk > ceil ? ceil / pk : 1.0f;
        if (need < holdGain) // a new peak: hold its gain while it crosses the look-ahead
        {
            holdGain = need;
            hold = la_;
        }
        else if (hold > 0)
            --hold;
        else
            holdGain = need;
        if (holdGain < g) // fall: reach the held gain before the peak leaves the look-ahead
        {
            // hold never exceeds la_, so the table step is already
            // at least as large as (g - holdGain) * (1 / la_).
            g -= (g - holdGain) * invHold_[static_cast<std::size_t>(std::max(1, hold))];
        }
        else
        {
            // rise: the exponential release; once a step no longer moves the gain (float rounding near the target),
            // it lands on the target, so the output is bit-transparent again after a peak
            const float next = release(g, holdGain, rel);
            g = next == g ? holdGain : next;
        }
        lineL_[static_cast<std::size_t>(w)] = xl;
        lineR_[static_cast<std::size_t>(w)] = xr;
        const auto r = static_cast<std::size_t>((w - la_) & mask_);
        w = (w + 1) & mask_;
        left[i] = std::clamp(lineL_[r] * g, -ceil, ceil);
        right[i] = std::clamp(lineR_[r] * g, -ceil, ceil);
        gmin = std::min(gmin, g);
    }
    inCur_ = in_;
    g_ = g;
    holdGain_ = holdGain;
    hold_ = hold;
    w_ = w;
    grDb_ = reductionDb(gmin);
    zeroRun_ = zero ? std::min(zeroRun_ + base::kBlockFrames, 1 << 30) : 0;
}
} // namespace fx

const fx::EffectDescriptor fx::effects::kLimiterEffect{
    .id = "limiter",
    .name = "LIMITER",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.limiter.gain", "fx.limiter.ceiling", "fx.limiter.release", "", "", ""},
    .options = {},
    .visual = "meters",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::WetOnly),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::Limiter>,
    .featureFlag = {}};
