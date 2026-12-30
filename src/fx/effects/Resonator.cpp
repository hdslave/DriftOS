// Resonator — see Resonator.h.
#include "fx/effects/Resonator.h"

#include "dsp/kernels/delay_kernels.h"
#include "dsp/kernels/dynamics_math.h"
#include "dsp/kernels/vec_math.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numbers>

namespace fx
{
namespace
{
constexpr int kN = base::kBlockFrames;
static_assert(kN % 4 == 0);
using F = base::simd::F32x4;
using dsp::delay::rintIdx;

constexpr float kChordTable[Resonator::kChords][Resonator::kVoices] = {
    {0.0f, 0.1f, -0.1f, 0.03f},  // UNISON (±10 cents)
    {0.0f, 12.0f, 24.0f, 36.0f}, // OCTAVES
    {0.0f, 7.0f, 12.0f, 19.0f},  // FIFTHS
    {0.0f, 4.0f, 7.0f, 12.0f},   // MAJOR
    {0.0f, 3.0f, 7.0f, 12.0f},   // MINOR
    {0.0f, 5.0f, 7.0f, 12.0f},   // SUS4
    {0.0f, 4.0f, 7.0f, 11.0f},   // MAJ7
    {0.0f, 3.0f, 7.0f, 10.0f},   // MIN7
};
constexpr const char* kChordNames[Resonator::kChords] = {"UNISON", "OCTAVES", "FIFTHS", "MAJOR",
                                                         "MINOR",  "SUS4",    "MAJ7",   "MIN7"};
constexpr float kSpreadSign[Resonator::kVoices] = {1.0f, -1.0f, 1.0f, -1.0f}; // the voices detune in turn

// atan(y/x) in the first quadrant. Reduce the argument to at most
// tan(pi/8) before the odd series. The first omitted term is < 4e-17.
double phase(double y, double x) noexcept
{
    constexpr double edge = std::numbers::sqrt2 - 1.0;
    double t = 0, offset = 0;
    if (y <= x * edge)
        t = y / x;
    else if (x <= y * edge)
    {
        offset = std::numbers::pi / 2.0;
        t = -x / y;
    }
    else
    {
        offset = std::numbers::pi / 4.0;
        t = (y - x) / (y + x);
    }
    static constexpr auto terms = [] {
        std::array<double, 19> a{};
        for (std::size_t i = 0; i < a.size(); ++i)
            a[i] = 1.0 / static_cast<double>(2 * i + 1);
        return a;
    }();
    const double z = -t * t;
    double v = terms.back();
    for (int i = 17; i >= 0; --i)
        v = terms[static_cast<std::size_t>(i)] + z * v;
    return offset + t * v;
}

// Design both fractional read positions in the same small code path.
// Keep libm for extreme rates and near a float or whole-sample boundary.
APP_NOINLINE double readAge(double p, double a) noexcept
{
    const double w = 2.0 * dsp::delay::kPi / p;
    if (w > 0.0 && w <= 1.3 && a >= 0.0 && a <= 0.995)
    {
        // Half-angle identities cancel the common (1 + t²) factor
        // from the sine and cosine in the low-pass phase.
        const double t = dsp::dynamics::tanDoubleAngle(0.25 * w);
        const double angle = phase(2.0 * a * t, (1.0 - a) + (1.0 + a) * t * t);
        const double age = p - angle / w;
        const double frac = age - static_cast<double>(static_cast<int>(age));
        const double margin = 1.0e-13 * p;
        if (frac > margin && frac < 1.0 - margin &&
            static_cast<float>(frac - margin) == static_cast<float>(frac + margin))
            return age;
    }
    return p - std::atan2(a * std::sin(w), 1.0 - a * std::cos(w)) / w;
}

// The feedback and excitation must both round correctly. Near unity, the
// subtraction in 1-g² magnifies small errors, so keep the original power
// there and whenever either float is close to a rounding boundary.
struct LoopGains
{
    float feedback, input;
};
LoopGains loopGains(double exponent) noexcept
{
    if (exponent >= -4.0 && exponent <= -0.001)
    {
        constexpr double log2Ten = std::numbers::log2e * std::numbers::ln10;
        const double gain = dsp::dynamics::exp2Normal(exponent * log2Ten);
        const double input = std::sqrt(1.0 - gain * gain);
        if (dsp::dynamics::roundsSafely(gain) && dsp::dynamics::roundsSafely(input))
            return {static_cast<float>(gain), static_cast<float>(input)};
    }
    const double g = std::pow(10.0, exponent);
    return {static_cast<float>(g), static_cast<float>(std::sqrt(1.0 - g * g))};
}
} // namespace

// ---------------------------------------------------------------------------------------------------- laws

int Resonator::note(float v) noexcept
{
    return rintIdx(kMinNote, kMaxNote + 1, v);
}
int Resonator::chord(float v) noexcept
{
    return rintIdx(0, kChords, v);
}
float Resonator::decaySec(float v) noexcept
{
    return dsp::dynamics::scaledPowF(0.05, 200.0, static_cast<double>(rintIdx(0, 101, v)) / 100.0);
}
float Resonator::brightHz(float v) noexcept
{
    return dsp::dynamics::scaledPowF(500.0, 32.0, static_cast<double>(rintIdx(0, 101, v)) / 100.0);
}
int Resonator::percent(float v) noexcept
{
    return rintIdx(0, 101, v);
}
float Resonator::chordSemis(int c, int voice) noexcept
{
    c = c < 0 ? 0 : (c >= kChords ? kChords - 1 : c);
    voice = voice < 0 ? 0 : (voice >= kVoices ? kVoices - 1 : voice);
    return kChordTable[c][voice];
}
const char* Resonator::chordName(int c) noexcept
{
    return kChordNames[c < 0 ? 0 : (c >= kChords ? kChords - 1 : c)];
}

// ---------------------------------------------------------------------------------------------------- set-up

void Resonator::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    int len = 64;
    const double need = sampleRate / static_cast<double>(kLowestHz) + 4.0;
    while (static_cast<double>(len) < need)
        len *= 2;
    len_ = len;
    for (auto& b : buf_)
    {
        b = std::make_unique<float[]>(static_cast<std::size_t>(4 * len_)); // rt-ok: prepare(), message thread
        std::memset(b.get(), 0, sizeof(float) * static_cast<std::size_t>(4 * len_));
    }
    dcR_ = static_cast<float>(1.0 - 2.0 * dsp::delay::kPi * static_cast<double>(kDcHz) / sampleRate);
    reset();
}

