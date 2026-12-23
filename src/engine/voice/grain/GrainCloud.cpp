// TIME STRETCH GRAIN's cloud (GrainCloud.h): ported from tristantinus's SP-16 APP, its own code.
#include "engine/voice/grain/GrainCloud.h"

#include "base/IntMath.h"
#include "base/NearMath.h"

#include "base/simd/F32x4.h"

#include <cmath>
#include <cstring>

namespace engine::voice::grain
{
namespace
{
using kernels::Fixed;
using kernels::kOne;

// 2^y for |y| ≤ 1 (a polynomial: no libm call per grain).
inline float exp2Near(float y) noexcept
{
    return 1.0f + y * (0.693147f + y * (0.240227f + y * (0.0555041f + y * 0.0096181f)));
}

inline float clampf(float v, float lo, float hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

// p wrapped into [lo, lo + length).
inline double wrap(double p, double lo, double length) noexcept
{
    double r = base::fmodNear(p - lo, length); // std::fmod, no call while p is within a length of the range
    if (r < 0.0)
        r += length;
    return lo + r;
}

// True when a grain may read from `pos` to `last` at `step`: not past the region's edge it moves towards, nor outside
// the sample behind it.
inline bool readable(const GrainCloud::Block& b, Fixed pos, Fixed last, Fixed step) noexcept
{
    if (step > 0)
        return kernels::indexOf(pos) >= 0 && kernels::indexOf(last) <= b.end;
    return kernels::indexOf(pos) <= b.buf->frames && kernels::indexOf(last) >= b.start - 1;
}

// out += src · window · pan for m frames from the grain's frame `age`. Window w(x) = c1·x − c2·x² (= 4a(1 − a)),
// exact for the first four frames, then stepped four frames at a time by its first and (constant) second difference.
void mixWindow(float* oL, float* oR, const float* sL, const float* sR, int m, int age, float inv, float gl,
               float gr) noexcept
{
    using base::simd::F32x4;
    const float c1 = 4.0f * inv, c2 = c1 * inv, a = static_cast<float>(age);
    int i = 0;
    if (m >= 4)
    {
        float w0[4], d0[4];
        for (int j = 0; j < 4; ++j)
        {
            const float x = a + static_cast<float>(j);
            w0[j] = x * (c1 - c2 * x);
            d0[j] = 4.0f * c1 - c2 * (8.0f * x + 16.0f); // w(x + 4) − w(x)
        }
        F32x4 w = F32x4::load(w0), d = F32x4::load(d0);
        const F32x4 dd = F32x4::splat(-32.0f * c2);
        for (; i + 4 <= m; i += 4)
        {
            base::simd::mulAdd(F32x4::load(sL + i), w * gl, F32x4::load(oL + i)).store(oL + i);
            base::simd::mulAdd(F32x4::load(sR + i), w * gr, F32x4::load(oR + i)).store(oR + i);
            w = w + d;
            d = d + dd;
        }
    }
    for (; i < m; ++i)
    {
        const float x = a + static_cast<float>(i), w = x * (c1 - c2 * x);
        oL[i] += sL[i] * (w * gl);
        oR[i] += sR[i] * (w * gr);
    }
}
} // namespace

void GrainCloud::reset(std::uint32_t seed) noexcept
{
    playing_ = false;
    key_ = 0;
    interval_ = 0.0f;
    countdown_ = 0.0f;
    rng_ = seed != 0 ? seed : 0x9e3779b9u;
    for (auto& g : g_)
        g.on = false;
}

float GrainCloud::random() noexcept // xorshift32
{
    std::uint32_t x = rng_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_ = x;
    return static_cast<float>(static_cast<std::int32_t>(x)) * (1.0f / 2147483648.0f);
}

void GrainCloud::spawn(Grain& g, const Knobs& k, const Block& b, double head, double length, int delay) noexcept
{
    float len = grainLen_;
    float x = static_cast<float>(k[Spray]) * (1.0f / 127.0f);
    const double spray = 3.0 * static_cast<double>(x * x) * static_cast<double>(b.sampleRate);
    x = static_cast<float>(k[Spread]) * (1.0f / 127.0f);
    const float pitch = exp2Near(random() * (x * x)); // up to ±1 octave
    const float pan = random() * x;
    const float inc = clampf(b.ratio * pitch, 0.05f, 8.0f);
    float need = len * inc + 2.0f; // source frames this grain reads
    if (static_cast<double>(need) > length) // the region is shorter than the grain: fit the grain to it
    {
        len = (static_cast<float>(length) - 2.0f) / inc;
        if (len < 8.0f)
            len = 8.0f;
        need = len * inc + 2.0f;
    }
    const double lo = base::toDouble(b.start);
    double hi = base::toDouble(b.end) - static_cast<double>(need);
    if (hi < lo)
        hi = lo;
    double p = wrap(head + static_cast<double>(random()) * spray, lo, length);
    p = p < lo ? lo : (p > hi ? hi : p);
    const bool unity = inc == 1.0f; // the sample's own rate: whole frames, a plain copy
    g.pos = unity ? static_cast<Fixed>(std::floor(p)) * kOne : kernels::toFixed(p);
    g.step = unity ? kOne : kernels::toFixed(static_cast<double>(inc));
    if (b.reverse) // the same place counted from the region's end
    {
        g.pos = (b.start + b.end - 1) * kOne - g.pos;
        g.step = -g.step;
    }
    g.age = 0;
    g.len = static_cast<int>(len) + (len > static_cast<float>(static_cast<int>(len)) ? 1 : 0);
    g.inv = 1.0f / len;
    g.gl = pan > 0.0f ? 1.0f - pan : 1.0f;
    g.gr = pan < 0.0f ? 1.0f + pan : 1.0f;
    g.delay = delay;
    g.on = true;
}

// REVERSE moved under a sounding note: the cloud keeps its place in the sample, and so does every grain that can read
// the rest of its window the other way.
void GrainCloud::turn(const Block& b, double length) noexcept
{
    const double rest = length - 1.0 - wrap(scanOff_, 0.0, length);
    scanOff_ = rest > 0.0 ? rest : 0.0;
    for (auto& g : g_)
    {
        const Fixed back = -g.step;
        if (g.on && (back < 0) == b.reverse && readable(b, g.pos, g.pos + back * (g.len - g.age - 1), back))
            g.step = back;
    }
}

bool GrainCloud::render(const Knobs& k, const Block& b, float* const out[2], int n, float& g0, float& g1) noexcept
{
    g0 = g1 = 0.0f;
    if (n <= 0)
        return false;
    std::memset(out[0], 0, static_cast<std::size_t>(n) * sizeof(float));
    std::memset(out[1], 0, static_cast<std::size_t>(n) * sizeof(float));
    const double length = base::toDouble(b.end - b.start), lo = base::toDouble(b.start);
    if (length < 2.0 || b.buf == nullptr)
    {
        playing_ = false;
        return false;
    }
    const float fs = b.sampleRate;

    // SIZE / DENSITY → grain length, spacing, level: only when they moved.
    const int key = 1 + k[Size] + (k[Density] << 8);
    if (key != key_)
    {
        const float x = static_cast<float>(k[Size]) * (1.0f / 127.0f);
        const float len = (0.010f + 0.990f * x * x) * fs;
        const float d = static_cast<float>(k[Density]) * (1.0f / 127.0f) - 0.5f;
        float overlap = exp2Near(d * 2.0f);
        overlap = overlap * overlap * overlap * overlap;
        overlap = overlap * exp2Near(d * 1.2f) * exp2Near(d * 1.2f); // 2^(10.4 d)
        float interval = len / overlap;
        if (interval < 16.0f)
            interval = 16.0f;
        satSpacing_ = 0.0f;
        if (interval < len * (1.0f / static_cast<float>(kGrains)))
        {
            interval = len * (1.0f / static_cast<float>(kGrains));
            satSpacing_ = kSatSpacing;
        }
        const float ov = overlap > static_cast<float>(kGrains) ? static_cast<float>(kGrains) : overlap;
        const float rs = std::sqrt(ov);
        if (interval_ > 0.0f && countdown_ > 0.0f)
            countdown_ *= interval / interval_; // keep the next grain's place
        grainLen_ = len;
        interval_ = interval;
        normCoherent_ = ov > 1.0f ? 1.0f / (rs * std::sqrt(rs)) : 1.0f; // 1 / overlap^0.75
        normScattered_ = ov > 1.0f ? 0.82f / std::sqrt(rs) : 1.0f - 0.18f * ov; // 0.82 / overlap^0.25
        key_ = key;
    }
    // Level: coherent … scattered; coherence falls with SPRAY, SPREAD's detune over a grain, and SPEED drifting from
    // the grains' own speed over one grain interval.
    float level;
    {
        float coh = 1.0f - static_cast<float>(k[Spray]) * (1.0f / 8.0f);
        const float xs = static_cast<float>(k[Spread]) * (1.0f / 127.0f);
        const float c2 = 1.0f - xs * xs * grainLen_ * (693.0f / fs);
        const float dl = static_cast<float>(k[Speed]) * (1.0f / 32.0f) - b.ratio;
        const float c3 = 1.0f - (dl < 0.0f ? -dl : dl) * interval_ * (1.0f / 64.0f);
        coh = clampf(coh, 0.0f, 1.0f) * clampf(c2, 0.0f, 1.0f) * clampf(c3, 0.0f, 1.0f);
        level = normScattered_ + (normCoherent_ - normScattered_) * coh;
    }

    const bool turned = playing_ && b.reverse != reverse_;
    if (turned)
        turn(b, length);
    else if (! playing_) // a new note: the cloud starts at the region's start on the note's frame
    {
        for (auto& g : g_)
            g.on = false;
        norm_ = level;
        scanOff_ = 0.0;
        countdown_ = 0.0f;
        jit_ = 0.0f;
    }
    playing_ = true;
    reverse_ = b.reverse;

    const double head = wrap(lo + scanOff_, lo, length);
    const double headRate = static_cast<double>(k[Speed]) * (1.0 / 32.0);
    scanOff_ = base::fmodNear(scanOff_ + headRate * static_cast<double>(n), length);

    float spacing = static_cast<float>(k[Jitter]) * (1.0f / 127.0f) * 0.9f;
    if (spacing < satSpacing_)
        spacing = satSpacing_;

    // The grains: first the ones already playing (freeAt = the frame each grain is free from), then new ones, each on
    // its own frame: when due, or with every grain busy, the frame one comes free.
    alignas(16) float tL[kChunk], tR[kChunk];
    float* const t[2] = {tL, tR};
    const bool stereo = b.buf->channels >= 2;
    int freeAt[kGrains];
    int next = 0;
    bool any = false;
    for (;;)
    {
        Grain* g;
        int idx;
        if (next < kGrains)
        {
            idx = next++;
            g = &g_[static_cast<std::size_t>(idx)];
            if (! g->on)
            {
                freeAt[idx] = 0;
                continue;
            }
        }
        else
        {
            if (! (countdown_ + jit_ < static_cast<float>(n)))
                break;
            int due = static_cast<int>(countdown_ + jit_), best = n;
            if (due < 0)
                due = 0;
            idx = -1;
            for (int i = 0; i < kGrains; ++i)
                if (freeAt[i] < best)
                {
                    best = freeAt[i];
                    idx = i;
                }
            if (idx < 0) // every grain busy to the block's end
            {
                countdown_ = static_cast<float>(n);
                jit_ = 0.0f;
                break;
            }
            g = &g_[static_cast<std::size_t>(idx)];
            if (best > due) // late: the next grain is timed from here
            {
                due = best;
                countdown_ = static_cast<float>(due);
            }
            spawn(*g, k, b, due != 0 ? wrap(head + headRate * static_cast<double>(due), lo, length) : head, length, due);
            countdown_ += interval_ * (1.0f + spacing * random()); // JITTER: uneven spacing
            jit_ = (random() + 1.0f) * (0.5f * kStartJitter);
        }
        any = true;
        int o = g->delay;
        g->delay = 0;
        while (o < n && g->age < g->len)
        {
            int m = n - o;
            if (m > kChunk)
                m = kChunk;
            if (m > g->len - g->age)
                m = g->len - g->age;
            const Fixed last = g->pos + g->step * (m - 1);
            if (! readable(b, g->pos, last, g->step))
            {
                g->age = g->len;
                break;
            }
            readFrames(b.buf, g->pos, g->step, b.interp, t, m);
            g->pos = last + g->step;
            mixWindow(out[0] + o, out[1] + o, tL, stereo ? tR : tL, m, g->age, g->inv, g->gl, g->gr);
            g->age += m;
            o += m;
        }
        if (g->age >= g->len)
        {
            g->on = false;
            freeAt[idx] = o < n ? o : n;
        }
        else
            freeAt[idx] = n;
    }
    countdown_ -= static_cast<float>(n);

    // The level ramp: a quarter of the way per 64 frames towards this overlap's level; not looping: down to 0 over
    // the last kEndFade frames before the note's play position reaches the region's edge.
    g0 = norm_;
    g1 = level;
    {
        const float d = g1 - g0;
        if (d > 1e-4f || d < -1e-4f)
        {
            const float c = static_cast<float>(n) * (1.0f / 256.0f);
            g1 = g0 + d * (c < 1.0f ? c : 1.0f);
        }
    }
    norm_ = g1;
    float fade0 = 1.0f, fade1 = 1.0f;
    if (! b.loop)
    {
        const double adv = b.edge0 - b.edge1;
        if (adv > 0.0 && adv < static_cast<double>(1 << 20))
        {
            const float span = static_cast<float>(adv) * (kEndFade / static_cast<float>(n));
            const float d0 = static_cast<float>(b.edge0), d1 = static_cast<float>(b.edge1);
            if (d1 < span)
            {
                const float is = 1.0f / span;
                fade0 = clampf(d0 * is, 0.0f, 1.0f);
                fade1 = clampf(d1 * is, 0.0f, 1.0f);
            }
        }
    }
    g0 *= turned ? edgeFade_ : fade0; // turned: the other edge's level is reached over this block
    g1 *= fade1;
    edgeFade_ = fade1;
    headPos_ = wrap(lo + scanOff_, lo, length);
    if (b.reverse)
    {
        headPos_ = lo + base::toDouble(b.end) - 1.0 - headPos_;
        headPos_ = headPos_ > lo ? headPos_ : lo; // a cloud between its last frame and the region's edge
    }
    return any;
}

int GrainCloud::grains(float* pos, float* alpha, int max) const noexcept
{
    int n = 0;
    for (const auto& g : g_)
    {
        if (n >= max)
            break;
        if (! g.on || g.len <= 0)
            continue;
        const float a = static_cast<float>(g.age) * g.inv;
        pos[n] = static_cast<float>(kernels::fromFixed(g.pos));
        alpha[n] = 4.0f * a * (1.0f - a);
        ++n;
    }
    return n;
}
} // namespace engine::voice::grain
