// Vintage Pitch Shifter — see VintagePitch.h. The per-sample chain is written once on dsp::vpitch::V2<Vec>, so the
// scalar reference and the NEON lanes run the same float operations in the same order; the event logic (clocks,
// pointers, crossfade) is shared scalar code. Control-rate maths (tan, exp, sin, exp2) runs once per block at most,
// and only for what changed.
#include "base/Limits.h"
#include "fx/effects/VintagePitch.h"

#include "dsp/kernels/dynamics_math.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Effects.h"
#include "fx/FxShell.h"
#include "dsp/kernels/delay_kernels.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <iterator>
#include <type_traits>
#include <utility>

namespace fx
{
namespace
{
using namespace dsp::vpitch;
using dsp::delay::rintIdx;

constexpr std::uint32_t kSeedDacA = 0xA7530A01u, kSeedDacB = 0xA7530B02u;

// Bit-weight errors of an R-2R multiplying D/A, as a per-code table at unit error: lut(c) = c/512 + k·err(c), k in
// LSBs of the MSB's relative error (equal relative error per bit, so the absolute error peaks at the MSB and the
// worst step is the 511 ↔ 512 carry: the audio zero crossing).
constexpr std::array<float, 1024> buildDacError(std::uint32_t seed) noexcept
{
    std::array<float, 1024> err{};
    Rng rng;
    rng.seed(seed);
    double w[10];
    for (int b = 0; b < 10; ++b)
        w[b] = static_cast<double>(1 << b) * static_cast<double>(rng.bipolar()) / (512.0 * 512.0);
    for (int c = 0; c < 1024; ++c)
    {
        double e = 0.0;
        for (int b = 0; b < 10; ++b)
            if ((c & (1 << b)) != 0)
                e += w[b];
        err[static_cast<std::size_t>(c)] = static_cast<float>(e);
    }
    return err;
}

// The converter errors depend only on two fixed seeds. Only the AGE
// adjustment and its resulting playback tables belong to each instance.
alignas(32) constexpr auto kErrorA = buildDacError(kSeedDacA);
alignas(32) constexpr auto kErrorB = buildDacError(kSeedDacB);
} // namespace

// ------------------------------------------------------------------------------------------------ parameter laws

int VintagePitch::semitones(float v) noexcept
{
    return rintIdx(-12, 13, v);
}
int VintagePitch::cents(float v) noexcept
{
    return rintIdx(-50, 51, v);
}
int VintagePitch::delayMs(float v) noexcept
{
    return rintIdx(0, 121, v);
}
int VintagePitch::feedbackPct(float v) noexcept
{
    return rintIdx(-100, 101, v);
}
int VintagePitch::agePct(float v) noexcept
{
    return rintIdx(0, 101, v);
}
float VintagePitch::ratioOf(int st, int ct) noexcept
{
    const double octaves = static_cast<double>(100 * st + ct) / 1200.0;
    if (octaves >= -2.0 && octaves <= 2.0)
    {
        const double r = dsp::dynamics::exp2Normal(octaves);
        if (dsp::dynamics::roundsSafely(r))
            return std::clamp(static_cast<float>(r), kRatioMin, kRatioMax);
    }
    return static_cast<float>(std::clamp(std::exp2(octaves), static_cast<double>(kRatioMin),
                                         static_cast<double>(kRatioMax)));
}

// ------------------------------------------------------------------------------------------------ lifecycle

template <bool Vec> void VintagePitch::Chain<Vec>::reset(const dsp::vpitch::CompanderCoefs& k) noexcept
{
    comp.reset();
    aa1.reset();
    aa2.reset();
    recon.reset();
    expand.reset(k);
    out.reset();
    blep.reset();
    held = V2<Vec>::dup(0.0f);
    noise.seed(0xADC0FFEEu, 0xADC1FFEEu);
}

void VintagePitch::prepare(double sampleRate, int)
{
    fs_ = sampleRate > 8000.0 ? sampleRate : 44100.0;
    const double fs = fs_;
    aa1_.setup(fs, static_cast<double>(kAaEdgeHz) * 0.5970, 0.7051);
    aa2_.setup(fs, static_cast<double>(kAaEdgeHz) * 1.0313, 2.9406);
    recon_.setup(fs, static_cast<double>(kReconHz), static_cast<double>(kReconQ));
    comp_.att = static_cast<float>(1.0 - std::exp(-1000.0 / (static_cast<double>(kAttackMs) * fs)));
    comp_.rel = static_cast<float>(1.0 - std::exp(-1000.0 / (static_cast<double>(kReleaseMs) * fs)));
    const double pole = static_cast<double>(kEmphasisZeroHz) * std::pow(10.0, static_cast<double>(kEmphasisDb) / 20.0);
    comp_.emph.setup(fs, static_cast<double>(kEmphasisZeroHz), pole);
    comp_.deemph.setup(fs, pole, static_cast<double>(kEmphasisZeroHz));
    comp_.expCouplingR = static_cast<float>(1.0 - 6.283185307179586 * static_cast<double>(kExpCouplingHz) / fs);
    outCouplingR_ = static_cast<float>(1.0 - 6.283185307179586 * static_cast<double>(kOutCouplingHz) / fs);
    outMaxStep_ = static_cast<float>(static_cast<double>(kOutSlewFsPerUs) * 1.0e6 / fs);
    finGrid_ = static_cast<float>(static_cast<double>(kFinGridHz) / fs);
    invFinGrid_ = 1.0f / finGrid_;
    const double dt = static_cast<double>(base::kBlockFrames) / fs; // control period
    const double a = std::exp(-dt / 12.0);                    // VCO drift: AR(1), τ 12 s, σ 0.1 %
    driftA_ = static_cast<float>(a);
    driftB_ = static_cast<float>(0.001 * std::sqrt(1.0 - a * a));
    fmInc_ = static_cast<float>(6.283185307179586 * 5.1 * dt); // supply-ripple FM at 5.1 Hz
    limitDecay_ = static_cast<float>(std::exp(-dt / 0.3));
    init();
}

void VintagePitch::init() noexcept
{
    for (float& a : applied_)
        a = -1.0f; // every knob re-applies
    age_ = -1;
    drift_ = fmPhase_ = 0.0f;
    ctlRng_.seed(0x4046u);
    jitRng_.seed(0x5EEDF1A5u);
    limitHold_ = 0.0f;
    splices_ = limitHits_ = 0;
    applyParams();
    clearMemory();
    fbCur_ = fbTarget_;
}

void VintagePitch::clearMemory() noexcept
{
    for (auto& word : ram_)
        word = wordOf(kAdcMid, kAdcMid);
    for (auto& word : echo_)
        word = wordOf(kAdcMid, kAdcMid);
    w_ = 0;
    e_ = 0;
    preset_ = presetTarget_;
    readPos_ = w_ - static_cast<std::uint32_t>(preset_ + kWindow / 2); // half a window behind: room both ways
    phRef_ = phIn_ = 0.0f;
    xfade_ = {};
    scalar_.reset(comp_);
    vector_.reset(comp_);
    std::fill(std::begin(fb_), std::end(fb_), 0.0f);
    std::fill_n(x_, 2 * kPast, 0.0f);
}

void VintagePitch::reset() noexcept // FX-032: activation / type change — an empty unit, the knobs as stored
{
    applyParams();
    clearMemory();
    fbCur_ = fbTarget_;
    limitHold_ = 0.0f;
}

void VintagePitch::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < base::kKnobs)
        v_[index] = value01;
}

