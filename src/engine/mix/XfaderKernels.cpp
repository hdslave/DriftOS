#include "engine/mix/XfaderKernels.h"

#include "base/simd/F32x2.h"
#include "base/simd/F32x4.h"
#include "engine/Block.h"

#include <cmath>

namespace engine::mix::xfk
{
namespace
{
constexpr float kQuiet = 1e-20f; // below this a filter's output is zero (no denormals)
}

namespace scalar
{
void highPass(const Biquad& q, State& s, float* l, float* r, int n) noexcept
{
    float* ch[2] = {l, r};
    for (int c = 0; c < 2; ++c)
    {
        float x1 = s.x1[c], x2 = s.x2[c], y1 = s.y1[c], y2 = s.y2[c];
        float* x = ch[c];
        for (int i = 0; i < n; ++i)
        {
            const float in = x[i];
            float y = q.b0 * in + q.b1 * x1 + q.b2 * x2 - q.a1 * y1 - q.a2 * y2;
            if (std::fabs(y) < kQuiet)
                y = 0.0f;
            x2 = x1;
            x1 = in;
            y2 = y1;
            y1 = y;
            x[i] = y;
        }
        s.x1[c] = x1;
        s.x2[c] = x2;
        s.y1[c] = y1;
        s.y2[c] = y2;
    }
}

void highPassPair(const Biquad& qa, State& sa, float* la, float* ra, const Biquad& qb, State& sb, float* lb,
                  float* rb, int n) noexcept
{
    highPass(qa, sa, la, ra, n);
    highPass(qb, sb, lb, rb, n);
}

void ramp(float from, float step, float* l, float* r, int n) noexcept
{
    float k = from;
    for (int i = 0; i < n; ++i)
    {
        k += step;
        l[i] *= k;
        r[i] *= k;
    }
}
} // namespace scalar

namespace vector
{
void highPass(const Biquad& q, State& s, float* l, float* r, int n) noexcept
{
    using base::simd::F32x2;
    const F32x2 b0 = F32x2::splat(q.b0), b1 = F32x2::splat(q.b1), b2 = F32x2::splat(q.b2);
    const F32x2 a1 = F32x2::splat(q.a1), a2 = F32x2::splat(q.a2), quiet = F32x2::splat(kQuiet);
    F32x2 x1 = F32x2::load(s.x1), x2 = F32x2::load(s.x2), y1 = F32x2::load(s.y1), y2 = F32x2::load(s.y2);
    for (int i = 0; i < n; ++i)
    {
        const F32x2 in = F32x2::set(l[i], r[i]);
        const F32x2 y = zeroBelow(b0 * in + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2, quiet);
        x2 = x1;
        x1 = in;
        y2 = y1;
        y1 = y;
        l[i] = y.lo();
        r[i] = y.hi();
    }
    x1.store(s.x1);
    x2.store(s.x2);
    y1.store(s.y1);
    y2.store(s.y2);
}

// Lanes 0 and 1 are track a's left and right, lanes 2 and 3 track b's. Each lane goes through highPass()'s
// operations in its order with its own track's coefficients; a frame's four channels are gathered by a transpose
// (four frames at a time), or lane by lane for the last frames of a length that is not a whole number of fours.
void highPassPair(const Biquad& qa, State& sa, float* la, float* ra, const Biquad& qb, State& sb, float* lb,
                  float* rb, int n) noexcept
{
    using base::simd::F32x4;
    const auto both = [&](float Biquad::* m) noexcept { return F32x4::set(qa.*m, qa.*m, qb.*m, qb.*m); };
    const F32x4 b0 = both(&Biquad::b0), b1 = both(&Biquad::b1), b2 = both(&Biquad::b2);
    const F32x4 a1 = both(&Biquad::a1), a2 = both(&Biquad::a2);
    const F32x4 quiet = F32x4::splat(kQuiet), zero = F32x4::zero();
    F32x4 x1 = F32x4::set(sa.x1[0], sa.x1[1], sb.x1[0], sb.x1[1]), x2 = F32x4::set(sa.x2[0], sa.x2[1], sb.x2[0], sb.x2[1]);
    F32x4 y1 = F32x4::set(sa.y1[0], sa.y1[1], sb.y1[0], sb.y1[1]), y2 = F32x4::set(sa.y2[0], sa.y2[1], sb.y2[0], sb.y2[1]);
    const auto frame = [&](F32x4 in) noexcept
    {
        const F32x4 sum = b0 * in + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        const F32x4 y = select(lessThan(abs(sum), quiet), zero, sum); // |y| < 1e-20 → +0
        x2 = x1;
        x1 = in;
        y2 = y1;
        y1 = y;
        return y;
    };
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        F32x4 f0 = F32x4::load(la + i), f1 = F32x4::load(ra + i), f2 = F32x4::load(lb + i), f3 = F32x4::load(rb + i);
        transpose4(f0, f1, f2, f3); // now one frame each: its four channels
        f0 = frame(f0);
        f1 = frame(f1);
        f2 = frame(f2);
        f3 = frame(f3);
        transpose4(f0, f1, f2, f3); // back to one channel each
        f0.store(la + i);
        f1.store(ra + i);
        f2.store(lb + i);
        f3.store(rb + i);
    }
    for (; i < n; ++i)
    {
        alignas(16) float lane[4];
        frame(F32x4::set(la[i], ra[i], lb[i], rb[i])).store(lane);
        la[i] = lane[0];
        ra[i] = lane[1];
        lb[i] = lane[2];
        rb[i] = lane[3];
    }
    const auto keep = [&](F32x4 v, float (State::* m)[2]) noexcept
    {
        alignas(16) float lane[4];
        v.store(lane);
        (sa.*m)[0] = lane[0];
        (sa.*m)[1] = lane[1];
        (sb.*m)[0] = lane[2];
        (sb.*m)[1] = lane[3];
    };
    keep(x1, &State::x1);
    keep(x2, &State::x2);
    keep(y1, &State::y1);
    keep(y2, &State::y2);
}

void ramp(float from, float step, float* l, float* r, int n) noexcept
{
    using base::simd::F32x4;
    alignas(16) float k[kBlockFrames];
    for (int done = 0; done < n;) // the gains first (each one rounded add after the last)
    {
        const int m = n - done < kBlockFrames ? n - done : kBlockFrames;
        for (int i = 0; i < m; ++i)
        {
            from += step;
            k[i] = from;
        }
        const int body = m - m % 4;
        for (int i = 0; i < body; i += 4)
        {
            const F32x4 g = F32x4::load(k + i);
            (F32x4::load(l + done + i) * g).store(l + done + i);
            (F32x4::load(r + done + i) * g).store(r + done + i);
        }
        for (int i = body; i < m; ++i)
        {
            l[done + i] *= k[i];
            r[done + i] *= k[i];
        }
        done += m;
    }
}
} // namespace vector
} // namespace engine::mix::xfk
