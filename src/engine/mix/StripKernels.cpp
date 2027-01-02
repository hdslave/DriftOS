#include "engine/mix/StripKernels.h"

#include "base/Compiler.h"
#include "base/Limits.h"
#include "base/simd/Interpolation.h"
#include "base/simd/Peak.h"
#include "base/simd/Stream.h"

#include <algorithm>
#include <bit>
#include <initializer_list>

namespace engine::mix::kernels
{
namespace
{
using base::simd::F32x4;

struct MeterAcc
{
    base::simd::Peak pl, pr;
    F32x4 sl = F32x4::zero(), sr = F32x4::zero();
    void add(F32x4 xl, F32x4 xr, bool sumSquares) noexcept
    {
        pl.add(xl);
        pr.add(xr);
        if (sumSquares)
        {
            sl = sl + xl * xl;
            sr = sr + xr * xr;
        }
    }
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    StereoMeter result(bool sumSquares = true) const noexcept
    {
        StereoMeter out;
        base::simd::Peak::stereo(pl, pr, out.peakL, out.peakR);
        if (sumSquares)
        {
            out.sumL = horizontalSum(sl);
            out.sumR = horizontalSum(sr);
        }
        return out;
    }
#else
    StereoMeter result() const noexcept
    {
        return {pl.result(), pr.result(), horizontalSum(sl), horizontalSum(sr)};
    }
#endif
};

template <bool kRamp, bool kMute, bool kSend, bool kMain, bool kTap = false>
StereoMeter stripT(const StripArgs& args, int n) noexcept
{
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    // ARMv7 GCC otherwise reloads the pointers and flags after every four samples.
    const StripArgs a = args;
#else
    const StripArgs& a = args;
#endif
    MeterAcc m;
    F32x4 cpl {}, cpr {}, cs {}, cf {};
    if constexpr (! kRamp)
    {
        cpl = F32x4::splat(a.gains[PanL]);
        cpr = F32x4::splat(a.gains[PanR]);
        cs = F32x4::splat(a.gains[Send]);
        cf = F32x4::splat(a.gains[Fader]);
    }
    for (int i = 0; i < n; i += 4)
    {
        F32x4 pl = cpl, pr = cpr, gs = cs, gf = cf;
        if constexpr (kRamp)
        {
            pl = F32x4::load(a.gains + PanL * n + i);
            pr = F32x4::load(a.gains + PanR * n + i);
            gs = F32x4::load(a.gains + Send * n + i);
            gf = F32x4::load(a.gains + Fader * n + i);
        }
        F32x4 xl = F32x4::load(a.l + i) * pl;
        F32x4 xr = F32x4::load(a.r + i) * pr;
        if constexpr (kMute)
        {
            const auto mg = F32x4::load(a.mute + i);
            xl = xl * mg;
            xr = xr * mg;
        }
        const auto preL = xl, preR = xr;
        xl = xl * gf;
        xr = xr * gf;
        if constexpr (kSend)
        {
            const auto sendL = a.sendPostFader ? xl : preL;
            const auto sendR = a.sendPostFader ? xr : preR;
            if constexpr (kTap)
            {
                (sendL * gs).store(a.sendL + i);
                (sendR * gs).store(a.sendR + i);
            }
            else
            {
                (F32x4::load(a.sendL + i) + sendL * gs).store(a.sendL + i);
                (F32x4::load(a.sendR + i) + sendR * gs).store(a.sendR + i);
            }
        }
        xl.store(a.l + i);
        xr.store(a.r + i);
        if constexpr (kMain)
        {
            (F32x4::load(a.mainL + i) + xl).store(a.mainL + i);
            (F32x4::load(a.mainR + i) + xr).store(a.mainR + i);
        }
        m.add(xl, xr, a.sumSquares);
    }
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    return m.result(a.sumSquares);
#else
    return m.result();
#endif
}

template <bool kMain, bool kTap = false> StereoMeter stripMain(const StripArgs& a, int n) noexcept
{
    const bool send = a.sendL != nullptr;
    const bool mute = a.mute != nullptr;
    if (a.rampGains)
    {
        if (mute)
            return send ? stripT<true, true, true, kMain, kTap>(a, n) : stripT<true, true, false, kMain>(a, n);
        return send ? stripT<true, false, true, kMain, kTap>(a, n) : stripT<true, false, false, kMain>(a, n);
    }
    if (mute)
        return send ? stripT<false, true, true, kMain, kTap>(a, n) : stripT<false, true, false, kMain>(a, n);
    return send ? stripT<false, false, true, kMain, kTap>(a, n) : stripT<false, false, false, kMain>(a, n);
}
} // namespace

StereoMeter strip(const StripArgs& a, int n) noexcept
{
    return a.mainL != nullptr ? stripMain<true>(a, n) : stripMain<false>(a, n);
}

StereoMeter stripTrack(const StripArgs& a, int n) noexcept
{
    return stripMain<false, true>(a, n);
}

StereoMeter unity(const float* l, const float* r, float* mainL, float* mainR, int n) noexcept
{
    MeterAcc m;
    for (int i = 0; i < n; i += 4)
    {
        const auto xl = F32x4::load(l + i), xr = F32x4::load(r + i);
        (F32x4::load(mainL + i) + xl).store(mainL + i);
        (F32x4::load(mainR + i) + xr).store(mainR + i);
        m.add(xl, xr, true);
    }
    return m.result();
}

namespace
{
bool wholeBlock(const Ramp4& s, int n) noexcept
{
    // Fast path (the usual block of a ramp): every lane either idle (start = end = 0, step 0, cur = target) or ramping
    // through the whole block (start 0, end > n): the four ramps advance in one vector, one add per frame.
    bool whole = (n & 3) == 0;
    for (int k = 0; k < kLanes; ++k)
        whole = whole && s.start[k] == 0 &&
                ((s.end[k] == 0 && s.step[k] == 0.0f && s.cur[k] == s.target[k]) || s.end[k] > n);
    return whole;
}
} // namespace

void rampAdvance(const Ramp4& s, float* accOut, int n) noexcept
{
    // Match rampFill's vector or scalar adds, including rounding, without transposing or storing unused gains.
    if (wholeBlock(s, n))
    {
        F32x4 acc = F32x4::load(s.cur);
        const F32x4 step = F32x4::load(s.step);
        for (int i = 0; i < n; ++i)
            acc = acc + step;
        acc.store(accOut);
        return;
    }
    for (int k = 0; k < kLanes; ++k)
    {
        const int end = std::clamp(s.end[k], 0, n);
        float acc = s.cur[k];
        for (int i = std::clamp(s.start[k], 0, end); i < end; ++i)
            acc = acc + s.step[k];
        accOut[k] = acc;
    }
}

void rampFill(const Ramp4& s, float* out, float* accOut, int n) noexcept
{
    if (wholeBlock(s, n))
    {
        F32x4 acc = F32x4::load(s.cur);
        const F32x4 step = F32x4::load(s.step);
        for (int i = 0; i < n; i += 4)
        {
            F32x4 f0 = acc; // frame i: one value per lane
            acc = acc + step;
            F32x4 f1 = acc;
            acc = acc + step;
            F32x4 f2 = acc;
            acc = acc + step;
            F32x4 f3 = acc;
            acc = acc + step;
            base::simd::transposeFrames(f0, f1, f2, f3); // → lane k over frames i … i + 3
            f0.store(out + PanL * n + i);
            f1.store(out + PanR * n + i);
            f2.store(out + Send * n + i);
            f3.store(out + Fader * n + i);
        }
        acc.store(accOut);
        return;
    }
    for (int k = 0; k < kLanes; ++k)
    {
        // Only the moving part needs sequential adds. Hold the initial value before it and use the
        // exact target afterwards, keeping the running value separate for finishBlock().
        const int end = std::clamp(s.end[k], 0, n);
        const int start = std::clamp(s.start[k], 0, end);
        float* lane = out + k * n;
        float acc = s.cur[k];
        // Keep the increment in a register across the stores to this lane.
        const float step = s.step[k];
        std::fill_n(lane, start, acc);
        for (int i = start; i < end; ++i)
        {
            lane[i] = acc;
            acc = acc + step;
        }
        std::fill(lane + end, lane + n, s.target[k]);
        accOut[k] = acc;
    }
}

StereoMeter meter(const float* l, const float* r, int n, bool sumSquares) noexcept
{
    MeterAcc m;
    for (int i = 0; i < n; i += 4)
        m.add(F32x4::load(l + i), F32x4::load(r + i), sumSquares);
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    return m.result(sumSquares);
#else
    return m.result();
#endif
}

namespace
{
constexpr auto kShiftedInfinity = 0xff000000u; // float infinity with the sign shifted out

// Keep the repair loop and its fallback meter out of the steady-state scan.
// Otherwise ARMv7 saves the address of every group for the unlikely second pass.
APP_COLD APP_NOINLINE unsigned repairInvalid(float* left, float* right, StereoMeter* peaks, std::uint32_t limit) noexcept
{
    unsigned count = 0;
    for (auto* channel : {left, right})
        for (int i = 0; i < base::kBlockFrames; ++i)
            if ((std::bit_cast<std::uint32_t>(channel[i]) << 1) >= limit)
            {
                channel[i] = 0.0f;
                ++count;
            }
    if (peaks != nullptr)
        *peaks = meter(left, right, base::kBlockFrames, false);
    return count;
}

unsigned guardBlock(float* left, float* right, StereoMeter* peaks, std::uint32_t limit) noexcept
{
    // Removing the sign orders IEEE-754 magnitudes as unsigned integers. This reduces to
    // vector shifts and maxima, with one test per stereo block and no writes on healthy input.
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    // Each load of eight feeds two independent peak reductions on Cortex-A9.
    static_assert(base::kBlockFrames % 8 == 0);
    const auto peak = [](const float* src) {
        const auto initial = base::simd::loadNext(src).v;
        auto first = vshlq_n_u32(vreinterpretq_u32_f32(initial.val[0]), 1);
        auto second = vshlq_n_u32(vreinterpretq_u32_f32(initial.val[1]), 1);
        for (int i = 8; i < base::kBlockFrames; i += 8)
        {
            const auto x = base::simd::loadNext(src).v;
            first = vmaxq_u32(first, vshlq_n_u32(vreinterpretq_u32_f32(x.val[0]), 1));
            second = vmaxq_u32(second, vshlq_n_u32(vreinterpretq_u32_f32(x.val[1]), 1));
        }
        const auto bits = vmaxq_u32(first, second);
        return vmax_u32(vget_low_u32(bits), vget_high_u32(bits));
    };
    const auto lr = vpmax_u32(peak(left), peak(right));
    const auto largest = vget_lane_u32(vpmax_u32(lr, lr), 0);
#else
    std::uint32_t largestL = 0, largestR = 0;
    for (int i = 0; i < base::kBlockFrames; ++i)
    {
        largestL = std::max(largestL, std::bit_cast<std::uint32_t>(left[i]) << 1);
        largestR = std::max(largestR, std::bit_cast<std::uint32_t>(right[i]) << 1);
    }
    const auto largest = std::max(largestL, largestR);
#endif
    if (largest < limit)
    {
        if (peaks != nullptr)
        {
            // Use the meter's floating maximum for the platform's subnormal handling.
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
            // The two magnitudes are already paired. Keep the shift and maximum in NEON.
            const auto pair = vreinterpret_f32_u32(vshr_n_u32(lr, 1));
            const auto values = vmax_f32(pair, vdup_n_f32(0.0f));
            *peaks = {vget_lane_f32(values, 0), vget_lane_f32(values, 1)};
#else
            const auto pair = F32x4::set(std::bit_cast<float>(largestL >> 1), std::bit_cast<float>(largestR >> 1),
                                         0.0f, 0.0f);
            float values[4];
            max(pair, F32x4::zero()).store(values);
            *peaks = {values[0], values[1]};
#endif
        }
        return 0;
    }
    return repairInvalid(left, right, peaks, limit);
}
} // namespace

unsigned clearNonFinite(float* left, float* right, StereoMeter* peaks) noexcept
{
    return guardBlock(left, right, peaks, kShiftedInfinity);
}

unsigned guardStrip(float* left, float* right, StereoMeter* peaks) noexcept
{
    // Even finite insert output near FLT_MAX can poison a filter indefinitely. At 2^60,
    // 64 squared samples sum to 2^126, below the float limit. This leaves normal boosts untouched.
    constexpr auto limit = std::bit_cast<std::uint32_t>(0x1p60f) << 1;
    return guardBlock(left, right, peaks, limit);
}
} // namespace engine::mix::kernels