void VintagePitch::setOption(int which, int value) noexcept
{
    if (which == kClearState && value != 0)
        init();
}

float VintagePitch::telemetry(int which) const noexcept
{
    if (which == kTelPointer)
        return std::clamp(static_cast<float>(pointerDelay()) * (1.0f / kWindow), 0.0f, 1.0f);
    if (which == kTelLimit)
        return limitHold_;
    return 0.0f;
}

// ------------------------------------------------------------------------------------------------ control rate

void VintagePitch::setAge(int pct) noexcept
{
    age_ = pct;
    const float a = static_cast<float>(pct) * 0.01f;
    const float nl = 0.1f + 0.9f * a;   // converter quality
    bow_ = 0.002f + 0.020f * nl;        // A/D current-sink bow (2nd order)
    acq_ = 1.0f - (0.01f + 0.05f * nl); // S&H acquisition per sample
    noiseLsb_ = 0.5f + 0.5f * nl;       // async count gating
    const float clockDetune = -0.02f * a;          // the LC master clock runs slow: gain and asymmetric clip
    adcGain_ = 1.0f + clockDetune;
    adcOffset_ = 0.5f * clockDetune;
    deadLsbs_ = pct < 60 ? 0 : (pct < 85 ? 1 : (pct < 97 ? 2 : 3));
    codeMask_ = ~((1 << deadLsbs_) - 1);
    inst_ = 0.15f + 0.85f * a;       // VCO drift, FM and period jitter
    const float fs = static_cast<float>(fs_);
    fref_ = kFrefHz * adcGain_;
    incRef_ = fref_ / fs;
    invIncRef_ = 1.0f / incRef_;
    jitter_ = inst_ * 30.0e-9f * fs; // CD4046 period jitter, in host samples
    comp_.slope1 = 1.0f + 0.05f * a; // compander modules mistrack (the two outputs differently)
    comp_.slope2 = 1.0f - 0.025f * a;
    refBGain_ = 1.0f + 0.02f * a;                               // RA/RB trim: a DC thump under every crossfade
    // AGE is an integer percent. Round 160 * pct / 100 to the nearest frame.
    xfStart_ = 512 - (8 * pct + 2) / 5;
    const float k = 0.25f + 1.75f * nl;                         // D/A bit-weight error, LSBs at the MSB
    using base::simd::F32x4;
    // Each step is an exact multiple of 1/512. Carry the scaled codes
    // forward and process two vectors per 32-byte cache line on ARMv7.
    auto ideal = F32x4::set(0.0f, 1.0f / 512, 2.0f / 512, 3.0f / 512);
    const auto step = F32x4::splat(4.0f / 512);
    const auto error = F32x4::splat(k);
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
#pragma GCC unroll 2
#endif
    for (int c = 0; c < 1024; c += 4, ideal = ideal + step)
    {
        addProduct(ideal, F32x4::load(kErrorA.data() + c), error).store(lutA_ + c);
        addProduct(ideal, F32x4::load(kErrorB.data() + c), error).store(lutB_ + c);
    }
}

APP_ALWAYS_INLINE void VintagePitch::applyParams() noexcept
{
    const auto moved = [&](int k)
    {
        const auto bits = std::bit_cast<std::uint32_t>(v_[k]);
        if (std::bit_cast<std::uint32_t>(applied_[k]) == bits)
            return false;
        applied_[k] = v_[k];
        return true;
    };
    const bool pitch = moved(0);
    const bool fine = moved(1);
    if (pitch || fine)
        ratio_ = ratioOf(semitones(v_[0]), cents(v_[1]));
    if (moved(2))
    {
        constexpr int rate = static_cast<int>(kFrefHz);
        static_assert(kFrefHz == static_cast<float>(rate));
        presetTarget_ = (delayMs(v_[2]) * rate + 500) / 1000;
    }
    if (moved(3))
        fbTarget_ = static_cast<float>(feedbackPct(v_[3])) * 0.01f * kFeedbackCeiling;
    if (moved(4))
        if (const int a = agePct(v_[4]); a != age_)
            setAge(a);
}