void Resonator::clearState() noexcept
{
    w_ = 0;
    fill_ = 0;
    for (int ch = 0; ch < 2; ++ch)
    {
        for (float& l : lp_[ch])
            l = 0.0f;
        dcX_[ch] = dcY_[ch] = 0.0f;
    }
}

void Resonator::reset() noexcept
{
    for (auto& v : lastV_)
        v = -1.0f;
    lastNote_ = lastChord_ = lastSpread_ = lastDecay_ = lastBrightness_ = -1;
    ageDirty_ = gainDirty_ = true;
    targets(true);
    tune();
    clearState();
}

void Resonator::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < base::kKnobs)
        v_[index] = value01;
}

void Resonator::setOption(int which, int value) noexcept
{
    if (which == kClearState && value != 0)
        clearState();
}

void Resonator::targets(bool snap) noexcept
{
    if (v_[0] != lastV_[0] || v_[1] != lastV_[1] || v_[4] != lastV_[4])
    {
        lastV_[0] = v_[0];
        lastV_[1] = v_[1];
        lastV_[4] = v_[4];
        const int n = note(v_[0]), c = chord(v_[1]), spreadStep = percent(v_[4]);
        if (lastNote_ != n || lastChord_ != c || lastSpread_ != spreadStep)
        {
            gliding_ = ! snap;
            const bool chordOnly = lastNote_ == n && lastSpread_ == spreadStep;
            const int oldChord = lastChord_;
            lastNote_ = n;
            lastChord_ = c;
            lastSpread_ = spreadStep;
            const double spread = static_cast<double>(kSpreadSemis) * static_cast<double>(spreadStep) / 100.0;
            for (int ch = 0; ch < 2; ++ch)
                for (int v = 0; v < kVoices; ++v)
                {
                    if (chordOnly && kChordTable[oldChord][v] == kChordTable[c][v])
                        continue;
                    if (ch == 1 && spreadStep == 0)
                    {
                        periodTgt_[ch][v] = periodTgt_[0][v];
                        continue;
                    }
                    const double side = (ch == 0 ? -1.0 : 1.0) * static_cast<double>(kSpreadSign[v]);
                    const double m = static_cast<double>(n) + static_cast<double>(kChordTable[c][v]) + side * spread;
                    periodTgt_[ch][v] = fs_ / (440.0 * std::pow(2.0, (m - 69.0) / 12.0));
                }
        }
    }
    if (v_[2] != lastV_[2])
    {
        lastV_[2] = v_[2];
        const int step = percent(v_[2]);
        if (lastDecay_ != step)
        {
            lastDecay_ = step;
            decay_ = static_cast<double>(decaySec(v_[2]));
            gainDirty_ = true;
        }
    }
    if (v_[3] != lastV_[3])
    {
        lastV_[3] = v_[3];
        const int step = percent(v_[3]);
        if (lastBrightness_ != step)
        {
            lastBrightness_ = step;
            bright_ = 1.0 - std::exp(-2.0 * dsp::delay::kPi * static_cast<double>(brightHz(v_[3])) / fs_);
            ageDirty_ = true;
        }
    }
    if (snap)
        for (int ch = 0; ch < 2; ++ch)
            for (int v = 0; v < kVoices; ++v)
                period_[ch][v] = periodTgt_[ch][v];
}

