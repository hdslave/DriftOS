// TAPE ECHO — see TapeEcho.h. loopScalar() is the per-sample reference for loopVector().
#include "fx/effects/TapeEcho.h"

#include "base/simd/F32x4.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>

namespace fx
{
namespace
{
constexpr float kDenorm = 1.0e-20f;  // added to the low-pass states (denormal guard)
constexpr float kSilentIn = 1.0e-6f; // −120 dBFS: input below this counts as silence
constexpr float kSilentTail = 1.0e-6f;
constexpr int kLowTail = 8 * base::kBlockFrames; // the wet output must be below kSilentTail this long before sleeping
constexpr double kMaxSeconds = 2.9525;           // 2950 ms plus the largest wow + drift offset the TIME clamp subtracts
constexpr int kMargin = 520;                     // modulation excursion + interpolation (the original's 512, + 8)
constexpr int kOldest = 2;                       // a read's tap furthest behind its place; the newest is 1 before it

// Note values in beats, ascending: 1/32, 1/16T, 1/16, 1/8T, 1/16D, 1/8, 1/4T, 1/8D, 1/4, 1/2T, 1/4D, 1/2, 1/2D, 1 BAR.
constexpr float kDivBeats[TapeEcho::kDivisions] = {0.125f, 1.0f / 6.0f, 0.25f, 1.0f / 3.0f, 0.375f,
                                                   0.5f,   2.0f / 3.0f, 0.75f, 1.0f,        4.0f / 3.0f,
                                                   1.5f,   2.0f,        3.0f,  4.0f};

inline float absf(float x) noexcept
{
    return x < 0.0f ? -x : x;
}
inline float clamp01(float x) noexcept
{
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}
// sin(2π·ph) for ph in [0, 1): a parabola with one refinement (error < 0.1 %), the original's
inline float sin2pi(float ph) noexcept
{
    const float x = ph < 0.5f ? ph : ph - 1.0f;
    const float y = 8.0f * x - 16.0f * x * absf(x);
    return y + 0.225f * (y * absf(y) - y);
}
// 1/d by a bit-twiddle seed and two Newton steps (rel. err < 7e-6 over the saturator's d ∈ [27, 108], −103 dBFS
// peak on the shaped value — inaudible there, and two multiplies' worth of latency instead of an unpipelined
// division). The seed is only valid for d > 0; the saturator's denominator is 27 + 9x² by construction.
inline float recip(float d) noexcept
{
    std::uint32_t u;
    std::memcpy(&u, &d, sizeof u);
    u = 0x7ef311f5u - u;
    float y;
    std::memcpy(&y, &u, sizeof y);
    y = y * (2.0f - d * y);
    y = y * (2.0f - d * y);
    return y;
}
// tanh-like soft clip, |x| held at 3 (exactly 1 there), the original's
inline float sat(float x) noexcept
{
    if (x > 3.0f)
        x = 3.0f;
    else if (x < -3.0f)
        x = -3.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) * recip(27.0f + 9.0f * x2);
}
// one-pole coefficient a = w/(1 + w), w = 2π·fc/fs
inline float onePole(float fc, float fs) noexcept
{
    const float w = 6.2831853f * fc / fs;
    return w / (1.0f + w);
}

using base::simd::F32x4;
using base::simd::I32x4;

// sin2pi() on four phases, the same operations in the same order.
APP_ALWAYS_INLINE F32x4 sin2pi4(F32x4 ph) noexcept
{
    const F32x4 x = select(lessThan(ph, F32x4::splat(0.5f)), ph, ph - F32x4::splat(1.0f));
    const F32x4 y = x * 8.0f - x * 16.0f * abs(x);
    return addProduct(y, y * abs(y) - y, F32x4::splat(0.225f));
}
// recip() on four values.
APP_ALWAYS_INLINE F32x4 recip4(F32x4 d) noexcept
{
    const F32x4 two = F32x4::splat(2.0f);
    F32x4 y = fromBits(I32x4::splat(0x7ef311f5) - bitsOf(d));
    y = y * (two - d * y);
    return y * (two - d * y);
}
// read() for four frames in a row: frame k's whole delay is di[k] and its fraction f's lane k; `head` is the record
// head's place before the first of them. Each row holds a frame's taps from the oldest (di + 2 behind) to the newest
// (di − 1); transposed, each variable holds one tap of the four frames. The caller has checked that every tap is
// recorded tape that does not wrap.
APP_ALWAYS_INLINE F32x4 readFour(const float* tape, int head, const int* di, F32x4 f) noexcept
{
    // For a wrapped read the virtual head can be beyond the array. Form
    // pointers only after subtracting the delay from its integer index.
    const auto row = [&](int k) { return F32x4::load(tape + (head + k - di[k] - kOldest)); };
    F32x4 x2 = row(0), x1 = row(1), x0 = row(2), xm1 = row(3);
    base::simd::transpose4(x2, x1, x0, xm1);
    const F32x4 c1 = (x1 - xm1) * 0.5f;
    const F32x4 c2 = xm1 - x0 * 2.5f + x1 * 2.0f - x2 * 0.5f;
    const F32x4 c3 = (x2 - xm1) * 0.5f + (x0 - x1) * 1.5f;
    return addProduct(x0, addProduct(c1, addProduct(c2, c3, f), f), f);
}
} // namespace