APP_ALWAYS_INLINE void VintagePitch::control() noexcept
{
    const float fs = static_cast<float>(fs_);
    const float fref = fref_;
    drift_ = driftA_ * drift_ + driftB_ * ctlRng_.bipolar();
    fmPhase_ += fmInc_;
    if (fmPhase_ > 6.2831853f)
        fmPhase_ -= 6.2831853f;
    const float fm = 0.0003f * std::sin(fmPhase_) + 0.0001f * ctlRng_.bipolar();
    const float wobble = 1.0f + inst_ * (drift_ + fm);
    const float fin = std::clamp(ratio_ * fref * wobble, kRatioMin * fref, kRatioMax * fref);
    incIn_ = fin / fs;
    invIncIn_ = 1.0f / incIn_;
    // DELAY: the read tap jumps by the difference, hidden by a crossfade like any pointer jump — once the previous
    // crossfade is over, so a turning knob never restarts a running one.
    if (presetTarget_ != preset_ && xfade_.idle())
    {
        readPos_ -= static_cast<std::uint32_t>(presetTarget_ - preset_);
        preset_ = presetTarget_;
        splice();
    }
}

// ------------------------------------------------------------------------------------------------ the digital board

void VintagePitch::splice() noexcept
{
    xfade_.countdown = xfStart_;
    ++splices_;
}

namespace
{
// A D/A's output for a word of the RAM.
template <bool Vec> APP_ALWAYS_INLINE V2<Vec> converted(const float* table, std::uint32_t word) noexcept
{
    const auto* const bytes = reinterpret_cast<const char*>(table); // (a whole number of floats on: see wordOf())
    const void *const l = bytes + (word & 0xFFFFu), *const r = bytes + (word >> 16);
    return V2<Vec>::load(static_cast<const float*>(l), static_cast<const float*>(r));
}

// The D/As at n ticks: a's word at the crossfade's REFA and b's at REFB, less 1. b then has a's word.
struct Playback
{
    const float *tableA, *tableB;
    float gainB; // of REFB
    // count: Crossfade::counts()' at the first.
    APP_NOINLINE void run(const std::uint32_t* a, std::uint32_t* b, int count, float* out, int n) const noexcept
    {
        APP_FX_NOFUSE
        using V = V2<true>;
        const V one = V::dup(1.0f);
        // counts() ends this run before the next splice fade starts. REFA stays at zero,
        // but its words must still reach tap B exactly one echo window later.
        if (count == Crossfade::kIdle)
        {
            const V gain = V::dup(gainB);
            for (int i = 0; i < n; ++i)
            {
                const auto word = std::exchange(b[i], a[i]);
                (converted<true>(tableB, word) * gain - one).storePair(out + 2 * i);
            }
            return;
        }
#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && defined(__thumb2__) && ! defined(__ARM_FEATURE_FMA)
        static_assert(kXfadeSteps == 1 << 7 && Crossfade::atCount(4) == 1);
        if (int fours = n & ~3; fours > 0)
        {
            const std::int32_t ahead[4] {0, 1, 2, 3};
            int32x4_t counts = vaddq_s32(vdupq_n_s32(count), vld1q_s32(ahead));
            n -= fours;
            count += fours;
            std::uint32_t w0, w1, x0, x1, t;
            asm volatile("1:\n\t"
                         "vsub.i32 q12, %q[length], %q[count]\n\t"
                         "ldrd %[w0], %[w1], [%[a]], #8\n\t"
                         "vmin.s32 q12, q12, %q[count]\n\t"
                         "ldrd %[x0], %[x1], [%[b]]\n\t"
                         "vadd.i32 %q[count], %q[count], %q[four]\n\t"
                         "strd %[w0], %[w1], [%[b]], #8\n\t"
                         "vmax.s32 q12, q12, %q[zero]\n\t"
                         "uxtah %[t], %[tableA], %[w0]\n\t"
                         "vld1.32 {d16[0]}, [%[t]]\n\t"
                         "vshr.s32 q12, q12, #2\n\t"
                         "add %[t], %[tableA], %[w0], lsr #16\n\t"
                         "vld1.32 {d16[1]}, [%[t]]\n\t"
                         "vcvt.f32.s32 q12, q12, #7\n\t" // … of kXfadeSteps
                         "uxtah %[t], %[tableB], %[x0]\n\t"
                         "vld1.32 {d20[0]}, [%[t]]\n\t"
                         "vsub.f32 q14, %q[one], q12\n\t"
                         "add %[t], %[tableB], %[x0], lsr #16\n\t"
                         "vld1.32 {d20[1]}, [%[t]]\n\t"
                         "vorr q13, q12, q12\n\t"
                         "uxtah %[t], %[tableA], %[w1]\n\t"
                         "vld1.32 {d17[0]}, [%[t]]\n\t"
                         "vmul.f32 q14, q14, %q[gain]\n\t"
                         "add %[t], %[tableA], %[w1], lsr #16\n\t"
                         "vld1.32 {d17[1]}, [%[t]]\n\t"
                         "vzip.32 q12, q13\n\t"
                         "uxtah %[t], %[tableB], %[x1]\n\t"
                         "vld1.32 {d21[0]}, [%[t]]\n\t"
                         "vorr q15, q14, q14\n\t"
                         "add %[t], %[tableB], %[x1], lsr #16\n\t"
                         "vld1.32 {d21[1]}, [%[t]]\n\t"
                         "vzip.32 q14, q15\n\t"
                         "ldrd %[w0], %[w1], [%[a]], #8\n\t"
                         "ldrd %[x0], %[x1], [%[b]]\n\t"
                         "strd %[w0], %[w1], [%[b]], #8\n\t"
                         "uxtah %[t], %[tableA], %[w0]\n\t"
                         "vld1.32 {d18[0]}, [%[t]]\n\t"
                         "add %[t], %[tableA], %[w0], lsr #16\n\t"
                         "vld1.32 {d18[1]}, [%[t]]\n\t"
                         "uxtah %[t], %[tableB], %[x0]\n\t"
                         "vld1.32 {d22[0]}, [%[t]]\n\t"
                         "add %[t], %[tableB], %[x0], lsr #16\n\t"
                         "vld1.32 {d22[1]}, [%[t]]\n\t"
                         "uxtah %[t], %[tableA], %[w1]\n\t"
                         "vld1.32 {d19[0]}, [%[t]]\n\t"
                         "add %[t], %[tableA], %[w1], lsr #16\n\t"
                         "vld1.32 {d19[1]}, [%[t]]\n\t"
                         "uxtah %[t], %[tableB], %[x1]\n\t"
                         "vld1.32 {d23[0]}, [%[t]]\n\t"
                         "add %[t], %[tableB], %[x1], lsr #16\n\t"
                         "vld1.32 {d23[1]}, [%[t]]\n\t"
                         "vmul.f32 q8, q8, q12\n\t"
                         "vmul.f32 q9, q9, q13\n\t"
                         "subs %[n], %[n], #4\n\t"
                         "vmla.f32 q8, q10, q14\n\t"
                         "vmla.f32 q9, q11, q15\n\t"
                         "vsub.f32 q8, q8, %q[one]\n\t"
                         "vsub.f32 q9, q9, %q[one]\n\t"
                         "vst1.32 {d16-d19}, [%[out]]!\n\t"
                         "bne 1b"
                         : [a] "+&r"(a), [b] "+&r"(b), [out] "+&r"(out), [n] "+&r"(fours), [count] "+&w"(counts),
                           [w0] "=&r"(w0), [w1] "=&r"(w1), [x0] "=&r"(x0), [x1] "=&r"(x1), [t] "=&r"(t)
                         : [tableA] "r"(tableA), [tableB] "r"(tableB), [gain] "w"(vdupq_n_f32(gainB)),
                           [one] "w"(vdupq_n_f32(1.0f)), [length] "w"(vdupq_n_s32(kXfadeLength)),
                           [four] "w"(vdupq_n_s32(4)), [zero] "w"(vdupq_n_s32(0))
                         : "q8", "q9", "q10", "q11", "q12", "q13", "q14", "q15", "cc", "memory");
        }
#endif
        for (; n > 0; --n, ++count, out += 2)
        {
            const V refA = V::dup(static_cast<float>(Crossfade::atCount(count)) * (1.0f / kXfadeSteps));
            const V refB = (one - refA) * gainB;
            const auto wordA = *a++, wordB = std::exchange(*b++, wordA);
            (plus(converted<true>(tableA, wordA) * refA, converted<true>(tableB, wordB), refB) - one).storePair(out);
        }
    }
};
} // namespace