// The per-voice loop constants from the (gliding) periods: libm here, only while something moves.
void Resonator::tune() noexcept
{
    if (! gliding_ && ! ageDirty_ && ! gainDirty_)
        return;
    bool moving = false;
    if (gliding_)
    {
        gliding_ = false;
        for (int ch = 0; ch < 2; ++ch)
            for (int v = 0; v < kVoices; ++v)
            {
                const double d = periodTgt_[ch][v] - period_[ch][v];
                if (d == 0.0)
                    continue;
                moving = true;
                if (std::fabs(d) < 1.0e-3 * period_[ch][v])
                    period_[ch][v] = periodTgt_[ch][v];
                else
                {
                    period_[ch][v] += d * static_cast<double>(kGlide);
                    gliding_ = true;
                }
            }
    }
    if (! moving && ! ageDirty_ && ! gainDirty_)
        return;
    const double a = 1.0 - bright_, maxAge = static_cast<double>(len_ - 3);
    const auto update = [&]<bool Age, bool Gain>() noexcept {
        for (int ch = 0; ch < 2; ++ch)
            for (int v = 0; v < kVoices; ++v)
            {
                const double p = period_[ch][v];
                // A spread change can leave the two periods gliding separately
                // even after their targets coincide. Compare the live periods.
                if (ch == 1 && p == period_[0][v])
                {
                    if constexpr (Age)
                    {
                        age_[ch][v] = age_[0][v];
                        frac_[ch][v] = frac_[0][v];
                    }
                    if constexpr (Gain)
                    {
                        gain_[ch][v] = gain_[0][v];
                        inGain_[ch][v] = inGain_[0][v];
                    }
                    continue;
                }
                if constexpr (Age)
                {
                    double age = readAge(p, a);
                    age = age < 1.0 ? 1.0 : (age > maxAge ? maxAge : age);
                    // The clamp bounds the age to positive, int-sized ring indices.
                    // Truncation gives its floor without a libm call per moving string.
                    const int whole = static_cast<int>(age);
                    age_[ch][v] = whole;
                    frac_[ch][v] = static_cast<float>(age - whole);
                }
                if constexpr (Gain)
                {
                    const auto gains = loopGains(-3.0 * p / (fs_ * decay_));
                    gain_[ch][v] = gains.feedback;
                    inGain_[ch][v] = gains.input;
                }
            }
    };
    // The common pitch glide keeps the original fused loop. A decay or tone
    // edit at stable pitch computes only the constants it actually changes.
    if (moving || (ageDirty_ && gainDirty_))
        update.template operator()<true, true>();
    else if (ageDirty_)
        update.template operator()<true, false>();
    else
        update.template operator()<false, true>();
    ageDirty_ = gainDirty_ = false;
}