double TapeEcho::freeMs(float v) noexcept
{
    return 10.0 * std::pow(295.0, static_cast<double>(clamp01(v)));
}

float TapeEcho::divisionBeats(int i) noexcept
{
    return kDivBeats[i < 0 ? 0 : (i >= kDivisions ? kDivisions - 1 : i)];
}

int TapeEcho::divisionOf(float v) noexcept
{
    const float x = clamp01(v) * static_cast<float>(kDivisions - 1);
    return static_cast<int>(std::nearbyint(static_cast<double>(x))); // the knob set's stepIndex (half to even)
}

void TapeEcho::prepare(double sampleRate, int)
{
    fs_ = static_cast<float>(sampleRate);
    cap_ = static_cast<int>(std::ceil(kMaxSeconds * sampleRate)) + kMargin;
    maxD_ = cap_ - 512;
    tape_ = std::make_unique<float[]>(static_cast<std::size_t>(cap_)); // rt-ok: message thread, prepare()
    reset();
}

void TapeEcho::clearTape() noexcept // the original's te_clear, with a logical clear of the tape
{
    filled_ = 0;
    lpL_ = lpR_ = hpX_ = hpY_ = 0.0f;
    lowTail_ = sinceWrite_ = 0;
    snap_ = true;
}

void TapeEcho::reset() noexcept // the original's te_init (the knob values are kept), asleep on an empty tape
{
    bpm_ = 120.0f;
    glide_ = 1.0f / (0.12f * fs_); // ≈ 120 ms slew
    hpA_ = onePole(100.0f, fs_);
    wowPh_ = 0.0f;
    wowInc_ = 0.6f / fs_;
    flutPh_ = 0.25f;
    flutInc_ = 6.5f / fs_;
    drift_ = 0.0f;
    driftC_ = onePole(1.5f, fs_);
    rng_ = 0x12345678u;
    w_ = 0;
    deriveTime();
    deriveDrive();
    deriveTone();
    snapControls();
    dCur_ = dTgt_;
    fbCur_ = v_[1] * 1.1f;
    clearTape();
    asleep_ = true;
}

void TapeEcho::deriveTime() noexcept
{
    const double ms = sync_
                          ? static_cast<double>(divisionBeats(divisionOf(v_[0]))) * 60000.0 / static_cast<double>(bpm_)
                          : freeMs(v_[0]);
    requestedDelay_ = static_cast<float>(ms * 0.001 * static_cast<double>(fs_));
    updateHeads();
}

void TapeEcho::updateHeads() noexcept
{
    const float wow = clamp01(v_[4]);
    wowA_ = wow * 0.008f * fs_ / (6.2831853f * 0.6f);
    flutA_ = wow * 0.0025f * fs_ / (6.2831853f * 6.5f);
    driftA_ = wow * 0.003f * fs_ / (6.2831853f * 1.5f);
    float d = requestedDelay_;
    if (d > static_cast<float>(maxD_) - wowA_ - driftA_)
        d = static_cast<float>(maxD_) - wowA_ - driftA_;
    if (d < 4.0f)
        d = 4.0f;
    dTgt_ = d;
    timeMs_ = d * 1000.0f / fs_;
    if (snap_)
        dCur_ = dTgt_;
}