// The A/D's and the D/As' trims, in both lanes, for a block.
template <bool Vec> struct VintagePitch::Trims
{
    using V = V2<Vec>;
    V acq, bow, adcOffset, adcGain, noiseLsb, jitter, finGrid, invFinGrid, refBGain;
    std::int32_t codeMask;
    explicit Trims(const VintagePitch& p) noexcept
        : acq(V::dup(p.acq_)), bow(V::dup(p.bow_)), adcOffset(V::dup(p.adcOffset_)), adcGain(V::dup(p.adcGain_)),
          noiseLsb(V::dup(p.noiseLsb_)), jitter(V::dup(p.jitter_)), finGrid(V::dup(p.finGrid_)),
          invFinGrid(V::dup(p.invFinGrid_)), refBGain(V::dup(p.refBGain_)), codeMask(p.codeMask_)
    {
    }

    // An A/D frame at t, between the middle two of four host samples.
    APP_ALWAYS_INLINE void convert(const float* x, V t, V& held, dsp::vpitch::Rng2<Vec>& noise,
                                   dsp::vpitch::Tally2<Vec>& limits, std::uint32_t& word) const noexcept
    {
        APP_FX_NOFUSE
        held = plus(held, hermite<Vec>(x, t) - held, acq);
        const V u = plus(adcOffset, plus(held, held * held - V::dup(0.5f), bow), adcGain);
        const V mid = V::dup(static_cast<float>(kAdcMid));
        const V code = plus(plus(mid, u, mid), noise.bipolar(), noiseLsb);
        // Its whole part is off the scale (the LIMIT LED): below 0, or 1024 and more (from the float before that on).
        limits.add(lt(code, V::dup(0.0f)) | gt(code, V::dup(1023.99994f)));
        vmin(vmax(code, V::dup(0.0f)), V::dup(1023.0f)).toWord(codeMask, word);
    }

    // The D/As step to `out` at t, re-timed to the system clock.
    APP_ALWAYS_INLINE void update(dsp::vpitch::Blep2<Vec>& blep, V out, V t, Rng& rng) const noexcept
    {
        APP_FX_NOFUSE
        const V at = vmin(vmax(plus(t, V::dup(rng.bipolar()), jitter), V::dup(0.0f)), V::dup(0.9999f));
        blep.step(out, whole(at * finGrid) * invFinGrid);
    }
};

// One block of it: the A/D's and the pitch clock's events in time order inside each host sample.
template <bool Vec> void VintagePitch::digitalBoard(Chain<Vec>& c) noexcept
{
    APP_FX_NOFUSE
    using V = V2<Vec>;
    const Trims<Vec> trims(*this);
    for (int i = 0; i < base::kBlockFrames; ++i)
    {
        c.blep.begin();
        float tr = (1.0f - phRef_) * invIncRef_;
        float ti = (1.0f - phIn_) * invIncIn_;
        for (;;)
            if (tr <= ti) // an A/D frame: convert, write
            {
                if (! (tr < 1.0f))
                    break;
                ++w_;
                trims.convert(x_ + 2 * i, V::dup(tr), c.held, c.noise, c.limits, ram_[w_ & kRamMask]);
                if (pointerDelay() > kWindow) // pitch down: a window behind → jump forward (one sample of
                {                             // hysteresis against the read side)
                    readPos_ += static_cast<std::uint32_t>(kWindow);
                    splice();
                }
                tr += invIncRef_;
            }
            else // the pitch clock: read, swap, D/A
            {
                if (! (ti < 1.0f))
                    break;
                ++readPos_;
                if (pointerDelay() < 0) // pitch up: caught up with the write tap → jump back a window
                {
                    readPos_ -= static_cast<std::uint32_t>(kWindow);
                    splice();
                }
                const auto a = ram_[readPos_ & kRamMask], b = std::exchange(echo_[e_], a); // tap B = A, 1024 events ago
                e_ = (e_ + 1u) & (kEchoWords - 1);
                const V refA = V::dup(static_cast<float>(xfade_.step()) * (1.0f / kXfadeSteps));
                const V refB = (V::dup(1.0f) - refA) * trims.refBGain;
                const V out = plus(converted<Vec>(lutA_, a) * refA, converted<Vec>(lutB_, b), refB) - V::dup(1.0f);
                trims.update(c.blep, out, V::dup(ti), jitRng_);
                ti += invIncIn_;
            }
        phRef_ = std::clamp(1.0f - (tr - 1.0f) * incRef_, 0.0f, 0.999999f);
        phIn_ = std::clamp(1.0f - (ti - 1.0f) * incIn_, 0.0f, 0.999999f);
        c.blep.acc.storePair(d_ + 2 * i);
    }
}

