#include "dsp/stretch/StretchKernels.h"

#include "base/simd/F32x4.h"

#include <algorithm>
#include <cmath>

namespace dsp::stretch::kernels
{
namespace
{
// atan(a) = a·P(a²) on [0, 1], least-squares fit on Chebyshev nodes (|error| < 5e-8 before float rounding).
constexpr float kA0 = 0.9999994367748251f, kA1 = -0.3333010635261202f, kA2 = 0.1994850483461732f,
                kA3 = -0.13915779661182806f, kA4 = 0.09656194575621337f, kA5 = -0.05606228148502346f,
                kA6 = 0.02194595844354606f, kA7 = -0.0040731207350607045f;
constexpr float kTiny = 1.0e-30f;

inline float atanPoly(float a) noexcept
{
    const float s = a * a;
    float t = kA7;
    t = kA6 + s * t;
    t = kA5 + s * t;
    t = kA4 + s * t;
    t = kA3 + s * t;
    t = kA2 + s * t;
    t = kA1 + s * t;
    t = kA0 + s * t;
    return a * t;
}
} // namespace

namespace scalar
{
void mulWindow(float* dst, const float* src, const float* win, int n) noexcept
{
    for (int i = 0; i < n; ++i)
        dst[i] = src[i] * win[i];
}

void addWindowed(float* acc, const float* src, const float* win, int n) noexcept
{
    for (int i = 0; i < n; ++i)
        acc[i] += src[i] * win[i];
}

float dot(const float* a, const float* b, int n) noexcept
{
    float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        s0 += a[i] * b[i];
        s1 += a[i + 1] * b[i + 1];
        s2 += a[i + 2] * b[i + 2];
        s3 += a[i + 3] * b[i + 3];
    }
    float s = (s0 + s2) + (s1 + s3);
    for (; i < n; ++i)
        s += a[i] * b[i];
    return s;
}

void dotRun(const float* a, int stride, const float* b, int n, float* out, int count) noexcept
{
    for (int j = 0; j < count; ++j)
        out[j] = dot(a + j * stride, b, n);
}

void hermiteRun(float* const* dst, const float* const* x, int channels, std::int64_t pos, std::int64_t step,
                int n) noexcept
{
    for (int k = 0; k < n; ++k, pos += step)
    {
        const std::int64_t i = pos >> 32;
        const float f = fractionOf(pos);
        for (int c = 0; c < channels; ++c)
        {
            const float* p = x[c] + i;
            const float xm1 = p[-1], x0 = p[0], x1 = p[1], x2 = p[2];
            const float c1 = 0.5f * (x1 - xm1);
            const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
            const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
            dst[c][k] = ((c3 * f + c2) * f + c1) * f + x0;
        }
    }
}

void butterflies(float* re, float* im, const float* wr, const float* wi, int half, int n) noexcept
{
    for (int b = 0; b < n; b += 2 * half)
    {
        float* ar = re + b;
        float* ai = im + b;
        float* br = ar + half;
        float* bi = ai + half;
        for (int j = 0; j < half; ++j)
        {
            const float tr = br[j] * wr[j] - bi[j] * wi[j];
            const float ti = br[j] * wi[j] + bi[j] * wr[j];
            br[j] = ar[j] - tr;
            bi[j] = ai[j] - ti;
            ar[j] = ar[j] + tr;
            ai[j] = ai[j] + ti;
        }
    }
}

void overlapAdd(float* out, float* tail, const float* x, const float* w, int hop) noexcept
{
    for (int i = 0; i < hop; ++i)
    {
        out[i] = tail[i] + x[i] * w[i];
        tail[i] = 0.0f + x[hop + i] * w[hop + i];
    }
}

void sum(float* out, const float* a, const float* b, int n) noexcept
{
    for (int i = 0; i < n; ++i)
        out[i] = a[i] + b[i];
}

void quarter(float* out, const float* x, int n) noexcept
{
    for (int i = 0; i < n; ++i, x += 4)
        out[i] = (x[0] + x[1]) + (x[2] + x[3]);
}

void windowPowers(float* out, const float* x, int window, int n) noexcept
{
    double power = static_cast<double>(dot(x, x, window));
    out[0] = static_cast<float>(power);
    for (int m = 0; m < n; ++m)
    {
        const float change = x[m + window] * x[m + window] - x[m] * x[m];
        power += static_cast<double>(change);
        out[m + 1] = static_cast<float>(power);
    }
}

float steepest(const float* l, const float* r, int n) noexcept
{
    float most = 0.0f;
    for (int i = 0; i < n; ++i)
        most = std::max(most, std::fabs(l[i + 1] - l[i]) + std::fabs(r[i + 1] - r[i]));
    return most;
}

void magSq(float* out, const float* re, const float* im, int n) noexcept
{
    for (int i = 0; i < n; ++i)
        out[i] = re[i] * re[i] + im[i] * im[i];
}

void atan2(float* out, const float* y, const float* x, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        const float ax = std::fabs(x[i]), ay = std::fabs(y[i]); // sign bit cleared (−0 → +0), as the vector abs
        const float big = ax > ay ? ax : ay;
        const float mx = big > kTiny ? big : kTiny;
        const float mn = ay < ax ? ay : ax;
        const float a = mn * reciprocal(mx);
        float r = atanPoly(a);
        r = ay > ax ? kPi * 0.5f - r : r;
        r = x[i] < 0.0f ? kPi - r : r;
        out[i] = y[i] < 0.0f ? r * -1.0f : r;
    }
}

