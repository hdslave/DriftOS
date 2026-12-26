// Per-sample / per-bin kernels of the time-stretch backends. Every kernel has a scalar reference (`scalar::`) and a
// vector version on base::simd (`vector::`, NEON / SSE2 / plain); the unqualified functions run the vector version.
// The two produce identical bits (tests/unit/dsp/test_stretch_kernels.cpp, also under qemu-arm): no fused
// multiply-adds, the scalar dot() sums in the vector's lane order (four lane sums, then (s0 + s2) + (s1 + s3), then
// the tail), and atan2() divides through the same division-free reciprocal on both paths (reciprocal() below; ARMv7
// NEON has no vector division).
//
// Real-time safe: no allocation, no libm, n >= 0 (a 4-wide body plus a scalar tail), any alignment.
#pragma once

#include "base/IntMath.h"

#include <cstdint>
#include <cstring>

namespace dsp::stretch::kernels
{
constexpr double kPiD = 3.14159265358979323846; // M_PI is not standard C++
constexpr float kPi = 3.14159265358979f;
constexpr float kTwoPi = 6.28318530717959f;

// Wraps a phase into [−π, π] (any finite input; two multiplies, no libm).
inline float princarg(float p) noexcept
{
    const float k = p * (1.0f / kTwoPi);
    const float r = static_cast<float>(static_cast<int>(k + (k >= 0.0f ? 0.5f : -0.5f)));
    return p - r * kTwoPi;
}

// sin and cos of θ in [−π, π] (|error| < 4e-7): quadrant reduction + Taylor polynomials on [−π/4, π/4].
inline void sinCos(float theta, float& s, float& c) noexcept
{
    const float qf = theta * (2.0f / kPi);
    const int q = static_cast<int>(qf + (qf >= 0.0f ? 0.5f : -0.5f));
    const float r = theta - static_cast<float>(q) * (kPi * 0.5f);
    const float r2 = r * r;
    const float sr = r * (1.0f + r2 * (-1.0f / 6.0f + r2 * (1.0f / 120.0f + r2 * (-1.0f / 5040.0f))));
    const float cr = 1.0f + r2 * (-0.5f + r2 * (1.0f / 24.0f + r2 * (-1.0f / 720.0f + r2 * (1.0f / 40320.0f))));
    switch (q & 3)
    {
        case 0: s = sr; c = cr; break;
        case 1: s = cr; c = -sr; break;
        case 2: s = -sr; c = -cr; break;
        default: s = -cr; c = sr; break;
    }
}

// 1 / x for a positive normal x, without a division: the exponent-flip estimate (magic constant) and three Newton
// steps e ← e·(2 − x·e) (relative error < 1.2e-7). The vector atan2 runs the same operations lane by lane.
constexpr std::int32_t kRecipMagic = 0x7EF311C3;
inline float reciprocal(float x) noexcept
{
    std::int32_t i;
    std::memcpy(&i, &x, sizeof i);
    i = kRecipMagic - i;
    float e;
    std::memcpy(&e, &i, sizeof e);
    e = e * (2.0f - x * e);
    e = e * (2.0f - x * e);
    e = e * (2.0f - x * e);
    return e;
}

// The fraction of a Q32.32 position as the resampler takes it: the low word over 2^32, rounded to float once.
inline float fractionOf(std::int64_t pos) noexcept
{
    return static_cast<float>(base::lowWordToDouble(pos) * (1.0 / 4294967296.0));
}

#define APP_STRETCH_KERNELS                                                                                            \
    void mulWindow(float* dst, const float* src, const float* win, int n) noexcept;   /* dst = src · win */            \
    void addWindowed(float* acc, const float* src, const float* win, int n) noexcept; /* acc += src · win */           \
    float dot(const float* a, const float* b, int n) noexcept;                       /* Σ a·b (lane order) */         \
    /* out[j] = dot(a + j·stride, b, n) for j in [0, count): a search's correlations against one template. Each is  \
       dot()'s sum in dot()'s order; the vector version runs four of them side by side, so their additions do not    \
       wait on one another, and loads the template once for the four. */                                             \
    void dotRun(const float* a, int stride, const float* b, int n, float* out, int count) noexcept;                  \
    /* A hop of a 50 % overlap: out = tail + x·w, and tail = the second halves of x·w (never a −0). */               \
    void overlapAdd(float* out, float* tail, const float* x, const float* w, int hop) noexcept;                      \
    void sum(float* out, const float* a, const float* b, int n) noexcept; /* out = a + b */                          \
    /* out[i] = (x[4i] + x[4i + 1]) + (x[4i + 2] + x[4i + 3]) for i in [0, n), n a multiple of 4. */                 \
    void quarter(float* out, const float* x, int n) noexcept;                                                        \
    /* out[m] = the power of x[m … m + window) for m in [0, n], n a multiple of 4, each from the one before. */      \
    void windowPowers(float* out, const float* x, int window, int n) noexcept;                                       \
    /* The most |l[i + 1] − l[i]| + |r[i + 1] − r[i]| for i in [0, n), n a multiple of 8. */                         \
    float steepest(const float* l, const float* r, int n) noexcept;                                                  \
    /* dst[c][k] = the cubic Hermite read of x[c] at pos + k·step (Q32.32; the taps x[i − 1] … x[i + 2] around the   \
       whole part i ≥ 1), for k in [0, n) and c in [0, channels): GrainStretcher's pitch resampler. The vector       \
       version reads four frames' taps and runs the same arithmetic in four lanes. */                              \
    void hermiteRun(float* const* dst, const float* const* x, int channels, std::int64_t pos, std::int64_t step,   \
                    int n) noexcept;                                                                                 \
    /* One radix-2 stage of an in-place complex FFT (structure of arrays): for every block of 2·half points,        \
       t = x[j + half]·w[j]; x[j + half] = x[j] − t; x[j] += t. w (wr, wi) holds `half` twiddles; n = all points. */ \
    void butterflies(float* re, float* im, const float* wr, const float* wi, int half, int n) noexcept;             \
    void magSq(float* out, const float* re, const float* im, int n) noexcept;          /* re² + im² */               \
    void atan2(float* out, const float* y, const float* x, int n) noexcept; /* |error| < 1e-6 rad; (0, 0) → 0 */   \
    void rotate(float* re, float* im, const float* cr, const float* ci, int n) noexcept; /* (re, im) ·= (cr, ci) */

namespace scalar
{
APP_STRETCH_KERNELS
} // namespace scalar
namespace vector
{
APP_STRETCH_KERNELS
} // namespace vector
#undef APP_STRETCH_KERNELS

inline void mulWindow(float* d, const float* s, const float* w, int n) noexcept { vector::mulWindow(d, s, w, n); }
inline void addWindowed(float* a, const float* s, const float* w, int n) noexcept { vector::addWindowed(a, s, w, n); }
inline float dot(const float* a, const float* b, int n) noexcept { return vector::dot(a, b, n); }
inline void dotRun(const float* a, int stride, const float* b, int n, float* out, int count) noexcept
{
    vector::dotRun(a, stride, b, n, out, count);
}
inline void overlapAdd(float* o, float* t, const float* x, const float* w, int hop) noexcept
{
    vector::overlapAdd(o, t, x, w, hop);
}
inline void sum(float* o, const float* a, const float* b, int n) noexcept { vector::sum(o, a, b, n); }
inline void quarter(float* o, const float* x, int n) noexcept { vector::quarter(o, x, n); }
inline void windowPowers(float* o, const float* x, int window, int n) noexcept { vector::windowPowers(o, x, window, n); }
inline float steepest(const float* l, const float* r, int n) noexcept { return vector::steepest(l, r, n); }
inline void butterflies(float* re, float* im, const float* wr, const float* wi, int half, int n) noexcept
{
    vector::butterflies(re, im, wr, wi, half, n);
}
inline void hermiteRun(float* const* dst, const float* const* x, int channels, std::int64_t pos, std::int64_t step,
                       int n) noexcept
{
    vector::hermiteRun(dst, x, channels, pos, step, n);
}
inline void magSq(float* o, const float* re, const float* im, int n) noexcept { vector::magSq(o, re, im, n); }
inline void atan2(float* o, const float* y, const float* x, int n) noexcept { vector::atan2(o, y, x, n); }
inline void rotate(float* re, float* im, const float* cr, const float* ci, int n) noexcept
{
    vector::rotate(re, im, cr, ci, n);
}
} // namespace dsp::stretch::kernels