// What a block's events are, in the order of time: digitalBoardInPasses() takes them one kind after another.
struct VintagePitch::Events
{
    static_assert(kRatioMax <= 2.0f);
    static constexpr int kFrames = base::kBlockFrames;    // of the A/D: at most one in a host sample
    static constexpr int kTicks = 3 * base::kBlockFrames; // of the pitch clock: two, and one for rounding
    struct Jump
    {
        std::int16_t tick, by; // Clock index and signed window jump, bounded by kTicks and kWindow.
        Jump() = default;
        Jump(int at, int offset) noexcept
            : tick(static_cast<std::int16_t>(at)), by(static_cast<std::int16_t>(offset)) {}
        static_assert(kTicks <= 32767 && kWindow <= 32767);
    };
    int frames = 0, ticks = 0, jumps = 0;
    const float* frameAt[kFrames];               // between the middle two of these four host samples
    alignas(16) float frameTime[2 * kFrames + 2]; // twice each
    // Once all tick weights are known, reuse the clock times for the
    // previous D/A level followed by one stereo level per tick.
    alignas(16) float tickTime[2 + 2 * kTicks];
    int ticksUntil[base::kBlockFrames]; // each host sample's end
    Jump jump[kFrames + kTicks];
};

// digitalBoard() for a host sample no longer than an A/D frame, in parts that each have as few numbers as the processor
// has registers and go through as many events side by side as they can: when everything is; the A/D's frames; what
// each tick of the pitch clock weighs; what the D/As have then; and the sound of that.
APP_SCHEDULE_AFTER_RELOAD void VintagePitch::digitalBoardInPasses(Chain<true>& c) noexcept
{
    APP_FX_NOFUSE
    using V = V2<true>;
    using base::simd::F32x4;
    constexpr int n = base::kBlockFrames;
    const Trims<true> trims(*this);
    Events events;
    findEvents(events);

    { // the A/D's frames. All of them first: a tick reads what was written before it, and nothing is written over that
        static_assert(kRamWords > 120 * 34 + kWindow + n); // the longest DELAY, 120 ms of 33.5 words
        AdcPairs adc {.bow = bow_, .gain = adcGain_, .noiseLsb = noiseLsb_, .acq = {acq_, acq_}, .held = c.held,
                      .noise = c.noise, .limits = c.limits};
        std::fill(std::begin(adc.mid), std::end(adc.mid), static_cast<float>(kAdcMid));
        std::fill(std::begin(adc.offset), std::end(adc.offset), adcOffset_);
        std::fill(std::begin(adc.mask), std::end(adc.mask), codeMask_ * 4);
        std::uint32_t w = w_;
        for (int k = 0; k < events.frames;)
        {
            auto* const words = ram_ + ((w + 1u) & kRamMask);
            const int pairs = std::min(events.frames - k, static_cast<int>(ram_ + kRamWords - words)) / 2;
            const float *const *const at = events.frameAt + k, *const t = events.frameTime + 2 * k;
            adc.run(at, t, words, pairs);
            if (pairs == 0) // the last, or the last before the memory's end
                trims.convert(at[0], V::dup(t[0]), adc.held, adc.noise, adc.limits, *words);
            const int done = std::max(2 * pairs, 1);
            k += done;
            w += static_cast<std::uint32_t>(done);
        }
        w_ = w;
        c.held = adc.held;
        c.noise = adc.noise;
        c.limits = adc.limits;
    }

    const int ticks = events.ticks;
    alignas(16) float weights[2 * (Events::kTicks + 4)];
    {
        const F32x4 jitter = F32x4::splat(jitter_), grid = F32x4::splat(finGrid_), inv = F32x4::splat(invFinGrid_);
        auto rng = jitRng_;
        // Consume each group immediately. Advance jitter exactly once per clock,
        // including when the last vector holds only one to three real ticks.
        const auto group = [&](int k, base::simd::I32x4 random) {
            const F32x4 by = toFloat(random) * F32x4::splat(kUnit);
            const F32x4 t = addProduct(F32x4::load(events.tickTime + k), by, jitter);
            const F32x4 in = min(max(t, F32x4::zero()), F32x4::splat(0.9999f));
            blepWeights(weights + 2 * k, toFloat(truncToInt(in * grid)) * inv);
        };
        int k = 0;
        for (; k + 4 <= ticks; k += 4)
        {
            const int j0 = static_cast<int>(rng.next());
            const int j1 = static_cast<int>(rng.next());
            const int j2 = static_cast<int>(rng.next());
            const int j3 = static_cast<int>(rng.next());
            group(k, base::simd::I32x4::set(j0, j1, j2, j3));
        }
        if (k < ticks)
        {
            int tail[4]{};
            std::fill_n(events.tickTime + ticks, 3, 0.0f);
            for (int i = k; i < ticks; ++i)
                tail[i - k] = static_cast<int>(rng.next());
            group(k, base::simd::I32x4::load(tail));
        }
        jitRng_ = rng;
    }

    float* const levels = events.tickTime;
    c.blep.level.storePair(levels);
    {
        auto xfade = xfade_;
        const auto *jump = events.jump, *const lastJump = jump + events.jumps;
        const auto jumpsBefore = [&](int tick) {
            for (; jump != lastJump && jump->tick == tick; ++jump)
            {
                readPos_ += static_cast<std::uint32_t>(jump->by);
                xfade.countdown = xfStart_;
                ++splices_;
            }
        };
        const Playback play {lutA_, lutB_, refBGain_};
        float* to = levels + 2;
        for (int k = 0; k < ticks;)
        {
            jumpsBefore(k);
            // Up to a jump, or either memory's end:
            const auto from = (readPos_ + 1u) & kRamMask;
            const int run = std::min({(jump != lastJump ? jump->tick : ticks) - k,
                                      kRamWords - static_cast<int>(from), kEchoWords - static_cast<int>(e_)});
            const auto* a = ram_ + from;
            auto* b = echo_ + e_; // tap B = tap A, 1024 ticks ago
            k += run;
            readPos_ += static_cast<std::uint32_t>(run);
            e_ = (e_ + static_cast<std::uint32_t>(run)) & (kEchoWords - 1);
            for (int left = run; left > 0;)
            {
                int count;
                const int some = xfade.counts(left, count);
                play.run(a, b, count, to, some);
                left -= some;
                a += some;
                b += some;
                to += 2 * some;
            }
        }
        jumpsBefore(ticks); // of a frame after the last tick
        xfade_ = xfade;
    }

    auto blep = c.blep;
#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && ! defined(__ARM_FEATURE_FMA)
    // The loop below, with each level read again as the one before the next. (at starts as levels and moves on: without
    // the & they may share a register.)
    const float *at = levels, *weight = weights, *end;
    const int* until = events.ticksUntil;
    float* to = d_;
    int left = n;
    asm volatile("vld1.32 {d1}, [%[levels]]\n\t"
                 "1:\n\t"
                 "ldr %[end], [%[until]], #4\n\t"
                 "vadd.f32 d2, d1, %P[pending]\n\t"
                 "vmov.i32 %P[pending], #0\n\t"
                 "add %[end], %[levels], %[end], lsl #3\n\t"
                 "cmp %[at], %[end]\n\t"
                 "beq 3f\n\t"
                 "2:\n\t"
                 "vld1.32 {d0-d1}, [%[at]], %[pair]\n\t" // the level before, this one
                 "vld1.32 {d3}, [%[weight]]!\n\t"
                 "cmp %[at], %[end]\n\t"
                 "vsub.f32 d0, d1, d0\n\t"
                 "vmla.f32 d2, d0, d3[0]\n\t"
                 "vmls.f32 %P[pending], d0, d3[1]\n\t"
                 "bne 2b\n\t"
                 "3:\n\t"
                 "subs %[left], %[left], #1\n\t"
                 "vst1.32 {d2}, [%[to]]!\n\t"
                 "bne 1b"
                 : [pending] "+&w"(blep.pending.v.v), [at] "+&r"(at), [weight] "+&r"(weight), [until] "+&r"(until),
                   [to] "+&r"(to), [left] "+&r"(left), [end] "=&r"(end)
                 : [levels] "r"(levels), [pair] "r"(8)
                 : "d0", "d1", "d2", "d3", "cc", "memory");
    blep.level = V::loadPair(levels + 2 * ticks);
#else
    const float *level = levels + 2, *weight = weights;
    for (int i = 0; i < n; ++i)
    {
        blep.begin();
        for (const float* const end = levels + 2 + 2 * events.ticksUntil[i]; level != end; level += 2, weight += 2)
            blep.stepWith(V::loadPair(level), V::loadPair(weight));
        blep.acc.storePair(d_ + 2 * i);
    }
#endif
    c.blep = blep;
}

