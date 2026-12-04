#include "engine/mix/XfaderKernels.h"

#include "base/simd/F32x2.h"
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

void ramp(float from, float step, float* l, float* r, int n) noexcept
{
    using base::simd::F32x4;
    alignas(16) float k[kBlockFrames];
    for (int done = 0; done < n; done += kBlockFrames) // the gains first (each one rounded add after the last)
    {
        const int m = n - done < kBlockFrames ? n - done : kBlockFrames;
        for (int i = 0; i < m; ++i)
        {
            from += step;
            k[i] = from;
        }
        int i = 0;
        for (; i + 4 <= m; i += 4)
        {
            const F32x4 g = F32x4::load(k + i);
            (F32x4::load(l + done + i) * g).store(l + done + i);
            (F32x4::load(r + done + i) * g).store(r + done + i);
        }
        for (; i < m; ++i)
        {
            l[done + i] *= k[i];
            r[done + i] *= k[i];
        }
    }
}
} // namespace vector
} // namespace engine::mix::xfk
