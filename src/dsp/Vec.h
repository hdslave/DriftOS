// Vector kernels of the effects framework (DSP kit, ported from v1 engine/fx/dsp/Vec): copy, gain, per-sample gain,
// add and the non-fused dry/wet mix out = f32(f32(x·d) + f32(c·w)) (FX-030). One source over base::simd::F32x4 (the
// v1 scalar reference and its NEON copy gave the same bits; this gives them on every architecture). Any n >= 0
// (4-wide body + scalar tail); pointers need no alignment; in place where documented.
#pragma once

#include "base/simd/F32x4.h"
#include "dsp/Numerics.h"

#include <bit>
#include <cstdint>
#include <cstring>

namespace dsp::vec
{
using base::simd::F32x4;

inline void copy(float* dst, const float* src, int n) noexcept
{
    if (n > 0)
        std::memmove(dst, src, sizeof(float) * static_cast<std::size_t>(n));
}

inline void mul(float* x, float g, int n) noexcept // x *= g
{
    const auto gv = F32x4::splat(g);
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
        (F32x4::load(x + i) * gv).store(x + i);
    for (int i = body; i < n; ++i)
        x[i] *= g;
}

inline void mulv(float* x, const float* g, int n) noexcept // x *= g[i]
{
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
        (F32x4::load(x + i) * F32x4::load(g + i)).store(x + i);
    for (int i = body; i < n; ++i)
        x[i] *= g[i];
}

inline void add(float* dst, const float* src, int n) noexcept // dst += src
{
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
        (F32x4::load(dst + i) + F32x4::load(src + i)).store(dst + i);
    for (int i = body; i < n; ++i)
        dst[i] += src[i];
}

inline void mix(float* x, const float* c, float d, float w, int n) noexcept // x = f32(x·d) + f32(c·w)
{
    const auto dv = F32x4::splat(d), wv = F32x4::splat(w);
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
        addProduct(F32x4::load(x + i) * dv, F32x4::load(c + i), wv).store(x + i);
    for (int i = body; i < n; ++i)
    {
        const float a = x[i] * d;
        const float b = c[i] * w;
        x[i] = a + b;
    }
}

inline void mixv(float* x, const float* c, const float* d, const float* w, int n) noexcept // per-sample gains
{
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
        addProduct(F32x4::load(x + i) * F32x4::load(d + i), F32x4::load(c + i), F32x4::load(w + i)).store(x + i);
    for (int i = body; i < n; ++i)
    {
        const float a = x[i] * d[i];
        const float b = c[i] * w[i];
        x[i] = a + b;
    }
}

// Keep the first-frame exit for playing tracks. For sparse blocks, OR the
// sample bits so a late hit in either channel survives the reduction.
inline bool silent(const float* l, const float* r, int n) noexcept
{
    if (n > 0 && (l[0] != 0.0f || r[0] != 0.0f))
        return false;
    std::uint32_t bits = 0;
    for (int i = 0; i < n; ++i)
        bits |= std::bit_cast<std::uint32_t>(l[i]) | std::bit_cast<std::uint32_t>(r[i]);
    if ((bits & 0x7fffffffu) == 0) // signed zeros only
        return true;
    if ((bits & 0x7f800000u) != 0) // at least one normal, infinity or NaN
        return false;
    // Only subnormals and zeros remain. Use the original float comparisons
    // so the thread's flush-to-zero mode decides which samples count.
    for (int i = 0; i < n; ++i)
        if (l[i] != 0.0f || r[i] != 0.0f)
            return false;
    return true;
}

inline float peakAbs(const float* x, int n) noexcept
{
    auto p4 = F32x4::zero();
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
        p4 = max(p4, abs(F32x4::load(x + i)));
    float p = horizontalMax(p4);
    for (int i = body; i < n; ++i)
    {
        const float a = absf(x[i]);
        p = a > p ? a : p;
    }
    return p;
}
} // namespace dsp::vec