void VintagePitch::findEvents(Events& events) noexcept
{
    APP_FX_NOFUSE
    using V = V2<true>; // the A/D, the pitch clock
    constexpr std::int32_t kOne = std::bit_cast<std::int32_t>(1.0f);
    const V one = V::dup(1.0f), zero = V::dup(0.0f), most = V::dup(0.999999f);
    const V inc = V::make(incRef_, incIn_), inv = V::make(invIncRef_, invIncIn_);
    const V nextTick = V::make(0.0f, invIncIn_);
    V phase = V::make(phRef_, phIn_);
    int ticks = 0, i = 0;
    const float** frameAt = events.frameAt;
    float* frameTime = events.frameTime;
#if APP_SIMD_NEON && defined(__ARM_ARCH_7A__) && defined(__thumb2__) && ! defined(__ARM_FEATURE_FMA)
    if (incIn_ <= 2.0f) // two ticks in a host sample at the most
    {
        const float* in = x_;
        int* until = events.ticksUntil;
        int left = base::kBlockFrames;
        std::uint32_t frame, tick;
        asm volatile("1:\n\t"
                     "vsub.f32 d16, %P[one], %P[phase]\n\t"
                     "vmul.f32 d16, d16, %P[inv]\n\t"
                     "vmov %[frame], %[tick], d16\n\t"
                     "str %[in], [%[at]]\n\t"
                     "strd %[frame], %[frame], [%[time]]\n\t"
                     "str %[tick], [%[tickTime], %[ticks], lsl #2]\n\t"
                     "cmp %[frame], #0x3f800000\n\t"
                     "itt lt\n\t"
                     "addlt %[at], %[at], #4\n\t"
                     "addlt %[time], %[time], #8\n\t"
                     "vcgt.f32 d17, %P[one], d16\n\t"
                     "vand d17, d17, %P[next]\n\t"
                     "cmp %[tick], #0x3f800000\n\t"
                     "it lt\n\t"
                     "addlt %[ticks], %[ticks], #1\n\t"
                     "vadd.f32 d16, d16, d17\n\t"
                     "vmov.32 %[tick], d16[1]\n\t"
                     "cmp %[tick], #0x3f800000\n\t" // the second
                     "bge 2f\n\t"
                     "str %[tick], [%[tickTime], %[ticks], lsl #2]\n\t"
                     "add %[ticks], %[ticks], #1\n\t"
                     "vadd.f32 d16, d16, %P[nextTick]\n\t"
                     "2:\n\t"
                     "vsub.f32 d16, d16, %P[one]\n\t"
                     "vmov.f32 %P[phase], #1.0\n\t"
                     "str %[ticks], [%[until]], #4\n\t"
                     "vmls.f32 %P[phase], d16, %P[inc]\n\t"
                     "add %[in], %[in], #8\n\t"
                     "subs %[left], %[left], #1\n\t"
                     "vmin.f32 %P[phase], %P[phase], %P[most]\n\t"
                     "vmax.f32 %P[phase], %P[phase], %P[zero]\n\t"
                     "bne 1b"
                     : [phase] "+&w"(phase.v.v), [in] "+&r"(in), [at] "+&r"(frameAt), [time] "+&r"(frameTime),
                       [ticks] "+&r"(ticks), [until] "+&r"(until), [left] "+&r"(left), [frame] "=&r"(frame),
                       [tick] "=&r"(tick)
                     : [tickTime] "r"(events.tickTime), [one] "w"(one.v.v), [inv] "w"(inv.v.v), [next] "w"(inv.v.v),
                       [nextTick] "w"(nextTick.v.v), [inc] "w"(inc.v.v), [most] "w"(most.v.v), [zero] "w"(zero.v.v)
                     : "d16", "d17", "cc", "memory");
        i = base::kBlockFrames;
    }
#endif
    // As in the two-clock loop above, write the candidate events and advance
    // only the cursors that fired. At most one A/D frame per sample fits here.
    for (; i < base::kBlockFrames; ++i)
    {
        V t = (one - phase) * inv;
        *frameAt = x_ + 2 * i;
        V::dup(t.first()).storePair(frameTime);
        events.tickTime[ticks] = t.second();
        const int frame = t.firstBits() < kOne;
        frameAt += frame;
        frameTime += 2 * frame;
        ticks += t.secondBits() < kOne;
        t = t + select(lt(t, one), inv, zero);
        for (; t.secondBits() < kOne; t = t + nextTick)
            events.tickTime[ticks++] = t.second();
        events.ticksUntil[i] = ticks;
        phase = vmax(vmin(minus(one, t - one, inc), most), zero);
    }
    events.frames = static_cast<int>(frameAt - events.frameAt);
    events.ticks = ticks;
    phRef_ = phase.first();
    phIn_ = phase.second();
    findJumps(events);
}

