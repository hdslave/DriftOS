// PLATE REVERB — see PlateReverb.h. Ported from tristantinus's SP-16 APP, its own code: the per-sample loop is the
// original's, line for line, with the wet signal as the output and every line read through one write position.
#include "fx/effects/PlateReverb.h"

#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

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
    const float a = rd<Guard>(b, t, static_cast<std::uint32_t>(i)), c = rd<Guard>(b, t, static_cast<std::uint32_t>(i + 1));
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
    guardUntil_ = 0;
    for (const auto s : sizes)
    {
        floats_ += s;
        guardUntil_ = s > guardUntil_ ? s : guardUntil_;
    }
    mem_ = std::make_unique<float[]>(floats_); // rt-ok: message thread, prepare()
    std::size_t at = 0;
    for (int i = 0; i < kLines; ++i)
    {
        line_[i] = {mem_.get() + at, sizes[i] - 1};
        at += sizes[i];
    }
    hpC_ = 6.2831853f * 60.0f / fs_; // the tank's one-pole high-pass, ≈ 60 Hz
    reset();
}

void PlateReverb::tune() noexcept // the original's rv_tune
{
    for (int j = 0; j < 4; ++j)
        inLen_[j] = scl(k_, kInLen[j], line_[kIn0 + j].mask + 1);
    lfoInc_ = 1.0f / fs_; // ≈ 1 Hz modulation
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
    tune(); // ROOM SIZE glides in process()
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

template <bool Guard>
float PlateReverb::runBlock(const float* inL, const float* inR, float* outL, float* outR, float fb, float dfb,
                            bool mv, float sc, float ds) noexcept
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
        if (mv)
            sc += ds;

        // LEFT branch (fed by the input + the right branch × decay)
        float lin = x + tankR * fb, e1l, e2l, dl;
        if (mv)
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
        if (mv)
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
        if (mv)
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
        if (mv)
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
        if (mv)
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
        const float a = absf(yl), b = absf(yr);
        pwet = a > pwet ? a : pwet;
        pwet = b > pwet ? b : pwet;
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

void PlateReverb::process(float* left, float* right, const ProcessContext&) noexcept
{
    constexpr int n = base::kBlockFrames;
    constexpr float invN = 1.0f / static_cast<float>(n);

    float pin = 0.0f;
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

    const float pwet = primed_ ? runBlock<false>(left, right, left, right, fb0, dfb, mv, s0, ds)
                               : runBlock<true>(left, right, left, right, fb0, dfb, mv, s0, ds);
    if (! primed_ && w_ >= guardUntil_)
        primed_ = true;
    if (mv)
        setLengths(s1); // the integer lengths for when the glide stops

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
