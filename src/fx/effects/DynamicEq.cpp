#include "fx/effects/DynamicEq.h"

#include "base/Compiler.h"
#include "dsp/kernels/dynamics_math.h"
#include "dsp/kernels/filter_fdlibm.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/Knobs.h"
#include "fx/effects/Effects.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace fx
{
namespace deq = base::deq;
using dsp::strip::Svf;
using dsp::strip::kSub;

namespace
{
constexpr int kTimeSteps = 100;

// Every detent scales to within one float step of an integer in [0, 100].
// Those integers have their low 16 bits clear. Reject fractional automation
// here to avoid fetching up to eight cold table lines on a slot change.
constexpr bool nearTimeStep(float scaled) noexcept
{
    return ((std::bit_cast<std::uint32_t>(scaled) + 1u) & 0xffffu) <= 2u;
}
static_assert([] {
    for (int i = 0; i <= kTimeSteps; ++i)
        if (!nearTimeStep((static_cast<float>(i) / kTimeSteps) * kTimeSteps))
            return false;
    return true;
}());

// Positive normal peaks only. Split the mantissa into 32 intervals and
// evaluate log(1 + r) with |r| <= 1/65. Keep the result in double until
// the meter and threshold detector share the same rounded dB value.
float peakDb(float peak) noexcept
{
    if (std::bit_cast<std::uint32_t>(peak) <= std::bit_cast<std::uint32_t>(1.0e-6f))
        return -120;
    struct Anchor { double inverse, db; };
    constexpr double scale = 20.0 / std::numbers::ln10;
    static constexpr auto anchors = [] {
        std::array<Anchor, 32> table{};
        for (int i = 0; i < 32; ++i)
        {
            const double m = 1.0 + (i + 0.5) / 32;
            // Compile-time log(m) = 2 atanh((m - 1)/(m + 1)).
            const double z = (m - 1) / (m + 1);
            double sum = 0;
            for (int j = 35; j >= 1; j -= 2)
                sum = 1.0 / j + z * z * sum;
            table[i] = {1.0 / m, 2 * scale * z * sum};
        }
        return table;
    }();
    const auto bits = std::bit_cast<std::uint32_t>(peak);
    const int exponent = static_cast<int>(bits >> 23) - 127;
    const float mantissa = std::bit_cast<float>((bits & 0x7fffffu) | 0x3f800000u);
    const auto& anchor = anchors[(bits >> 18) & 31];
    const double r = static_cast<double>(mantissa) * anchor.inverse - 1;
    const double residual = r * (1 + r * (-0.5 + r * (1.0 / 3 + r * (-0.25 + r / 5))));
    return static_cast<float>(exponent * (scale * std::numbers::ln2) + anchor.db + scale * residual);
}

// Split the bounded ±33 dB sum into a whole-dB factor and a residual.
// |t| < ln(10)/40, so the degree-seven remainder is below 4e-15.
APP_NOINLINE double designGain(float db) noexcept
{
    constexpr int limit = 33;
    static constexpr auto factors = [] {
        std::array<double, 2 * limit + 1> a{};
        a[limit] = 1;
        constexpr double step = 1.0592537251772889; // 10^(1/40)
        for (int i = 1; i <= limit; ++i)
        {
            a[limit + i] = a[limit + i - 1] * step;
            a[limit - i] = 1.0 / a[limit + i];
        }
        return a;
    }();
    const int whole = static_cast<int>(db);
    const double t = (static_cast<double>(db) - whole) * (std::numbers::ln10 / 40);
    const double t2 = t * t;
    const double even = 1.0 + t2 * (0.5 + t2 * (1.0 / 24 + t2 / 720));
    const double odd = 1.0 + t2 * (1.0 / 6 + t2 * (1.0 / 120 + t2 / 5040));
    return factors[std::clamp(whole, -limit, limit) + limit] * (even + t * odd);
}

// Bounded single-precision fdlibm expm1 for continuous time controls.
// fdlibm notice (must be preserved):
//   Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.
//   Developed at SunPro, a Sun Microsystems, Inc. business.
//   Permission to use, copy, modify, and distribute this software is freely granted,
//   provided that this notice is preserved.
//   Conversion to float by Ian Lance Taylor, Cygnus Support.
float decayStep(float rate) noexcept
{
    // Evaluate 1 - exp(-rate) on the engine's bounded interval, with the
    // same single-precision rounding points as the ARM time controls.
    // At 44.1 kHz, 16 frames and 0.2 to 2000 ms give 0 < rate < 1.815.
    // Reduce at 0.5, 1.5 and 2.5 times ln(2), retaining the low part
    // so the residual and the final reconstruction round like expm1f.
    static_assert(1000.0 * kSub / (0.2 * base::kEngineRate) < 1.815);
    const float x = -rate;
    const auto bits = std::bit_cast<std::uint32_t>(rate);
    float r = x, c = 0;
    int n = 0;
    if (bits > 0x3eb17218u)
    {
        n = 1 + (bits >= 0x3f851592u) + (bits >= 0x3fddce9eu);
        constexpr float ln2Hi = std::bit_cast<float>(0x3f317180u);
        constexpr float ln2Lo = std::bit_cast<float>(0x3717f7d1u);
        static constexpr float hiPart[] = {0, ln2Hi, 2 * ln2Hi, 3 * ln2Hi};
        static constexpr float loPart[] = {0, ln2Lo, 2 * ln2Lo, 3 * ln2Lo};
        const float hi = x + hiPart[n];
        const float lo = loPart[n];
        r = hi + lo;
        c = (hi - r) + lo;
    }
    const float h = 0.5f * r;
    const float z = h * r;
    const float q5 = 4.0082177293e-06f - z * 2.0109921195e-07f;
    const float q3 = 1.5873016091e-03f + z * (-7.9365076090e-05f + z * q5);
    const float q = 1 + z * (-3.3333335072e-02f + z * q3);
    const float t = 3 - q * h;
    const float e = z * ((q - t) / (6 - r * t));
    if (n == 0)
        return (r * e - z) - r;
    const float error = (r * (e - c) - c) - z;
    if (n == 1)
        return 0.5f - 0.5f * (r - error);
    return 1 - (1 - (error - r)) * (n == 2 ? 0.25f : 0.125f);
}

float timeRate(float v, bool attack, float fs) noexcept
{
    const float ms = attack ? 0.2f * dsp::fdlibm::powf(1000.0f, v) : 10.0f * dsp::fdlibm::powf(200.0f, v);
    return 1000.0f * kSub / (ms * fs);
}
} // namespace

void DynamicEq::prepare(double sampleRate, int)
{
    // Build once off the audio thread. A slot activation replays all eight time
    // controls at once, even when no knob has moved since the last activation.
    static const auto times = [] {
        std::array<Times, kTimeSteps + 1> table{};
        for (int i = 0; i <= kTimeSteps; ++i)
        {
            const float v = static_cast<float>(i) / kTimeSteps;
            table[i] = {-std::expm1(-timeRate(v, true, base::kEngineRate)),
                        -std::expm1(-timeRate(v, false, base::kEngineRate)), v};
        }
        return table;
    }();
    times_ = sampleRate == base::kEngineRate ? times.data() : nullptr;
    fs_ = sampleRate;
    applied_.fill(-1.0f);
    for (const auto& p : kDynamicEqParamSet.params)
        setParam(p.k, p.defInsert);
    reset();
    // Prime the default warps on the message thread. A slot replays its
    // saved parameters and resets before the first audio block.
    for (auto& b : bands_)
        b.tuneFrequency(fs_);
}

void DynamicEq::reset() noexcept
{
    states_ = {};
    keysSettled_ = false;
    for (auto& b : bands_)
    {
        b.audio.clear();
        b.audio.on = false;
        b.designedDb = 0;
        const bool changedHold = (b.currentShape == deq::LowShelf) != (b.shape == deq::LowShelf);
        b.retune |= changedHold || std::bit_cast<std::uint32_t>(b.frequency.cur) !=
                                   std::bit_cast<std::uint32_t>(b.frequency.target);
        b.frequency.snap(b.frequency.target);
        b.q.snap(b.q.target);
        b.gain.cur = b.mode == deq::Off ? 0 : b.gain.target;
        b.currentShape = b.shape;
        b.level = -120;
        b.peak = b.windowPeak = 0;
        b.change = 0;
        b.hold = 0;
        b.dirty = true;
    }
    output_.snap(output_.target);
}

APP_NOINLINE float DynamicEq::coefficient(float v, bool attack) const noexcept
{
    const float scaled = v * kTimeSteps;
    if (times_ && nearTimeStep(scaled))
    {
        const int i = static_cast<int>(scaled + 0.5f);
        // Only exact matches use the table. Keep the continuous law between detents.
        if (std::bit_cast<std::uint32_t>(v) == std::bit_cast<std::uint32_t>(times_[i].normalized))
            return attack ? times_[i].attack : times_[i].release;
    }
    const float rate = timeRate(v, attack, static_cast<float>(fs_));
    return times_ ? decayStep(rate) : -std::expm1(-rate);
}

// Normalized, finite controls in integer registers on ARM softfp. Keep
// invalid values away from the time table even on a direct preset load.
static float controlValue(float value) noexcept
{
    const auto bits = std::bit_cast<std::uint32_t>(value);
    return bits <= 0x3f800000u ? value : (bits < 0x7f800000u ? 1.0f : 0.0f);
}

void DynamicEq::setParam(int k, float value) noexcept
{
    if (k < 0 || k >= base::kEffectKnobs)
        return;
    const float v = controlValue(value);
    if (k < base::kKnobs)
    {
        auto& last = applied_[static_cast<std::size_t>(k)];
        if (std::bit_cast<std::uint32_t>(last) == std::bit_cast<std::uint32_t>(v))
            return;
        last = v;
        if (k < deq::kBands)
            bands_[static_cast<std::size_t>(k)].range = deq::range(v);
        else if (k == deq::kOutput)
            output_.target = dsp::fdlibm::powf(10.0f, deq::gain(v) * 0.05f);
        return; // the shell handles mix
    }
    const int index = k - base::kKnobs;
    setControl(bands_[static_cast<std::size_t>(index / deq::Count)], k, index % deq::Count, v);
}

APP_ALWAYS_INLINE void DynamicEq::setControl(Band& b, int k, int control, float v) noexcept
{
    auto& last = applied_[static_cast<std::size_t>(k)];
    if (std::bit_cast<std::uint32_t>(last) == std::bit_cast<std::uint32_t>(v))
        return;
    last = v;
    switch (control)
    {
    case deq::Frequency: keysSettled_ = false; b.frequency.target = v; break;
    case deq::Gain: b.gain.target = deq::gain(v); break;
    case deq::Q: keysSettled_ = false; b.q.target = deq::q(v); break;
    case deq::Threshold: b.threshold = deq::threshold(v); break;
    case deq::Ratio: b.slope = 1.0f - 1.0f / deq::ratio(v); break;
    case deq::Attack: b.attack = coefficient(v, true); break;
    case deq::Release: b.release = coefficient(v, false); break;
    case deq::Mode: b.mode = static_cast<int>(v * 2.0f + 0.5f); break;
    case deq::Shape: keysSettled_ = false; b.shape = static_cast<int>(v * 2.0f + 0.5f); break;
    }
}

void DynamicEq::restoreParams(std::span<const float> values) noexcept
{
    if (values.size() != base::kEffectKnobs)
        return EffectBase::restoreParams(values);
    for (int k = 0; k < base::kKnobs; ++k)
        setParam(k, values[static_cast<std::size_t>(k)]);
    // Give each call a constant control index so the compiler eliminates
    // the switch. The per-control cache still catches prefetched values.
    static_assert(deq::Count == 9);
    for (int band = 0; band < deq::kBands; ++band)
    {
        auto& b = bands_[band];
        const int first = deq::index(band, deq::Frequency);
        const auto restore = [&](int control) {
            const int k = first + control;
            setControl(b, k, control, controlValue(values[static_cast<std::size_t>(k)]));
        };
        restore(deq::Frequency);
        restore(deq::Gain);
        restore(deq::Q);
        restore(deq::Threshold);
        restore(deq::Ratio);
        restore(deq::Attack);
        restore(deq::Release);
        restore(deq::Mode);
        restore(deq::Shape);
    }
}

void DynamicEq::setOption(int which, int value) noexcept
{
    if (which == kClearState && value)
        reset();
}

void DynamicEq::Band::tuneFrequency(double fs) noexcept
{
    retune = false;
    constexpr double octaves = 3 * std::numbers::log2e * std::numbers::ln10;
    const double hz = 20.0 * dsp::dynamics::exp2Normal(static_cast<double>(frequency.cur) * octaves);
    warped = dsp::dynamics::tanDoubleAngle((0.5 * std::numbers::pi) * std::min(hz, deq::kMaxCycles * fs) / fs);
    // Hold at least half a cycle between rectified peaks, including bass notes.
    const double low = currentShape == deq::LowShelf ? 20.0 : hz;
    // Round positive intervals up exactly without an ARMv7 libm call on retunes.
    const double intervals = fs / (2.0 * low * kSub);
    const int whole = static_cast<int>(intervals);
    holdTime = std::max(1, whole + static_cast<int>(intervals > static_cast<double>(whole)));
    // Drop the old bass window if it would outlast a full hold at the new tuning.
    if (hold > holdTime)
    {
        hold = 0;
        windowPeak = 0;
    }
}

void DynamicEq::Band::tuneKey() noexcept
{
    Svf filter;
    if (currentShape == deq::Bell)
    {
        filter.designWarped(Svf::Bell, warped, static_cast<double>(q.cur), 1);
        filter.m1 = 1.0f / q.cur; // unity at the centre, independent of Q
    }
    else
    {
        const auto qBits = std::min(std::bit_cast<std::uint32_t>(q.cur), std::bit_cast<std::uint32_t>(2.0f));
        shelfK = 1.0 / static_cast<double>(std::bit_cast<float>(qBits));
        filter.designWarped(currentShape == deq::LowShelf ? Svf::LowPass : Svf::HighPass, warped, 0.7071, 1);
    }
    // Low pass takes v2 directly. Give it unity scale when paired with a bell.
    const float scale = currentShape == deq::LowShelf ? 1.0f : filter.m1;
    key = {filter.a1, filter.a2, filter.a3, scale, filter.m2};
}

// Compare magnitudes without transferring the VFP flags for every
// envelope update. Removing the sign preserves order for finite values.
static std::uint64_t magnitudeBits(double v) noexcept
{
    return std::bit_cast<std::uint64_t>(v) << 1;
}

static bool nonzero(float v) noexcept
{
    return (std::bit_cast<std::uint32_t>(v) & 0x7fffffffu) != 0;
}

APP_NOINLINE float DynamicEq::Band::targetDb() const noexcept
{
    if (mode == deq::Off || currentShape != shape || ! nonzero(range) || ! nonzero(slope))
        return 0;
    const float over = mode == deq::Above ? level - threshold : threshold - level;
    // A 3 dB soft knee, then the chosen ratio, capped by the signed range.
    constexpr float knee = 3;
    // Only the interior of the knee needs the quadratic. Test its
    // magnitude once, including the lower half when over is negative.
    const auto delta = std::bit_cast<std::uint32_t>(over);
    float excess = (delta >> 31) ? 0.0f : over;
    if ((delta & 0x7fffffffu) < std::bit_cast<std::uint32_t>(knee * 0.5f))
    {
        const float x = over + knee * 0.5f;
        excess = x * x / (2 * knee);
    }
    const auto bits = std::bit_cast<std::uint32_t>(range);
    const auto magnitude = std::min(bits & 0x7fffffffu, std::bit_cast<std::uint32_t>(excess * slope));
    return std::bit_cast<float>((bits & 0x80000000u) | magnitude);
}

static base::simd::F32x4 flushTiny(base::simd::F32x4 x) noexcept
{
    return zeroBelow(x, base::simd::F32x4::splat(dsp::strip::kTiny));
}

// With four bells or four high-pass keys, each channel can scan all
// four bands at once. The two stereo histories stay independent.
template <bool Bell> void DynamicEq::detectFourKeys(const float* stereo, int windows, Peaks& peaks) noexcept
{
    using namespace base::simd;
    using Key = Band::KeyCoefficients;
    const auto pack = [&](float Key::*member) {
        return F32x4::set(bands_[0].key.*member, bands_[1].key.*member,
                          bands_[2].key.*member, bands_[3].key.*member);
    };
    const auto a1 = pack(&Key::a1), a2 = pack(&Key::a2), a3 = pack(&Key::a3);
    const auto m1 = Bell ? pack(&Key::m1) : F32x4::splat(bands_[0].key.m1);
    const auto history = [&](int i) { return join(states_[i].c1, states_[i].c2); };
    auto l1 = history(0), r1 = history(1), l2 = history(2), r2 = history(3);
    transpose4(l1, r1, l2, r2);
    const auto step = [&](F32x4& c1, F32x4& c2, F32x4 x) {
        const auto v3 = x - c2;
        const auto v1 = addProduct(a1 * c1, a2, v3);
        const auto v2 = addProduct(addProduct(c2, a2, c1), a3, v3);
        c1 = v1 + v1 - c1;
        c2 = v2 + v2 - c2;
        if constexpr (Bell)
            return abs(v1);
        else
            return absDiff(addProduct(x, m1, v1), v2);
    };
    for (int w = 0; w < windows; ++w)
    {
        auto high = F32x4::zero();
        for (int j = 0; j < kSub; ++j)
        {
            const auto* in = stereo + 2 * (w * kSub + j);
            const auto left = step(l1, l2, F32x4::splat(in[0]));
            const auto right = step(r1, r2, F32x4::splat(in[1]));
            high = max(high, max(left, right));
        }
        // The bell scale is positive and constant for the whole window.
        if constexpr (Bell)
            high = high * m1;
        high.store(peaks[w]);
        l1 = flushTiny(l1);
        r1 = flushTiny(r1);
        l2 = flushTiny(l2);
        r2 = flushTiny(r2);
    }
    transpose4(l1, r1, l2, r2);
    const auto unpack = [](F32x4 row) { return KeyState{lowHalf(row), highHalf(row)}; };
    states_[0] = unpack(l1);
    states_[1] = unpack(r1);
    states_[2] = unpack(l2);
    states_[3] = unpack(r2);
}

// One stereo pair of detectors per vector. Accumulate the peaks in registers
// instead of storing and rescanning eight streams of filtered samples.
void DynamicEq::detectKeys(const float* stereo, int windows, Peaks& peaks) noexcept
{
    using namespace base::simd;
    // Keep detector pairs in band order even when a neighbouring key changes shape.
    static_assert(deq::kBands == 4);
    const int shape = bands_[0].currentShape;
    if (bands_[1].currentShape == shape && bands_[2].currentShape == shape &&
        bands_[3].currentShape == shape)
    {
        if (shape == deq::HighShelf)
            return detectFourKeys<false>(stereo, windows, peaks);
        // On AArch64 the transpose pays for itself across a full block.
        // During a retune, keep each stereo pair in its existing layout.
#if APP_SIMD_NEON_64
        const bool parallelBells = windows > 1;
#else
        constexpr bool parallelBells = true;
#endif
        if (shape == deq::Bell && parallelBells)
            return detectFourKeys<true>(stereo, windows, peaks);
    }
    for (int i = 0; i < deq::kBands; i += 2)
    {
        const int p = i, q = i + 1;
        const auto& a = bands_[p].key;
        const auto& b = bands_[q].key;
        const auto pair = [](float x, float y) { return join(F32x2::splat(x), F32x2::splat(y)); };
        const auto a1 = pair(a.a1, b.a1), a2 = pair(a.a2, b.a2), a3 = pair(a.a3, b.a3);
        const auto m1 = pair(a.m1, b.m1), m2 = pair(a.m2, b.m2);
        // For the key filters m2 is +1 for low pass, 0 for bell, -1 for high pass.
        const auto low = equal(bitsOf(m2), bitsOf(F32x4::splat(1)));
        const auto highPass = equal(bitsOf(m2), bitsOf(F32x4::splat(-1)));
        auto& firstState = states_[p];
        auto& secondState = states_[q];
        auto c1 = join(firstState.c1, secondState.c1), c2 = join(firstState.c2, secondState.c2);
        const auto scan = [&](auto key, bool scalePeak) {
            for (int w = 0; w < windows; ++w)
            {
                auto high = F32x4::zero();
                for (int j = 0; j < kSub; ++j)
                {
                    const auto lr = F32x2::load(stereo + 2 * (w * kSub + j));
                    const auto x = join(lr, lr);
                    const auto v3 = x - c2, v1 = addProduct(a1 * c1, a2, v3), v2 = addProduct(addProduct(c2, a2, c1), a3, v3);
                    c1 = v1 + v1 - c1;
                    c2 = v2 + v2 - c2;
                    const auto magnitude = abs(key(x, v1, v2));
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
                    // Nonnegative magnitudes have the same order as their integer bits.
                    high = fromBits(max(bitsOf(high), bitsOf(magnitude)));
#else
                    high = max(high, magnitude);
#endif
                }
                if (scalePeak)
                    high = high * m1;
                high = max(high, swapPairs(high));
                peaks[w][p] = high.lane(0);
                peaks[w][q] = high.lane(2);
                c1 = flushTiny(c1);
                c2 = flushTiny(c2);
            }
        };
        const int first = bands_[p].currentShape, second = bands_[q].currentShape;
        // Without a high pass, the positive bell scale can follow the peak scan.
        if (first == deq::Bell && second == deq::Bell)
            scan([](F32x4, F32x4 v1, F32x4) { return v1; }, true);
        else if (first != deq::HighShelf && second != deq::HighShelf)
            scan([&](F32x4, F32x4 v1, F32x4 v2) { return select(low, v2, v1); }, true);
        else
        {
            // Only high pass has a dry term. Only low pass omits v1.
            // m2 selects +v2, zero or -v2 without a second mix per lane.
            const auto mid = select(low, F32x4::zero(), m1);
            scan([&](F32x4 x, F32x4 v1, F32x4 v2) {
                return addProduct(addProduct(select(highPass, x, F32x4::zero()), mid, v1), m2, v2);
            }, false);
        }
        firstState = {lowHalf(c1), lowHalf(c2)};
        secondState = {highHalf(c1), highHalf(c2)};
    }
}

APP_ALWAYS_INLINE void DynamicEq::Band::detect(float sample, bool refresh) noexcept
{
    // Retain the previous window while filling the current one. Replacing an
    // expired peak with a single sub-block can land on a zero crossing.
    // Peaks are nonnegative. Their IEEE bits preserve ordering, so the
    // softfp ABI can keep these comparisons in integer registers.
    const auto oldPeak = std::bit_cast<std::uint32_t>(peak);
    if (hold <= 0)
    {
        peak = windowPeak;
        windowPeak = 0;
        hold = holdTime;
    }
    const auto bits = std::bit_cast<std::uint32_t>(sample);
    const auto magnitude = bits < 0x7f800000u ? bits : 0u;
    const auto next = std::max(std::bit_cast<std::uint32_t>(peak), magnitude);
    windowPeak = std::bit_cast<float>(std::max(std::bit_cast<std::uint32_t>(windowPeak), magnitude));
    peak = std::bit_cast<float>(next);
    if (next != oldPeak)
        level = peakDb(peak);
    --hold;
    // Controls are fixed during a callback. Reuse the knee and ratio
    // while the peak is held, refreshing after a filter change as well.
    if (refresh || next != oldPeak || dirty)
        target = static_cast<double>(targetDb());
    if (std::bit_cast<std::uint64_t>(change) == std::bit_cast<std::uint64_t>(target))
        return;
    const auto now = magnitudeBits(change);
    const bool fade = currentShape != shape || mode == deq::Off || ! nonzero(range) ||
                      (now != 0 && (std::signbit(change) != std::signbit(range)));
    const double step = static_cast<double>(fade ? 0.55f : (magnitudeBits(target) > now ? attack : release));
    change += (target - change) * step;
    // Accumulate slow releases in double so a sub-ulp step cannot end the glide early.
    if (magnitudeBits(change - target) < magnitudeBits(0.00001))
        change = target;
}

// Keep Glide's floating-point equality check off the settled control path.
// It still handles the two representations of zero when the bits differ.
static APP_NOINLINE bool advanceGlide(dsp::strip::Glide& g) noexcept
{
    return g.step();
}

APP_ALWAYS_INLINE void DynamicEq::Band::update() noexcept
{
    // Fade the band through unity when switching shape, without resetting other bands.
    const bool switching = currentShape != shape;
    if (mode == deq::Off || switching)
    {
        const float saved = gain.target;
        gain.target = 0;
        gain.step();
        gain.target = saved;
    }
    else if (std::bit_cast<std::uint32_t>(gain.cur) != std::bit_cast<std::uint32_t>(gain.target))
        advanceGlide(gain);
    const float db = static_cast<float>(static_cast<double>(gain.cur) + change);
    start = audio.on ? Svf::Mix{audio.m0, audio.m1, audio.m2} : Svf::Mix{};
    if (nonzero(db))
    {
        if (! dirty && ! switching &&
            std::bit_cast<std::uint32_t>(db) == std::bit_cast<std::uint32_t>(designedDb))
            return;
        dirty = false;
        designedDb = db;
        audio.on = true;
        const auto filter = currentShape == deq::Bell ? Svf::Bell :
                            currentShape == deq::LowShelf ? Svf::LowShelf : Svf::HighShelf;
        // A = 10^(dB/40). Keep the double intermediate for small changes near unity.
        const double a = designGain(db);
        audio.designDamped(filter, warped, static_cast<double>(q.cur), a, shelfK);
    }
    else
    {
        dirty = false;
        if (! audio.on && ! switching)
            return;
        // When a static boost and a dynamic cut cancel, render the final
        // ramp to unity before retiring the filter.
        if (audio.on && designedDb != 0 && ! switching)
        {
            designedDb = 0;
            audio.m0 = 1;
            audio.m1 = audio.m2 = 0;
            return;
        }
        designedDb = 0;
        audio.on = false;
        audio.clear();
        if (switching)
        {
            retune = true;
            currentShape = shape;
            peak = windowPeak = 0;
            level = -120;
            hold = 0;
            dirty = true;
        }
    }
}

void DynamicEq::process(float* left, float* right, const ProcessContext&) noexcept
{
    static_assert(base::kBlockFrames % kSub == 0 && deq::kBands % 2 == 0);
    // Fixed keys can scan the entire dry block with one coefficient and state load.
    // Retunes and shape transitions need fresh coefficients every 16 frames.
    const auto tune = [&] {
        bool stable = true;
        for (auto& b : bands_)
        {
            const auto moving = [](const dsp::strip::Glide& g) {
                return std::bit_cast<std::uint32_t>(g.cur) != std::bit_cast<std::uint32_t>(g.target);
            };
            if ((moving(b.frequency) && advanceGlide(b.frequency)) || b.retune)
            {
                b.tuneFrequency(fs_);
                b.dirty = true;
            }
            if ((moving(b.q) && advanceGlide(b.q)) || b.dirty)
            {
                b.tuneKey();
                b.dirty = true;
                // After reset or the last glide step these new keys already
                // apply to the whole block. The audio filters still need design.
                if (moving(b.frequency) || moving(b.q))
                    stable = false;
            }
            stable = stable && b.shape == b.currentShape;
        }
        return stable;
    };
    // Frequency, Q and shape are the only controls that retune keys.
    // Run all detector and audio windows even when the tuning is fixed.
    const bool stable = keysSettled_ || tune();
    keysSettled_ = stable;
    bool filtered = false;
    Peaks peaks; // detectKeys writes every peak consumed below
    // Pack once for both dry detector pairs and the serial audio passes.
    // A retune reads the next untouched window before filtering it in place.
    alignas(16) float stereo[base::kBlockFrames * 2];
    for (int i = 0; i < base::kBlockFrames; i += 4)
        base::simd::storePairs(stereo + 2 * i, base::simd::F32x4::load(left + i), base::simd::F32x4::load(right + i));
    detectKeys(stereo, stable ? kWindows : 1, peaks);
    for (int w = 0; w < kWindows; ++w)
    {
        const int i = w * kSub;
        if (! stable && w)
        {
            tune();
            detectKeys(stereo + 2 * i, 1, peaks);
        }
        Band* active[deq::kBands];
        int count = 0;
        for (int k = 0; k < deq::kBands; ++k)
        {
            auto& b = bands_[k];
            b.detect(peaks[stable ? w : 0][k], w == 0);
            b.update();
            if (b.dirty) // A shape transition needs a fresh detector. Preserve its neighbour.
                states_[k] = {};
            if (b.audio.on)
                active[count++] = &b;
        }
        filtered |= count != 0;
        int j = 0;
        using Ramp = Svf::Ramp;
        const Svf::Interleaved block{stereo + 2 * i};
        for (; j + 1 < count; j += 2)
        {
            auto& a = *active[j];
            auto& b = *active[j + 1];
            if (a.currentShape == deq::Bell && b.currentShape == deq::Bell)
                Svf::processPair<Ramp::Bell>(a.audio, b.audio, block, kSub, a.start, b.start);
            else
                Svf::processPair<Ramp::Full>(a.audio, b.audio, block, kSub, a.start, b.start);
        }
        if (j < count)
        {
            auto& b = *active[j];
            b.audio.process<Ramp::Full>(block, kSub, b.start);
        }
    }
    if (filtered)
    {
        // At fixed gain, scale each channel as it is unpacked.
        const bool settled = output_.cur == output_.target;
        const auto gain = base::simd::F32x4::splat(settled ? output_.cur : 1.0f);
        for (int i = 0; i < base::kBlockFrames; i += 4)
        {
            base::simd::F32x4 l, r;
            base::simd::loadPairs(stereo + 2 * i, l, r);
            (l * gain).store(left + i);
            (r * gain).store(right + i);
        }
        if (settled)
            return;
    }
    output_.apply(left, right, base::kBlockFrames);
}

bool DynamicEq::needsSilentInput(const ProcessContext& ctx) const noexcept
{
    return needsQuietInput(1.0e-6f, ctx);
}

bool DynamicEq::needsQuietInput(float level, const ProcessContext&) const noexcept
{
    for (const auto& b : bands_)
        if (b.peak > level || b.change != static_cast<double>(b.targetDb()) || b.currentShape != b.shape)
            return true;
    return false;
}

float DynamicEq::telemetry(int which) const noexcept
{
    if (which < 0 || which >= 2 * deq::kBands)
        return 0;
    const auto& b = bands_[static_cast<std::size_t>(which % deq::kBands)];
    return which < deq::kBands ? static_cast<float>(b.change) : b.level;
}
} // namespace fx

