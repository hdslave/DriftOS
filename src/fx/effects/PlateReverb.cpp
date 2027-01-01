// PLATE REVERB — see PlateReverb.h. Ported from tristantinus's SP-16 APP, its own code: runBlock()'s per-sample loop is
// the original's, line for line, with the wet signal as the output and every line read through one write position:
// the reference. runBlockVector() gives the same bits four frames at a time (see it).
#include "fx/effects/PlateReverb.h"

#include "base/Compiler.h"
#include "base/simd/F32x4.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <algorithm>
#include <cmath>

namespace fx
{
namespace
{
constexpr float kDenorm = 1.0e-20f;       // added to the cross-feed (denormal guard)
constexpr float kSilentIn = 1.0e-6f;      // −120 dBFS: input below this counts as silence
constexpr float kSilentTail = 1.0e-6f;    // −120 dBFS: a wet tail below this counts as gone
constexpr int kLowTail = 8 * 64;          // samples of a gone tail (after 0.5 s of silent input) before sleeping
constexpr float kSizeGlide = 1.0f / 1.5f; // ROOM SIZE slew: the full range in ≈ 1.5 s
constexpr float kBaseRate = 29761.0f;     // the rate of Dattorro's published lengths
constexpr float kMinScale = 0.4f;         // ROOM SIZE 0
constexpr float kMaxScale = 1.2f;         // ROOM SIZE 100: 0.4 + 0.8
constexpr int kExcursion = 16;            // the modulated allpasses' ± excursion, samples

// Dattorro's lengths at 29761 Hz: the four input diffusers, the tank's lines and the seven output taps per side
constexpr int kInLen[4] = {142, 107, 379, 277};
constexpr float kInGain[4] = {0.75f, 0.75f, 0.625f, 0.625f};
constexpr int kMapL = 672, kMapR = 908, kD1L = 4453, kD1R = 4217, kAp2L = 1800, kAp2R = 2656, kD2L = 3720,
              kD2R = 3163;
constexpr int kTapL[7] = {266, 2974, 1913, 1996, 1990, 187, 1066};
constexpr int kTapR[7] = {353, 3627, 1228, 2673, 2111, 335, 121};

inline float absf(float x) noexcept
{
    return x < 0.0f ? -x : x;
}
inline float clamp01(float x) noexcept
{
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}
// a length at scale k, rounded, held to 1 … cap − 1 (the original's scl)
inline int scl(float k, int v, std::uint32_t cap) noexcept
{
    int t = static_cast<int>(k * static_cast<float>(v) + 0.5f);
    if (t < 1)
        t = 1;
    if (t >= static_cast<int>(cap))
        t = static_cast<int>(cap) - 1;
    return t;
}
// the smallest power of two above n (a line of that size holds n samples of history)
std::uint32_t pow2Above(int n) noexcept
{
    std::uint32_t p = 1;
    while (p <= static_cast<std::uint32_t>(n))
        p <<= 1;
    return p;
}

struct Ring
{
    float* p;
    std::uint32_t mask;
};

// The sample written `age` samples before sample t (t = samples since the last clear); with Guard, one written
// before that clear reads as 0 (the logical clear: the stale contents are never seen).
template <bool Guard> inline float rd(const Ring& b, std::uint32_t t, std::uint32_t age) noexcept
{
    if constexpr (Guard)
        if (age > t)
            return 0.0f;
    return b.p[(t - age) & b.mask];
}
// fractional read `len` samples behind sample t (linear interpolation), the original's rdf
template <bool Guard> inline float rdf(const Ring& b, std::uint32_t t, float len) noexcept
{
    const int i = static_cast<int>(len);
    const float f = len - static_cast<float>(i);
    const std::uint32_t age = static_cast<std::uint32_t>(i);
    if constexpr (Guard)
        if (age >= t)
        {
            if (age > t)
                return 0.0f;
            const float first = b.p[0];
            return first + f * (0.0f - first);
        }
    const auto at = t - age;
    const float a = b.p[at & b.mask], c = b.p[(at - 1) & b.mask];
    return a + f * (c - a);
}
// Schroeder allpass, integer length (the original's ap)
template <bool Guard> inline float ap(const Ring& b, std::uint32_t t, int len, float g, float in) noexcept
{
    const float bo = rd<Guard>(b, t, static_cast<std::uint32_t>(len));
    const float v = in - g * bo;
    b.p[t & b.mask] = v;
    return bo + g * v;
}
// allpass with a fractional length (the original's apf)
template <bool Guard> inline float apf(const Ring& b, std::uint32_t t, float len, float g, float in) noexcept
{
    const float bo = rdf<Guard>(b, t, len);
    const float v = in - g * bo;
    b.p[t & b.mask] = v;
    return bo + g * v;
}

// The fractional reads of a gliding room, as multiples of the scale: each branch's delays and second allpass, the
// output taps, and last the two modulated allpasses, which also swing with the LFO.
constexpr int kTaps = 7; // lint-ok: the output taps of a side, not a knob count
enum : int
{
    kAgeD1L,
    kAgeAp2L,
    kAgeD2L,
    kAgeD1R,
    kAgeAp2R,
    kAgeD2R,
    kAgeTapL,
    kAgeTapR = kAgeTapL + kTaps,
    kAgeMapL = kAgeTapR + kTaps,
    kAgeMapR,
    kAges
};
constexpr float kAgeOf[kAges] = {
    kD1L,     kAp2L,    kD2L,     kD1R,     kAp2R,    kD2R,     kTapL[0], kTapL[1], kTapL[2], kTapL[3], kTapL[4],
    kTapL[5], kTapL[6], kTapR[0], kTapR[1], kTapR[2], kTapR[3], kTapR[4], kTapR[5], kTapR[6], // lint-ok: seven taps
    kMapL,    kMapR};

using base::simd::F32x4;
constexpr int kGroup = 4; // frames taken together by runBlockVector()

// During the first few thousand frames after a logical clear, a
// subtraction that wraps below zero addresses unwritten history.
// A group straddling sample zero has at most three valid lanes.
APP_NOINLINE F32x4 firstGroup(const Ring& b, std::int32_t first) noexcept
{
    const auto lane = [&](int i) { return first + i < 0 ? 0.0f : b.p[first + i]; };
    return F32x4::set(0.0f, lane(1), lane(2), lane(3));
}

// Each diffuser and tank line mirrors its last samples in the gap before it.
// Index the newest sample so a read straddling the wrap starts in that gap.
constexpr int kHistory = kGroup + 1; // two neighbours plus a possible one-sample step
template <int Back> APP_ALWAYS_INLINE const float* endingAt(const Ring& b, std::uint32_t last) noexcept
{
    static_assert(Back <= kHistory);
    const float* const from = b.p + (last & b.mask) - Back;
    APP_PREFETCH_AHEAD(from, 64);
    return from;
}

// PRE DELAY is first in the allocation and has no gap.
APP_NOINLINE F32x4 wrappedGroup(const Ring& b, std::uint32_t i) noexcept
{
    return F32x4::set(b.p[i], b.p[(i + 1) & b.mask], b.p[(i + 2) & b.mask], b.p[(i + 3) & b.mask]);
}

// The four samples at ring positions first … first + 3.
template <bool Guard, bool Pre = false> APP_ALWAYS_INLINE F32x4 take4(const Ring& b, std::uint32_t first) noexcept
{
    if constexpr (Guard)
    {
        const auto offset = static_cast<std::int32_t>(first);
        if (offset < 0)
            return offset <= -kGroup ? F32x4::zero() : firstGroup(b, offset);
    }
    if constexpr (Pre)
    {
        const std::uint32_t i = first & b.mask;
        APP_PREFETCH_AHEAD(b.p + i, 64);
        if (i + (kGroup - 1) > b.mask)
            return wrappedGroup(b, i);
        return F32x4::load(b.p + i);
    }
    else
        return F32x4::load(endingAt<kGroup - 1>(b, first + (kGroup - 1)));
}
// Writes v's lanes at ring positions t … t + 3. t is a multiple of four (fourAtATime()), so in a ring of a power
// of two they never cross its end.
APP_ALWAYS_INLINE void put4(const Ring& b, std::uint32_t t, F32x4 v) noexcept
{
    v.store(b.p + (t & b.mask));
}
// An allpass for the four frames from sample t on, with what its line gave back for them.
APP_ALWAYS_INLINE F32x4 ap4From(const Ring& b, std::uint32_t t, F32x4 bo, float g, F32x4 in) noexcept
{
    const F32x4 v = in - bo * g;
    put4(b, t, v);
    return addProduct(bo, v, F32x4::splat(g));
}
// ap() for the four frames from sample t on, each `len` behind its own frame (len ≥ 4: no frame reads what another
// of the four writes).
template <bool Guard> APP_ALWAYS_INLINE F32x4 ap4(const Ring& b, std::uint32_t t, int len, float g, F32x4 in) noexcept
{
    return ap4From(b, t, take4<Guard>(b, t - static_cast<std::uint32_t>(len)), g, in);
}

// The ages of one fractional read for four frames: whole samples, and the part of a sample beyond them.
struct Ages
{
    alignas(16) int whole[kGroup];
    alignas(16) float part[kGroup];
    APP_ALWAYS_INLINE void set(F32x4 len) noexcept
    {
        const auto i = truncToInt(len);
        i.store(whole);
        (len - toFloat(i)).store(part);
    }
};
// rdf() for four frames whose ages can turn or whose samples cross the last clear.
template <bool Guard> APP_NOINLINE F32x4 lerpApart(const Ring& b, std::uint32_t t, const Ages& ages) noexcept
{
    alignas(16) float newer[kGroup], older[kGroup];
    for (int k = 0; k < kGroup; ++k)
    {
        const auto at = t + static_cast<std::uint32_t>(k), age = static_cast<std::uint32_t>(ages.whole[k]);
        newer[k] = rd<Guard>(b, at, age);
        older[k] = rd<Guard>(b, at, age + 1);
    }
    const F32x4 a = F32x4::load(newer);
    return addProduct(a, F32x4::load(ages.part), F32x4::load(older) - a);
}
// rdf() for the four frames from sample t on, whose ages only grow or only shrink from frame to frame, by far less
// than a sample each (a moving ROOM SIZE). The first and the last frame's whole ages mostly agree, and then so do the
// two between them: both neighbours of the four frames lie side by side. Else they step once by one sample.
template <bool Guard> APP_ALWAYS_INLINE F32x4 lerp4(const Ring& b, std::uint32_t t, const Ages& ages) noexcept
{
    const int age = ages.whole[0], lastAge = ages.whole[kGroup - 1];
    const int nearer = age < lastAge ? age : lastAge;
    // The oldest sample any lane can need: one more for a step, one for the older neighbour.
    const std::uint32_t first = t - static_cast<std::uint32_t>(nearer) - 2;
    if constexpr (Guard)
        if (static_cast<std::int32_t>(first) < 0) [[unlikely]]
            return static_cast<std::int32_t>(first) < -(kGroup + 1) ? F32x4::zero() // all from before the last clear
                                                                    : lerpApart<Guard>(b, t, ages);
    const float* const from = endingAt<kHistory>(b, first + kHistory);
    F32x4 older = F32x4::load(from + 1), newer = F32x4::load(from + 2);
    if (age != lastAge)
    {
        const auto near = equal(base::simd::I32x4::load(ages.whole), base::simd::I32x4::splat(nearer));
        newer = select(near, newer, older);
        older = select(near, older, F32x4::load(from));
    }
    return addProduct(newer, F32x4::load(ages.part), older - newer);
}
// Only a block crossing an integer excursion needs different tap ages.
// Keep the two allpasses on the same clock, even at a triangle reversal.
template <bool Guard> APP_NOINLINE F32x4 modulated(const Ring& b, std::uint32_t t, int len,
                                                  const int* offsets, F32x4 in) noexcept
{
    const auto at = [&](int k) {
        return rd<Guard>(b, t + static_cast<std::uint32_t>(k), static_cast<std::uint32_t>(len + offsets[k]));
    };
    const auto bo = F32x4::set(at(0), at(1), at(2), at(3));
    const auto v = in - bo * 0.7f;
    put4(b, t, v);
    return addProduct(bo, v, F32x4::splat(0.7f));
}
} // namespace

float PlateReverb::feedbackOf(float decay01) noexcept
{
    return 0.25f + 0.70f * clamp01(decay01);
}

void PlateReverb::prepare(double sampleRate, int)
{
    double fs = sampleRate;
    fs = fs < 8000.0 ? 8000.0 : (fs > 384000.0 ? 384000.0 : fs);
    fs_ = static_cast<float>(fs);
    k_ = fs_ * (1.0f / kBaseRate);
    // The largest age each kind of line is read at (ROOM SIZE 100, the excursion, the interpolation's second sample
    // and a rounding margin), and the power of two above it: at 44.1 kHz 4096, 1024, 2048, 8192, 8192, 8192, the
    // original's fixed sizes.
    const float sMax = k_ * kMaxScale;
    const auto widest = [&](int base) { return static_cast<int>(sMax * static_cast<float>(base)) + 4; };
    const std::uint32_t pre = pow2Above(static_cast<int>(0.08f * fs_));
    const std::uint32_t in = pow2Above(scl(k_, kInLen[2], 1u << 30));
    const std::uint32_t map = pow2Above(widest(kMapR) + kExcursion);
    const std::uint32_t d1 = pow2Above(widest(kD1L));
    const std::uint32_t ap2 = pow2Above(widest(kAp2R));
    const std::uint32_t d2 = pow2Above(widest(kD2L));
    const std::uint32_t sizes[kLines] = {pre, in, in, in, in, map, d1, ap2, d2, map, d1, ap2, d2};
    floats_ = 0;
    guardUntil_ = pre;
    for (const auto s : sizes)
        floats_ += s;
    // Power-of-two rings share a write clock. Stagger the heads one
    // Cortex-A9 cache line apart so they do not evict one another.
    mem_ = std::make_unique<float[]>(storageFloats()); // rt-ok: message thread, prepare()
    std::size_t at = 0;
    for (int i = 0; i < kLines; ++i)
    {
        line_[i] = {mem_.get() + at, sizes[i] - 1};
        at += sizes[i] + kGap;
    }
    for (int j = 0; j < 4; ++j)
        inLen_[j] = scl(k_, kInLen[j], line_[kIn0 + j].mask + 1);
    vectorGlide_ = movesFourAtATime();
    lfoInc_ = 1.0f / fs_;
    hpC_ = 6.2831853f * 60.0f / fs_; // the tank's one-pole high-pass, ≈ 60 Hz
    reset();
}

void PlateReverb::tune() noexcept // the original's rv_tune
{
    dampC_ = 1.0f - 0.9f * v_[3];
    bw_ = 0.15f + 0.85f * v_[4];
    int p = static_cast<int>(v_[0] * 0.08f * fs_);
    const int cap = static_cast<int>(line_[kPre].mask);
    preLen_ = p < 0 ? 0 : (p > cap ? cap : p);
}

void PlateReverb::setLengths(float s) noexcept // integer lengths at scale s (the original's set_lengths)
{
    const std::uint32_t map = line_[kMapLeft].mask + 1, d1 = line_[kD1Left].mask + 1, ap2 = line_[kAp2Left].mask + 1,
                        d2 = line_[kD2Left].mask + 1;
    mapLen_[0] = scl(s, kMapL, map);
    mapLen_[1] = scl(s, kMapR, map);
    d1Len_[0] = scl(s, kD1L, d1);
    d1Len_[1] = scl(s, kD1R, d1);
    ap2Len_[0] = scl(s, kAp2L, ap2);
    ap2Len_[1] = scl(s, kAp2R, ap2);
    d2Len_[0] = scl(s, kD2L, d2);
    d2Len_[1] = scl(s, kD2R, d2);
    // taps 0, 1, 4 read the d1 lines, 2 and 5 the ap2 lines, 3 and 6 the d2 lines
    constexpr int kOn[7] = {0, 0, 1, 2, 0, 1, 2};
    const std::uint32_t caps[3] = {d1, ap2, d2};
    for (int i = 0; i < 7; ++i)
    {
        tapL_[i] = scl(s, kTapL[i], caps[kOn[i]]);
        tapR_[i] = scl(s, kTapR[i], caps[kOn[i]]);
    }
    lengthsDirty_ = false;
    vectorLengths_ = fourAtATime();
}

void PlateReverb::clear() noexcept // the original's rv_clear, with a logical clear of the lines
{
    w_ = 0;
    primed_ = false;
    band_ = dampL_ = hpL_ = dampR_ = hpR_ = tankL_ = tankR_ = 0.0f;
    quiet_ = lowTail_ = 0;
}

void PlateReverb::reset() noexcept // the original's rv_init (the knob values are kept), asleep on empty lines
{
    lfo_ = 0.0f;
    sCur_ = k_ * (0.4f + 0.8f * v_[1]);
    setLengths(sCur_);
    tune();
    preCur_ = preLen_;
    fbCur_ = feedbackOf(v_[2]);
    clear();
    asleep_ = true;
}

void PlateReverb::setParam(int index, float value01) noexcept
{
    if (index < 0 || index > 4)
        return; // k5 MIX is the shell's
    const float v = clamp01(value01);
    if (v_[index] == v)
        return;
    v_[index] = v;
    if (index != 1 && index != 2)
        tune(); // ROOM SIZE and DECAY glide in process()
}

void PlateReverb::setOption(int which, int value) noexcept
{
    if (which == kClearState && value != 0)
    {
        clear();
        asleep_ = true;
        sCur_ = k_ * (0.4f + 0.8f * v_[1]);
        setLengths(sCur_);
    }
}

template <bool Guard, bool Moving>
float PlateReverb::runBlock(const float* inL, const float* inR, float* outL, float* outR, float fb, float dfb,
                            float sc, float ds) noexcept
{
    constexpr int n = base::kBlockFrames;
    const Ring pre{line_[kPre].p, line_[kPre].mask};
    const Ring ina[4] = {{line_[kIn0].p, line_[kIn0].mask},
                         {line_[kIn1].p, line_[kIn1].mask},
                         {line_[kIn2].p, line_[kIn2].mask},
                         {line_[kIn3].p, line_[kIn3].mask}};
    const Ring mapL{line_[kMapLeft].p, line_[kMapLeft].mask}, d1L{line_[kD1Left].p, line_[kD1Left].mask},
        ap2L{line_[kAp2Left].p, line_[kAp2Left].mask}, d2L{line_[kD2Left].p, line_[kD2Left].mask};
    const Ring mapR{line_[kMapRight].p, line_[kMapRight].mask}, d1R{line_[kD1Right].p, line_[kD1Right].mask},
        ap2R{line_[kAp2Right].p, line_[kAp2Right].mask}, d2R{line_[kD2Right].p, line_[kD2Right].mask};
    const int mapCap = static_cast<int>(mapL.mask);
    const float dampc = dampC_, bw = bw_, hpc = hpC_, lfoInc = lfoInc_;
    const int prel = preLen_;
    const bool preMoves = preCur_ != prel;
    float lfo = lfo_, band = band_, dampL = dampL_, hpL = hpL_, dampR = dampR_, hpR = hpR_, tankL = tankL_,
          tankR = tankR_;
    std::uint32_t t = w_;
    float pwet = 0.0f;

    for (int s = 0; s < n; ++s, ++t)
    {
        const float xl = inL[s], xr = inR[s];
        float in = 0.5f * (xl + xr);
        // PRE DELAY: delay the reverb feed
        pre.p[t & pre.mask] = in;
        in = rd<Guard>(pre, t, static_cast<std::uint32_t>(prel));
        if (preMoves)
        {
            const float old = rd<Guard>(pre, t, static_cast<std::uint32_t>(preCur_));
            in = old + (in - old) * (static_cast<float>(s) * (1.0f / static_cast<float>(n)));
        }
        // input bandwidth low-pass (TONE) and the four series diffusers
        band += bw * (in - band);
        float x = band;
        x = ap<Guard>(ina[0], t, inLen_[0], kInGain[0], x);
        x = ap<Guard>(ina[1], t, inLen_[1], kInGain[1], x);
        x = ap<Guard>(ina[2], t, inLen_[2], kInGain[2], x);
        x = ap<Guard>(ina[3], t, inLen_[3], kInGain[3], x);

        // the modulated allpasses' LFO (triangle)
        lfo += lfoInc;
        if (lfo >= 1.0f)
            lfo -= 1.0f;
        const float tri = lfo < 0.5f ? (4.0f * lfo - 1.0f) : (3.0f - 4.0f * lfo);
        const int exc = static_cast<int>(static_cast<float>(kExcursion) * tri);
        if constexpr (Moving)
            sc += ds;

        // LEFT branch (fed by the input + the right branch × decay)
        float lin = x + tankR * fb, e1l, e2l, dl;
        if constexpr (Moving)
        {
            float len = sc * kMapL + static_cast<float>(exc);
            if (len < 1.0f)
                len = 1.0f;
            lin = apf<Guard>(mapL, t, len, 0.7f, lin);
            d1L.p[t & d1L.mask] = lin;
            e1l = rdf<Guard>(d1L, t, sc * kD1L);
        }
        else
        {
            int len = mapLen_[0] + exc;
            len = len < 1 ? 1 : (len > mapCap ? mapCap : len);
            lin = ap<Guard>(mapL, t, len, 0.7f, lin);
            d1L.p[t & d1L.mask] = lin;
            e1l = rd<Guard>(d1L, t, static_cast<std::uint32_t>(d1Len_[0]));
        }
        dampL += dampc * (e1l - dampL);
        hpL += hpc * (dampL - hpL); // a low-frequency follower: subtracting it is the 60 Hz high-pass
        dl = (dampL - hpL) * fb;
        if constexpr (Moving)
        {
            dl = apf<Guard>(ap2L, t, sc * kAp2L, 0.5f, dl);
            d2L.p[t & d2L.mask] = dl;
            e2l = rdf<Guard>(d2L, t, sc * kD2L);
        }
        else
        {
            dl = ap<Guard>(ap2L, t, ap2Len_[0], 0.5f, dl);
            d2L.p[t & d2L.mask] = dl;
            e2l = rd<Guard>(d2L, t, static_cast<std::uint32_t>(d2Len_[0]));
        }

        // RIGHT branch (fed by the input + the left branch × decay)
        float rin = x + tankL * fb, e1r, e2r, dr;
        if constexpr (Moving)
        {
            float len = sc * kMapR + static_cast<float>(exc);
            if (len < 1.0f)
                len = 1.0f;
            rin = apf<Guard>(mapR, t, len, 0.7f, rin);
            d1R.p[t & d1R.mask] = rin;
            e1r = rdf<Guard>(d1R, t, sc * kD1R);
        }
        else
        {
            int len = mapLen_[1] + exc;
            len = len < 1 ? 1 : (len > mapCap ? mapCap : len);
            rin = ap<Guard>(mapR, t, len, 0.7f, rin);
            d1R.p[t & d1R.mask] = rin;
            e1r = rd<Guard>(d1R, t, static_cast<std::uint32_t>(d1Len_[1]));
        }
        dampR += dampc * (e1r - dampR);
        hpR += hpc * (dampR - hpR);
        dr = (dampR - hpR) * fb;
        if constexpr (Moving)
        {
            dr = apf<Guard>(ap2R, t, sc * kAp2R, 0.5f, dr);
            d2R.p[t & d2R.mask] = dr;
            e2r = rdf<Guard>(d2R, t, sc * kD2R);
        }
        else
        {
            dr = ap<Guard>(ap2R, t, ap2Len_[1], 0.5f, dr);
            d2R.p[t & d2R.mask] = dr;
            e2r = rd<Guard>(d2R, t, static_cast<std::uint32_t>(d2Len_[1]));
        }

        tankL = e2l + kDenorm;
        tankR = e2r + kDenorm;

        // Dattorro's decorrelated output taps (the ap2 lines are read one sample on, as the original's advanced
        // write index did)
        const std::uint32_t t1 = t + 1;
        float yl, yr;
        if constexpr (Moving)
        {
            yl = rdf<Guard>(d1R, t, sc * kTapL[0]) + rdf<Guard>(d1R, t, sc * kTapL[1]) -
                 rdf<Guard>(ap2R, t1, sc * kTapL[2]) + rdf<Guard>(d2R, t, sc * kTapL[3]) -
                 rdf<Guard>(d1L, t, sc * kTapL[4]) - rdf<Guard>(ap2L, t1, sc * kTapL[5]) -
                 rdf<Guard>(d2L, t, sc * kTapL[6]); // lint-ok: the seventh output tap, not a knob count
            yr = rdf<Guard>(d1L, t, sc * kTapR[0]) + rdf<Guard>(d1L, t, sc * kTapR[1]) -
                 rdf<Guard>(ap2L, t1, sc * kTapR[2]) + rdf<Guard>(d2L, t, sc * kTapR[3]) -
                 rdf<Guard>(d1R, t, sc * kTapR[4]) - rdf<Guard>(ap2R, t1, sc * kTapR[5]) -
                 rdf<Guard>(d2R, t, sc * kTapR[6]); // lint-ok: the seventh output tap, not a knob count
        }
        else
        {
            const auto u = [](int v) { return static_cast<std::uint32_t>(v); };
            yl = rd<Guard>(d1R, t, u(tapL_[0])) + rd<Guard>(d1R, t, u(tapL_[1])) - rd<Guard>(ap2R, t1, u(tapL_[2])) +
                 rd<Guard>(d2R, t, u(tapL_[3])) - rd<Guard>(d1L, t, u(tapL_[4])) - rd<Guard>(ap2L, t1, u(tapL_[5])) -
                 rd<Guard>(d2L, t, u(tapL_[6])); // lint-ok: the seventh output tap, not a knob count
            yr = rd<Guard>(d1L, t, u(tapR_[0])) + rd<Guard>(d1L, t, u(tapR_[1])) - rd<Guard>(ap2L, t1, u(tapR_[2])) +
                 rd<Guard>(d2L, t, u(tapR_[3])) - rd<Guard>(d1R, t, u(tapR_[4])) - rd<Guard>(ap2R, t1, u(tapR_[5])) -
                 rd<Guard>(d2R, t, u(tapR_[6])); // lint-ok: the seventh output tap, not a knob count
        }
        yl *= 0.6f;
        yr *= 0.6f;
        // clear() resets both clocks. At every supported rate the pre-delay ring
        // spans at most 160 ms and the longest tank tap less than 181 ms.
        // Even the last guarded block ends before the 500 ms sleep check.
        if constexpr (! Guard)
        {
            const float a = absf(yl), b = absf(yr);
            pwet = a > pwet ? a : pwet;
            pwet = b > pwet ? b : pwet;
        }
        outL[s] = yl;
        outR[s] = yr;
        fb += dfb;
    }

    lfo_ = lfo;
    band_ = band;
    dampL_ = dampL;
    hpL_ = hpL;
    dampR_ = dampR;
    hpR_ = hpR;
    tankL_ = tankL;
    tankR_ = tankR;
    w_ = t;
    return pwet;
}

// Whether four frames can be taken together at the current lengths. A line read before the four frames write it
// must be read at least four frames back (else a frame would need what an earlier one of the four writes). A line
// read after they wrote it must not be read so far back that the ring brings it round to a later one of the four.
// The write position must be a multiple of four. All three hold at every rate and setting prepare() and the knobs
// give (blocks are 64 frames and a clear restarts the position at 0); this is the guard for that.
bool PlateReverb::fourAtATime() const noexcept
{
    static_assert(base::kBlockFrames % kGroup == 0); // the write clock starts at zero
    for (const int len : inLen_)
        if (len < kGroup)
            return false;
    for (int c = 0; c < 2; ++c)
        if (mapLen_[c] - kExcursion < kGroup ||
            static_cast<std::uint32_t>(mapLen_[c] + kExcursion) > line_[kMapLeft].mask ||
            d1Len_[c] < kGroup || ap2Len_[c] < kGroup || d2Len_[c] < kGroup)
            return false;
    const auto wraps = [](int age, std::uint32_t mask) noexcept
    {
        return static_cast<std::uint32_t>(age) + (kGroup - 1) > mask;
    };
    // taps 0, 1, 4 read the d1 lines, 2 and 5 the ap2 lines, 3 and 6 the d2 lines (each side's lines are one size).
    // Every tap is at least 1 (scl()), so the ap2 lines, read one sample on, are never read ahead of their frame.
    constexpr int kOn[7] = {kD1Left, kD1Left, kAp2Left, kD2Left, kD1Left, kAp2Left, kD2Left};
    for (int i = 0; i < 7; ++i) // lint-ok: the seven output taps
        if (wraps(tapL_[i], line_[kOn[i]].mask) || wraps(tapR_[i], line_[kOn[i]].mask))
            return false;
    return true;
}

// fourAtATime() for a gliding ROOM SIZE: the same three conditions at the ends of its range, with a sample for the
// older neighbour of each fractional read and one for the rounding of the glide.
bool PlateReverb::movesFourAtATime() const noexcept
{
    constexpr int kMargin = 2;
    const float least = k_ * kMinScale, most = k_ * kMaxScale;
    for (const int len : inLen_)
        if (len < kGroup)
            return false;
    const auto fits = [&](int base, int around, Line line) noexcept
    {
        return static_cast<int>(least * static_cast<float>(base)) - around >= kGroup + kMargin &&
               static_cast<std::uint32_t>(static_cast<int>(most * static_cast<float>(base)) + around + kMargin +
                                          (kGroup - 1)) <= line_[line].mask;
    };
    // The output taps read shorter ages on the same lines, all at least a sample back.
    return fits(kMapL, kExcursion, kMapLeft) && fits(kMapR, kExcursion, kMapRight) && fits(kD1L, 0, kD1Left) &&
           fits(kD1R, 0, kD1Right) && fits(kAp2L, 0, kAp2Left) && fits(kAp2R, 0, kAp2Right) &&
           fits(kD2L, 0, kD2Left) && fits(kD2R, 0, kD2Right) &&
           least * static_cast<float>(kTapR[6]) >= 2.0f; // lint-ok: the seventh output tap, the shortest
}

// runBlock with ROOM SIZE at rest or (Moving) gliding, four frames at a time. What steps from frame to frame is
// stepped frame by frame, in the reference's order: the input low-pass, the LFO, the DECAY ramp, a gliding room's
// scale, and each branch's damping low-pass and 60 Hz follower. Everything between those is a delay line read far
// behind its write (fourAtATime()), so the four frames' allpasses, delays, cross-feeds and output taps are computed
// together, each value by the reference's operations in the reference's order. The 22 fractional ages of a gliding room
// are worked out for four frames together, before the first of them is used as an address.
template <bool Guard, bool Moving>
float PlateReverb::runBlockVector(const float* inL, const float* inR, float* outL, float* outR, float fb,
                                  float dfb, float sc, float ds) noexcept
{
    constexpr int n = base::kBlockFrames;
    static_assert(n % kGroup == 0);
    const Ring pre{line_[kPre].p, line_[kPre].mask};
    const Ring ina[4] = {{line_[kIn0].p, line_[kIn0].mask},
                         {line_[kIn1].p, line_[kIn1].mask},
                         {line_[kIn2].p, line_[kIn2].mask},
                         {line_[kIn3].p, line_[kIn3].mask}};
    const Ring mapL{line_[kMapLeft].p, line_[kMapLeft].mask}, d1L{line_[kD1Left].p, line_[kD1Left].mask},
        ap2L{line_[kAp2Left].p, line_[kAp2Left].mask}, d2L{line_[kD2Left].p, line_[kD2Left].mask};
    const Ring mapR{line_[kMapRight].p, line_[kMapRight].mask}, d1R{line_[kD1Right].p, line_[kD1Right].mask},
        ap2R{line_[kAp2Right].p, line_[kAp2Right].mask}, d2R{line_[kD2Right].p, line_[kD2Right].mask};
    const float dampc = dampC_, bw = bw_, hpc = hpC_, lfoInc = lfoInc_;
    const auto prel = static_cast<std::uint32_t>(preLen_);
    const bool preMoves = preCur_ != preLen_;
    const auto u = [](int v) noexcept { return static_cast<std::uint32_t>(v); };
    float lfo = lfo_, band = band_, dampL = dampL_, hpL = hpL_, dampR = dampR_, hpR = hpR_, tankL = tankL_,
          tankR = tankR_;
    std::uint32_t t = w_;
    auto peaks = F32x4::zero();
    const F32x4 denorm = F32x4::splat(kDenorm);
    Ages ages[Moving ? kAges : 1];

    // Advance by the original single-precision additions. Within one
    // monotone half-cycle, equal end taps guarantee the same tap throughout.
    const auto excursion = [](float phase) {
        const float tri = phase < 0.5f ? (4.0f * phase - 1.0f) : (3.0f - 4.0f * phase);
        return static_cast<int>(static_cast<float>(kExcursion) * tri);
    };
    const float first = lfo + lfoInc;
    float last = first;
    for (int i = 1; i < n; ++i)
        last += lfoInc;
    const int offset = excursion(first);
    const bool fixed = last < 1.0f && (first < 0.5f) == (last < 0.5f) && offset == excursion(last);
    int offsets[n];
    if (fixed)
        lfo = last;
    else
        for (int& v : offsets)
        {
            lfo += lfoInc;
            if (lfo >= 1.0f)
                lfo -= 1.0f;
            v = excursion(lfo);
        }

    for (int s = 0; s < n; s += kGroup, t += kGroup)
    {
        // Even on a modulation step, only groups that straddle it need separate reads.
        // Check both middle lanes too in case the triangle turns inside the group.
        const int shift = fixed ? offset : offsets[s];
        const bool together = fixed || (shift == offsets[s + 1] && shift == offsets[s + 2] && shift == offsets[s + 3]);
        alignas(16) float fbs[kGroup];
        for (float& gain : fbs)
        {
            gain = fb;
            fb += dfb;
        }
        const F32x4 vfb = F32x4::load(fbs);
        if constexpr (Moving)
        {
            alignas(16) float scales[kGroup], around[kGroup];
            for (int k = 0; k < kGroup; ++k)
                scales[k] = (sc += ds);
            const F32x4 scale = F32x4::load(scales);
            for (int j = 0; j < kAgeMapL; ++j)
                ages[j].set(scale * kAgeOf[j]);
            for (int k = 0; k < kGroup; ++k)
                around[k] = static_cast<float>(fixed ? offset : offsets[s + k]);
            const F32x4 swing = F32x4::load(around);
            for (const int j : {kAgeMapL, kAgeMapR}) // never as short as the reference's floor (movesFourAtATime())
                ages[j].set(scale * kAgeOf[j] + swing);
        }
        // One read of a line, `len` back at rest and ages[at] back in a gliding room.
        const auto back = [&](const Ring& b, std::uint32_t from, [[maybe_unused]] int len,
                              [[maybe_unused]] int at) noexcept
        {
            if constexpr (Moving)
                return lerp4<Guard>(b, from, ages[at]);
            else
                return take4<Guard>(b, from - u(len));
        };
        // The modulated allpasses, whose ages can turn round within a block.
        const auto swung = [&](const Ring& b, [[maybe_unused]] int len, [[maybe_unused]] int at,
                               F32x4 in) noexcept
        {
            if constexpr (Moving)
                return ap4From(b, t, together ? lerp4<Guard>(b, t, ages[at]) : lerpApart<Guard>(b, t, ages[at]), 0.7f, in);
            else
                return together ? ap4<Guard>(b, t, len + shift, 0.7f, in) : modulated<Guard>(b, t, len, offsets + s, in);
        };

        // PRE DELAY, the input bandwidth low-pass (TONE) and the four series diffusers
        put4(pre, t, (F32x4::load(inL + s) + F32x4::load(inR + s)) * 0.5f);
        alignas(16) float fed[kGroup];
        take4<Guard, true>(pre, t - prel).store(fed);
        if (preMoves)
        {
            const F32x4 old = take4<Guard, true>(pre, t - u(preCur_));
            const F32x4 mix = (F32x4::splat(static_cast<float>(s)) + F32x4::set(0.0f, 1.0f, 2.0f, 3.0f)) *
                              (1.0f / static_cast<float>(n));
            (old + (F32x4::load(fed) - old) * mix).store(fed);
        }
        for (float& v : fed)
        {
            band += bw * (v - band);
            v = band;
        }
        F32x4 x = F32x4::load(fed);
        for (int j = 0; j < 4; ++j)
            x = ap4<Guard>(ina[j], t, inLen_[j], kInGain[j], x);

        // Each branch's read of its second delay: what the other branch is fed with a frame later.
        alignas(16) float tl[kGroup], tr[kGroup];
        (back(d2L, t, d2Len_[0], kAgeD2L) + denorm).store(tl);
        (back(d2R, t, d2Len_[1], kAgeD2R) + denorm).store(tr);

        // LEFT branch (fed by the input + the right branch × decay)
        alignas(16) float e[kGroup], d[kGroup];
        F32x4 lin = addProduct(x, F32x4::set(tankR, tr[0], tr[1], tr[2]), vfb);
        lin = swung(mapL, mapLen_[0], kAgeMapL, lin);
        back(d1L, t, d1Len_[0], kAgeD1L).store(e);
        put4(d1L, t, lin);
        for (int k = 0; k < kGroup; ++k)
        {
            dampL += dampc * (e[k] - dampL);
            hpL += hpc * (dampL - hpL); // a low-frequency follower: subtracting it is the 60 Hz high-pass
            d[k] = (dampL - hpL) * fbs[k];
        }
        put4(d2L, t, ap4From(ap2L, t, back(ap2L, t, ap2Len_[0], kAgeAp2L), 0.5f, F32x4::load(d)));

        // RIGHT branch (fed by the input + the left branch × decay)
        F32x4 rin = addProduct(x, F32x4::set(tankL, tl[0], tl[1], tl[2]), vfb);
        rin = swung(mapR, mapLen_[1], kAgeMapR, rin);
        back(d1R, t, d1Len_[1], kAgeD1R).store(e);
        put4(d1R, t, rin);
        for (int k = 0; k < kGroup; ++k)
        {
            dampR += dampc * (e[k] - dampR);
            hpR += hpc * (dampR - hpR);
            d[k] = (dampR - hpR) * fbs[k];
        }
        put4(d2R, t, ap4From(ap2R, t, back(ap2R, t, ap2Len_[1], kAgeAp2R), 0.5f, F32x4::load(d)));
        tankL = tl[kGroup - 1];
        tankR = tr[kGroup - 1];

        // Dattorro's decorrelated output taps (the ap2 lines are read one sample on, as the original's advanced
        // write index did)
        const std::uint32_t t1 = t + 1;
        const auto tapL = [&](const Ring& b, std::uint32_t from, int i) noexcept
        { return back(b, from, tapL_[i], kAgeTapL + i); };
        F32x4 yl = tapL(d1R, t, 0) + tapL(d1R, t, 1) - tapL(ap2R, t1, 2) + tapL(d2R, t, 3) -
                   tapL(d1L, t, 4) - tapL(ap2L, t1, 5) - tapL(d2L, t, 6);
        const auto tapR = [&](const Ring& b, std::uint32_t from, int i) noexcept
        { return back(b, from, tapR_[i], kAgeTapR + i); };
        F32x4 yr = tapR(d1L, t, 0) + tapR(d1L, t, 1) - tapR(ap2L, t1, 2) + tapR(d2L, t, 3) -
                   tapR(d1R, t, 4) - tapR(ap2R, t1, 5) - tapR(d2R, t, 6);
        yl = yl * 0.6f;
        yr = yr * 0.6f;
        // As in runBlock(), the sleep gate cannot close during guarded reads.
        if constexpr (! Guard)
            peaks = max(peaks, max(abs(yl), abs(yr)));
        yl.store(outL + s);
        yr.store(outR + s);
    }

    lfo_ = lfo;
    band_ = band;
    dampL_ = dampL;
    hpL_ = hpL;
    dampR_ = dampR;
    hpR_ = hpR;
    tankL_ = tankL;
    tankR_ = tankR;
    w_ = t;
    return horizontalMax(peaks);
}

template <bool Vector> void PlateReverb::run(float* left, float* right) noexcept
{
    constexpr int n = base::kBlockFrames;
    constexpr float invN = 1.0f / static_cast<float>(n);

    float pin = 0.0f;
    // The gate only asks whether any input reaches the wake threshold.
    if (absf(left[0]) >= kSilentIn)
        pin = kSilentIn;
    else if (Vector)
    {
        const auto magnitude = [](F32x4 x) noexcept // absf(): x < 0 ? −x : x
        {
            return select(lessThan(x, F32x4::zero()), F32x4::zero() - x, x);
        };
        F32x4 peaks = F32x4::zero();
        for (int s = 0; s < n; s += kGroup)
        {
            const F32x4 a = magnitude(F32x4::load(left + s)), b = magnitude(F32x4::load(right + s));
            peaks = select(greaterThan(a, peaks), a, peaks);
            peaks = select(greaterThan(b, peaks), b, peaks);
        }
        float lane[kGroup];
        peaks.store(lane);
        for (const float a : lane)
            pin = a > pin ? a : pin;
    }
    else
        for (int s = 0; s < n; ++s)
        {
            const float a = absf(left[s]), b = absf(right[s]);
            pin = a > pin ? a : pin;
            pin = b > pin ? b : pin;
        }

    // DECAY: the tank feedback, ramped across the block
    const float fb1 = feedbackOf(v_[2]);
    float fb0 = fbCur_;
    fbCur_ = fb1;

    const float sTgt = k_ * (0.4f + 0.8f * v_[1]);
    if (asleep_)
    {
        // nothing in the tank: ROOM SIZE and DECAY take effect at once (no glide or ramp to play through)
        if (sCur_ != sTgt)
        {
            sCur_ = sTgt;
            setLengths(sCur_);
        }
        fb0 = fb1;
        preCur_ = preLen_;
        if (pin < kSilentIn) // still silent: exact zeros out
        {
            for (int s = 0; s < n; ++s)
                left[s] = right[s] = 0.0f;
            return;
        }
        asleep_ = false;
        quiet_ = 0;
        lowTail_ = 0;
    }
    // At 8 kHz even the shortest line has 128 samples. All lengths are powers of two,
    // so a wrap always starts a block and also wraps the shortest line. Refresh on
    // scalar blocks too, since the next read may be vectorized. Guard still masks
    // unwritten history after a clear.
    static_assert(kGap >= kHistory && 128 % n == 0);
    if ((w_ & line_[kIn0].mask) == 0)
        for (int i = kIn0; i < kLines; ++i)
        {
            const auto& line = line_[i];
            if ((w_ & line.mask) == 0)
                std::copy_n(line.p + line.mask + 1 - kHistory, kHistory, line.p - kHistory);
        }

    const float dfb = (fb1 - fb0) * invN;

    // ROOM SIZE glide: the scale ramps across the block toward its target, at most kSizeGlide of the range a second
    const float s0 = sCur_, smax = k_ * 0.8f * kSizeGlide * static_cast<float>(n) / fs_;
    float s1 = sTgt;
    if (s1 > s0 + smax)
        s1 = s0 + smax;
    if (s1 < s0 - smax)
        s1 = s0 - smax;
    const bool mv = s1 != s0;
    const float ds = (s1 - s0) * invN;
    sCur_ = s1;

    // A moving room reads fractional ages directly. Only rebuild the
    // integer taps when they will be used, including a reversed glide.
    if (mv)
        lengthsDirty_ = true;
    else if (lengthsDirty_)
        setLengths(s1);
    const auto preFits = [&](int age) { return static_cast<std::uint32_t>(age) + (kGroup - 1) <= line_[kPre].mask; };
    float pwet;
    if (Vector && ! mv && vectorLengths_ && preFits(preLen_) && preFits(preCur_))
        pwet = primed_ ? runBlockVector<false, false>(left, right, left, right, fb0, dfb, s0, ds)
                       : runBlockVector<true, false>(left, right, left, right, fb0, dfb, s0, ds);
    else if (Vector && mv && vectorGlide_ && preFits(preLen_) && preFits(preCur_))
        pwet = primed_ ? runBlockVector<false, true>(left, right, left, right, fb0, dfb, s0, ds)
                       : runBlockVector<true, true>(left, right, left, right, fb0, dfb, s0, ds);
    else if (mv)
        pwet = primed_ ? runBlock<false, true>(left, right, left, right, fb0, dfb, s0, ds)
                       : runBlock<true, true>(left, right, left, right, fb0, dfb, s0, ds);
    else
        pwet = primed_ ? runBlock<false, false>(left, right, left, right, fb0, dfb, s0, ds)
                       : runBlock<true, false>(left, right, left, right, fb0, dfb, s0, ds);
    if (std::isnan(pwet)) // the tank is cleared of it as of a tail that has died, which is not to be put off
        pwet = 0.0f;
    preCur_ = preLen_;
    if (! primed_ && w_ >= guardUntil_)
    {
        // All possible pre-delay taps are covered. The longest tank
        // delay grows by less than one sample per frame at maximum
        // room slew, so it cannot catch the advancing write clock.
        const float longest = s1 * kD1L + 4.0f;
        primed_ = static_cast<float>(w_) >= longest;
    }

    // idle gate: 0.5 s of silent input and a wet tail under −120 dBFS for kLowTail samples → clear and sleep
    if (pin < kSilentIn)
    {
        if (quiet_ < 0x40000000)
            quiet_ += n;
    }
    else
        quiet_ = 0;
    if (quiet_ >= static_cast<int>(0.5f * fs_) && pwet < kSilentTail)
        lowTail_ += n;
    else
        lowTail_ = 0;
    if (lowTail_ >= kLowTail)
    {
        clear();
        asleep_ = true;
    }
}

void PlateReverb::process(float* left, float* right, const ProcessContext&) noexcept
{
    run<true>(left, right);
}

void PlateReverb::processScalar(float* left, float* right) noexcept
{
    run<false>(left, right);
}
} // namespace fx

// Registration: every FX slot (FX1–FX3, SEND, MASTER, as the other SP-16 APP effects), the shell's input fade (as
// the reverbs), no wet high-pass (the tank has its own), MIX = dry 1 − v / wet v (the original's law).
const fx::EffectDescriptor fx::effects::kPlateReverbEffect{
    .id = "platereverb",
    .name = "PLATE REVERB",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.platereverb.preDelay", "fx.platereverb.size", "fx.platereverb.decay", "fx.platereverb.damping",
               "fx.platereverb.tone", "fx.platereverb.mix"},
    .options = {},
    .visual = "decayCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::InputFade),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::PlateReverb>,
    .featureFlag = {}};