void rotate(float* re, float* im, const float* cr, const float* ci, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        const float r = re[i] * cr[i] - im[i] * ci[i];
        const float m = re[i] * ci[i] + im[i] * cr[i];
        re[i] = r;
        im[i] = m;
    }
}
} // namespace scalar

namespace vector
{
using base::simd::addProduct;
using base::simd::F32x4;
using base::simd::I32x4;

void mulWindow(float* dst, const float* src, const float* win, int n) noexcept
{
    int i = 0;
    for (; i + 4 <= n; i += 4)
        (F32x4::load(src + i) * F32x4::load(win + i)).store(dst + i);
    scalar::mulWindow(dst + i, src + i, win + i, n - i);
}

void addWindowed(float* acc, const float* src, const float* win, int n) noexcept
{
    int i = 0;
    for (; i + 4 <= n; i += 4)
        addProduct(F32x4::load(acc + i), F32x4::load(src + i), F32x4::load(win + i)).store(acc + i);
    scalar::addWindowed(acc + i, src + i, win + i, n - i);
}

namespace
{
#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA)
 #define APP_STRETCH_ARMV7 1
// The loops of a search and of an overlap, as ARMv7 does them in the fewest steps: one load takes eight floats and moves
// its pointer. (GCC loads four at a time, and keeps sums that sit in an array in memory.) VMLA rounds twice, see addProduct().

// sums[j] += Σ a[j]·t over n frames, n > 0 and a multiple of 8. No sum waits for its own last product.
APP_ALWAYS_INLINE void addProducts(F32x4 (&sums)[4], const float* (&a)[4], const float*& t, int n) noexcept
{
    asm("1:\n\t"
        "vld1.32 {d0-d3}, [%[t]]!\n\t"
        "vld1.32 {d4-d7}, [%[a0]]!\n\t"
        "vmla.f32 %q[s0], q2, q0\n\t"
        "vld1.32 {d16-d19}, [%[a1]]!\n\t"
        "vmla.f32 %q[s1], q8, q0\n\t"
        "vld1.32 {d20-d23}, [%[a2]]!\n\t"
        "vmla.f32 %q[s2], q10, q0\n\t"
        "vmla.f32 %q[s0], q3, q1\n\t"
        "vld1.32 {d4-d7}, [%[a3]]!\n\t"
        "vmla.f32 %q[s1], q9, q1\n\t"
        "vmla.f32 %q[s3], q2, q0\n\t"
        "subs %[n], %[n], #8\n\t"
        "vmla.f32 %q[s2], q11, q1\n\t"
        "vmla.f32 %q[s3], q3, q1\n\t"
        "bne 1b"
        : [s0] "+w"(sums[0].v), [s1] "+w"(sums[1].v), [s2] "+w"(sums[2].v), [s3] "+w"(sums[3].v), [a0] "+r"(a[0]),
          [a1] "+r"(a[1]), [a2] "+r"(a[2]), [a3] "+r"(a[3]), [t] "+r"(t), [n] "+r"(n)
        :
        : "q0", "q1", "q2", "q3", "q8", "q9", "q10", "q11", "cc", "memory");
}

APP_ALWAYS_INLINE void addProducts(F32x4& sum, const float*& a, const float*& t, int n) noexcept
{
    asm("1:\n\t"
        "vld1.32 {d0-d3}, [%[t]]!\n\t"
        "vld1.32 {d4-d7}, [%[a]]!\n\t"
        "vmla.f32 %q[sum], q2, q0\n\t"
        "subs %[n], %[n], #8\n\t"
        "vmla.f32 %q[sum], q3, q1\n\t"
        "bne 1b"
        : [sum] "+w"(sum.v), [a] "+r"(a), [t] "+r"(t), [n] "+r"(n)
        :
        : "q0", "q1", "q2", "q3", "cc", "memory");
}

// overlapAdd() over n frames, n > 0 and a multiple of 8. (Volatile: nothing uses what it leaves in registers, and GCC
// drops an asm like that even when it says that it writes to memory.)
APP_ALWAYS_INLINE void addOverlap(float* out, float* tail, const float* x, const float* w, int hop, int n) noexcept
{
    const float* x2 = x + hop;
    const float* w2 = w + hop;
    asm volatile("vmov.i32 q15, #0\n"
        "1:\n\t"
        "vld1.32 {d0-d3}, [%[x]]!\n\t"
        "vld1.32 {d4-d7}, [%[w]]!\n\t"
        "vld1.32 {d16-d19}, [%[tail]]\n\t"
        "vmla.f32 q8, q0, q2\n\t"
        "vld1.32 {d20-d23}, [%[x2]]!\n\t"
        "vmla.f32 q9, q1, q3\n\t"
        "vld1.32 {d24-d27}, [%[w2]]!\n\t"
        "vmul.f32 q10, q10, q12\n\t"
        "vmul.f32 q11, q11, q13\n\t"
        "vst1.32 {d16-d19}, [%[out]]!\n\t"
        "vadd.f32 q10, q15, q10\n\t"
        "subs %[n], %[n], #8\n\t"
        "vadd.f32 q11, q15, q11\n\t"
        "vst1.32 {d20-d23}, [%[tail]]!\n\t"
        "bne 1b"
        : [out] "+r"(out), [tail] "+r"(tail), [x] "+r"(x), [w] "+r"(w), [x2] "+r"(x2), [w2] "+r"(w2), [n] "+r"(n)
        :
        : "q0", "q1", "q2", "q3", "q8", "q9", "q10", "q11", "q12", "q13", "q15", "cc", "memory");
}

// sum(), n > 0 and a multiple of 8; quarter() and windowPowers() after its first, n > 0. Volatile as addOverlap() is.
APP_ALWAYS_INLINE void addInto(float* out, const float* a, const float* b, int n) noexcept
{
    asm volatile("1:\n\t"
                 "vld1.32 {d0-d3}, [%[a]]!\n\t"
                 "vld1.32 {d4-d7}, [%[b]]!\n\t"
                 "vadd.f32 q0, q0, q2\n\t"
                 "subs %[n], %[n], #8\n\t"
                 "vadd.f32 q1, q1, q3\n\t"
                 "vst1.32 {d0-d3}, [%[out]]!\n\t"
                 "bne 1b"
                 : [out] "+r"(out), [a] "+r"(a), [b] "+r"(b), [n] "+r"(n)
                 :
                 : "q0", "q1", "q2", "q3", "cc", "memory");
}

APP_ALWAYS_INLINE void addFours(float* out, const float* x, int n) noexcept
{
    asm volatile("1:\n\t"
                 "vld1.32 {d0-d3}, [%[x]]!\n\t"
                 "vld1.32 {d4-d7}, [%[x]]!\n\t"
                 "vpadd.f32 d0, d0, d1\n\t"
                 "vpadd.f32 d1, d2, d3\n\t"
                 "vpadd.f32 d2, d4, d5\n\t"
                 "vpadd.f32 d3, d6, d7\n\t"
                 "subs %[n], %[n], #4\n\t"
                 "vpadd.f32 d0, d0, d1\n\t"
                 "vpadd.f32 d1, d2, d3\n\t"
                 "vst1.32 {d0-d1}, [%[out]]!\n\t"
                 "bne 1b"
                 : [out] "+r"(out), [x] "+r"(x), [n] "+r"(n)
                 :
                 : "q0", "q1", "q2", "q3", "cc", "memory");
}

APP_ALWAYS_INLINE void slidePower(float* out, const float* enters, const float* leaves, double power, int n) noexcept
{
    asm volatile("1:\n\t"
                 "vld1.32 {d0-d1}, [%[enters]]!\n\t"
                 "vld1.32 {d2-d3}, [%[leaves]]!\n\t"
                 "vmul.f32 q0, q0, q0\n\t"
                 "vmls.f32 q0, q1, q1\n\t"
                 "vcvt.f64.f32 d4, s0\n\t"
                 "vcvt.f64.f32 d5, s1\n\t"
                 "vcvt.f64.f32 d6, s2\n\t"
                 "vcvt.f64.f32 d7, s3\n\t"
                 "vadd.f64 %P[power], %P[power], d4\n\t"
                 "vcvt.f32.f64 s0, %P[power]\n\t"
                 "vadd.f64 %P[power], %P[power], d5\n\t"
                 "vcvt.f32.f64 s1, %P[power]\n\t"
                 "vadd.f64 %P[power], %P[power], d6\n\t"
                 "vcvt.f32.f64 s2, %P[power]\n\t"
                 "vadd.f64 %P[power], %P[power], d7\n\t"
                 "subs %[n], %[n], #4\n\t"
                 "vcvt.f32.f64 s3, %P[power]\n\t"
                 "vst1.32 {d0-d1}, [%[out]]!\n\t"
                 "bne 1b"
                 : [out] "+r"(out), [enters] "+r"(enters), [leaves] "+r"(leaves), [power] "+w"(power), [n] "+r"(n)
                 :
                 : "q0", "q1", "q2", "q3", "cc", "memory");
}

// steepest(), n > 0 and a multiple of 8: most and more get the lanes' maxima.
APP_ALWAYS_INLINE void addSteps(F32x4& most, F32x4& more, const float* l, const float* r, int n) noexcept
{
    const float *l1 = l + 1, *r1 = r + 1;
    asm volatile("1:\n\t"
                 "vld1.32 {d0-d3}, [%[l]]!\n\t"
                 "vld1.32 {d4-d7}, [%[l1]]!\n\t"
                 "vabd.f32 q0, q2, q0\n\t"
                 "vld1.32 {d20-d23}, [%[r]]!\n\t"
                 "vabd.f32 q1, q3, q1\n\t"
                 "vld1.32 {d24-d27}, [%[r1]]!\n\t"
                 "vabd.f32 q10, q12, q10\n\t"
                 "vabd.f32 q11, q13, q11\n\t"
                 "vadd.f32 q0, q0, q10\n\t"
                 "vadd.f32 q1, q1, q11\n\t"
                 "subs %[n], %[n], #8\n\t"
                 "vmax.f32 %q[most], %q[most], q0\n\t"
                 "vmax.f32 %q[more], %q[more], q1\n\t"
                 "bne 1b"
                 : [most] "+w"(most.v), [more] "+w"(more.v), [l] "+r"(l), [l1] "+r"(l1), [r] "+r"(r), [r1] "+r"(r1),
                   [n] "+r"(n)
                 :
                 : "q0", "q1", "q2", "q3", "q10", "q11", "q12", "q13", "cc", "memory");
}
#endif
} // namespace

float dot(const float* a, const float* b, int n) noexcept
{
    F32x4 acc = F32x4::zero();
    int i = 0;
#if APP_STRETCH_ARMV7
    if (n >= 8)
    {
        i = n & ~7;
        const float* from = a;
        const float* with = b;
        addProducts(acc, from, with, i);
    }
#endif
    for (; i + 4 <= n; i += 4)
        acc = addProduct(acc, F32x4::load(a + i), F32x4::load(b + i));
    float t[4];
    acc.store(t);
    float s = (t[0] + t[2]) + (t[1] + t[3]);
    for (; i < n; ++i)
        s += a[i] * b[i];
    return s;
}

namespace
{
// Four of dotRun's sums side by side: at a[0] … a[3].
APP_NOINLINE void dotFour(const float* const (&a)[4], const float* b, int n, float* out) noexcept
{
    F32x4 sums[4] = {F32x4::zero(), F32x4::zero(), F32x4::zero(), F32x4::zero()};
    const float* from[4] = {a[0], a[1], a[2], a[3]};
    const float* t = b;
    int i = 0;
#if APP_STRETCH_ARMV7
    if (n >= 8)
    {
        i = n & ~7;
        addProducts(sums, from, t, i);
    }
#endif
    for (; i + 4 <= n; i += 4, t += 4)
        for (int j = 0; j < 4; ++j, from[j - 1] += 4)
            sums[j] = addProduct(sums[j], F32x4::load(from[j]), F32x4::load(t));
    // dot()'s last steps, for the four at a time.
    base::simd::transpose4(sums[0], sums[1], sums[2], sums[3]);
    ((sums[0] + sums[2]) + (sums[1] + sums[3])).store(out);
    for (; i < n; ++i)
        for (int j = 0; j < 4; ++j)
            out[j] += a[j][i] * b[i];
}

inline F32x4 hermite4(F32x4 xm1, F32x4 x0, F32x4 x1, F32x4 x2, F32x4 f) noexcept
{
    const F32x4 c1 = (x1 - xm1) * 0.5f;
    const F32x4 c2 = ((xm1 - x0 * 2.5f) + x1 * 2.0f) - x2 * 0.5f;
    const F32x4 c3 = (x2 - xm1) * 0.5f + (x0 - x1) * 1.5f;
    return ((c3 * f + c2) * f + c1) * f + x0;
}

} // namespace

void dotRun(const float* a, int stride, const float* b, int n, float* out, int count) noexcept
{
    int j = 0;
    for (; j + 4 <= count; j += 4, a += 4 * stride)
        dotFour({a, a + stride, a + 2 * stride, a + 3 * stride}, b, n, out + j);
    // The last two or three go side by side too, one of them twice: small runs in TWO BAND and the fine WSOLA pass.
    if (const int left = count - j; left >= 2)
    {
        float last[4];
        dotFour({a, a + stride, a + (left - 1) * stride, a + (left - 1) * stride}, b, n, last);
        for (int k = 0; k < left; ++k)
            out[j + k] = last[k];
    }
    else if (left == 1)
        out[j] = dot(a, b, n);
}

void overlapAdd(float* out, float* tail, const float* x, const float* w, int hop) noexcept
{
    int i = 0;
#if APP_STRETCH_ARMV7
    if (hop >= 8)
    {
        i = hop & ~7;
        addOverlap(out, tail, x, w, hop, i);
    }
#endif
    for (; i + 4 <= hop; i += 4)
    {
        addProduct(F32x4::load(tail + i), F32x4::load(x + i), F32x4::load(w + i)).store(out + i);
        (F32x4::zero() + F32x4::load(x + hop + i) * F32x4::load(w + hop + i)).store(tail + i);
    }
    for (; i < hop; ++i)
    {
        out[i] = tail[i] + x[i] * w[i];
        tail[i] = 0.0f + x[hop + i] * w[hop + i];
    }
}

void sum(float* out, const float* a, const float* b, int n) noexcept
{
    int i = 0;
#if APP_STRETCH_ARMV7
    if (n >= 8)
    {
        i = n & ~7;
        addInto(out, a, b, i);
    }
#endif
    for (; i + 4 <= n; i += 4)
        (F32x4::load(a + i) + F32x4::load(b + i)).store(out + i);
    scalar::sum(out + i, a + i, b + i, n - i);
}

void quarter(float* out, const float* x, int n) noexcept
{
#if APP_STRETCH_ARMV7
    if (n > 0)
        addFours(out, x, n);
#else
    for (int i = 0; i < n; i += 4, x += 16)
        base::simd::laneSums(F32x4::load(x), F32x4::load(x + 4), F32x4::load(x + 8), F32x4::load(x + 12)).store(out + i);
#endif
}

void windowPowers(float* out, const float* x, int window, int n) noexcept
{
    double power = static_cast<double>(dot(x, x, window));
    *out++ = static_cast<float>(power);
#if APP_STRETCH_ARMV7
    if (n > 0)
        slidePower(out, x + window, x, power, n);
#else
    for (int m = 0; m < n; m += 4)
    {
        const F32x4 enters = F32x4::load(x + window + m), leaves = F32x4::load(x + m);
        float change[4];
        (enters * enters - leaves * leaves).store(change);
        for (const float c : change)
        {
            power += static_cast<double>(c);
            *out++ = static_cast<float>(power);
        }
    }
#endif
}

float steepest(const float* l, const float* r, int n) noexcept
{
    using base::simd::max;
    F32x4 most = F32x4::zero(), more = F32x4::zero();
#if APP_STRETCH_ARMV7
    addSteps(most, more, l, r, n);
#else
    using base::simd::absDiff;
    const float *l1 = l + 1, *r1 = r + 1;
    for (const float* const end = l + n; l != end; l += 8, l1 += 8, r += 8, r1 += 8)
    {
        most = max(most, absDiff(F32x4::load(l1), F32x4::load(l)) + absDiff(F32x4::load(r1), F32x4::load(r)));
        more = max(more, absDiff(F32x4::load(l1 + 4), F32x4::load(l + 4)) +
                             absDiff(F32x4::load(r1 + 4), F32x4::load(r + 4)));
    }
#endif
    return base::simd::horizontalMax(max(most, more));
}

void hermiteRun(float* const* dst, const float* const* x, int channels, std::int64_t pos, std::int64_t step,
                int n) noexcept
{
    // On exact octaves, whole input positions need no interpolation.
    // At half speed the four intervening samples share contiguous taps.
    constexpr std::int64_t one = std::int64_t {1} << 32;
    int k = 0;
    if ((pos & (one - 1)) == 0)
    {
        if (step == 2 * one)
        {
            for (int c = 0; c < channels; ++c)
                for (int i = 0; i < n; ++i)
                    dst[c][i] = x[c][(pos >> 32) + 2 * static_cast<std::int64_t>(i)];
            return;
        }
        if (step == one / 2)
        {
            for (; k + 8 <= n; k += 8, pos += 4 * one)
                for (int c = 0; c < channels; ++c)
                {
                    const float* s = x[c] + (pos >> 32);
                    float half[4];
                    hermite4(F32x4::load(s - 1), F32x4::load(s), F32x4::load(s + 1), F32x4::load(s + 2),
                             F32x4::splat(0.5f)).store(half);
                    for (int i = 0; i < 4; ++i)
                    {
                        dst[c][k + 2 * i] = s[i];
                        dst[c][k + 2 * i + 1] = half[i];
                    }
                }
        }
    }
    for (; k + 4 <= n; k += 4)
    {
        const std::int64_t p1 = pos + step, p2 = p1 + step, p3 = p2 + step;
        const std::int64_t i0 = pos >> 32, i1 = p1 >> 32, i2 = p2 >> 32, i3 = p3 >> 32;
        const F32x4 f = F32x4::set(fractionOf(pos), fractionOf(p1), fractionOf(p2), fractionOf(p3));
        for (int c = 0; c < channels; ++c)
        {
            const float* s = x[c];
            // One frame's four taps per load; transposed, each vector holds one tap of the four frames.
            F32x4 xm1 = F32x4::load(s + i0 - 1), x0 = F32x4::load(s + i1 - 1), x1 = F32x4::load(s + i2 - 1),
                  x2 = F32x4::load(s + i3 - 1);
            transpose4(xm1, x0, x1, x2);
            hermite4(xm1, x0, x1, x2, f).store(dst[c] + k);
        }
        pos = p3 + step;
    }
    if (k < n)
    {
        float* rest[2] = {dst[0] + k, channels > 1 ? dst[1] + k : nullptr};
        scalar::hermiteRun(rest, x, channels, pos, step, n - k);
    }
}

void butterflies(float* re, float* im, const float* wr, const float* wi, int half, int n) noexcept
{
    if ((half & 3) != 0)
    {
        scalar::butterflies(re, im, wr, wi, half, n);
        return;
    }
    for (int b = 0; b < n; b += 2 * half)
    {
        float* ar = re + b;
        float* ai = im + b;
        float* br = ar + half;
        float* bi = ai + half;
        for (int j = 0; j < half; j += 4)
        {
            const F32x4 xr = F32x4::load(br + j), xi = F32x4::load(bi + j);
            const F32x4 cr = F32x4::load(wr + j), ci = F32x4::load(wi + j);
            const F32x4 tr = xr * cr - xi * ci;
            const F32x4 ti = xr * ci + xi * cr;
            const F32x4 yr = F32x4::load(ar + j), yi = F32x4::load(ai + j);
            (yr - tr).store(br + j);
            (yi - ti).store(bi + j);
            (yr + tr).store(ar + j);
            (yi + ti).store(ai + j);
        }
    }
}

void magSq(float* out, const float* re, const float* im, int n) noexcept
{
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        const F32x4 r = F32x4::load(re + i), m = F32x4::load(im + i);
        (r * r + m * m).store(out + i);
    }
    scalar::magSq(out + i, re + i, im + i, n - i);
}