void TapeEcho::deriveTone() noexcept
{
    lpA_ = onePole(1500.0f * std::exp2(3.0f * clamp01(v_[2])), fs_); // 1.5 … 12 kHz
}

void TapeEcho::deriveDrive() noexcept
{
    const float drive = clamp01(v_[3]);
    const float g = 1.0f + 7.0f * drive * drive; // 1 … 8
    drvG_ = g;
    drvIg_ = 1.0f / g;
    makeUp_ = std::sqrt(g);
}

void TapeEcho::snapControls() noexcept
{
    oldDrive_ = drvG_;
    oldInv_ = drvIg_;
    oldMakeUp_ = makeUp_;
    wowStart_ = wowA_;
    flutStart_ = flutA_;
    driftStart_ = driftA_;
    flutterLeft_ = 0;
    wowStep_ = flutStep_ = driftStep_ = 0.0f;
}

void TapeEcho::setParam(int index, float value01) noexcept
{
    if (index < 0 || index > 4 || v_[index] == value01)
        return; // k5 MIX is the shell's
    v_[index] = value01;
    if (index == 2)
        deriveTone();
    else if (index == 3)
        deriveDrive();
    else if (index == 0)
        deriveTime();
    else if (index == 4)
    {
        updateHeads();
        // A full turn can displace the read heads by over 4 ms. Spread
        // that motion over at least 20 ms, ending on a block boundary.
        constexpr int n = base::kBlockFrames;
        flutterLeft_ = std::max(1, static_cast<int>(std::ceil(0.020f * fs_ / n)));
        const float inv = 1.0f / static_cast<float>(flutterLeft_ * n);
        wowStep_ = (wowA_ - wowStart_) * inv;
        flutStep_ = (flutA_ - flutStart_) * inv;
        driftStep_ = (driftA_ - driftStart_) * inv;
    }
}

void TapeEcho::setOption(int which, int value) noexcept
{
    if (which == kOptSync)
    {
        if (sync_ != (value != 0))
        {
            sync_ = value != 0;
            deriveTime();
        }
    }
    else if (which == kClearState && value != 0)
    {
        clearTape();
        dCur_ = dTgt_;
        asleep_ = true;
    }
}

float TapeEcho::read(float d) const noexcept // cubic Hermite at fractional delay d behind the record head
{
    d = d < 1.0f ? 1.0f : (d > static_cast<float>(cap_ - 4) ? static_cast<float>(cap_ - 4) : d);
    const int di = static_cast<int>(d);
    return readAt(di, d - static_cast<float>(di), w_, filled_);
}

// The read di + f behind the record head at w, on a tape recorded `filled` samples back.
float TapeEcho::readAt(int di, float f, int w, int filled) const noexcept
{
    if (di - 1 >= filled)
        return 0.0f; // all four taps predate the first recording
    const auto tap = [&](int age) { return age < filled ? tape_[w < age ? w - age + cap_ : w - age] : 0.0f; };
    const float xm1 = tap(di - 1), x0 = tap(di), x1 = tap(di + 1), x2 = tap(di + 2);
    const float c1 = 0.5f * (x1 - xm1);
    const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
    return ((c3 * f + c2) * f + c1) * f + x0;
}

// One head's reads for the four frames from the block's frame i on, each at least 4 frames behind the record head: for
// a block that crosses the ring's seam, or reaches back to where the recording began. Most groups in such a block still
// have their taps in one piece, or nothing recorded there yet.
void TapeEcho::readTaps(const int* whole, const float* frac, int i, float* out) const noexcept
{
    const int w = wrapped(w_ + i), filled = std::min(filled_ + i, cap_);
    const int nearest = std::min({whole[0], whole[1], whole[2], whole[3]});
    const int furthest = std::max({whole[0], whole[1], whole[2], whole[3]});
    if (nearest - 1 >= filled + 3)
    {
        F32x4::zero().store(out);
        return;
    }
    if (furthest + kOldest < filled)
    {
        const bool behind = w >= furthest + kOldest;
        if (behind || w + 4 < nearest)
        {
            readFour(tape_.get(), behind ? w : w + cap_, whole, F32x4::load(frac)).store(out);
            return;
        }
    }
    for (int k = 0; k < 4; ++k)
        out[k] = readAt(whole[k], frac[k], wrapped(w + k), std::min(filled + k, cap_));
}