// The read tap comes a word nearer to the write tap with each tick of the pitch clock, and is left a word behind with
// each of the A/D's frames. In most blocks it comes to neither end of the window.
void VintagePitch::findJumps(Events& events) const noexcept
{
    const int most = events.ticks - events.frames, start = pointerDelay();
    // Of the slower clock at most one event more than of the faster in any stretch of time; two where rounding tells.
    const bool up = incIn_ > incRef_, apart = std::abs(incIn_ - incRef_) > incRef_ * (1.0f / 256.0f);
    const int more = apart ? 1 : 2;
    auto* jump = events.jump;
    if (start >= std::max(most, 0) + more && start + std::max(-most, 0) + more <= kWindow)
        events.jumps = 0;
    else if (apart && (up ? start < kWindow : start > 0))
    {
        // One jump at the most: at the first of the faster clock's events that comes before the slower's it has to
        // wait for. From there on they all do.
        const auto tickIsFirst = [&](int tick, int frame) {
            const auto i = (events.frameAt[frame] - x_) / 2;
            if (tick >= events.ticksUntil[i])
                return false;
            const bool sooner = i > 0 && tick < events.ticksUntil[i - 1];
            return sooner || events.tickTime[tick] < events.frameTime[2 * frame];
        };
        const int ahead = up ? start : kWindow - start; // of the faster clock's events
        const int count = up ? events.ticks : events.frames, others = up ? events.frames : events.ticks;
        int from = std::min(ahead, count), to = count;
        while (from < to)
        {
            const int middle = (from + to) / 2, other = middle - ahead;
            if (other >= others || (up ? tickIsFirst(middle, other) : ! tickIsFirst(other, middle)))
                to = middle;
            else
                from = middle + 1;
        }
        // Pitch up: caught up with the write tap → back a window. Pitch down: a window behind → forward.
        if (from < count)
            *jump++ = up ? Events::Jump{from, -kWindow} : Events::Jump{from - ahead, kWindow};
        events.jumps = static_cast<int>(jump - events.jump);
    }
    else
        findJumpsInTurn(events);
}

// The same, event by event.
void VintagePitch::findJumpsInTurn(Events& events) const noexcept
{
    int behind = pointerDelay(), tick = 0, frame = 0;
    auto* jump = events.jump;
    for (int i = 0; i < base::kBlockFrames; ++i)
    {
        const auto ticksTo = [&](float time) {
            for (; tick < events.ticksUntil[i] && events.tickTime[tick] < time; ++tick)
                if (--behind < 0)
                {
                    *jump++ = {tick, -kWindow};
                    behind += kWindow;
                }
        };
        if (frame < events.frames && events.frameAt[frame] == x_ + 2 * i)
        {
            ticksTo(events.frameTime[2 * frame++]);
            if (++behind > kWindow) // one sample of hysteresis against the read side
            {
                *jump++ = {tick, kWindow};
                behind -= kWindow;
            }
        }
        ticksTo(1.0f);
    }
    events.jumps = static_cast<int>(jump - events.jump);
}

template <> VintagePitch::Chain<false>& VintagePitch::chain<false>() noexcept
{
    return scalar_;
}
template <> VintagePitch::Chain<true>& VintagePitch::chain<true>() noexcept
{
    return vector_;
}

