#include "engine/voice/InterpKernels.h"

#include "base/simd/F32x4.h"
#include "base/simd/Interpolation.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iterator>


namespace engine::voice::kernels
{
namespace scalar
{
void hermite4(const float* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept
{
    for (int c = 0; c < channels; ++c)
    {
        const float* s = src[c];
        float* d = dst[c];
        Fixed p = pos;
        for (int k = 0; k < frames; ++k, p += step)
        {
            const float* t = s + indexOf(p) - 1;
            const HermiteWeights w = hermiteWeights(fractionOf(p));
            d[k] = t[0] * w.wm1 + t[1] * w.w0 + t[2] * w.w1 + t[3] * w.w2;
        }
    }
}

void linear(const float* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept
{
    if (channels == 2)
    {
        // Both sides of a stereo sample share one Q32 cursor and interpolation weight.
        for (int k = 0; k < frames; ++k, pos += step)
        {
            const auto index = indexOf(pos);
            const float x = fractionOf(pos);
            const float* l = src[0] + index;
            const float* r = src[1] + index;
            dst[0][k] = l[0] + x * (l[1] - l[0]);
            dst[1][k] = r[0] + x * (r[1] - r[0]);
        }
        return;
    }
    for (int c = 0; c < channels; ++c)
    {
        const float* s = src[c];
        float* d = dst[c];
        Fixed p = pos;
        for (int k = 0; k < frames; ++k, p += step)
        {
            const float* t = s + indexOf(p);
            const float x = fractionOf(p);
            d[k] = t[0] + x * (t[1] - t[0]);
        }
    }
}
} // namespace scalar

namespace vector
{
namespace
{
using base::simd::F32x4;

// Only the ARMv7-A target without FMA uses this instruction. Its VMLA rounds the
// product before the addition (ARM ARM A8.8.338). The same intrinsic on AArch64
// can fuse the two roundings, which would change both weights and output samples.
APP_ALWAYS_INLINE F32x4 accumulateTap(F32x4 sum, F32x4 value, F32x4 weight) noexcept
{
#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA)
    return {vmlaq_f32(sum.v, value.v, weight.v)};
#else
    return sum + value * weight;
#endif
}

// One channel's 4 output frames: rows a…d are the taps of frames 0…3; transposed, row m holds tap m of every frame.
// Summed in the scalar reference's order: ((t0·wm1 + t1·w0) + t2·w1) + t3·w2.
APP_ALWAYS_INLINE F32x4 hermiteGroup(const float* s, const std::ptrdiff_t (&i)[4], F32x4 wm1, F32x4 w0, F32x4 w1,
                                     F32x4 w2) noexcept
{
    F32x4 t0 = F32x4::load(s + i[0]), t1 = F32x4::load(s + i[1]);
    F32x4 t2 = F32x4::load(s + i[2]), t3 = F32x4::load(s + i[3]);
    base::simd::transposeFrames(t0, t1, t2, t3);
    const auto first = accumulateTap(t0 * wm1, t1, w0);
    return accumulateTap(accumulateTap(first, t2, w1), t3, w2);
}

struct Weights
{
    F32x4 wm1, w0, w1, w2;
};

APP_ALWAYS_INLINE Weights weightsFor(F32x4 x) noexcept
{
    const F32x4 half = F32x4::splat(0.5f), one = F32x4::splat(1.0f), two = F32x4::splat(2.0f);
    const F32x4 twoHalf = F32x4::splat(2.5f);
    const F32x4 x2 = x * x;
    const F32x4 halfX = base::simd::halfFraction(x);
    const F32x4 wm1 = accumulateTap(F32x4::splat(-0.5f), one - halfX, x) * x;
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    // halfX is exact. The addition rounds the same 1.5x product once and
    // avoids keeping another constant live across both channels.
    const F32x4 scaled = x + halfX;
#else
    const F32x4 scaled = F32x4::splat(1.5f) * x;
#endif
    const F32x4 w0 = accumulateTap(one, scaled - twoHalf, x2);
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    // ARMv7 NEON always rounds to nearest, so the negative product is exactly the negation of scaled.
    const F32x4 w1 = accumulateTap(half, two - scaled, x) * x;
#else
    // Preserve the signed multiply on backends that can round toward positive or negative infinity.
    const F32x4 w1 = ((x * -1.5f + two) * x + half) * x;
#endif
    return {wm1, w0, w1, (halfX - half) * x2};
}

#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
// x = n / 2^24. The encoding of 1 - x/2 is 0x3f800000 - roundEven(n/2).
// Only n mod 4 == 3 rounds up. Each lane advances by four steps, so its
// correction stays constant even across phase wraps.
APP_ALWAYS_INLINE uint32x4_t complementBias(uint32x4_t phase) noexcept
{
    const auto odd = vandq_u32(vshrq_n_u32(phase, 9), vshrq_n_u32(phase, 8));
    return vsubq_u32(vdupq_n_u32(0x3f800000u), vandq_u32(odd, vdupq_n_u32(1)));
}

// A phase with eight zero low bits has at most 24 significant bits. Normalize
// it directly into binary32. The leading one supplies the last exponent bit.
APP_ALWAYS_INLINE Weights exactWeights(uint32x4_t phase, uint32x4_t bias) noexcept
{
    const auto zeros = vclzq_u32(phase);
    const auto normalized = vshlq_u32(phase, vreinterpretq_s32_u32(zeros));
    const auto exponent = vshlq_n_u32(vsubq_u32(vdupq_n_u32(125), zeros), 23);
    const auto bits = vsraq_n_u32(exponent, normalized, 8);
    const F32x4 x {vreinterpretq_f32_u32(vbicq_u32(bits, vceqq_u32(phase, vdupq_n_u32(0))))};

    const auto complement = vsubq_u32(bias, vshrq_n_u32(phase, 9));

    // The offsets from 1.5*x need roundEven(3n/4) and roundEven(3n/8).
    // VRSHR rounds ties up. Correct just the ties with an even quotient:
    // 3n mod 8 == 2 or 3n mod 16 == 4, i.e. n mod 16 in {6, 14, 12}.
    // Subtracting one there never crosses the other shift's threshold.
    constexpr auto ties = (1u << (31 - 6)) | (1u << (31 - 14)) | (1u << (31 - 12));
    const auto n = vshrq_n_u32(phase, 8);
    const auto residue = vreinterpretq_s32_u32(vandq_u32(n, vdupq_n_u32(15)));
    const auto flags = vreinterpretq_s32_u32(vshlq_u32(vdupq_n_u32(ties), residue));
    const auto correction = vreinterpretq_u32_s32(vshrq_n_s32(flags, 31));
    const auto triple = vmlaq_u32(correction, n, vdupq_n_u32(3));
    const auto u = vrshrq_n_u32(triple, 2);
    const auto v = vrshrq_n_u32(triple, 3);

    // Materialize the three encodings here. Hoisting them across the stereo
    // tap loads spills vectors on ARMv7. These VMOVs perform no FP arithmetic.
    uint32x4_t four, negativeTwoHalf, negativeThree;
    asm volatile("vmov.f32 %q0, #4.0" : "=w"(four));
    asm volatile("vmov.f32 %q0, #-2.5" : "=w"(negativeTwoHalf));
    asm volatile("vmov.f32 %q0, #-3.0" : "=w"(negativeThree));

    // Pick the smaller encoding at each exponent boundary. For 2 - scaled
    // this is min(0x40000000 - u, 0x40800000 - 2u), sharing the first u.
    const auto down = vsubq_u32(vsubq_u32(four, u), vmaxq_u32(vdupq_n_u32(0x00800000u), u));
    const auto up = vminq_u32(vsubq_u32(negativeTwoHalf, v), vsubq_u32(negativeThree, u));

    // Keep the same floating-point products and sums as weightsFor.
    const auto x2 = x * x;
    const auto half = F32x4::splat(0.5f);
    const auto wm1 = accumulateTap(F32x4::splat(-0.5f), {vreinterpretq_f32_u32(complement)}, x) * x;
    const auto w0 = accumulateTap(F32x4::splat(1.0f), {vreinterpretq_f32_u32(up)}, x2);
    const auto w1 = accumulateTap(half, {vreinterpretq_f32_u32(down)}, x) * x;
    return {wm1, w0, w1, (base::simd::halfFraction(x) - half) * x2};
}

// Rebase the first tap so all 64 output positions fit in an unsigned 8.24
// cursor. The caller checked that no fractional bits would be lost.
APP_HOT APP_NOINLINE APP_SCHEDULE_AFTER_RELOAD
void exactBlock(const float* const* src, Fixed pos, Fixed step, float* const* dst) noexcept
{
    const auto first = static_cast<std::ptrdiff_t>(indexOf(pos)) - 1;
    const auto* left = src[0] + first;
    const auto* right = src[1] + first;
    const auto low = static_cast<std::uint32_t>(pos);
    const auto delta = vdupq_n_u32(static_cast<std::uint32_t>(step));
    const uint32x4_t lanes {0, 1, 2, 3};
    auto phase = vmlaq_u32(vdupq_n_u32(low), delta, lanes);
    const auto stride = vshlq_n_u32(delta, 2);
    const auto increment = static_cast<std::uint32_t>(step >> 8);
    auto p = low >> 8;
    const auto bias = complementBias(phase);
    float* d0 = dst[0];
    float* d1 = dst[1];
    const auto* end = d0 + 64;
    APP_PREFETCH_AHEAD(right, 0);
    while (d0 != end)
    {
        const auto p1 = p + increment, p2 = p1 + increment, p3 = p2 + increment;
        const auto tap = [](std::uint32_t at) { return static_cast<std::ptrdiff_t>(at >> 24); };
        const std::ptrdiff_t i[4] = {tap(p), tap(p1), tap(p2), tap(p3)};
        APP_PREFETCH_AHEAD(left + i[0], 64);
        APP_PREFETCH_AHEAD(right + i[0], 64);
        const auto w = exactWeights(phase, bias);
        phase = vaddq_u32(phase, stride);
        p = p3 + increment;
        hermiteGroup(left, i, w.wm1, w.w0, w.w1, w.w2).store(d0);
        hermiteGroup(right, i, w.wm1, w.w0, w.w1, w.w2).store(d1);
        d0 += 4;
        d1 += 4;
    }
}

APP_ALWAYS_INLINE Weights cycleWeights(HermiteCycle& cycle, F32x4 x) noexcept
{
    const auto i = cycle.next;
    cycle.next += 4;
    if (cycle.next >= cycle.period)
        cycle.next -= cycle.period;
    // The period only predicts where to look. One differing fraction, even
    // by one bit after rounding, requires recomputing the group.
    if (base::simd::sameBits(x, F32x4::load(cycle.phase + i)))
        return {F32x4::load(cycle.wm1 + i), F32x4::load(cycle.w0 + i),
                F32x4::load(cycle.w1 + i), F32x4::load(cycle.w2 + i)};

    const auto w = weightsFor(x);
    x.store(cycle.phase + i);
    w.wm1.store(cycle.wm1 + i);
    w.w0.store(cycle.w0 + i);
    w.w1.store(cycle.w1 + i);
    w.w2.store(cycle.w2 + i);
    return w;
}
#endif

#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA)
// hermiteBody<2>, under rounding to nearest: a frame's four taps go straight into the lanes that they are summed in.
APP_HOT APP_NOINLINE void hermiteStereo(const float* const* src, Fixed pos, Fixed step, float* const* dst,
                                        int groups) noexcept
{
    if (groups <= 0)
        return;
    const auto start = static_cast<std::uint64_t>(pos) - kOne, increment = static_cast<std::uint64_t>(step);
    auto lo = static_cast<std::uint32_t>(start), hi = static_cast<std::uint32_t>(start >> 32);
    const uint32x4_t lanes {0, 1, 2, 3};
    const auto delta = vdupq_n_u32(static_cast<std::uint32_t>(increment));
    auto phase = vmlaq_u32(vdupq_n_u32(lo), delta, lanes);
    float *l = dst[0], *r = dst[1];
    const float* at;
    asm volatile("1:\n\t"
                 "vcvt.f32.u32 q8, %q[phase], #32\n\t"
                 "add %[at], %[left], %[hi], lsl #2\n\t"
                 "vmov.f32 q9, #0.5\n\t"
                 "vadd.i32 %q[phase], %q[phase], %q[stride]\n\t"
                 "vmov.f32 q1, #1.0\n\t"
                 "vmul.f32 q10, q8, q9\n\t" // x / 2
                 "vmul.f32 q11, q8, q8\n\t" // x * x
                 "vmov.f32 q0, #-0.5\n\t"
                 "vadd.f32 q12, q8, q10\n\t"
                 "vsub.f32 q13, q1, q10\n\t"
                 "vsub.f32 q3, q10, q9\n\t"
                 "vmla.f32 q0, q13, q8\n\t"
                 "vsub.f32 q14, q12, %q[twoHalf]\n\t"
                 "vsub.f32 q15, %q[two], q12\n\t"
                 "vmla.f32 q1, q14, q11\n\t" // w0
                 "vmla.f32 q9, q15, q8\n\t"
                 "vmul.f32 q3, q3, q11\n\t" // w2
                 "vmul.f32 q0, q0, q8\n\t" // wm1
                 "vmul.f32 q2, q9, q8\n\t" // w1
                 "vld4.32 {d16[0], d18[0], d20[0], d22[0]}, [%[at]], %[right]\n\t"
                 "adds %[lo], %[lo], %[stepLo]\n\t"
                 "adc %[hi], %[hi], %[stepHi]\n\t"
                 "vld4.32 {d24[0], d26[0], d28[0], d30[0]}, [%[at]]\n\t"
                 "add %[at], %[left], %[hi], lsl #2\n\t"
                 "vld4.32 {d16[1], d18[1], d20[1], d22[1]}, [%[at]], %[right]\n\t"
                 "adds %[lo], %[lo], %[stepLo]\n\t"
                 "adc %[hi], %[hi], %[stepHi]\n\t"
                 "vld4.32 {d24[1], d26[1], d28[1], d30[1]}, [%[at]]\n\t"
                 "add %[at], %[left], %[hi], lsl #2\n\t"
                 "vld4.32 {d17[0], d19[0], d21[0], d23[0]}, [%[at]], %[right]\n\t"
                 "adds %[lo], %[lo], %[stepLo]\n\t"
                 "adc %[hi], %[hi], %[stepHi]\n\t"
                 "vld4.32 {d25[0], d27[0], d29[0], d31[0]}, [%[at]]\n\t"
                 "add %[at], %[left], %[hi], lsl #2\n\t"
                 "vld4.32 {d17[1], d19[1], d21[1], d23[1]}, [%[at]], %[right]\n\t"
                 "adds %[lo], %[lo], %[stepLo]\n\t"
                 "adc %[hi], %[hi], %[stepHi]\n\t"
                 "vld4.32 {d25[1], d27[1], d29[1], d31[1]}, [%[at]]\n\t"
                 "vmul.f32 q8, q8, q0\n\t"
                 "vmul.f32 q12, q12, q0\n\t"
                 "vmla.f32 q8, q9, q1\n\t"
                 "vmla.f32 q12, q13, q1\n\t"
                 "vmla.f32 q8, q10, q2\n\t"
                 "vmla.f32 q12, q14, q2\n\t"
                 "vmla.f32 q8, q11, q3\n\t"
                 "vmla.f32 q12, q15, q3\n\t"
                 "subs %[groups], %[groups], #1\n\t"
                 "vst1.32 {d16-d17}, [%[l]]!\n\t"
                 "vst1.32 {d24-d25}, [%[r]]!\n\t"
                 "bne 1b"
                 : [phase] "+&w"(phase), [lo] "+&r"(lo), [hi] "+&r"(hi), [l] "+&r"(l), [r] "+&r"(r), [groups] "+&r"(groups),
                   [at] "=&r"(at)
                 : [left] "r"(src[0]), [stepLo] "r"(static_cast<std::uint32_t>(increment)),
                   [right] "r"(reinterpret_cast<std::intptr_t>(src[1]) - reinterpret_cast<std::intptr_t>(src[0])),
                   [stepHi] "r"(static_cast<std::uint32_t>(increment >> 32)), [stride] "w"(vshlq_n_u32(delta, 2)),
                   [two] "w"(vdupq_n_f32(2.0f)), [twoHalf] "w"(vdupq_n_f32(2.5f))
                 : "q0", "q1", "q2", "q3", "q8", "q9", "q10", "q11", "q12", "q13", "q14", "q15", "cc", "memory");
}
#endif

template <int Channels, bool Reuse = false>
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
// On ARMv7, keeping this loop out of the interpolator dispatch reduces stack traffic.
APP_HOT APP_NOINLINE
#endif
void hermiteBody(const float* const* src, Fixed pos, Fixed step, float* const* dst, int groups,
                 [[maybe_unused]] HermiteCycle* cache = nullptr) noexcept
{
    const float* s0 = src[0];
    const float* s1 = Channels == 2 ? src[1] : nullptr;
    float* d0 = dst[0];
    float* d1 = Channels == 2 ? dst[1] : nullptr;
    base::simd::FractionRamp fractions(static_cast<std::uint32_t>(pos), static_cast<std::uint32_t>(step));
    // Advance the first tap (one frame before the playhead) directly. The low word is unchanged.
    // Unsigned steps wrap in either direction. Recover signed indices before each load.
    using Phase = std::uint64_t;
    const auto fraction = [](Phase at) { return fractionOf(static_cast<Fixed>(at)); };
    const auto first = [](Phase at) { return static_cast<std::ptrdiff_t>(indexOf(static_cast<Fixed>(at))); };
    const Phase increment = static_cast<Phase>(step);
    Phase p = static_cast<Phase>(pos) - kOne;
    // Walk the two destinations directly. Keeping the group index out of the tap gather
    // frees an ARMv7 register for the Q32 cursor without moving addresses through NEON.
    const float* const end = d0 + groups * 4;
    while (d0 != end)
    {
        const Phase p1 = p + increment, p2 = p1 + increment, p3 = p2 + increment;
        const F32x4 x = fractions.next([&] {
            return F32x4::set(fraction(p), fraction(p1), fraction(p2), fraction(p3));
        });
        const std::ptrdiff_t i[4] = {first(p), first(p1), first(p2), first(p3)};
        if constexpr (Channels == 2)
        {
            APP_PREFETCH_AHEAD(s0 + i[0], 64);
            APP_PREFETCH_AHEAD(s1 + i[0], 64);
        }
        p = p3 + increment;
        const auto w = [&] {
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
            if constexpr (Reuse)
                return cycleWeights(*cache, x);
#endif
            return weightsFor(x);
        }();
        hermiteGroup(s0, i, w.wm1, w.w0, w.w1, w.w2).store(d0);
        if constexpr (Channels == 2)
            hermiteGroup(s1, i, w.wm1, w.w0, w.w1, w.w2).store(d1);
        d0 += 4;
        if constexpr (Channels == 2)
            d1 += 4;
    }
}
} // namespace

void hermiteBlock(const float* const* src, Fixed pos, Fixed step, float* const* dst, int frames,
                  HermiteCycle* cycle) noexcept
{
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    if (cycle == nullptr && frames == 64 && pos >= 0 && step > 0 && step <= 2 * kOne &&
        ((pos | step) & 255) == 0 && base::simd::nearestRounding())
    {
        exactBlock(src, pos, step, dst);
        return;
    }
    if (cycle != nullptr && frames > 0 && frames % 4 == 0)
    {
        const auto increment = static_cast<std::uint32_t>(step);
        if (cycle->increment != increment)
        {
            cycle->increment = increment;
            cycle->period = cycle->next = 0;
            // A tempo ratio rounded to Q32 can drift by half a phase unit
            // per frame. Skip the cache entirely for non-repeating rates.
            for (unsigned n = 4; n <= HermiteCycle::kMaxPeriod; ++n)
            {
                const auto drift = n * increment; // modulo one frame
                if (drift <= n / 2 || 0u - drift <= n / 2)
                {
                    cycle->period = n;
                    break;
                }
            }
        }
        if (cycle->period != 0)
        {
            hermiteBody<2, true>(src, pos, step, dst, frames / 4, cycle);
            return;
        }
    }
#else
    (void) cycle;
#endif
    hermite4(src, 2, pos, step, dst, frames);
}

void hermite4(const float* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept
{
    const int groups = frames / 4;
    if (groups <= 0)
        return scalar::hermite4(src, channels, pos, step, dst, frames);
    const auto body = [&](Fixed at, float* const* to, int count) {
#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA)
        if (channels == 2 && base::simd::nearestRounding())
            return hermiteStereo(src, at, step, to, count);
#endif
        if (channels == 2)
            hermiteBody<2>(src, at, step, to, count);
        else
            hermiteBody<1>(src, at, step, to, count);
    };
    body(pos, dst, groups);
    // End on the last four frames rather than finishing one by one. The frames rendered twice get the same bits
    // from the same positions, and every tap belongs to a frame the caller asked for.
    if (frames % 4 != 0)
    {
        const int last = frames - 4;
        float* tail[2] = {dst[0] + last, channels == 2 ? dst[1] + last : nullptr};
        body(pos + last * step, tail, 1);
    }
}

namespace
{
// hermiteBody's loop for two taps: one cursor, the destinations walked directly, no dispatch around it.
template <int Channels>
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
APP_HOT APP_NOINLINE
#endif
void linearBody(const float* const* src, Fixed pos, Fixed step, float* const* dst, int groups) noexcept
{
    const float* s0 = src[0];
    const float* s1 = Channels == 2 ? src[1] : nullptr;
    float* d0 = dst[0];
    float* d1 = Channels == 2 ? dst[1] : nullptr;
    base::simd::FractionRamp fractions(static_cast<std::uint32_t>(pos), static_cast<std::uint32_t>(step));
    using Phase = std::uint64_t; // wraps in either direction, as in hermiteBody
    const auto fraction = [](Phase at) { return fractionOf(static_cast<Fixed>(at)); };
    const auto index = [](Phase at) { return static_cast<std::ptrdiff_t>(indexOf(static_cast<Fixed>(at))); };
    const Phase increment = static_cast<Phase>(step);
    Phase p = static_cast<Phase>(pos);
    const float* const end = d0 + groups * 4;
    while (d0 != end)
    {
        const Phase p1 = p + increment, p2 = p1 + increment, p3 = p2 + increment;
        const F32x4 x = fractions.next([&] {
            return F32x4::set(fraction(p), fraction(p1), fraction(p2), fraction(p3));
        });
        const std::ptrdiff_t i[4] = {index(p), index(p1), index(p2), index(p3)};
        p = p3 + increment;
        base::simd::linearFrames(s0 + i[0], s0 + i[1], s0 + i[2], s0 + i[3], x).store(d0);
        d0 += 4;
        if constexpr (Channels == 2)
        {
            base::simd::linearFrames(s1 + i[0], s1 + i[1], s1 + i[2], s1 + i[3], x).store(d1);
            d1 += 4;
        }
    }
}
} // namespace

void linear(const float* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept
{
    const int groups = frames / 4;
    if (groups <= 0)
        return scalar::linear(src, channels, pos, step, dst, frames);
    const auto body = [&](Fixed at, float* const* to, int count) {
        if (channels == 2)
            linearBody<2>(src, at, step, to, count);
        else
            linearBody<1>(src, at, step, to, count);
    };
    body(pos, dst, groups);
    if (frames % 4 != 0) // ends on the last four frames, as hermite4 does
    {
        const int last = frames - 4;
        float* tail[2] = {dst[0] + last, channels == 2 ? dst[1] + last : nullptr};
        body(pos + last * step, tail, 1);
    }
}
} // namespace vector

void copy(const float* const* src, int channels, std::int64_t index, int direction, float* const* dst,
          int frames) noexcept
{
    if (frames <= 0)
        return;
    for (int c = 0; c < channels; ++c)
    {
        const float* s = src[c] + index;
        float* d = dst[c];
        if (direction > 0)
        {
            std::memcpy(d, s, static_cast<std::size_t>(frames) * sizeof(float));
            continue;
        }
        int k = 0;
        for (; k + 4 <= frames; k += 4) // [s−k−3 … s−k] reversed: moves only
            base::simd::swapHalves(base::simd::swapPairs(base::simd::F32x4::load(s - k - 3))).store(d + k);
        for (; k < frames; ++k)
            d[k] = s[-k];
    }
}

namespace
{
// Splits [0, frames) into runs whose taps idx + lo … idx + hi all lie in the readable range (the fast kernel) and
// single frames that need the zero-outside reader.
template <typename Fast, typename Slow>
void splitRuns(std::int64_t srcFrames, int pad, int lo, int hi, Fixed pos, Fixed step, int frames, Fast&& fast,
               Slow&& slow) noexcept
{
    const std::int64_t first = -static_cast<std::int64_t>(pad) - lo;   // smallest idx with idx + lo >= −pad
    const std::int64_t last = srcFrames + pad - 1 - hi;                // largest idx with idx + hi < srcFrames + pad
    // The places run one way, so the first and the last tell of all: most often every one is inside.
    const std::int64_t from = indexOf(pos), to = indexOf(pos + step * (frames - 1));
    if (std::min(from, to) >= first && std::max(from, to) <= last)
        return fast(0, pos, frames);
    int k = 0;
    Fixed p = pos;
    while (k < frames)
    {
        int m = 0;
        Fixed q = p;
        while (k + m < frames)
        {
            const std::int64_t i = indexOf(q);
            if (i < first || i > last)
                break;
            ++m;
            q += step;
        }
        if (m > 0)
        {
            fast(k, p, m);
            k += m;
            p = q;
        }
        else
        {
            slow(k, p);
            ++k;
            p += step;
        }
    }
}

inline float tapAt(const float* s, std::int64_t i, std::int64_t srcFrames, int pad) noexcept
{
    return i >= -pad && i < srcFrames + pad ? s[i] : 0.0f;
}
} // namespace

void hermite4Checked(const float* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos, Fixed step,
                     float* const* dst, int frames) noexcept
{
    splitRuns(
        srcFrames, pad, -1, 2, pos, step, frames,
        [&](int k, Fixed p, int m) {
            float* d[2] = {dst[0] + k, channels == 2 ? dst[1] + k : nullptr};
            hermite4(src, channels, p, step, d, m);
        },
        [&](int k, Fixed p) {
            const std::int64_t i = indexOf(p);
            const HermiteWeights w = hermiteWeights(fractionOf(p));
            for (int c = 0; c < channels; ++c)
                dst[c][k] = tapAt(src[c], i - 1, srcFrames, pad) * w.wm1 + tapAt(src[c], i, srcFrames, pad) * w.w0
                    + tapAt(src[c], i + 1, srcFrames, pad) * w.w1 + tapAt(src[c], i + 2, srcFrames, pad) * w.w2;
        });
}

void linearChecked(const float* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos, Fixed step,
                   float* const* dst, int frames) noexcept
{
    splitRuns(
        srcFrames, pad, 0, 1, pos, step, frames,
        [&](int k, Fixed p, int m) {
            float* d[2] = {dst[0] + k, channels == 2 ? dst[1] + k : nullptr};
            vector::linear(src, channels, p, step, d, m);
        },
        [&](int k, Fixed p) {
            const std::int64_t i = indexOf(p);
            const float x = fractionOf(p);
            for (int c = 0; c < channels; ++c)
            {
                const float a = tapAt(src[c], i, srcFrames, pad), b = tapAt(src[c], i + 1, srcFrames, pad);
                dst[c][k] = a + x * (b - a);
            }
        });
}
namespace
{
// Windowed-sinc tables, one per cutoff band, built once at start-up (static initialisation on the main thread, long
// before the audio thread runs; 472 KiB including the deck bands). Band b serves |rate| <= kBandRate[b] with cutoff
// 0.92 / kBandRate[b] of Nyquist; faster rates use the last band.
constexpr int kSincPhases = 256;
constexpr int kSincBands = 5;
constexpr double kBandRate[kSincBands] = {1.0, 1.4142135623730951, 2.0, 2.8284271247461903, 4.0};

// Extra deck cutoffs between normal and double speed. A small nudge must not
// switch straight from the full band to the next half-octave. Keep the same
// 16-tap stereo inner loop, interpolating 64 phases in these narrower bands.
constexpr int kDeckBands = 40, kDeckBits = 6;
// Store the slope beside its phase. This saves four vector subtractions for
// every fractional stereo frame. The ARMv7 reader loads all 32 floats in order.
struct alignas(64) SincPhase
{
    float taps[kSincTaps], delta[kSincTaps];
};
static_assert(offsetof(SincPhase, delta) == sizeof(float) * kSincTaps);
struct SincTables
{
    SincPhase coef[kSincBands][kSincPhases];
    SincPhase deck[kDeckBands - 1][1 << kDeckBits];

    static double besselI0(double x) noexcept
    {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 40; ++k)
        {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;
        }
        return sum;
    }

    SincTables() noexcept
    {
        constexpr double beta = 7.0, half = kSincTaps / 2.0, pi = 3.14159265358979323846;
        constexpr int before = kSincTaps / 2 - 1; // tap j reads frame j - before
        // The window is the same in every band. It is even: phase 256 - p has the values of phase p, last one first.
        double window[kSincPhases + 1][kSincTaps];
        const double i0beta = besselI0(beta);
        for (int ph = 0; ph <= kSincPhases / 2; ++ph)
            for (int j = 0; j < kSincTaps; ++j)
            {
                const double r = (static_cast<double>(j - before) - static_cast<double>(ph) / kSincPhases) / half;
                const double w = r * r < 1.0 ? besselI0(beta * std::sqrt(1.0 - r * r)) / i0beta : 0.0;
                window[ph][j] = window[kSincPhases - ph][kSincTaps - 1 - j] = w;
            }
        const auto fill = [&](auto& table, double fc) {
            const int phases = static_cast<int>(std::size(table));
            double tapSin[kSincTaps], tapCos[kSincTaps];
            for (int j = 0; j < kSincTaps; ++j)
            {
                tapSin[j] = std::sin(pi * fc * (j - before));
                tapCos[j] = std::cos(pi * fc * (j - before));
            }
            const int stride = kSincPhases / phases;
            static_assert(kSincPhases % (1 << kDeckBits) == 0);
            for (int ph = 0; ph <= phases; ++ph)
            {
                const double x = static_cast<double>(ph) / phases;
                const double phaseSin = std::sin(pi * fc * x), phaseCos = std::cos(pi * fc * x);
                double h[kSincTaps], sum = 0.0;
                for (int j = 0; j < kSincTaps; ++j)
                {
                    const double u = fc * (static_cast<double>(j - before) - x);
                    const double sinc =
                        std::fabs(u) < 1e-12 ? 1.0 : (tapSin[j] * phaseCos - tapCos[j] * phaseSin) / (pi * u);
                    h[j] = fc * sinc * window[ph * stride][j];
                    sum += h[j];
                }
                for (int j = 0; j < kSincTaps; ++j)
                {
                    // Round both endpoints to float before subtracting, just as in the reader.
                    const float tap = static_cast<float>(h[j] / sum);
                    if (ph > 0)
                        table[ph - 1].delta[j] = tap - table[ph - 1].taps[j];
                    if (ph < phases)
                        table[ph].taps[j] = tap;
                }
            }
        };
        for (int b = 0; b < kSincBands; ++b)
            fill(coef[b], 0.92 / kBandRate[b]);
        for (int b = 1; b < kDeckBands; ++b)
            fill(deck[b - 1], 0.92 - 0.46 * b / kDeckBands);
    }
};
const SincTables gSinc;

int sincBand(Fixed step) noexcept
{
    const double rate = std::fabs(fromFixed(step));
    for (int b = 0; b < kSincBands; ++b)
        if (rate <= kBandRate[b] * 1.000001)
            return b;
    return kSincBands - 1;
}

// Interpolate the 16 phase weights once per output frame (shared across stereo channels) and dot with base::simd so
// scalar, SSE2 and NEON — as well as the fast and edge-checked paths — agree bit for bit.
constexpr int kSincQuads = kSincTaps / 4;
static_assert(kSincQuads == 4 && kSincQuads * 4 == kSincTaps);

APP_ALWAYS_INLINE void sincWeights(const SincPhase& phase, base::simd::F32x4 f,
                                   base::simd::F32x4 (&w)[kSincQuads]) noexcept
{
    using base::simd::F32x4;
    for (int q = 0; q < kSincQuads; ++q)
    {
        const F32x4 a = F32x4::load(phase.taps + 4 * q);
        const F32x4 delta = F32x4::load(phase.delta + 4 * q);
        w[q] = vector::accumulateTap(a, delta, f);
    }
}

APP_ALWAYS_INLINE base::simd::F32x4 sincSums(const float* t, const base::simd::F32x4 (&w)[kSincQuads]) noexcept
{
    using base::simd::F32x4;
    const F32x4 s0 = vector::accumulateTap(F32x4::load(t) * w[0], F32x4::load(t + 4), w[1]);
    const F32x4 s1 = vector::accumulateTap(F32x4::load(t + 8) * w[2], F32x4::load(t + 12), w[3]);
    return s0 + s1;
}

// Between two of the 256 phases (the top 8 bits of a place's fraction): its other 24 bits over 2^24, exact in a float.
APP_ALWAYS_INLINE base::simd::F32x4 sincFraction(std::uint32_t low) noexcept
{
#if APP_SIMD_NEON
    return {vcvtq_n_f32_u32(vdupq_n_u32(low << 8), 32)};
#else
    return base::simd::F32x4::splat(static_cast<float>(low & 0xFFFFFFu) * (1.0f / 16777216.0f));
#endif
}

#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA)
// sincWeights() for a place `fraction` / 2^32 of the way from a phase to the next, then sincSums() and storeSum() for
// both channels, in the fewest steps ARMv7 has for it: one load takes eight values. (GCC loads four, and keeps sums that
// it must have in order in memory.) VMLA rounds twice, see accumulateTap(). Volatile: it writes to memory, and GCC would
// drop it where nothing uses the pointers after it.
// Exact selects a single row at assembly time. The stereo dot products are the same in both loops.
template <bool Exact>
APP_ALWAYS_INLINE void sincFrame(const SincPhase& phase, std::uint32_t fraction, const float* left, const float* right,
                                 float*& l, float*& r) noexcept
{
    const SincPhase* row = &phase;
    asm volatile("vld1.32 {d0-d3}, [%[c]]!\n\t"
        ".if %c[exact]\n\t"
        "vld1.32 {d4-d7}, [%[c]]\n\t"
        ".else\n\t"
        "vdup.32 q15, %[f]\n\t"
        "vld1.32 {d4-d7}, [%[c]]!\n\t"
        "vcvt.f32.u32 q15, q15, #32\n\t"
        "vld1.32 {d16-d19}, [%[c]]!\n\t"
        "vld1.32 {d20-d23}, [%[c]]\n\t"
        "vmla.f32 q0, q8, q15\n\t"
        "vmla.f32 q2, q10, q15\n\t"
        "vmla.f32 q1, q9, q15\n\t"
        ".endif\n\t"
        "vld1.32 {d16-d19}, [%[a]]!\n\t"
        ".if !%c[exact]\n\t"
        "vmla.f32 q3, q11, q15\n\t"
        ".endif\n\t"
        "vld1.32 {d20-d23}, [%[a]]\n\t"
        "vmul.f32 q8, q8, q0\n\t"
        "vld1.32 {d24-d27}, [%[b]]!\n\t"
        "vmul.f32 q10, q10, q2\n\t"
        "vld1.32 {d28-d31}, [%[b]]\n\t"
        "vmul.f32 q12, q12, q0\n\t"
        "vmla.f32 q8, q9, q1\n\t"
        "vmul.f32 q14, q14, q2\n\t"
        "vmla.f32 q10, q11, q3\n\t"
        "vmla.f32 q12, q13, q1\n\t"
        "vmla.f32 q14, q15, q3\n\t"
        "vadd.f32 q8, q8, q10\n\t"
        "vadd.f32 q12, q12, q14\n\t"
        "vpadd.f32 d16, d16, d17\n\t"
        "vpadd.f32 d24, d24, d25\n\t"
        "vpadd.f32 d16, d16, d24\n\t"
        "vst1.32 {d16[0]}, [%[l]]!\n\t"
        "vst1.32 {d16[1]}, [%[r]]!"
        : [c] "+&r"(row), [a] "+&r"(left), [b] "+&r"(right), [l] "+&r"(l), [r] "+&r"(r)
        : [f] "r"(Exact ? 0 : fraction), [exact] "i"(Exact)
        : "q0", "q1", "q2", "q3", "q8", "q9", "q10", "q11", "q12", "q13", "q14", "q15", "memory");
}
#else
template <bool Exact>
APP_ALWAYS_INLINE void sincFrame(const SincPhase& phase, std::uint32_t fraction, const float* left, const float* right,
                                 float*& l, float*& r) noexcept
{
    base::simd::F32x4 w[kSincQuads];
    if constexpr (Exact)
        for (int q = 0; q < kSincQuads; ++q)
            w[q] = base::simd::F32x4::load(phase.taps + 4 * q);
    else
        sincWeights(phase, sincFraction(fraction >> 8), w);
#if APP_SIMD_NEON_64
    // Add adjacent pairs in each channel, then finish both sums in the same vector.
    // This preserves the two rounding steps in storeSum.
    const auto halves = vpaddq_f32(sincSums(left, w).v, sincSums(right, w).v);
    const auto lr = vpadd_f32(vget_low_f32(halves), vget_high_f32(halves));
    vst1_lane_f32(l++, lr, 0);
    vst1_lane_f32(r++, lr, 1);
#else
    base::simd::storeSum(l++, sincSums(left, w));
    base::simd::storeSum(r++, sincSums(right, w));
#endif
}
#endif

APP_ALWAYS_INLINE Fixed advanceSinc(Fixed pos, Fixed step) noexcept
{
#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA)
    // Keep the Q32.32 cursor in one register pair across successive frames.
    // GCC otherwise spills live pointers or copies the cursor between iterations.
    asm("adds %Q0, %Q0, %Q1\n\tadc %R0, %R0, %R1" : "+&r"(pos) : "r"(step) : "cc");
    return pos;
#else
    return pos + step;
#endif
}

// The checked reader and the deck both provide positive runs divisible by Group.
template <bool Exact, int Group, int Bits = 8>
APP_ALWAYS_INLINE void sincFixed(const SincPhase* table, const float* left, const float* right, Fixed pos,
                                Fixed step, float* l, float* r, int frames) noexcept
{
    // Fold the float stride into each ARMv7 address. Sharing a separate shift costs an instruction
    // per frame at fixed rates. Keep the compiler's register allocation for the bending cursor.
    const auto taps = [](const float* base, std::ptrdiff_t at) {
#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA)
        const float* p;
        asm("add %0, %1, %2, lsl #2" : "=r"(p) : "r"(base), "r"(at));
        return p;
#else
        return base + at;
#endif
    };
    const float* const end = l + frames;
    do
    {
        for (int i = 0; i < Group; ++i)
        {
            const auto low = static_cast<std::uint32_t>(pos);
            const auto at = static_cast<std::ptrdiff_t>(indexOf(pos));
            sincFrame<Exact>(table[low >> (32 - Bits)], low << Bits, taps(left, at), taps(right, at), l, r);
            pos = advanceSinc(pos, step);
        }
    } while (l != end);
}

// Two channels with every tap readable, apart from its callers: on ARMv7 their other variables would take the
// registers of its places and pointers. The step grows by `bend` a frame.
template <bool Bends, int Bits = 8>
APP_HOT APP_NOINLINE void sincStereo(const SincPhase* table, const float* left, const float* right, Fixed pos,
                                     Fixed step, [[maybe_unused]] Fixed bend, float* l, float* r, int frames) noexcept
{
    constexpr int before = kSincTaps / 2 - 1;
    // After a tempo glide or a loop wrap the position can still be fractional
    // at normal speed. Every frame then uses exactly the same 16 weights.
    if constexpr (! Bends)
    {
        if (step == kOne || step == -kOne)
        {
            const auto low = static_cast<std::uint32_t>(pos);
            base::simd::F32x4 w[kSincQuads];
            sincWeights(table[low >> (32 - Bits)], sincFraction((low << Bits) >> 8), w);
            auto at = static_cast<std::ptrdiff_t>(indexOf(pos)) - before;
            const int stride = step > 0 ? 1 : -1;
            for (int i = 0; i < frames; ++i, at += stride)
            {
                base::simd::storeSum(l + i, sincSums(left + at, w));
                base::simd::storeSum(r + i, sincSums(right + at, w));
            }
            return;
        }
    }
    // Offset the fixed-point position, keeping the base pointers inside the source.
    pos -= before * kOne;
    if constexpr (! Bends)
    {
        // Skip interpolation if both the initial position and the step fall exactly on rows.
        if ((static_cast<std::uint32_t>(pos | step) << Bits) == 0)
            return sincFixed<true, 1, Bits>(table, left, right, pos, step, l, r, frames);
#if APP_SIMD_NEON_64 || (APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA))
        // Most blocks have 64 frames. Group four cursor advances per loop branch.
        // An odd or split run uses the one-frame loop without any extra reads.
        if ((frames & 3) == 0)
            return sincFixed<false, 4, Bits>(table, left, right, pos, step, l, r, frames);
#endif
        return sincFixed<false, 1, Bits>(table, left, right, pos, step, l, r, frames);
    }
    const float* const end = l + frames;
    const auto one = [&] {
        const auto low = static_cast<std::uint32_t>(pos);
        const auto at = static_cast<std::ptrdiff_t>(indexOf(pos));
        sincFrame<false>(table[low >> (32 - Bits)], low << Bits, left + at, right + at, l, r);
        pos += step;
        step += bend;
    };
#if APP_SIMD_NEON_64
    // Group the changing steps too. Split pieces can still use the one-frame loop.
    if ((frames & 3) == 0)
    {
        while (l != end)
            for (int i = 0; i < 4; ++i)
                one();
        return;
    }
#endif
    while (l != end)
        one();
}
} // namespace

void sinc16Checked(const float* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos, Fixed step,
                   float* const* dst, int frames) noexcept
{
    if (channels <= 0 || frames <= 0)
        return;
    const auto& table = gSinc.coef[sincBand(step)];
    constexpr int lo = -(kSincTaps / 2 - 1), hi = kSincTaps / 2;
    const auto weightsAt = [&](Fixed p, base::simd::F32x4 (&w)[kSincQuads]) noexcept {
        const auto low = static_cast<std::uint32_t>(p);
        sincWeights(table[low >> 24], sincFraction(low), w);
    };
    splitRuns(
        srcFrames, pad, lo, hi, pos, step, frames,
        [&](int k, Fixed p, int m) {
            if (channels == 2)
                return sincStereo<false>(table, src[0], src[1], p, step, 0, dst[0] + k, dst[1] + k, m);
            for (int i = 0; i < m; ++i, p += step)
            {
                base::simd::F32x4 w[kSincQuads];
                weightsAt(p, w);
                const auto at = static_cast<std::ptrdiff_t>(indexOf(p)) + lo;
                for (int c = 0; c < channels; ++c)
                    base::simd::storeSum(&dst[c][k + i], sincSums(src[c] + at, w));
            }
        },
        [&](int k, Fixed p) {
            base::simd::F32x4 w[kSincQuads];
            weightsAt(p, w);
            const std::int64_t baseIdx = indexOf(p) + lo;
            for (int c = 0; c < channels; ++c)
            {
                alignas(16) float t[kSincTaps];
                for (int j = 0; j < kSincTaps; ++j)
                    t[j] = tapAt(src[c], baseIdx + j, srcFrames, pad);
                base::simd::storeSum(&dst[c][k], sincSums(t, w));
            }
        });
}

void sinc16Stereo(const float* left, const float* right, Fixed pos, Fixed step, float* l, float* r, int frames) noexcept
{
    if (frames > 0)
        sincStereo<false>(gSinc.coef[sincBand(step)], left, right, pos, step, 0, l, r, frames);
}

void sinc16Glide(const float* const* src, double rate, Fixed pos, Fixed step, Fixed bend, float* const* dst,
                 int frames) noexcept
{
    sincStereo<true>(gSinc.coef[sincBand(toFixed(rate))], src[0], src[1], pos, step, bend, dst[0], dst[1], frames);
}

void sinc16Deck(const float* left, const float* right, double rate, Fixed pos, Fixed step, Fixed bend,
                float* l, float* r, int frames) noexcept
{
    // Reach the half-band cutoff by the original half-octave boundary.
    // This leaves room for the roll-off of the scratch half-band filters.
    if (frames <= 0)
        return;
    constexpr double bandsPerRate = kDeckBands / (kBandRate[1] - 1.0);
    const int band = static_cast<int>((rate - 1.0) * bandsPerRate + 0.5);
    if (band > 0 && band < kDeckBands)
    {
        const auto& table = gSinc.deck[band - 1];
        if (bend == 0)
            return sincStereo<false, kDeckBits>(table, left, right, pos, step, 0, l, r, frames);
        return sincStereo<true, kDeckBits>(table, left, right, pos, step, bend, l, r, frames);
    }
    const int coarse = band <= 0 ? 0 : std::max(2, sincBand(toFixed(rate)));
    const auto& table = gSinc.coef[coarse];
    if (bend == 0)
        return sincStereo<false>(table, left, right, pos, step, 0, l, r, frames);
    return sincStereo<true>(table, left, right, pos, step, bend, l, r, frames);
}

int halve(float* x, int frames) noexcept
{
    using base::simd::earlier;
    using base::simd::F32x4;
    // 15 taps, every other one is 0: half the middle one, and pairs 1, 3, 5 and 7 away from it (Kaiser, β = 4.5).
    constexpr float kPairs[4] = {0.309312382f, -0.079788483f, 0.027225448f, -0.006749347f};
    const F32x4 half = F32x4::splat(0.5f), p0 = F32x4::splat(kPairs[0]), p1 = F32x4::splat(kPairs[1]);
    const F32x4 p2 = F32x4::splat(kPairs[2]), p3 = F32x4::splat(kPairs[3]);
    const int count = std::max(0, (frames - 2 * kHalveDelay + 1) / 2);
    const float* from = x;
    F32x4 e0, e1, e2, o0, o1, o2;
    const auto load = [&](F32x4& even, F32x4& odd) {
        base::simd::loadPairs(from, even, odd);
        from += 8;
    };
    // Four of them, with the eight frames before these and those before them.
    const auto four = [&](float* to, F32x4 a0, F32x4 a1, F32x4& a2, F32x4 b0, F32x4 b1, F32x4& b2) {
        using vector::accumulateTap;
        load(a2, b2);
        const F32x4 first = earlier<1>(a0, a1) + a1;
        const F32x4 second = earlier<2>(a0, a1) + earlier<3>(a1, a2);
        const F32x4 third = earlier<3>(a0, a1) + earlier<2>(a1, a2);
        const F32x4 fourth = a0 + earlier<1>(a1, a2);
        const F32x4 inner = accumulateTap(earlier<1>(b0, b1) * half, first, p0);
        accumulateTap(inner + accumulateTap(second * p1, third, p2), fourth, p3).store(to);
    };
    load(e0, o0);
    load(e1, o1);
    int k = 0;
    for (; k + 8 < count; k += 12) // three at a time: they come round to the same registers
    {
        four(x + k, e0, e1, e2, o0, o1, o2);
        four(x + k + 4, e1, e2, e0, o1, o2, o0);
        four(x + k + 8, e2, e0, e1, o2, o0, o1);
    }
    if (k < count)
    {
        four(x + k, e0, e1, e2, o0, o1, o2);
        if (k + 4 < count)
            four(x + k + 4, e1, e2, e0, o1, o2, o0);
    }
    return count;
}
} // namespace engine::voice::kernels