template <bool Vector> void TapeEcho::run(float* left, float* right, const ProcessContext& ctx) noexcept
{
    constexpr int n = base::kBlockFrames;
    const auto bpm = static_cast<float>(ctx.bpm);
    if (bpm >= 20.0f && bpm <= 999.0f && bpm != bpm_)
    {
        bpm_ = bpm;
        if (sync_)
            deriveTime();
    }
    const float fb0 = fbCur_;
    float fbT = clamp01(v_[1]) * 1.1f;
    if (! asleep_ && fbT < fb0)
    {
        // Give circulating audio a few passes to fade after a fast cut. Never prolong
        // self-oscillation or hold a long delay at high feedback after the knob moves.
        const float release = std::clamp(4.0f * dCur_, 0.08f * fs_, 0.75f * fs_);
        fbT = std::max(fbT, std::min(0.85f, fb0 - static_cast<float>(n) / release));
    }
    const float dfb = (fbT - fb0) * (1.0f / static_cast<float>(n));

    // Only scan for a wake-up on a sleeping tape. A single stereo
    // frame at the threshold is enough, including late in the block.
    if (asleep_ && Vector)
    {
        const auto threshold = F32x4::splat(kSilentIn);
        base::simd::M32x4 active{};
        for (int i = 0; i < n; i += 4)
        {
            const auto level = abs(F32x4::load(left + i)) + abs(F32x4::load(right + i));
            active = active | greaterEqual(level, threshold);
        }
        asleep_ = ! any(active);
    }
    else if (asleep_)
    {
        for (int i = 0; i < n; ++i)
            if (absf(left[i]) + absf(right[i]) >= kSilentIn)
            {
                asleep_ = false;
                break;
            }
    }
    if (asleep_)
    {
        for (int i = 0; i < n; ++i)
            left[i] = right[i] = 0.0f;
        fbCur_ = fbT;
        dCur_ = dTgt_;
        return;
    }

    if (snap_)
    {
        dCur_ = dTgt_;
        snapControls();
    }
    Run s {dCur_, lpL_, lpR_, hpX_, hpY_, wowPh_, flutPh_, drift_, rng_, 0.0f, sinceWrite_};
    if (Vector)
        loopVector(s, fb0, dfb, left, right);
    else
        loopScalar(s, fb0, dfb, left, right);

    if (flutterLeft_ > 0)
    {
        wowStart_ += wowStep_ * n;
        flutStart_ += flutStep_ * n;
        driftStart_ += driftStep_ * n;
        if (--flutterLeft_ == 0)
            snapControls();
    }
    oldDrive_ = drvG_;
    oldInv_ = drvIg_;
    oldMakeUp_ = makeUp_;
    dCur_ = s.d;
    snap_ = false;
    lpL_ = s.lpL;
    lpR_ = s.lpR;
    hpX_ = s.hpx;
    hpY_ = s.hpy;
    wowPh_ = s.wph;
    flutPh_ = s.fph;
    drift_ = s.drift;
    rng_ = s.rng;
    fbCur_ = fbT;
    sinceWrite_ = s.since;
    if (s.wetPeak < kSilentTail)
        lowTail_ += lowTail_ < kLowTail ? n : 0;
    else
        lowTail_ = 0;

    // Sleep only when nothing audible has been written to the tape for longer than the longest read delay (+ 0.5 s):
    // every echo on the tape has played out (feedback re-writes each repeat, which keeps it awake while it
    // recirculates), and the output tail is gone too.
    if (lowTail_ >= kLowTail && static_cast<float>(s.since) >
        0.5f * fs_ + s.d + std::max(wowA_, wowStart_) * 2.0f + std::max(flutA_, flutStart_) * 2.0f +
        std::max(driftA_, driftStart_) * 4.0f)
    {
        clearTape();
        asleep_ = true;
        dCur_ = dTgt_;
    }
}

void TapeEcho::process(float* left, float* right, const ProcessContext& ctx) noexcept
{
    run<true>(left, right, ctx);
}

void TapeEcho::processScalar(float* left, float* right, const ProcessContext& ctx) noexcept
{
    run<false>(left, right, ctx);
}

