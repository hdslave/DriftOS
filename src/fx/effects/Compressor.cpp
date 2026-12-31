// Compressor — see Compressor.h. Line for line the MIT model tools/fx/compressor.py (research pinned commit 8901c97);
// F(x) there = a float32 rounding here. Float + − × ÷ of two floats are computed in float (equal to the model's double
// operation rounded once); the model's mixed double steps are written out as double.
#include "base/Limits.h"
#include "fx/effects/Compressor.h"

#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Effects.h"
#include "fx/FxShell.h"
#include "dsp/Vec.h"
#include "dsp/kernels/compressor_kernels.h"
#include "dsp/kernels/dynamics_math.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace fx::effects
{
namespace
{
namespace ck = dsp::compressor;

constexpr float kMilli = 0.001f;
constexpr float kTenth = 0.1f;
constexpr float k005 = 0.05f;
constexpr float kM005 = -0.05f;
constexpr float kHyst = 1.4125376f; // 0x3fb4ce08, +3 dB
constexpr float kMeterDecay = 0.89125091f; // 0x3f642905, −1 dB per block
constexpr double kSqrt2 = static_cast<double>(1.4142135f); // the double of the float literal (0x3ff6a09e60000000)
constexpr int kGainSteps = 51;
constexpr float kInvSoftKneeTwoK = 1.0f / 36.0f;

consteval double ceLog2(double x) noexcept
{
    const double s = (x - 1.0) / (x + 1.0);
    const double t = s * s;
    double f = 1.0 / 39.0;
    for (int k = 37; k > 0; k -= 2)
        f = 1.0 / static_cast<double>(k) + t * f;
    return (2.0 * std::numbers::log2e * s) * f;
}

consteval double ceExp2(double x) noexcept
{
    const double u = x * std::numbers::ln2;
    double v = 1.0;
    for (int k = 24; k >= 1; --k)
        v = 1.0 + u * v / static_cast<double>(k);
    return v;
}

constexpr auto kLog2InvC = []() consteval {
    std::array<double, 33> t{};
    for (std::size_t i = 0; i < t.size(); ++i)
        t[i] = 1.0 / (1.0 + static_cast<double>(i) / 32.0);
    return t;
}();

constexpr auto kLog2C = []() consteval {
    std::array<double, 33> t{};
    t[0] = 0.0;
    for (std::size_t i = 1; i < 32; ++i)
        t[i] = ceLog2(1.0 + static_cast<double>(i) / 32.0);
    t[32] = 1.0;
    return t;
}();

constexpr auto kExp2Frac = []() consteval {
    std::array<double, 32> t{};
    t[0] = 1.0;
    for (std::size_t j = 1; j < t.size(); ++j)
        t[j] = ceExp2(static_cast<double>(j) / 32.0);
    return t;
}();

// Positive normal float. Table-reduced to |u| <= 1/64 with a degree-7 Estrin polynomial (no vdiv.f64).
inline double log2Fast(float x) noexcept
{
    const auto bits = std::bit_cast<std::uint32_t>(x);
    const int exponent = static_cast<int>(bits >> 23) - 127;
    const std::uint32_t mant = bits & 0x007fffffu;
    const std::size_t idx = static_cast<std::size_t>((mant + (1u << 17)) >> 18);
    const double m = static_cast<double>(std::bit_cast<float>(mant | 0x3f800000u));
    const double u = m * kLog2InvC[idx] - 1.0;
    const double u2 = u * u;
    const double u4 = u2 * u2;
    const double p01 = 1.0 - (1.0 / 2.0) * u;
    const double p23 = (1.0 / 3.0) - (1.0 / 4.0) * u;
    const double p45 = (1.0 / 5.0) - (1.0 / 6.0) * u;
    const double p67 = (1.0 / 7.0) - (1.0 / 8.0) * u;
    const double poly = (p01 + u2 * p23) + u4 * (p45 + u2 * p67);
    return (static_cast<double>(exponent) + kLog2C[idx]) + (std::numbers::log2e * u) * poly;
}

// Exponents in [-300, 798]: table-reduced to |t| <= ln(2)/64 with a degree-5 Estrin polynomial.
inline double exp2Fast(double exponent) noexcept
{
    const double scaled = exponent * 32.0;
    const int ki = static_cast<int>(scaled + (scaled < 0.0 ? -0.5 : 0.5));
    const int rem = ki & 31;
    const int power = (ki - rem) / 32;
    const double t = (exponent - static_cast<double>(ki) * (1.0 / 32.0)) * std::numbers::ln2;
    const double t2 = t * t;
    const double t4 = t2 * t2;
    const double p01 = 1.0 + t;
    const double p23 = (1.0 / 2.0) + (1.0 / 6.0) * t;
    const double p45 = (1.0 / 24.0) + (1.0 / 120.0) * t;
    const double p = (p01 + t2 * p23) + t4 * p45;
    const double scale = std::bit_cast<double>(static_cast<std::uint64_t>(power + 1023) << 52);
    return (kExp2Frac[static_cast<std::size_t>(rem)] * p) * scale;
}

int rintEven(float x) noexcept // (double)x + 1.5·2^52: round half to even
{
    return static_cast<int>(std::nearbyint(static_cast<double>(x)));
}
int truncS32(float x) noexcept // vcvt.s32.f32
{
    if (! (x == x))
        return 0;
    if (x >= 2147483647.0f)
        return 2147483647;
    if (x <= -2147483648.0f)
        return -2147483647 - 1;
    return static_cast<int>(x);
}
int qmap(float v, int lo, int hi) noexcept // rint(F(lo + F(v · (hi − 1 − lo))))
{
    APP_FX_NOFUSE
    const float s = v * static_cast<float>(hi - 1 - lo);
    return rintEven(static_cast<float>(lo) + s);
}
float thrDb(float v) noexcept
{
    return static_cast<float>(qmap(v, -52, 1));
}
float ratioOf(float v) noexcept
{
    return static_cast<float>(qmap(v, 10, 301)) * kTenth;
}
int gainDbStep(float v) noexcept
{
    return std::clamp(qmap(v, 0, kGainSteps), 0, kGainSteps - 1);
}
float attackMs(float v) noexcept
{
    const int i = qmap(v, 1, 1020);
    return i <= 20 ? static_cast<float>(i) * k005 : static_cast<float>(i - 19);
}
float releaseMs(float v) noexcept
{
    return static_cast<float>(qmap(v, 10, 4001));
}
float clamp01(float x) noexcept
{
    return x >= 0.0f ? (x <= 1.0f ? x : 1.0f) : 0.0f;
}
// Bit-exact with static_cast<float>(std::exp(static_cast<double>(x))) via inline polynomial, falling back to libm
// near float rounding midpoints or outside [-60, 60].
float expF(float x) noexcept
{
    const double xd = static_cast<double>(x);
    if (xd >= -60.0 && xd <= 60.0)
    {
        const double z = exp2Fast(xd * std::numbers::log2e);
        if (dsp::dynamics::roundsSafely(z))
            return static_cast<float>(z);
    }
    return static_cast<float>(std::exp(xd));
}

APP_NOINLINE float powBlock(float x, float y) noexcept
{
    if (x >= 1.0e-30f && x <= 1024.0f && y >= -8.0f && y <= 3.0f)
    {
        const double z = exp2Fast(log2Fast(x) * static_cast<double>(y));
        if (dsp::dynamics::roundsSafely(z))
            return static_cast<float>(z);
    }
    return static_cast<float>(std::pow(static_cast<double>(x), static_cast<double>(y)));
}

APP_NOINLINE float pow10Block(float y) noexcept
{
    if (y >= -8.0f && y <= 3.0f)
    {
        const double z = exp2Fast(static_cast<double>(y) * (std::numbers::log2e * std::numbers::ln10));
        if (dsp::dynamics::roundsSafely(z))
            return static_cast<float>(z);
    }
    return static_cast<float>(std::pow(10.0, static_cast<double>(y)));
}

APP_NOINLINE void copyStereoFloats(float* APP_RESTRICT dstL, float* APP_RESTRICT dstR, const float* APP_RESTRICT srcL,
                                   const float* APP_RESTRICT srcR, int n) noexcept
{
    ck::copyStereoBlock(dstL, dstR, srcL, srcR, n);
}

template <bool Vec>
APP_NOINLINE void applyConstGain(float constGain, const float* pl, const float* pr, float* left, float* right,
                                 float& outL, float& outR) noexcept
{
    if constexpr (Vec)
    {
        using base::simd::F32x4;
        static_assert(base::kBlockFrames % 4 == 0);
        auto peakL = F32x4::zero(), peakR = F32x4::zero();
        const auto g = F32x4::splat(constGain);
#if defined(__GNUC__) && ! defined(__clang__)
#pragma GCC unroll 2
#endif
        for (int i = 0; i < base::kBlockFrames; i += 4)
        {
            const auto l = g * F32x4::load(pl + i), r = F32x4::load(pr + i) * g;
            l.store(left + i);
            r.store(right + i);
            peakL = max(peakL, abs(l));
            peakR = max(peakR, abs(r));
        }
        outL = horizontalMax(peakL);
        outR = horizontalMax(peakR);
    }
    else
    {
        for (int i = 0; i < base::kBlockFrames; ++i)
        {
            left[i] = constGain * pl[i];
            right[i] = pr[i] * constGain;
        }
        outL = dsp::vec::peakAbs(left, base::kBlockFrames);
        outR = dsp::vec::peakAbs(right, base::kBlockFrames);
    }
}

template <bool Vec>
APP_NOINLINE void lookAheadFade(float* aL, float* aR, const float* l, const float* r, float& laFade, float laStep,
                                bool lookAheadOn, bool linearLookAhead) noexcept
{
    alignas(16) float fbuf[base::kBlockFrames];
    alignas(16) float cbuf[base::kBlockFrames];
    const float step = lookAheadOn ? -laStep : laStep;
    for (int i = 0; i < base::kBlockFrames; ++i)
    {
        // The phase stays linear so rapid reversals retrace the same fade.
        // Zero slope at both ends avoids a tick between out-of-phase taps.
        laFade = std::clamp(laFade + step, 0.0f, 1.0f);
        const float f = linearLookAhead ? laFade : laFade * laFade * (3.0f - 2.0f * laFade);
        fbuf[i] = f;
        cbuf[i] = 1.0f - f;
    }
    if constexpr (Vec)
    {
        ck::vec::crossfade(aL, aL, l, cbuf, fbuf, base::kBlockFrames);
        ck::vec::crossfade(aR, aR, r, cbuf, fbuf, base::kBlockFrames);
    }
    else
    {
        ck::scalar::crossfade(aL, aL, l, cbuf, fbuf, base::kBlockFrames);
        ck::scalar::crossfade(aR, aR, r, cbuf, fbuf, base::kBlockFrames);
    }
}

template <bool Vec>
APP_NOINLINE float detectPeakHpf(const float* l, const float* r, const ck::ScHpfCoefs& coefs, ck::ScHpfState& state,
                                 int& pos, float& inL, float& inR) noexcept
{
    if constexpr (Vec)
        return ck::vec::hpfPeakDetect(l, r, base::kBlockFrames, coefs, state, pos, inL, inR);
    return ck::scalar::hpfPeakDetect(l, r, base::kBlockFrames, coefs, state, pos, inL, inR);
}

template <bool Vec>
APP_NOINLINE bool squareMeterHpf(const float* l, const float* r, float* sq, const ck::ScHpfCoefs& coefs,
                                 ck::ScHpfState& state, float& inL, float& inR) noexcept
{
    if constexpr (Vec)
        return ck::vec::hpfRmsSquareMeter(l, r, sq, base::kBlockFrames, coefs, state, inL, inR);
    return ck::scalar::hpfRmsSquareMeter(l, r, sq, base::kBlockFrames, coefs, state, inL, inR);
}

float levelDbOf(float x) noexcept
{
    if (x >= 1.0e-30f && x < 1.0e30f)
    {
        const double db = log2Fast(x) * (20.0 * std::numbers::ln2 / std::numbers::ln10);
        if (dsp::dynamics::roundsSafely(db))
            return static_cast<float>(db);
    }
    return static_cast<float>(20.0 * std::log10(static_cast<double>(x)));
}

// Initialised on the message thread via prepare() before any audio-thread read.
float makeupForDb(int db) noexcept
{
    static const auto kTable = [] {
        std::array<float, kGainSteps> t{};
        for (int i = 0; i < kGainSteps; ++i)
            t[static_cast<std::size_t>(i)] =
                static_cast<float>(std::pow(10.0, static_cast<double>(static_cast<float>(i) * k005)));
        return t;
    }();
    return kTable[static_cast<std::size_t>(db)];
}

int scHpfStepOf(float value01) noexcept
{
    return std::clamp(qmap(clamp01(value01), 0, 101), 0, 100);
}

double scHpfHzForStep(int step) noexcept
{
    if (step <= 0)
        return 0.0;
    return 20.0 * std::pow(30.0, static_cast<double>(step - 1) / 99.0);
}

} // namespace

double Compressor::scHpfHz(float value01) noexcept
{
    return scHpfHzForStep(scHpfStepOf(value01));
}

// ------------------------------------------------------------------------------------------------ meters (FX-1126)

void Compressor::Meter::update(float peak) noexcept
{
    float p = peak;
    if (p <= ck::kLevelFloor)
        p = ck::kLevelFloor;
    float v = 2.0f;
    if (p <= v)
        v = p;
    if (cur < v)
    {
        cur = v;
        cnt = 0;
    }
    else if (hold < cnt)
    {
        cnt = 0;
        const float d = cur * kMeterDecay;
        if (! (d < ck::kLevelFloor))
            cur = d;
    }
    else
        ++cnt;
}

void Compressor::Meter::reset() noexcept
{
    cur = ck::kLevelFloor;
    cnt = 0;
}

// ------------------------------------------------------------------------------------------------ set-up

void Compressor::prepare(double sampleRate, int)
{
    (void) makeupForDb(0); // ensure static LUT is constructed off the audio thread
    fs_ = sampleRate;
    const float fsf = static_cast<float>(sampleRate);
    win_ = std::max(1, truncS32((fsf * 3.0f) / 1000.0f)); // 132 / 144 / 288
    invWin_ = static_cast<float>(1.0 / static_cast<double>(win_));
    ring_.assign(static_cast<std::size_t>(win_), 0.0f);           // rt-ok: prepare, message thread
    laLen_ = truncS32((fsf + fsf) / 1000.0f) + 1;                  // 89 / 97 / 193
    laL_.assign(static_cast<std::size_t>(laLen_), 0.0f);           // rt-ok: prepare, message thread
    laR_.assign(static_cast<std::size_t>(laLen_), 0.0f);           // rt-ok: prepare, message thread
    laStep_ = static_cast<float>(1000.0 / static_cast<double>(fsf * 3.3333333f)); // 1/147
    r1_ = truncS32((fsf * kMilli) * 10.0f);                                        // 441 (10 ms)
    const int m = truncS32(fsf * kMilli);                                          // 44
    ms44_ = base::kBlockFrames >= m ? base::kBlockFrames : m;
    invMs44_ = static_cast<float>(1.0 / static_cast<double>(ms44_));
    invRamp_[0] = 1.0f;
    for (int i = 1; i <= base::kBlockFrames; ++i)
        invRamp_[static_cast<std::size_t>(i)] = static_cast<float>(1.0 / static_cast<double>(i));
    e_ = expF(1.0f);
    einv_ = expF(-1.0f);
    floorDb_ = static_cast<float>(20.0 * std::log10(static_cast<double>(ck::kLevelFloor)));
    const int hold = truncS32(10.0f / ((static_cast<float>(base::kBlockFrames) / fsf) * 1000.0f)); // 6 at 44.1 kHz
    for (auto& mtr : mtr_)
        mtr.hold = hold;
    clear();
}

void Compressor::clear() noexcept
{
    p_[0] = 1.0f; // compressor.py constructor values (the shell sends the full set on activation, FX-056)
    p_[1] = 0.0f;
    p_[2] = 1.0f;
    p_[3] = 1.0f;
    p_[4] = 0.5f;
    p_[5] = 0.0f;
    p_[kParamScHpf] = 0.0f;
    knee_ = 0.0f;
    detect_ = 0;
    lookAheadParam_ = lookAhead_ = false;
    dirtyMask_ = kDirtyAll;
    scHpfOn_ = false;
    scHpfStep_ = 0;
    scHpfHz_ = 0.0;
    scHpfCoefs_ = {};
    scHpfState_.zero();
    slope_ = 1.0f;
    thrPt_ = 0.0f;
    gain_ = makeup_ = 1.0f;
    peak_ = 0.0f;
    ramp_ = 0;
    minGain_ = 1.0f;
    levelDb_ = 0.0f;
    hold_ = 0;
    target_ = 1.0f;
    lastKnee_ = 0.0f;
    lastThr_ = 1.0f;
    lastRatio_ = 0.0f;
    dry_ = 1.0f;
    wet_ = 0.0f;
    std::fill(ring_.begin(), ring_.end(), 0.0f);
    pos_ = cnt_ = rmsZeroRun_ = 0;
    sum_ = 0.0;
    std::fill(laL_.begin(), laL_.end(), 0.0f);
    std::fill(laR_.begin(), laR_.end(), 0.0f);
    laPos_ = 0;
    laFade_ = 1.0f;
    delayedBlock_ = false;
    dryAlign_ = 0.0f;
    for (auto& m : mtr_)
        m.reset();
    updateConstants();
    // FX-1183: the reference constructor computes the hold length before the release time is set (0); Sixteen
    // computes it from the actual release. Unobservable on the output (the hold only counts after an attack).
    holdLim_ = quirkHoldInit_ ? 0 : std::min(r2_, r1_);
}

void Compressor::reset() noexcept // slot 27 (0xf7fb8 → 0xf7e38), then slot 26 (EffectBase activation)
{
    gain_ = makeup_ = minGain_ = 1.0f;
    laPos_ = 0;
    std::fill(laL_.begin(), laL_.end(), 0.0f);
    std::fill(laR_.begin(), laR_.end(), 0.0f);
    // FX-1161: the crossfade restarts fully on the side of the current setting (the reference reads the copy of the
    // last block; the shell sends the options before reset(), so the current setting is the one the next block runs).
    lookAhead_ = lookAheadParam_;
    laFade_ = lookAhead_ ? 0.0f : 1.0f;
    delayedBlock_ = false;
    dryAlign_ = 0.0f;
    cnt_ = rmsZeroRun_ = 0;
    hold_ = 0;
    sum_ = 0.0;
    target_ = 1.0f;
    scHpfState_.zero();
    for (auto& m : mtr_)
        m.reset();
    // slot 26: the mix uses make-up 1 until the next block
    dry_ = 1.0f - p_[5];
    wet_ = p_[5] * makeup_;
}

void Compressor::setParam(int index, float value01) noexcept
{
    if (index < 0 || index >= kParamCount)
        return;
    if (p_[index] == value01)
        return;
    p_[index] = value01;
    // Mix (index 5) is applied directly in run() and needs no constant update.
    if (index != 5)
        dirtyMask_ |= static_cast<std::uint16_t>(1u << index);
}

void Compressor::setOption(int which, int value) noexcept
{
    switch (which)
    {
    case kOptLookAhead:
        lookAheadParam_ = value != 0; // copied at the next block start (process_send)
        break;
    case kOptDetect:
        detect_ = value;
        break;
    case kOptKnee:
    {
        const float k = value != 0 ? 1.0f : 0.0f;
        if (knee_ != k)
        {
            knee_ = k;
            dirtyMask_ |= kDirtyKnee;
        }
        break;
    }
    case kClearState:
        if (value != 0)
            clear();
        break;
    default:
        break;
    }
}

int Compressor::latencySamples() const noexcept
{
    return lookAheadParam_ ? laLen_ - 1 : 0;
}

int Compressor::quietWindowFrames() const noexcept
{
    return (lookAhead_ || laFade_ < 1.0f) ? laLen_ : 0;
}

void Compressor::advance(std::int64_t frames) noexcept
{
    if (frames > 0)
        scHpfState_.zero();
}

float Compressor::telemetry(int which) const noexcept
{
    switch (which)
    {
    case kTelemetryDry:
        return dry_;
    case kTelemetryWet:
        return wet_;
    case kTelGainReduction:
    {
        if (minGain_ >= 1.0f)
            return 0.0f;
        const float g = minGain_ > ck::kLevelFloor ? minGain_ : ck::kLevelFloor;
        const float db = -levelDbOf(g);
        const float v = db / kGrFullScaleDb;
        return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
    }
    case kTelOutput:
    {
        const float a = mtr_[2].cur > mtr_[3].cur ? mtr_[2].cur : mtr_[3].cur;
        const float v = a * makeup_;
        return v > 2.0f ? 2.0f : v;
    }
    case kTelInputL:
        return mtr_[0].cur;
    case kTelInputR:
        return mtr_[1].cur;
    case kTelMinGain:
        return minGain_;
    default:
        return 0.0f;
    }
}

// ------------------------------------------------------------------------------------------------ per block

APP_NOINLINE void Compressor::updateConstants() noexcept // the parameter reads of gain_stage, recomputed only for dirty fields
{
    APP_FX_NOFUSE
    const std::uint16_t mask = dirtyMask_;
    const float fsf = static_cast<float>(fs_);
    if ((mask & kDirtyThr) != 0)
        thr_ = thrDb(p_[0]);
    if ((mask & kDirtyRatio) != 0)
        invRatio_ = 1.0f / ratioOf(p_[1]);
    if ((mask & kDirtyKnee) != 0)
        kneeDb_ = knee_ * 18.0f;
    if ((mask & kDirtyGain) != 0)
        makeupTarget_ = makeupForDb(gainDbStep(p_[4]));
    if ((mask & kDirtyAttack) != 0)
    {
        const float A = attackMs(p_[2]);
        a_ = A == 0.0f ? einv_ : expF(-(1.0f / ((A * fsf) * kMilli)));
        aPowMs44Safe_ = static_cast<float>(std::pow(static_cast<double>(a_), static_cast<double>(ms44_)) * 0.9995);
    }
    if ((mask & kDirtyRelease) != 0)
    {
        const float Rl = releaseMs(p_[3]);
        r_ = Rl == 0.0f ? e_ : expF(1.0f / ((Rl * fsf) * kMilli));
        r2_ = truncS32(((fsf * Rl) * kMilli) * 0.25f); // release / 4 in samples
        rPowMs44Safe_ = static_cast<float>(std::pow(static_cast<double>(r_), static_cast<double>(ms44_)) * 1.0005);
    }
    if ((mask & kDirtyScHpf) != 0)
    {
        const int step = scHpfStepOf(p_[kParamScHpf]);
        if (step != scHpfStep_)
        {
            const bool wasOn = scHpfOn_;
            scHpfStep_ = step;
            scHpfOn_ = step > 0;
            if (scHpfOn_)
            {
                scHpfHz_ = scHpfHzForStep(step);
                scHpfCoefs_ = ck::designScHpf(fs_, scHpfHz_);
                if (! wasOn)
                    scHpfState_.zero();
            }
            else
            {
                scHpfHz_ = 0.0;
                scHpfCoefs_ = {};
            }
        }
    }
    dirtyMask_ = 0;
}

template <bool Vec>
void Compressor::detectRms(const float* l, const float* r, float& inL, float& inR) noexcept // slot 25 inline, LevelDetect == 1
{
    constexpr int n = base::kBlockFrames;
    alignas(16) float sq[n];
    bool blockZero;
    if (scHpfOn_)
        blockZero = squareMeterHpf<Vec>(l, r, sq, scHpfCoefs_, scHpfState_, inL, inR);
    else if constexpr (Vec)
        blockZero = ck::vec::rmsSquareMeter(l, r, sq, n, inL, inR);
    else
        blockZero = ck::scalar::rmsSquareMeter(l, r, sq, n, inL, inR);
    ramp_ = 1;
    const int win = win_;
    int pos = pos_;
    if (blockZero && cnt_ >= win && rmsZeroRun_ >= win)
    {
        pos += n;
        while (pos >= win)
            pos -= win;
        pos_ = pos;
        peak_ = ck::kLevelFloor;
        return;
    }
    float mx = 0.0f;
    double maxS = 0.0;
    double s = sum_;
    const double invWinD = static_cast<double>(invWin_);
    float* ring = ring_.data();
    // A detector switch invalidates only the old window. Split out the
    // refill so the full window needs no per-frame counter or gain.
    const int filling = std::min(win - cnt_, n);
    cnt_ += filling;
    int i = 0;
    if (APP_UNLIKELY(filling > 0))
    {
        int rem = filling;
        while (rem > 0)
        {
            const int chunk = std::min(rem, win - pos);
            for (int k = 0; k < chunk; ++k, ++i, ++pos)
            {
                const float x = sq[i];
                ring[pos] = x;
                s += static_cast<double>(x);
                if (s > maxS)
                {
                    maxS = s;
                    const float ms = static_cast<float>(s * invWinD);
                    if (ms > mx)
                    {
                        ramp_ = i + 1;
                        mx = ms;
                    }
                }
            }
            if (pos >= win)
                pos = 0;
            rem -= chunk;
        }
    }
    int rem = n - i;
    while (rem > 0)
    {
        const int chunk = std::min(rem, win - pos);
        for (int k = 0; k < chunk; ++k, ++i, ++pos)
        {
            const float x = sq[i];
            s -= static_cast<double>(ring[pos]);
            ring[pos] = x;
            s += static_cast<double>(x);
            if (s > maxS)
            {
                maxS = s;
                const float ms = static_cast<float>(s * invWinD);
                if (ms > mx)
                {
                    ramp_ = i + 1;
                    mx = ms;
                }
            }
        }
        if (pos >= win)
            pos = 0;
        rem -= chunk;
    }
    if (! (s >= 0.0))
    {
        if (std::isnan(s)) // from the effect before it: the window fills again
            cnt_ = 0;
        s = 0.0;
    }
    if (blockZero)
    {
        rmsZeroRun_ = std::min(win, rmsZeroRun_ + n);
        if (rmsZeroRun_ >= win)
            s = 0.0;
    }
    else
        rmsZeroRun_ = 0;
    pos_ = pos;
    sum_ = s;
    const float lv = static_cast<float>(std::sqrt(static_cast<double>(mx)) * kSqrt2);
    peak_ = lv < ck::kLevelFloor ? ck::kLevelFloor : lv;
}

bool Compressor::gainComputer(float& constGain) noexcept // gain_stage 0xf8c40 up to the per-sample ramp
{
    APP_FX_NOFUSE
    constexpr int n = base::kBlockFrames;
    if (p_[0] != lastThr_)
    {
        lastThr_ = p_[0];
        ramp_ = ms44_;
    }
    if (p_[1] != lastRatio_)
    {
        lastRatio_ = p_[1];
        ramp_ = ms44_;
    }
    const float T = thr_, invR = invRatio_, K = kneeDb_;
    const float L = peak_ == ck::kLevelFloor ? floorDb_ : levelDbOf(peak_);
    levelDb_ = L;
    if (K > 0.0f)
    {
        if (lastKnee_ <= 0.0f)
            ramp_ = ms44_;
        const float lo = T - K, hi = T + K;
        slope_ = 1.0f;
        if (lo < L)
        {
            if (hi < L)
                slope_ = invR;
            if (hi >= L)
            {
                const float s10 = (L - lo) * kInvSoftKneeTwoK;
                slope_ = 1.0f + (invR - 1.0f) * s10;
            }
            thrPt_ = -160.0f;
            if (hi < L)
                thrPt_ = T;
            else if (hi >= L)
            {
                const float s14 = (L - lo) * kInvSoftKneeTwoK;
                thrPt_ = lo + (T - lo) * s14;
            }
        }
        else
            thrPt_ = -160.0f;
    }
    else
    {
        if (lastKnee_ > 0.0f)
            ramp_ = ms44_;
        slope_ = 1.0f;
        if (T < L)
        {
            slope_ = invR;
            thrPt_ = T;
        }
        else
            thrPt_ = -160.0f;
    }
    lastKnee_ = K;
    const int r1 = r1_;
    int r2 = r2_;
    int r3 = r2 < r1 ? r2 : r1;
    bool attack = false;
    float gt = 1.0f;
    if (L > -160.0f && (belowThrRound_ || slope_ != 1.0f))
    {
        const float y = thrPt_ + (L - thrPt_) * slope_;
        const float gr = L - y;
        gt = gr == 0.0f ? 1.0f : pow10Block(gr * kM005);
        if (gt < 1.0f && ! (gt > target_ * kHyst))
        {
            attack = true;
            hold_ = r2;
            r3 = ramp_;
            if (gt < target_)
                target_ = gt;
            if (r2 > r1)
            {
                hold_ = r1;
                r2 = r1;
            }
            holdLim_ = r2;
        }
    }
    if (! attack)
    {
        bool expired = true;
        int h = hold_;
        if (h > 0)
        {
            h -= n;
            hold_ = h;
            if (r3 < holdLim_ && r3 < h)
            {
                hold_ = r3;
                h = r3;
            }
            if (h > 0)
                expired = false;
        }
        if (expired)
        {
            float tg = target_ * e_;
            target_ = tg;
            if (gt < tg)
            {
                target_ = gt;
                tg = gt;
            }
            if (tg > 1.0f)
                target_ = 1.0f;
        }
        ramp_ = ms44_;
        r3 = ramp_;
    }
    if (r3 <= 0)
    {
        r3 = 1;
        ramp_ = 1;
    }
    float g = gain_;
    const float tgt = target_;
    if (g == tgt && a_ * g < g)
    {
        // Settled: the ramp keeps g and the slew limit passes it (g > a·g); the block's gain is constant.
        constGain = g;
        minGain_ = g < 1.0f ? g : 1.0f;
        makeup_ = makeupTarget_;
        return true;
    }
    // Elide powBlock and tgt/g division when the ramp multiplier is provably clamped by the slew limit r_ or a_.
    float k;
    if (tgt > g && r_ > 1.0f && r3 == ms44_ && tgt > g * rPowMs44Safe_)
        k = r_;
    else if (tgt < g && a_ < 1.0f && r3 <= ms44_ && tgt < g * aPowMs44Safe_)
        k = a_;
    else
    {
        const float ratio = tgt / g;
        if (ratio == 1.0f)
            k = 1.0f;
        else
        {
            const float invR3 = r3 <= n ? invRamp_[static_cast<std::size_t>(r3)] : invMs44_;
            k = powBlock(ratio, invR3);
        }
    }
    if (k == 1.0f && g == tgt && a_ * g < g)
    {
        constGain = g;
        minGain_ = g < 1.0f ? g : 1.0f;
        makeup_ = makeupTarget_;
        return true;
    }
    // The ramp and slew start at the same positive gain. With both moving
    // toward the same target, the slower multiplier wins on every sample,
    // including the last clamped one. Preserve each float multiplication.
    float cur = g;
    if (k > 1.0f)
    {
        const float step = std::min(k, r_);
        for (int i = 0; i < n; ++i)
        {
            cur = std::min(cur * step, tgt);
            gbuf_[i] = cur;
            if (cur == tgt)
            {
                for (int j = i + 1; j < n; ++j)
                    gbuf_[j] = tgt;
                break;
            }
        }
    }
    else if (k < 1.0f)
    {
        const float step = std::max(k, a_);
        for (int i = 0; i < n; ++i)
        {
            cur = std::max(cur * step, tgt);
            gbuf_[i] = cur;
            if (cur == tgt)
            {
                for (int j = i + 1; j < n; ++j)
                    gbuf_[j] = tgt;
                break;
            }
        }
    }
    else
    {
        // A tiny positive change can round the multiplier to exactly one.
        g = std::max(g, tgt);
        for (int i = 0; i < n; ++i)
        {
            cur = std::min(g, r_ * cur);
            gbuf_[i] = cur;
        }
    }
    gain_ = cur;
    minGain_ = std::min(1.0f, std::min(gbuf_[0], cur));
    makeup_ = makeupTarget_;
    return false;
}

template <bool Vec> bool Compressor::lookAhead(const float* l, const float* r) noexcept
{
    // process_send: per sample, read the delayed sample (laLen_ − 1 behind) and then write the input. The ring is at
    // least one block + 1 long, so this is one block read from w + 1 followed by one block write at w (each read
    // happens before the write of the same slot, as in the per-sample loop), in at most two segments each.
    const int nl = laLen_, w = laPos_;
    const bool settledOff = ! lookAhead_ && laFade_ == 1.0f;
    if (! settledOff)
    {
        const int rd = w + 1 < nl ? w + 1 : 0;
        const int a = nl - rd < base::kBlockFrames ? nl - rd : base::kBlockFrames;
        copyStereoFloats(aL_, aR_, laL_.data() + rd, laR_.data() + rd, a);
        const int rem = base::kBlockFrames - a;
        if (rem > 0)
            copyStereoFloats(aL_ + a, aR_ + a, laL_.data(), laR_.data(), rem);
    }
    const int b = nl - w < base::kBlockFrames ? nl - w : base::kBlockFrames;
    copyStereoFloats(laL_.data() + w, laR_.data() + w, l, r, b);
    const int wrem = base::kBlockFrames - b;
    if (wrem > 0)
        copyStereoFloats(laL_.data(), laR_.data(), l + b, r + b, wrem);
    laPos_ = w + base::kBlockFrames < nl ? w + base::kBlockFrames : w + base::kBlockFrames - nl;
    // Settled on one side: the mix is the identity on that side (up to the sign of a zero).
    if (settledOff)
        return false; // the gain applies to the input itself
    if (lookAhead_ && laFade_ == 0.0f)
        return true; // aL_/aR_ hold the delayed signal
    lookAheadFade<Vec>(aL_, aR_, l, r, laFade_, laStep_, lookAhead_, linearLookAhead_);
    return true;
}

template <bool Vec> void Compressor::run(float* left, float* right) noexcept
{
    if (dirtyMask_ != 0)
        updateConstants();
    lookAhead_ = lookAheadParam_;
    const bool delayed = lookAhead<Vec>(left, right);
    delayedBlock_ = delayed;
    const float* pl = delayed ? aL_ : left;
    const float* pr = delayed ? aR_ : right;
    float inL, inR;
    if (detect_ == 1)
        detectRms<Vec>(left, right, inL, inR); // the input meters ride the detector's pass
    else
    {
        // detect_peak: also clears the RMS sum, fill count and zero-run guard (the reference shares the fields)
        sum_ = 0.0;
        cnt_ = 0;
        rmsZeroRun_ = 0;
        int pos = 1;
        if (scHpfOn_)
            peak_ = detectPeakHpf<Vec>(left, right, scHpfCoefs_, scHpfState_, pos, inL, inR);
        else if constexpr (Vec)
            peak_ = ck::vec::peakDetect(left, right, base::kBlockFrames, pos, inL, inR);
        else
        {
            inL = dsp::vec::peakAbs(left, base::kBlockFrames);
            inR = dsp::vec::peakAbs(right, base::kBlockFrames);
            peak_ = ck::scalar::peakDetect(left, right, base::kBlockFrames, pos);
        }
        ramp_ = pos;
    }
    if (scHpfOn_ && ! scHpfState_.finite()) // a NaN from the effect before it would stay
        scHpfState_.zero();
    mtr_[0].update(inL);
    mtr_[1].update(inR);
    float constGain = 1.0f;
    const bool settled = gainComputer(constGain);
    float outL, outR;
    if (settled)
    {
        if (constGain == 1.0f && ! delayed)
        {
            outL = inL;
            outR = inR;
        }
        else
            applyConstGain<Vec>(constGain, pl, pr, left, right, outL, outR);
    }
    else if constexpr (Vec)
    {
        using base::simd::F32x4;
        static_assert(base::kBlockFrames % 4 == 0);
        auto peakL = F32x4::zero(), peakR = F32x4::zero();
        for (int i = 0; i < base::kBlockFrames; i += 4)
        {
            const auto g = F32x4::load(gbuf_ + i);
            const auto l = g * F32x4::load(pl + i), r = F32x4::load(pr + i) * g;
            l.store(left + i);
            r.store(right + i);
            peakL = max(peakL, abs(l));
            peakR = max(peakR, abs(r));
        }
        outL = horizontalMax(peakL);
        outR = horizontalMax(peakR);
    }
    else
    {
        ck::scalar::applyGain(gbuf_, pl, pr, left, right, base::kBlockFrames);
        outL = dsp::vec::peakAbs(left, base::kBlockFrames);
        outR = dsp::vec::peakAbs(right, base::kBlockFrames);
    }
    mtr_[2].update(outL);
    mtr_[3].update(outR);
    // slot 26 (update_mix): dry = F(1 − v), wet = F(v · makeup)
    dry_ = 1.0f - p_[5];
    wet_ = p_[5] * makeup_;
}

void Compressor::alignDryForMix(float* left, float* right, bool active, bool usesDry) noexcept
{
    APP_FX_NOFUSE
    // aL_/aR_ already contain the exact pre-gain signal, including any look-ahead crossfade.
    // Follow the shell fade when entering or leaving the slot so its direct path stays continuous.
    const float target = active ? 1.0f : 0.0f;
    if (! delayedBlock_ || immediateDry_ || ! usesDry)
    {
        dryAlign_ = target;
        return;
    }
    if (dryAlign_ == target)
    {
        if (active)
            copyStereoFloats(left, right, aL_, aR_, base::kBlockFrames);
        return;
    }
    float t = dryAlign_;
    // At MIX 0 the shell can finish a stop in this very block.
    const float step = active ? laStep_ : 1.0f / base::kBlockFrames;
    for (int i = 0; i < base::kBlockFrames; ++i)
    {
        left[i] += t * (aL_[i] - left[i]);
        right[i] += t * (aR_[i] - right[i]);
        t = active ? std::min(1.0f, t + step) : std::max(0.0f, t - step);
    }
    dryAlign_ = t;
}

void Compressor::processScalar(float* left, float* right) noexcept
{
    run<false>(left, right);
}

void Compressor::processVector(float* left, float* right) noexcept
{
    run<true>(left, right);
}

void Compressor::process(float* left, float* right, const ProcessContext&) noexcept
{
    run<true>(left, right);
}
} // namespace fx::effects

// Registration: Insert, Send and Master; shell gate mode 0 (FX-1162), no wet high-pass (FX-028),
// the effect-defined mix dry 1 − v / wet v·makeup (FX-1124), and the reference Insert skip/clamp (FX-033/1180, honoured
// by the shell only in an Insert slot with the Reference quirk profile).
const fx::EffectDescriptor fx::effects::kCompressorEffect{
    .id = "compressor",
    .name = "COMPRESSOR",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.compressor.ratio", "fx.compressor.attack", "fx.compressor.release", "fx.compressor.threshold",
               "fx.compressor.gain", "fx.compressor.mix", "fx.compressor.scHpf"},
    .options = fx::effects::kCompressorOptions,
    .visual = "meters",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::EffectDefined),
              .wetHighPass = false,
              .skipWhenSilent = true,
              .clampOutput = true},
    .create = &fx::make<fx::effects::Compressor>};