// ---------------------------------------------------------------------------------------------------- audio

void Resonator::process(float* left, float* right, const ProcessContext&) noexcept
{
    render(left, right, false);
}
void Resonator::processScalar(float* left, float* right) noexcept
{
    render(left, right, true);
}

void Resonator::render(float* left, float* right, bool reference) noexcept
{
    namespace vm = dsp::vmath;
    targets(false);
    tune();
    const bool fresh = fill_ < len_;

    // ½ · the voices' sum, soft-clipped, four samples per vector (the rows transposed)
    namespace s = base::simd;
    const F half = F::splat(kOutGain);
    const auto longer = [](const int (&ages)[kVoices]) { return *std::min_element(ages, ages + kVoices) >= 4; };
    if (! reference && ! fresh && longer(age_[0]) && longer(age_[1]))
    {
        strings(0, left);
        strings(1, right);
        w_ = w_ + kN < len_ ? w_ + kN : 0;
        for (float* const out : {left, right})
            for (int i = 0; i < kN; i += 4)
                vm::softClip(F::load(out + i) * half).store(out + i);
        return;
    }
    fresh ? run<true>(left, right) : run<false>(left, right);
    fill_ = fill_ + kN < len_ ? fill_ + kN : len_;
    for (int ch = 0; ch < 2; ++ch)
    {
        float* const out = ch == 0 ? left : right;
        for (int i = 0; i < kN; i += 4)
        {
            F a = F::load(rows_[ch][i]), b = F::load(rows_[ch][i + 1]), c = F::load(rows_[ch][i + 2]),
              d = F::load(rows_[ch][i + 3]);
            s::transpose4(a, b, c, d); // a = voice 0 of the four samples, …
            vm::softClip(((a + b) + (c + d)) * half).store(out + i);
        }
    }
}

namespace
{
// The next four samples of each voice's string, from[v] on (four floats apart): t[i] = the voices' samples i.
APP_ALWAYS_INLINE void nextFour(const float* (&from)[4], F (&t)[4]) noexcept
{
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    F a, b, c, d;
    constexpr int kStep = 4 * sizeof(float);
    asm("vld1.32 {%e[a][0]}, [%[p0]], %[s]\n\t"
        "vld1.32 {%e[b][0]}, [%[p0]], %[s]\n\t"
        "vld1.32 {%e[c][0]}, [%[p0]], %[s]\n\t"
        "vld1.32 {%e[d][0]}, [%[p0]], %[s]\n\t"
        "vld1.32 {%e[a][1]}, [%[p1]], %[s]\n\t"
        "vld1.32 {%e[b][1]}, [%[p1]], %[s]\n\t"
        "vld1.32 {%e[c][1]}, [%[p1]], %[s]\n\t"
        "vld1.32 {%e[d][1]}, [%[p1]], %[s]\n\t"
        "vld1.32 {%f[a][0]}, [%[p2]], %[s]\n\t"
        "vld1.32 {%f[b][0]}, [%[p2]], %[s]\n\t"
        "vld1.32 {%f[c][0]}, [%[p2]], %[s]\n\t"
        "vld1.32 {%f[d][0]}, [%[p2]], %[s]\n\t"
        "vld1.32 {%f[a][1]}, [%[p3]], %[s]\n\t"
        "vld1.32 {%f[b][1]}, [%[p3]], %[s]\n\t"
        "vld1.32 {%f[c][1]}, [%[p3]], %[s]\n\t"
        "vld1.32 {%f[d][1]}, [%[p3]], %[s]"
        : [a] "=&w"(a.v), [b] "=&w"(b.v), [c] "=&w"(c.v), [d] "=&w"(d.v), [p0] "+&r"(from[0]), [p1] "+&r"(from[1]),
          [p2] "+&r"(from[2]), [p3] "+&r"(from[3])
        : [s] "r"(kStep)
        : "memory");
    t[0] = a;
    t[1] = b;
    t[2] = c;
    t[3] = d;
#else
    for (int i = 0; i < 4; ++i)
        t[i] = F::set(from[0][4 * i], from[1][4 * i], from[2][4 * i], from[3][4 * i]);
    for (const float*& p : from)
        p += 16;
#endif
}
} // namespace