const fx::EffectDescriptor fx::effects::kDynamicEqEffect{
    .id = "dynamiceq",
    .name = "DYNAMIC EQ",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.dynamiceq.b1range", "fx.dynamiceq.b2range", "fx.dynamiceq.b3range", "fx.dynamiceq.b4range",
               "fx.dynamiceq.output", "fx.dynamiceq.mix",
               "fx.dynamiceq.b1freq", "fx.dynamiceq.b1gain", "fx.dynamiceq.b1q",
               "fx.dynamiceq.b1thresh", "fx.dynamiceq.b1ratio", "fx.dynamiceq.b1attack",
               "fx.dynamiceq.b1release", "fx.dynamiceq.b1mode", "fx.dynamiceq.b1shape",
               "fx.dynamiceq.b2freq", "fx.dynamiceq.b2gain", "fx.dynamiceq.b2q",
               "fx.dynamiceq.b2thresh", "fx.dynamiceq.b2ratio", "fx.dynamiceq.b2attack",
               "fx.dynamiceq.b2release", "fx.dynamiceq.b2mode", "fx.dynamiceq.b2shape",
               "fx.dynamiceq.b3freq", "fx.dynamiceq.b3gain", "fx.dynamiceq.b3q",
               "fx.dynamiceq.b3thresh", "fx.dynamiceq.b3ratio", "fx.dynamiceq.b3attack",
               "fx.dynamiceq.b3release", "fx.dynamiceq.b3mode", "fx.dynamiceq.b3shape",
               "fx.dynamiceq.b4freq", "fx.dynamiceq.b4gain", "fx.dynamiceq.b4q",
               "fx.dynamiceq.b4thresh", "fx.dynamiceq.b4ratio", "fx.dynamiceq.b4attack",
               "fx.dynamiceq.b4release", "fx.dynamiceq.b4mode", "fx.dynamiceq.b4shape"},
    .options = {},
    .visual = "eqCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false, .skipWhenSilent = false, .clampOutput = false},
    .create = &fx::make<fx::DynamicEq>};