// Interpolating the drive and its reciprocal independently can boost the
// feedback loop. Crossfade the two bounded record curves instead.
float TapeEcho::recordSample(float rec, int i) const noexcept
{
    const float next = sat(rec * drvG_) * drvIg_;
    if (oldDrive_ == drvG_)
        return next;
    const float old = sat(rec * oldDrive_) * oldInv_;
    return old + (next - old) * (static_cast<float>(i) / base::kBlockFrames);
}

float TapeEcho::outputGain(int i) const noexcept
{
    return oldMakeUp_ + (makeUp_ - oldMakeUp_) * (static_cast<float>(i) / base::kBlockFrames);
}

// Scalar reference, one frame at a time.
void TapeEcho::loopScalar(Run& s, float fb0, float dfb, float* left, float* right) noexcept
{
    constexpr int n = base::kBlockFrames;
    float d = s.d;
    const float dt = dTgt_, gl = glide_;
    const float lpa = lpA_, hpa = hpA_;
    float lpL = s.lpL, lpR = s.lpR, hpx = s.hpx, hpy = s.hpy;
    float wph = s.wph, fph = s.fph;
    const float winc = wowInc_, finc = flutInc_, dc = driftC_;
    float drift = s.drift;
    unsigned rng = s.rng;
    float wetPeak = s.wetPeak;
    int since = s.since;

    for (int i = 0; i < n; ++i)
    {
        const float fbk = fb0 + dfb * static_cast<float>(i);
        const float inL = left[i], inR = right[i];

        // modulation
        d += (dt - d) * gl;
        wph += winc;
        if (wph >= 1.0f)
            wph -= 1.0f;
        fph += finc;
        if (fph >= 1.0f)
            fph -= 1.0f;
        rng = rng * 1664525u + 1013904223u;
        const float noise = static_cast<float>(static_cast<int>(rng >> 9)) * (1.0f / 4194304.0f) - 1.0f; // [−1, 1)
        drift += (noise - drift) * dc;
        const float sw = sin2pi(wph), sf = sin2pi(fph);
        const float at = static_cast<float>(i);
        const float wa = wowStart_ + wowStep_ * at, fa = flutStart_ + flutStep_ * at, da = driftStart_ + driftStep_ * at;
        const float base = d + da * drift * 4.0f;
        const float dL = base + wa * (1.0f + sw) + fa * (1.0f + sf);
        // R head: wow in quadrature, flutter inverted: decorrelated, the same mean delay
        float wph2 = wph + 0.25f;
        if (wph2 >= 1.0f)
            wph2 -= 1.0f;
        const float dR = base + wa * (1.0f + sin2pi(wph2)) + fa * (1.0f - sf);

        const float yL = read(dL), yR = read(dR);
        lpL += (yL - lpL) * lpa + kDenorm;
        lpR += (yR - lpR) * lpa + kDenorm;
        // feedback path: the L playback, high-passed
        hpy = (1.0f - hpa) * (hpy + lpL - hpx);
        hpx = lpL;

        const float rec = 0.5f * (inL + inR) + fbk * hpy;
        if (++w_ == cap_)
            w_ = 0;
        const float wr = recordSample(rec, i);
        const float mk = outputGain(i);
        tape_[static_cast<std::size_t>(w_)] = wr;
        if (filled_ < cap_)
            ++filled_;
        if (absf(wr) > kSilentTail)
            since = 0;
        else if (since < 0x7fffffff)
            ++since;

        const float aL = absf(lpL);
        wetPeak = aL > wetPeak ? aL : wetPeak;
        left[i] = lpL * mk;
        right[i] = lpR * mk;
    }

    s = {d, lpL, lpR, hpx, hpy, wph, fph, drift, rng, wetPeak, since};
}

// One frame after its modulation, as the reference does it: the two reads at dL and dR behind the record head, the
// TONE low-pass, the feedback's high-pass, and the record head.
void TapeEcho::frame(Run& s, int i, float fbk, float dL, float dR, float& left, float& right) noexcept
{
    const float lpa = lpA_, hpa = hpA_;
    const float inL = left, inR = right;
    const float yL = read(dL), yR = read(dR);
    s.lpL += (yL - s.lpL) * lpa + kDenorm;
    s.lpR += (yR - s.lpR) * lpa + kDenorm;
    s.hpy = (1.0f - hpa) * (s.hpy + s.lpL - s.hpx);
    s.hpx = s.lpL;

    const float rec = 0.5f * (inL + inR) + fbk * s.hpy;
    if (++w_ == cap_)
        w_ = 0;
    const float wr = recordSample(rec, i);
    const float mk = outputGain(i);
    tape_[static_cast<std::size_t>(w_)] = wr;
    if (filled_ < cap_)
        ++filled_;
    if (absf(wr) > kSilentTail)
        s.since = 0;
    else if (s.since < 0x7fffffff)
        ++s.since;

    const float aL = absf(s.lpL);
    s.wetPeak = aL > s.wetPeak ? aL : s.wetPeak;
    left = s.lpL * mk;
    right = s.lpR * mk;
}

