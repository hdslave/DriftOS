// TIME STRETCH WAVE's table builder and oscillator (WaveTable.h): ported from tristantinus's SP-16 APP, its own code.
#include "engine/voice/wave/WaveTable.h"

#include "base/IntMath.h"
#include "base/NearMath.h"
#include "base/simd/F32x4.h"
#include "engine/Block.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <numbers>

namespace engine::voice::wave
{
namespace
{
using Complex = std::complex<double>;

// In-place radix-2 FFT (n a power of two); the inverse uses conjugate twiddles and does not scale.
void fft(Complex* a, int n, bool inverse) noexcept
{
    for (int i = 1, j = 0; i < n; ++i)
    {
        int bit = n >> 1;
        for (; (j & bit) != 0; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[i], a[j]);
    }
    for (int len = 2; len <= n; len <<= 1)
    {
        const double angle = 2.0 * std::numbers::pi / len * (inverse ? 1.0 : -1.0);
        const Complex wl(std::cos(angle), std::sin(angle));
        for (int i = 0; i < n; i += len)
        {
            Complex w(1.0);
            for (int k = 0; k < len / 2; ++k)
            {
                const Complex u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

// The region's frames [from, from + n) as mono (stereo summed (L + R) / 2), through the voices' sample reader.
void readMono(const SampleBuffer* buf, std::int64_t from, std::int64_t n, double* out)
{
    alignas(16) float l[kBlockFrames], r[kBlockFrames];
    float* dst[2] = {l, r};
    const bool stereo = buf->channels > 1;
    for (std::int64_t at = 0; at < n; at += kBlockFrames)
    {
        const int m = static_cast<int>(std::min<std::int64_t>(kBlockFrames, n - at));
        readFrames(buf, kernels::toFixed(static_cast<double>(from + at)), kernels::kOne, InterpolatorKind::Hermite4,
                   dst, m);
        for (int i = 0; i < m; ++i)
            out[at + i] = stereo ? 0.5 * (static_cast<double>(l[i]) + static_cast<double>(r[i])) : static_cast<double>(l[i]);
    }
}

// MORPH: x 0 … 1 between two frames → the blend (w 1 = linear, 0 = the nearest frame).
inline float shape(float x, float w) noexcept
{
    x = x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
    if (w >= 0.999f)
        return x;
    if (w <= 0.001f)
        return x < 0.5f ? 0.0f : 1.0f;
    const float b = (x - 0.5f) / w + 0.5f;
    return b < 0.0f ? 0.0f : (b > 1.0f ? 1.0f : b);
}

// The first level whose top harmonic stays at or below half the engine rate.
inline int pickLevel(float cyclesPerFrame) noexcept
{
    int j = 0;
    while (static_cast<float>(levelHarmonics(j)) * cyclesPerFrame > 0.5f && j < kLevels - 1)
        ++j;
    return j;
}

// The phase's index shift for a level (phase >> shift = table index).
inline int shiftOf(int level) noexcept
{
    int sh = 32;
    for (int q = levelSize(level); q > 1; q >>= 1)
        --sh;
    return sh;
}
} // namespace

namespace wavek
{
namespace
{
constexpr float kFrac = 1.0f / 65536.0f; // the phase's 16 fraction bits below the table index

inline float hermite(const float* x, std::uint32_t k, float f) noexcept
{
    const int i = static_cast<int>(k);
    const float xm = x[i - 1], x0 = x[i], x1 = x[i + 1], x2 = x[i + 2];
    const float c1 = 0.5f * (x1 - xm), c2 = xm - 2.5f * x0 + 2.0f * x1 - 0.5f * x2,
                c3 = 0.5f * (x2 - xm) + 1.5f * (x0 - x1);
    return ((c3 * f + c2) * f + c1) * f + x0;
}

using base::simd::F32x4;
using base::simd::I32x4;

// hermite() at four phases: rows are the taps x[k − 1 … k + 2] of each lane; transposed, row m holds tap m of every
// lane. The same operations in the same order as the scalar one.
APP_ALWAYS_INLINE F32x4 hermite4(const float* x, const std::uint32_t (&k)[4], F32x4 f) noexcept
{
    F32x4 xm = F32x4::load(x + k[0] - 1), x0 = F32x4::load(x + k[1] - 1);
    F32x4 x1 = F32x4::load(x + k[2] - 1), x2 = F32x4::load(x + k[3] - 1);
    base::simd::transpose4(xm, x0, x1, x2);
    const F32x4 c1 = (x1 - xm) * 0.5f;
    const F32x4 c2 = xm - x0 * 2.5f + x1 * 2.0f - x2 * 0.5f;
    const F32x4 c3 = (x2 - xm) * 0.5f + (x0 - x1) * 1.5f;
    return ((c3 * f + c2) * f + c1) * f + x0;
}

// g[i] = the reference's running value before frame i: v, v + d, (v + d) + d, … One rounded add per frame, so a ramp
// is laid out frame by frame; a steady value (d = 0) is v, then v + d for every later frame.
inline void runningValue(float* g, int n, float v, float d) noexcept
{
    if (d == 0.0f)
    {
        const F32x4 rest = F32x4::splat(v + d);
        for (int i = 0; i < n; i += 4)
            rest.store(g + i);
        g[0] = v;
        return;
    }
    for (int i = 0; i < n; ++i)
    {
        g[i] = v;
        v += d;
    }
}
} // namespace

namespace scalar
{
void tap(const float* a, const float* b, int sh, std::uint32_t ph, std::uint32_t inc, float blend, float dBlend,
         float w, float dw, float* out, int n) noexcept
{
    const int fs = sh - 16;
    if (a == b || (blend == 0.0f && dBlend == 0.0f))
    {
        for (int i = 0; i < n; ++i)
        {
            const std::uint32_t k = ph >> sh;
            const float f = static_cast<float>((ph >> fs) & 0xffffu) * kFrac;
            out[i] += w * hermite(a, k, f);
            ph += inc;
            w += dw;
        }
        return;
    }
    for (int i = 0; i < n; ++i)
    {
        const std::uint32_t k = ph >> sh;
        const float f = static_cast<float>((ph >> fs) & 0xffffu) * kFrac;
        const float x = hermite(a, k, f), y = hermite(b, k, f);
        out[i] += w * (x + (y - x) * blend);
        ph += inc;
        blend += dBlend;
        w += dw;
    }
}

void spread(const float* oscA, const float* oscB, float nearGain, float farGain, float* outL, float* outR,
            int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        outL[i] = nearGain * oscA[i] + farGain * oscB[i];
        outR[i] = farGain * oscA[i] + nearGain * oscB[i];
    }
}
} // namespace scalar

namespace vector
{
void tap(const float* a, const float* b, int sh, std::uint32_t ph, std::uint32_t inc, float blend, float dBlend,
         float w, float dw, float* out, int n) noexcept
{
    if (n > kBlockFrames) // more than the block this is laid out for: the reference (no caller asks for it)
    {
        scalar::tap(a, b, sh, ph, inc, blend, dBlend, w, dw, out, n);
        return;
    }
    if (n <= 0)
        return;
    const int fs = sh - 16;
    const bool single = a == b || (blend == 0.0f && dBlend == 0.0f);
    alignas(16) float wv[kBlockFrames], bv[kBlockFrames];
    runningValue(wv, n, w, dw);
    if (! single)
        runningValue(bv, n, blend, dBlend);
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        const std::uint32_t p0 = ph + inc * static_cast<std::uint32_t>(i), p1 = p0 + inc, p2 = p1 + inc;
        const std::uint32_t p3 = p2 + inc;
        const std::uint32_t k[4] = {p0 >> sh, p1 >> sh, p2 >> sh, p3 >> sh};
        const auto frac = [fs](std::uint32_t p) noexcept { return static_cast<int>((p >> fs) & 0xffffu); };
        const F32x4 f = toFloat(I32x4::set(frac(p0), frac(p1), frac(p2), frac(p3))) * kFrac;
        F32x4 x = hermite4(a, k, f);
        if (! single)
            x = x + (hermite4(b, k, f) - x) * F32x4::load(bv + i);
        (F32x4::load(out + i) + F32x4::load(wv + i) * x).store(out + i);
    }
    for (; i < n; ++i)
    {
        const std::uint32_t p = ph + inc * static_cast<std::uint32_t>(i), k = p >> sh;
        const float f = static_cast<float>((p >> fs) & 0xffffu) * kFrac;
        float x = hermite(a, k, f);
        if (! single)
            x = x + (hermite(b, k, f) - x) * bv[i];
        out[i] += wv[i] * x;
    }
}

void spread(const float* oscA, const float* oscB, float nearGain, float farGain, float* outL, float* outR,
            int n) noexcept
{
    const F32x4 vn = F32x4::splat(nearGain), vf = F32x4::splat(farGain);
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        const F32x4 va = F32x4::load(oscA + i), vb = F32x4::load(oscB + i);
        (vn * va + vf * vb).store(outL + i);
        (vf * va + vn * vb).store(outR + i);
    }
    for (; i < n; ++i)
    {
        outL[i] = nearGain * oscA[i] + farGain * oscB[i];
        outR[i] = farGain * oscA[i] + nearGain * oscB[i];
    }
}
} // namespace vector
} // namespace wavek

std::unique_ptr<WaveTable> build(const SampleBuffer* buf, std::int64_t start, std::int64_t length, int size)
{
    if (buf == nullptr || buf->frames < 2)
        return nullptr;
    const std::int64_t total = buf->frames;
    start = std::clamp<std::int64_t>(start, 0, total - 2);
    if (length < 2 || start + length > total)
        length = total - start;
    if (length < 2)
        return nullptr;
    size = clampKnob(FrameSize, size);
    const std::int64_t fl = frameLength(size, length);
    if (fl < 2)
        return nullptr;
    const std::int64_t all = std::max<std::int64_t>(1, length / fl);
    const int n = static_cast<int>(std::min<std::int64_t>(all, kMaxFrames));
    auto t = std::make_unique<WaveTable>(); // rt-ok: the table builder (a worker thread, never the audio thread)
    t->contentId = buf->contentId;
    t->sourceFrames = total;
    t->start = start;
    t->length = length;
    t->frameLength = fl;
    t->available = all;
    t->sizeKnob = size;
    t->frames = n;
    t->data.assign(static_cast<std::size_t>(n) * kStride, 0.0f);
    int p2 = 1;
    while (p2 < fl)
        p2 <<= 1;
    std::vector<double> x(static_cast<std::size_t>(fl));
    std::vector<Complex> spectrum(static_cast<std::size_t>(p2)), level(static_cast<std::size_t>(kLevel0));
    const int maxHarmonic = std::min(p2 / 2 - 1, kTopHarmonic);
    for (int f = 0; f < n; ++f)
    {
        readMono(buf, t->frameStart(f), fl, x.data()); // frameStart(f) + fl ≤ start + length ≤ the sample's frames
        if (p2 == fl)
            for (int i = 0; i < p2; ++i)
                spectrum[static_cast<std::size_t>(i)] = x[static_cast<std::size_t>(i)];
        else // a periodic Catmull-Rom resize up to the power of two
            for (int i = 0; i < p2; ++i)
            {
                const double pos = static_cast<double>(i) * static_cast<double>(fl) / static_cast<double>(p2);
                const auto k = static_cast<std::int64_t>(pos);
                const double u = pos - static_cast<double>(k);
                const auto at = [&](std::int64_t q) {
                    q %= fl;
                    if (q < 0)
                        q += fl;
                    return x[static_cast<std::size_t>(q)];
                };
                const double xm = at(k - 1), x0 = at(k), x1 = at(k + 1), x2 = at(k + 2);
                spectrum[static_cast<std::size_t>(i)] =
                    x0 + 0.5 * u * (x1 - xm + u * (2.0 * xm - 5.0 * x0 + 4.0 * x1 - x2 + u * (3.0 * (x0 - x1) + x2 - xm)));
            }
        fft(spectrum.data(), p2, false);
        for (int j = 0; j < kLevels; ++j)
        {
            const int sz = levelSize(j), h = std::min(levelHarmonics(j), maxHarmonic);
            std::fill(level.begin(), level.begin() + sz, Complex(0.0));
            for (int k = 1; k <= h; ++k) // harmonics 1 … h (no DC)
            {
                const Complex c = spectrum[static_cast<std::size_t>(k)] / static_cast<double>(p2);
                level[static_cast<std::size_t>(k)] = c;
                level[static_cast<std::size_t>(sz - k)] = std::conj(c);
            }
            fft(level.data(), sz, true);
            float* out = t->data.data() + static_cast<std::size_t>(f) * kStride + levelOffset(j);
            for (int i = 0; i < sz; ++i)
                out[i] = static_cast<float>(level[static_cast<std::size_t>(i)].real());
            out[-1] = out[sz - 1]; // the guards
            out[sz] = out[0];
            out[sz + 1] = out[1];
            out[sz + 2] = out[2 % sz];
        }
    }
    return t;
}

void WaveOsc::reset() noexcept
{
    ph_[0] = 0;
    ph_[1] = 0x40000000u; // the second oscillator a quarter cycle later
    scanOff_ = 0.0f;
    pos_ = -1.0f;
    std::memset(lp_, 0, sizeof lp_);
    toneKey_ = -1;
    level_ = -1;
    cut_ = 1.0f;
}

void WaveOsc::render(const WaveTable& t, const Knobs& knobs, float cps, float rate, float* outL, float* outR,
                     int n) noexcept
{
    n = std::clamp(n, 0, kBlockFrames);
    const int frames = t.frames;
    if (frames <= 0 || n <= 0 || ! (rate > 0.0f))
    {
        std::memset(outL, 0, sizeof(float) * static_cast<std::size_t>(n));
        std::memset(outR, 0, sizeof(float) * static_cast<std::size_t>(n));
        return;
    } // else both are written whole below
    const auto fN = static_cast<float>(frames);
    // The position: POSITION plus the scan's offset, in frames; a scan wraps round, else the position is clamped.
    const float base = static_cast<float>(knobs[Position]) * (1.0f / 127.0f) * static_cast<float>(frames - 1);
    if (const int sc = knobs[Scan]; sc != 0)
    {
        const float sweeps = scanSweeps_.get(sc, [](int scan) noexcept { // one exp2 per SCAN value, not per block
            return 0.03f * std::exp2(static_cast<float>((scan < 0 ? -scan : scan) - 1) * (7.0f / 63.0f)) *
                   (scan < 0 ? -1.0f : 1.0f);
        });
        scanOff_ = base::fmodNear(scanOff_ + sweeps * fN * static_cast<float>(n) / rate, fN);
        if (scanOff_ < 0.0f)
            scanOff_ += fN;
    }
    const bool wrap = scanOff_ != 0.0f;
    float p1 = base + scanOff_;
    if (wrap)
        p1 = p1 >= fN ? p1 - fN : p1;
    else if (p1 > fN - 1.0f)
        p1 = fN - 1.0f;
    float p0 = pos_ >= 0.0f && pos_ < fN ? pos_ : p1; // a new note, or a table with fewer frames: no glide
    // The scan's movement inside one block stays continuous: p1 unwrapped next to p0 when it wrapped round.
    if (wrap && frames > 1)
    {
        if (p1 - p0 > fN * 0.5f)
            p1 -= fN;
        else if (p0 - p1 > fN * 0.5f)
            p1 += fN;
    }
    pos_ = p1 < 0.0f ? p1 + fN : (p1 >= fN ? p1 - fN : p1);
    const float morph = static_cast<float>(knobs[Morph]) * (1.0f / 127.0f);
    const auto frameOf = [&](float p, int& fa, int& fb, float& x) {
        if (p < 0.0f)
            p += fN;
        int a = static_cast<int>(p);
        x = p - static_cast<float>(a);
        a = base::modNear(a, frames); // a % frames (a < 2 · frames: no division)
        fa = a;
        fb = base::modNear(a + 1, frames);
        if (! wrap && a == frames - 1)
        {
            fb = a;
            x = 0.0f;
        }
    };
    // Oscillators: DETUNE 0 = one; else two at ∓d/2 cents (x², up to ±25 cents).
    const int dt = knobs[Detune];
    const int oscs = dt > 0 ? 2 : 1;
    float c[2] = {cps, cps};
    if (dt > 0)
    {
        const float r = detuneRatio_.get(dt, [](int detune) noexcept { // one exp2 per DETUNE value, not per block
            const float cents = 25.0f * static_cast<float>(detune * detune) / (127.0f * 127.0f);
            return std::exp2(cents / 1200.0f);
        });
        c[0] = cps / r;
        c[1] = cps * r;
    }
    // The level: a change (the pitch crossed an octave boundary) crossfades old → new over this block.
    const int j = pickLevel(c[oscs - 1]);
    const int levels[2] = {level_ < 0 ? j : level_, j};
    const int nl = levels[0] != levels[1] ? 2 : 1;
    level_ = j;
    alignas(16) float bufA[kBlockFrames], bufB[kBlockFrames];
    float* ob[2] = {bufA, bufB};
    int fa0 = 0, fb0 = 0, fa1 = 0, fb1 = 0;
    float x0 = 0.0f, x1 = 0.0f;
    frameOf(p0, fa0, fb0, x0);
    frameOf(p1, fa1, fb1, x1);
    const bool same = fa0 == fa1;
    const float inv = 1.0f / static_cast<float>(n);
    for (int o = 0; o < oscs; ++o)
    {
        float* out = ob[o];
        std::memset(out, 0, sizeof(float) * static_cast<std::size_t>(n));
        const auto inc = static_cast<std::uint32_t>(static_cast<double>(c[o]) * 4294967296.0);
        for (int li = 0; li < nl; ++li)
        {
            const int lv = levels[nl == 1 ? 1 : li], sh = shiftOf(lv);
            const float w0 = nl == 1 ? 1.0f : (li == 0 ? 1.0f : 0.0f), dw = nl == 1 ? 0.0f : (li == 0 ? -inv : inv);
            if (same)
            {
                const float b0 = shape(x0, morph), b1 = shape(x1, morph);
                wavek::vector::tap(t.level(fa0, lv), t.level(fb0, lv), sh, ph_[o], inc, b0, (b1 - b0) * inv, w0, dw,
                                   out, n);
            }
            else if (nl == 1) // moved to another frame pair: crossfade the two
            {
                wavek::vector::tap(t.level(fa0, lv), t.level(fb0, lv), sh, ph_[o], inc, shape(x0, morph), 0.0f, 1.0f,
                                   -inv, out, n);
                wavek::vector::tap(t.level(fa1, lv), t.level(fb1, lv), sh, ph_[o], inc, shape(x1, morph), 0.0f, 0.0f,
                                   inv, out, n);
            }
            else // both at once: the old pair on the old level → the new pair on the new level
                wavek::vector::tap(li == 0 ? t.level(fa0, lv) : t.level(fa1, lv),
                                   li == 0 ? t.level(fb0, lv) : t.level(fb1, lv), sh, ph_[o], inc,
                                   shape(li == 0 ? x0 : x1, morph), 0.0f, w0, dw, out, n);
        }
        ph_[o] += inc * static_cast<std::uint32_t>(n);
    }
    if (oscs == 1)
    {
        std::memcpy(outL, bufA, sizeof(float) * static_cast<std::size_t>(n));
        std::memcpy(outR, bufA, sizeof(float) * static_cast<std::size_t>(n));
    }
    else // the spread: oscillator 1 left, oscillator 2 right
    {
        constexpr float kEqual = 0.7071f;
        const float spread = 0.5f * static_cast<float>(dt) / 127.0f;
        const float gn = kEqual, gf = kEqual * (1.0f - spread);
        wavek::vector::spread(bufA, bufB, gn, gf, outL, outR, n);
    }
    // TONE: two one-pole low-pass stages (12 dB / oct); 127 = off.
    const int tone = knobs[Tone];
    if (tone < 127)
    {
        if (toneKey_ < 0) // switched on: no jump
        {
            lp_[0][0] = lp_[0][1] = outL[0];
            lp_[1][0] = lp_[1][1] = outR[0];
        }
        if (tone != toneKey_)
        {
            const float fc = 20.0f * std::exp2(static_cast<float>(tone) * (10.0f / 127.0f));
            cut_ = 1.0f - std::exp(-2.0f * std::numbers::pi_v<float> * fc / rate);
            toneKey_ = tone;
        }
        const float a = cut_;
        float l0 = lp_[0][0], l1 = lp_[0][1], r0 = lp_[1][0], r1 = lp_[1][1];
        for (int i = 0; i < n; ++i)
        {
            l0 += a * (outL[i] - l0);
            l1 += a * (l0 - l1);
            outL[i] = l1;
            r0 += a * (outR[i] - r0);
            r1 += a * (r0 - r1);
            outR[i] = r1;
        }
        lp_[0][0] = l0;
        lp_[0][1] = l1;
        lp_[1][0] = r0;
        lp_[1][1] = r1;
    }
    else
    {
        toneKey_ = -1;
        std::memset(lp_, 0, sizeof lp_);
    }
}
} // namespace engine::voice::wave