// run<false>() for one channel, four samples at a time: no string is shorter than that, so what it reads is written
// already. The voices' sums go where the input was. The same operations on every sample, in the same order.
void Resonator::strings(int ch, float* io) noexcept
{
    using base::simd::addProduct;
    float* const ring = buf_[ch].get();
    alignas(16) float in[kN]; // DC-blocked
    float x1 = dcX_[ch], y1 = dcY_[ch];
    for (int i = 0; i < kN; ++i)
    {
        y1 = io[i] - x1 + dcR_ * y1;
        x1 = io[i];
        in[i] = y1;
    }
    dcX_[ch] = x1;
    dcY_[ch] = y1;

    int at[kVoices]; // each voice's place in the ring, at the newer neighbour
    float before[kVoices];
    for (int v = 0; v < kVoices; ++v)
    {
        at[v] = w_ - age_[ch][v] + (w_ < age_[ch][v] ? len_ : 0);
        before[v] = ring[4 * (at[v] > 0 ? at[v] - 1 : len_ - 1) + v];
    }
    const F fraction = F::load(frac_[ch]), gain = F::load(gain_[ch]), inGain = F::load(inGain_[ch]);
    const F bright = F::splat(static_cast<float>(bright_));
    F prev = F::load(before), lp = F::load(lp_[ch]);
    const float* x = in;
    float* to = ring + 4 * w_;
    const auto four = [&](const F (&t)[4]) {
        F sum[4];
        for (int i = 0; i < 4; ++i, to += 4)
        {
            const F between = addProduct(t[i], prev - t[i], fraction);
            prev = t[i];
            lp = addProduct(lp, between - lp, bright);
            sum[i] = addProduct(F::splat(x[i]) * inGain, lp, gain);
            sum[i].store(to);
        }
        x += 4;
        base::simd::laneSums(sum[0], sum[1], sum[2], sum[3]).store(io);
        io += 4;
    };
    for (int left = kN / 4; left > 0;)
    {
        int runs = left; // until the first voice comes to the ring's end
        for (const int p : at)
            runs = std::min(runs, (len_ - p) >> 2);
        F t[4];
        if (runs == 0) // one of them goes round in these four
        {
            const int mask = len_ - 1; // len_ is a power of two
            const auto tap = [&](int i, int v) { return ring[4 * ((at[v] + i) & mask) + v]; };
            for (int i = 0; i < 4; ++i)
                t[i] = F::set(tap(i, 0), tap(i, 1), tap(i, 2), tap(i, 3));
            four(t);
            runs = 1;
        }
        else
        {
            const float* from[kVoices];
            for (int v = 0; v < kVoices; ++v)
                from[v] = ring + 4 * at[v] + v;
            for (int i = 0; i < runs; ++i)
            {
                nextFour(from, t);
                four(t);
            }
        }
        for (int& p : at)
            p = (p + 4 * runs) & (len_ - 1);
        left -= runs;
    }
    lp.store(lp_[ch]);
}