template <bool Vec> void VintagePitch::run(float* left, float* right) noexcept
{
    APP_FX_NOFUSE
    using V = V2<Vec>;
    using namespace dsp::delay;
    constexpr int n = base::kBlockFrames;
    applyParams();
    control();
    auto& c = chain<Vec>();
    // S1: the input trim and the feedback (the previous block's output, ramped to the knob), as (L, R) pairs.
    using base::simd::F32x4;
    float* const x = x_ + 2 * kPast;
    const F32x4 trim = F32x4::splat(kTrim);
    if (fbCur_ != 0.0f || fbTarget_ != 0.0f)
    {
        const auto feed = [&](int i, F32x4 gain) {
            F32x4 l, r;
            base::simd::loadPairs(fb_ + 2 * i, l, r);
            base::simd::storePairs(x + 2 * i, base::simd::addProduct(F32x4::load(left + i) * trim, l, gain),
                                   base::simd::addProduct(F32x4::load(right + i) * trim, r, gain));
        };
        const F32x4 from = F32x4::splat(fbCur_);
        if (fbCur_ == fbTarget_)
        {
            for (int i = 0; i < n; i += 4)
                feed(i, from);
        }
        else
        {
            const F32x4 step = F32x4::splat((fbTarget_ - fbCur_) * (1.0f / n));
            F32x4 count = F32x4::set(1.0f, 2.0f, 3.0f, 4.0f);
            for (int i = 0; i < n; i += 4, count = count + F32x4::splat(4.0f))
                feed(i, from + step * count);
        }
    }
    else
        for (int i = 0; i < n; i += 4)
            base::simd::storePairs(x + 2 * i, F32x4::load(left + i) * trim, F32x4::load(right + i) * trim);
    fbCur_ = fbTarget_;

    // S2: the compressor (pre-emphasis, 2:1), 4-pole anti-alias filter. Here and in S4 the loop has copies of its state
    // and coefficients: the members it would load and store again on every sample.
    const CompanderLanes<Vec> compander(comp_);
    {
        auto comp = c.comp;
        auto aa1 = c.aa1, aa2 = c.aa2;
        if constexpr (Vec)
        {
            compressPairs(comp, compander, x, n / kGainQuad);
            filterPairs(aa1, aa2, aa1_, aa2_, x, n / 4);
        }
        else
        {
            const SvfLanes<Vec> first(aa1_), second(aa2_);
            for (float* p = x; p != x + 2 * n;)
            {
                comp.quad();
                for (float* const end = p + 2 * kGainQuad; p != end; p += 2)
                    aa2.process(aa1.process(comp.process(V::loadPair(p), compander), first), second).storePair(p);
            }
        }
        c.comp = comp;
        c.aa1 = aa1;
        c.aa2 = aa2;
    }

    // S3: the digital board
    c.limits = {};
    bool done = false;
    if constexpr (Vec)
        if (done = incRef_ <= 1.0f; done)
            digitalBoardInPasses(c);
    if (! done)
        digitalBoard(c); // the reference, and for a host slower than the A/D
    std::copy_n(x_ + 2 * n, 2 * kPast, x_);
    const auto limits = c.limits.count();
    limitHits_ += limits;
    limitHold_ = limits > 0 ? 1.0f : limitHold_ * limitDecay_;

    // S4: reconstruction filter, expander (1:2, de-emphasis), output buffer → the next block's feedback.
    {
        const SvfLanes<Vec> low(recon_);
        const V couplingR = V::dup(outCouplingR_), maxStep = V::dup(outMaxStep_), least = V::dup(-outMaxStep_);
        auto recon = c.recon;
        auto expand = c.expand;
        auto out = c.out;
        if constexpr (Vec)
        {
            // The expander's detector for the whole block first, for the gains side by side.
            alignas(16) float gains[2 * n / kGainQuad];
            listenToPairs(recon, low, expand, compander, d_, gains, n / kGainQuad);
            expanderGains(gains, n / kGainQuad, compander);
            playPairs(expand, out, compander, couplingR, maxStep, least, d_, gains, fb_, n / kGainQuad);
        }
        else
        {
            float* to = fb_;
            for (const float* p = d_; p != d_ + 2 * n;)
            {
                expand.quad(compander);
                for (const float* const end = p + 2 * kGainQuad; p != end; p += 2, to += 2)
                {
                    const V y = expand.process(recon.process(V::loadPair(p), low), compander);
                    out.process(y, couplingR, maxStep, least).storePair(to);
                }
            }
        }
        c.recon = recon;
        c.expand = expand;
        c.out = out;
    }

    // Its rails, and S5: the make-up gain.
    const F32x4 makeup = F32x4::splat(kMakeup);
    for (int i = 0; i < n; i += 4)
    {
        F32x4 l, r;
        base::simd::loadPairs(fb_ + 2 * i, l, r);
        l = atRails(l);
        r = atRails(r);
        base::simd::storePairs(fb_ + 2 * i, l, r);
        (l * makeup).store(left + i);
        (r * makeup).store(right + i);
    }
}

void VintagePitch::processScalar(float* left, float* right) noexcept
{
    run<false>(left, right);
}

void VintagePitch::processVector(float* left, float* right) noexcept
{
    run<true>(left, right);
}


void VintagePitch::process(float* left, float* right, const ProcessContext&) noexcept
{
    run<true>(left, right);
}
} // namespace fx

// Registration: every slot kind (a harmonizer on a send is the classic doubler), the shell's input fade, no wet
// high-pass (the unit has its own coupling capacitors), MIX = dry 1 − v / wet v.
const fx::EffectDescriptor fx::effects::kVintagePitchEffect{
    .id = "vpitch",
    .name = "VINTAGE PITCH",
    .slots = static_cast<std::uint8_t>(fx::SlotKind::Insert | fx::SlotKind::Send) |
             static_cast<std::uint8_t>(fx::SlotKind::Master),
    .params = {"fx.vpitch.pitch", "fx.vpitch.fine", "fx.vpitch.delay", "fx.vpitch.feedback", "fx.vpitch.age",
               "fx.vpitch.mix"},
    .options = {},
    .visual = "pitchSplice",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::InputFade),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::VintagePitch>,
    .featureFlag = {}};