// The same values with less work. What steps from frame to frame stays stepped frame by frame, in the reference's
// order: the delay's glide, the wow and flutter phases, the drift, the two low-passes and the high-pass. What is
// computed afresh for every frame runs four frames at a time with each value's operations in the reference's
// order: the three sines, the two delays, the two cubic reads of the tape and the saturator.
//
// Four frames can be read together only when none of them reaches a sample the same four frames record (every read at
// least 4 frames behind). Every delay the knobs give is longer; a block with a shorter one, at a very low sample rate,
// goes through frame(), one frame at a time. Most blocks then read and record tape in one piece. One that crosses the
// ring's seam, or reads tape from before the recording began (the first repeat), looks at each four frames by itself.
void TapeEcho::loopVector(Run& s, float fb0, float dfb, float* left, float* right) noexcept
{
    constexpr int n = base::kBlockFrames;
    static_assert(n % 4 == 0);
    // 1. The modulation's running values (they never read the tape).
    alignas(16) float delay[n], wow[n], flutter[n], drifts[n];
    // Advance the independent recurrences together. Keep all the original
    // float additions, including the wrap on the exact frame it occurs.
    const float wi = wowInc_, fi = flutInc_;
    const float dt = dTgt_, gl = glide_, dc = driftC_;
    const auto modulate = [&](auto mayWrap) {
        float wp = s.wph, fp = s.fph, d = s.d, drift = s.drift;
        unsigned rng = s.rng;
        for (int i = 0; i < n; ++i)
        {
            wp += wi;
            fp += fi;
            if constexpr (decltype(mayWrap)::value)
            {
                if (wp >= 1.0f)
                    wp -= 1.0f;
                if (fp >= 1.0f)
                    fp -= 1.0f;
            }
            d += (dt - d) * gl;
            rng = rng * 1664525u + 1013904223u;
            // At exponent 1 the mantissa is in units of 2^-22. Subtracting
            // three gives the scalar noise sequence exactly, including zero.
            const float noise = std::bit_cast<float>(0x40000000u | (rng >> 9)) - 3.0f;
            drift += (noise - drift) * dc;
            wow[i] = wp;
            flutter[i] = fp;
            delay[i] = d;
            drifts[i] = drift;
        }
        s.wph = wp;
        s.fph = fp;
        s.d = d;
        s.drift = drift;
        s.rng = rng;
    };
    constexpr float margin = (n + 1) * std::numeric_limits<float>::epsilon();
    if (s.wph + n * wi < 1.0f - margin && s.fph + n * fi < 1.0f - margin)
        modulate(std::false_type {});
    else
        modulate(std::true_type {});
    // 2. Both heads' delays, and each read's whole frames and fraction as read() takes them.
    alignas(16) float fracL[n], fracR[n];
    alignas(16) int wholeL[n], wholeR[n];
    int nearest = 0, furthest = 0;
    {
        const F32x4 one = F32x4::splat(1.0f), longest = F32x4::splat(static_cast<float>(cap_ - 4));
        F32x4 index = F32x4::set(0.0f, 1.0f, 2.0f, 3.0f);
        F32x4 low = longest, high = one;
        const auto split = [&](F32x4 d, int* whole, float* frac) noexcept
        {
            d = min(longest, max(one, d));
            low = min(low, d);
            high = max(high, d);
            const I32x4 di = truncToInt(d);
            di.store(whole);
            (d - toFloat(di)).store(frac);
        };
        for (int i = 0; i < n; i += 4)
        {
            const F32x4 wph = F32x4::load(wow + i);
            const F32x4 sw = sin2pi4(wph), sf = sin2pi4(F32x4::load(flutter + i));
            auto wa = F32x4::splat(wowStart_);
            auto fa = F32x4::splat(flutStart_);
            auto da = F32x4::splat(driftStart_);
            if (flutterLeft_ > 0)
            {
                wa = addProduct(wa, index, F32x4::splat(wowStep_));
                fa = addProduct(fa, index, F32x4::splat(flutStep_));
                da = addProduct(da, index, F32x4::splat(driftStep_));
                index = index + F32x4::splat(4.0f);
            }
            const F32x4 base = F32x4::load(delay + i) + da * F32x4::load(drifts + i) * 4.0f;
            const F32x4 l = addProduct(addProduct(base, wa, one + sw), fa, one + sf);
            // R head: wow in quadrature, flutter inverted
            F32x4 wph2 = wph + F32x4::splat(0.25f);
            wph2 = select(greaterEqual(wph2, one), wph2 - one, wph2);
            const F32x4 r = addProduct(addProduct(base, wa, one + sin2pi4(wph2)), fa, one - sf);
            split(l, wholeL + i, fracL + i);
            split(r, wholeR + i, fracR + i);
        }
        alignas(16) float lows[4], highs[4];
        low.store(lows);
        high.store(highs);
        nearest = static_cast<int>(*std::min_element(lows, lows + 4));
        furthest = static_cast<int>(*std::max_element(highs, highs + 4));
    }
    if (nearest < 4)
    {
        // Only the short-delay fallback needs the original clamped values.
        // For d >= 1 the subtraction of its integer part was exact.
        for (int i = 0; i < n; ++i)
        {
            const float dl = static_cast<float>(wholeL[i]) + fracL[i];
            const float dr = static_cast<float>(wholeR[i]) + fracR[i];
            frame(s, i, fb0 + dfb * static_cast<float>(i), dl, dr, left[i], right[i]);
        }
        return;
    }
    // 3. Where the block's taps lie: all behind the record head, or all wrapped to the end of the ring. If neither, or
    // some are not recorded yet, readTaps() finds each group's. The block's last frames may go to the ring's start.
    // If even the newest tap at the last frame predates the recording,
    // both heads read zero. Filters and feedback still run on every frame.
    const bool blank = nearest - 1 >= filled_ + n - 1;
    int head = -1;
    const int atStart = std::max(0, w_ + n + 1 - cap_);
    if (furthest + kOldest < filled_ && atStart == 0)
    {
        if (w_ - (furthest + kOldest) >= 0)
            head = w_;
        else if (w_ + n - nearest < 0)
            head = w_ + cap_;
    }
    // 4. Four frames at a time: the reads, the three filters frame by frame, then the record head.
    const float lpa = lpA_, keep = 1.0f - hpA_;
    float lpL = s.lpL, lpR = s.lpR, hpx = s.hpx, hpy = s.hpy;
    const F32x4 g = F32x4::splat(drvG_), ig = F32x4::splat(drvIg_);
    const F32x4 limit = F32x4::splat(3.0f), lowLimit = F32x4::splat(-3.0f), c27 = F32x4::splat(27.0f);
    float* const record = tape_.get() + w_ + 1;
    F32x4 at = F32x4::set(0.0f, 1.0f, 2.0f, 3.0f);
    const auto play = [&](auto inOnePiece) noexcept
    {
        for (int i = 0; i < n; i += 4)
        {
            alignas(16) float yL[4], yR[4], hp[4];
            if constexpr (decltype(inOnePiece)::value)
            {
                readFour(tape_.get(), head + i, wholeL + i, F32x4::load(fracL + i)).store(yL);
                readFour(tape_.get(), head + i, wholeR + i, F32x4::load(fracR + i)).store(yR);
            }
            else if (blank)
            {
                F32x4::zero().store(yL);
                F32x4::zero().store(yR);
            }
            else
            {
                readTaps(wholeL + i, fracL + i, i, yL);
                readTaps(wholeR + i, fracR + i, i, yR);
            }
            const F32x4 in = F32x4::load(left + i) + F32x4::load(right + i);
            for (int k = 0; k < 4; ++k)
            {
                lpL += (yL[k] - lpL) * lpa + kDenorm;
                lpR += (yR[k] - lpR) * lpa + kDenorm;
                // feedback path: the L playback, high-passed
                hpy = keep * (hpy + lpL - hpx);
                hpx = lpL;
                hp[k] = hpy;
                left[i + k] = lpL;
                right[i + k] = lpR;
            }
            const F32x4 fbk = addProduct(F32x4::splat(fb0), F32x4::splat(dfb), at);
            const F32x4 rec = addProduct(in * 0.5f, fbk, F32x4::load(hp));
            // sat(rec · g): the clip, then x · (27 + x²) / (27 + 9 · x²)
            const auto shape = [&](F32x4 x) {
                // Keep the signal second in both operations. This also
                // propagates a NaN on backends that select the second operand.
                x = min(limit, max(lowLimit, x));
                const F32x4 x2 = x * x;
                return x * (c27 + x2) * recip4(addProduct(c27, x2, F32x4::splat(9.0f)));
            };
            auto wr = shape(rec * g) * ig;
            if (oldDrive_ != drvG_)
            {
                const auto old = shape(rec * oldDrive_) * oldInv_;
                wr = addProduct(old, wr - old, at * (1.0f / n));
            }
            if (decltype(inOnePiece)::value || atStart == 0)
                wr.store(record + i);
            else
            {
                alignas(16) float x[4];
                wr.store(x);
                for (int k = 0; k < 4; ++k)
                    tape_[static_cast<std::size_t>(wrapped(w_ + 1 + i + k))] = x[k];
            }
            at = at + F32x4::splat(4.0f);
        }
    };
    // Chosen once, so that the usual block does not ask for every group.
    if (head >= 0)
        play(std::true_type {});
    else
        play(std::false_type {});
    s.lpL = lpL;
    s.lpR = lpR;
    s.hpx = hpx;
    s.hpy = hpy;
    // 5. The level of the wet signal, its make-up gain, and how long the tape has been recorded silent.
    at = F32x4::set(0.0f, 1.0f, 2.0f, 3.0f);
    F32x4 peaks = F32x4::splat(s.wetPeak);
    for (int i = 0; i < n; i += 4)
    {
        const F32x4 l = F32x4::load(left + i);
        const F32x4 a = abs(l);
        peaks = select(greaterThan(a, peaks), a, peaks); // not max(), which keeps a NaN: the tape would never clear
        const auto mk = addProduct(F32x4::splat(oldMakeUp_), at, F32x4::splat((makeUp_ - oldMakeUp_) / n));
        at = at + F32x4::splat(4.0f);
        (l * mk).store(left + i);
        (F32x4::load(right + i) * mk).store(right + i);
    }
    alignas(16) float lane[4];
    peaks.store(lane);
    s.wetPeak = *std::max_element(lane, lane + 4);
    const auto quietBefore = [](const float* end, int count) {
        int quiet = 0;
        while (quiet < count && ! (absf(end[-1 - quiet]) > kSilentTail))
            ++quiet;
        return quiet;
    };
    int quiet = atStart == 0 ? quietBefore(record + n, n) : quietBefore(tape_.get() + atStart, atStart);
    if (atStart > 0 && quiet == atStart)
        quiet += quietBefore(tape_.get() + cap_, n - atStart);
    s.since = quiet < n ? quiet : (s.since < 0x7fffffff - n ? s.since + n : 0x7fffffff);
    w_ = wrapped(w_ + n);
    filled_ = std::min(filled_ + n, cap_);
}
} // namespace fx

namespace
{
constexpr std::string_view kTapeEchoOptions[] = {"fx.tapeecho.sync"};
} // namespace

// Registration: the track inserts (as in the SP-16 APP), the shell's input fade (as the delays), no wet high-pass,
// MIX = dry 1 − v / wet v.
const fx::EffectDescriptor fx::effects::kTapeEchoEffect{
    .id = "tapeecho",
    .name = "TAPE ECHO",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.tapeecho.time", "fx.tapeecho.feedback", "fx.tapeecho.tone", "fx.tapeecho.drive",
               "fx.tapeecho.flutter", "fx.tapeecho.mix"},
    .options = kTapeEchoOptions,
    .visual = "delayTaps",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::InputFade),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::TapeEcho>,
    .featureFlag = {},
    .quietWindowMs = static_cast<int>(::fx::kMaxSeconds * 1000.0) + 1}; // FX sleep waits out the longest gap between repeats
