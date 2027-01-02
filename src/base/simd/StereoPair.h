// Four consecutive planar frames in L/R lanes for recursive stereo filters.
// Load both channels before storing either output. Each step sees its predecessor's state.
#pragma once

#include "base/simd/F32x2.h"

namespace base::simd
{
// A changing filter selects its coefficient lane by the index within this group.
template <class Step>
APP_ALWAYS_INLINE void processStereoFour(float* l, float* r, Step step) noexcept
{
#if APP_SIMD_NEON
    const auto in = vzipq_f32(vld1q_f32(l), vld1q_f32(r));
    const auto a = step.template operator()<0>(F32x2 {vget_low_f32(in.val[0])});
    const auto b = step.template operator()<1>(F32x2 {vget_high_f32(in.val[0])});
    const auto c = step.template operator()<2>(F32x2 {vget_low_f32(in.val[1])});
    const auto d = step.template operator()<3>(F32x2 {vget_high_f32(in.val[1])});
    const auto out = vuzpq_f32(join(a, b).v, join(c, d).v);
    vst1q_f32(l, out.val[0]);
    vst1q_f32(r, out.val[1]);
#else
    const auto a = step.template operator()<0>(F32x2::set(l[0], r[0]));
    const auto b = step.template operator()<1>(F32x2::set(l[1], r[1]));
    const auto c = step.template operator()<2>(F32x2::set(l[2], r[2]));
    const auto d = step.template operator()<3>(F32x2::set(l[3], r[3]));
    F32x4::set(a.lo(), b.lo(), c.lo(), d.lo()).store(l);
    F32x4::set(a.hi(), b.hi(), c.hi(), d.hi()).store(r);
#endif
}

template <class Step>
APP_ALWAYS_INLINE void processStereoPairs(float* l, float* r, int n, Step step) noexcept
{
    int i = 0;
#if APP_SIMD_NEON
    for (; i < (n & ~3); i += 4)
    {
        const auto in = vzipq_f32(vld1q_f32(l + i), vld1q_f32(r + i));
        const auto a = step(F32x2{vget_low_f32(in.val[0])});
        const auto b = step(F32x2{vget_high_f32(in.val[0])});
        const auto c = step(F32x2{vget_low_f32(in.val[1])});
        const auto d = step(F32x2{vget_high_f32(in.val[1])});
        const auto out = vuzpq_f32(join(a, b).v, join(c, d).v);
        vst1q_f32(l + i, out.val[0]);
        vst1q_f32(r + i, out.val[1]);
    }
#endif
    for (; i < n; ++i)
    {
        const auto y = step(F32x2::set(l[i], r[i]));
        l[i] = y.lo();
        r[i] = y.hi();
    }
}
} // namespace base::simd