void atan2(float* out, const float* y, const float* x, int n) noexcept
{
    namespace s = base::simd;
    const F32x4 halfPi = F32x4::splat(kPi * 0.5f), pi = F32x4::splat(kPi), tiny = F32x4::splat(kTiny);
    const F32x4 zero = F32x4::zero(), two = F32x4::splat(2.0f);
    const I32x4 magic = I32x4::splat(kRecipMagic);
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        const F32x4 vx = F32x4::load(x + i), vy = F32x4::load(y + i);
        const F32x4 ax = s::abs(vx), ay = s::abs(vy);
        const F32x4 mx = s::max(s::max(ax, ay), tiny);
        const F32x4 mn = s::min(ax, ay);
        F32x4 e = s::fromBits(magic - s::bitsOf(mx));
        e = e * (two - mx * e);
        e = e * (two - mx * e);
        e = e * (two - mx * e);
        const F32x4 a = mn * e;
        const F32x4 q = a * a;
        F32x4 t = F32x4::splat(kA7);
        t = F32x4::splat(kA6) + q * t;
        t = F32x4::splat(kA5) + q * t;
        t = F32x4::splat(kA4) + q * t;
        t = F32x4::splat(kA3) + q * t;
        t = F32x4::splat(kA2) + q * t;
        t = F32x4::splat(kA1) + q * t;
        t = F32x4::splat(kA0) + q * t;
        F32x4 r = a * t;
        r = s::select(s::greaterThan(ay, ax), halfPi - r, r);
        r = s::select(s::lessThan(vx, zero), pi - r, r);
        r = s::select(s::lessThan(vy, zero), r * -1.0f, r);
        r.store(out + i);
    }
    scalar::atan2(out + i, y + i, x + i, n - i);
}

void rotate(float* re, float* im, const float* cr, const float* ci, int n) noexcept
{
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        const F32x4 r = F32x4::load(re + i), m = F32x4::load(im + i);
        const F32x4 c = F32x4::load(cr + i), s = F32x4::load(ci + i);
        (r * c - m * s).store(re + i);
        (r * s + m * c).store(im + i);
    }
    scalar::rotate(re + i, im + i, cr + i, ci + i, n - i);
}
} // namespace vector
} // namespace dsp::stretch::kernels