// The strings over one block. Fresh: fewer than len_ samples written since the clear, so a read older than that
// returns 0 (the ring holds the samples from before the clear).
template <bool Fresh> void Resonator::run(const float* left, const float* right) noexcept
{
    float* const bl = buf_[0].get();
    float* const br = buf_[1].get();
    const int len4 = 4 * len_, w = w_;
    // the read index of every voice (4·pos + v, the newer neighbour at age ⌊age⌋) and the older neighbour now
    int il[kVoices], ir[kVoices];
    float pl[kVoices], pr[kVoices];
    for (int v = 0; v < kVoices; ++v)
    {
        const int al = age_[0][v], ar = age_[1][v];
        int pos = w - al;
        il[v] = 4 * (pos < 0 ? pos + len_ : pos) + v;
        pos = w - ar;
        ir[v] = 4 * (pos < 0 ? pos + len_ : pos) + v;
        const int ol = il[v] >= 4 ? il[v] - 4 : il[v] - 4 + len4, or_ = ir[v] >= 4 ? ir[v] - 4 : ir[v] - 4 + len4;
        pl[v] = ! Fresh || al + 1 <= fill_ ? bl[ol] : 0.0f;
        pr[v] = ! Fresh || ar + 1 <= fill_ ? br[or_] : 0.0f;
    }
    F prevL = F::set(pl[0], pl[1], pl[2], pl[3]), prevR = F::set(pr[0], pr[1], pr[2], pr[3]);

    const F frL = F::load(frac_[0]), frR = F::load(frac_[1]);
    const F gL = F::load(gain_[0]), gR = F::load(gain_[1]);
    const F inL = F::load(inGain_[0]), inR = F::load(inGain_[1]);
    const F b = F::splat(static_cast<float>(bright_));
    F lpL = F::load(lp_[0]), lpR = F::load(lp_[1]);
    const float r = dcR_;
    float xl1 = dcX_[0], yl1 = dcY_[0], xr1 = dcX_[1], yr1 = dcY_[1];
    int wi = 4 * w;
    for (int i = 0; i < kN; ++i)
    {
        // the input, DC-blocked
        const float xl = left[i], xr = right[i];
        yl1 = xl - xl1 + r * yl1;
        yr1 = xr - xr1 + r * yr1;
        xl1 = xl;
        xr1 = xr;

        // the newer neighbour of every voice; the older one is the previous sample's newer one
        F tl, tr;
        if constexpr (Fresh)
        {
            const int f = fill_ + i; // samples written before this one since the clear
            tl = F::set(age_[0][0] <= f ? bl[il[0]] : 0.0f, age_[0][1] <= f ? bl[il[1]] : 0.0f,
                        age_[0][2] <= f ? bl[il[2]] : 0.0f, age_[0][3] <= f ? bl[il[3]] : 0.0f);
            tr = F::set(age_[1][0] <= f ? br[ir[0]] : 0.0f, age_[1][1] <= f ? br[ir[1]] : 0.0f,
                        age_[1][2] <= f ? br[ir[2]] : 0.0f, age_[1][3] <= f ? br[ir[3]] : 0.0f);
        }
        else
        {
            tl = F::set(bl[il[0]], bl[il[1]], bl[il[2]], bl[il[3]]);
            tr = F::set(br[ir[0]], br[ir[1]], br[ir[2]], br[ir[3]]);
        }
        for (int v = 0; v < kVoices; ++v)
        {
            il[v] = il[v] + 4 < len4 ? il[v] + 4 : il[v] + 4 - len4;
            ir[v] = ir[v] + 4 < len4 ? ir[v] + 4 : ir[v] + 4 - len4;
        }

        // the read (linear between the neighbours), damping, decay, the excitation; one store writes the four voices
        lpL = lpL + ((tl + (prevL - tl) * frL) - lpL) * b;
        lpR = lpR + ((tr + (prevR - tr) * frR) - lpR) * b;
        prevL = tl;
        prevR = tr;
        const F wl = F::splat(yl1) * inL + lpL * gL;
        const F wr = F::splat(yr1) * inR + lpR * gR;
        wl.store(bl + wi);
        wr.store(br + wi);
        wl.store(rows_[0][i]);
        wr.store(rows_[1][i]);
        wi = wi + 4 < len4 ? wi + 4 : 0;
    }
    w_ = wi / 4;
    lpL.store(lp_[0]);
    lpR.store(lp_[1]);
    dcX_[0] = xl1;
    dcY_[0] = yl1;
    dcX_[1] = xr1;
    dcY_[1] = yr1;
}
} // namespace fx

// Registration: every slot kind; the input never faded (a ring keeps ringing after the input stops: the tail is the
// point), no wet high-pass (the input is DC-blocked), MIX = the shell's crossfade.
const fx::EffectDescriptor fx::effects::kResonatorEffect{
    .id = "resonator",
    .name = "RESONATOR",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.resonator.note", "fx.resonator.chord", "fx.resonator.decay", "fx.resonator.bright",
               "fx.resonator.spread", "fx.resonator.mix"},
    .options = {},
    .visual = "none",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::Resonator>,
    .featureFlag = {}};
