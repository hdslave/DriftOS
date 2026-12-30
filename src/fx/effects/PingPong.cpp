// Ping Pong Delay — see PingPong.h.
#include "fx/effects/PingPong.h"

#include "base/simd/F32x2.h"
#include "base/simd/F32x4.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"
#include "fx/effects/InsertDelay.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace fx
{
namespace
{
constexpr double kTwoPi = 6.283185307179586;

#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
// ARMv7 NEON always rounds to nearest and flushes denormals to zero, while VFP follows the FPSCR. The paired
// loop below repeats the scalar arithmetic lane by lane, so it gives the same bits only in that mode: FZ set
// and round to nearest, as on every DSP thread (ReverseReverb's gate).
APP_ALWAYS_INLINE bool neonMatchesVfp() noexcept
{
    unsigned fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    constexpr unsigned kFlushToZero = 1u << 24, kRoundingMode = 3u << 22;
    return (fpscr & (kFlushToZero | kRoundingMode)) == kFlushToZero;
}
#endif

APP_NOINLINE void fadeInput(float* left, float* right, bool cross) noexcept
{
    constexpr int last = base::kBlockFrames - 1;
    // Leave the fully stereo endpoint untouched, even for nearly cancelling inputs.
    int i = cross ? 0 : 1;
    const int end = cross ? last : last + 1;
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    if (neonMatchesVfp())
#endif
    {
        using base::simd::F32x4;
        const auto step = F32x4::splat(cross ? 4.0f : -4.0f);
        auto pos = cross ? F32x4::set(0, 1, 2, 3) : F32x4::set(last - 1, last - 2, last - 3, last - 4);
        for (; i + 4 <= end; i += 4)
        {
            const auto l = F32x4::load(left + i), r = F32x4::load(right + i);
            const auto mono = (l + r) * F32x4::splat(0.5f);
            const auto mix = pos * F32x4::splat(1.0f / last);
            addProduct(mono, l - mono, mix).store(left + i);
            (r * mix).store(right + i);
            pos = pos + step;
        }
    }
    for (; i < end; ++i)
    {
        const float mono = 0.5f * (left[i] + right[i]);
        const float mix = static_cast<float>(cross ? i : last - i) * (1.0f / last);
        left[i] = mono + (left[i] - mono) * mix;
        right[i] *= mix;
    }
}

float onePole(double hz, double fs) noexcept // the one-pole's coefficient a: y += a·(x − y)
{
    return static_cast<float>(1.0 - std::exp(-kTwoPi * hz / fs));
}
} // namespace

float PingPong::timeMs(float v, bool sync, float bpm) noexcept
{
    return sync ? InsertDelay::syncMs(v, bpm) : InsertDelay::freeMs(v);
}

int PingPong::feedbackPct(float v) noexcept
{
    return static_cast<int>(std::lrint(std::fmin(std::fmax(v, 0.0f), 1.0f) * 100.0f));
}

float PingPong::hiCutHz(float v) noexcept
{
    return 1000.0f * std::pow(20.0f, std::fmin(std::fmax(v, 0.0f), 1.0f));
}

float PingPong::loCutHz(float v) noexcept
{
    return 20.0f * std::pow(50.0f, std::fmin(std::fmax(v, 0.0f), 1.0f));
}

int PingPong::widthPct(float v) noexcept
{
    return feedbackPct(v);
}

namespace
{
// 1/d by a bit-twiddle seed and two Newton steps (rel. err < 7e-6 over the saturator's d ∈ [27, 108] — the
// shaped value's peak error is −103 dBFS, inaudible there) instead of an unpipelined division per sample.
// Valid for d > 0 only; the saturator's denominator is 27 + 9x² by construction.
float recip(float d) noexcept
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
} // namespace

float PingPong::saturate(float x) noexcept
{
    x = x > 3.0f ? 3.0f : (x < -3.0f ? -3.0f : x);
    const float x2 = x * x;
    return x * (27.0f + x2) * recip(27.0f + 9.0f * x2);
}

void PingPong::prepare(double sampleRate, int)
{
    fs_ = sampleRate;
    maxDelay_ = static_cast<std::uint32_t>(std::ceil(static_cast<double>(kMaxMs) * 0.001 * sampleRate)) + 2u;
    std::uint32_t size = 1024;
    while (size < maxDelay_ + 4u)
        size <<= 1u;
    ringL_.assign(size, 0.0f); // rt-ok: prepare (message thread, start-up)
    ringR_.assign(size, 0.0f); // rt-ok: prepare
    mask_ = size - 1u;
    glide_ = 1.0 - std::exp(-1.0 / (0.050 * sampleRate));  // 50 ms
    smooth_ = static_cast<float>(1.0 - std::exp(-1.0 / (0.010 * sampleRate))); // 10 ms
    init();
}

void PingPong::init() noexcept
{
    constexpr float kDefaults[base::kKnobs] = {49.0f / 99.0f, 0.45f, 0.75f, 0.25f, 1.0f, 0.45f};
    for (int k = 0; k < base::kKnobs; ++k)
    {
        v_[k] = kDefaults[k];
        applied_[k] = -1.0f;
    }
    sync_ = cross_ = syncApplied_ = false;
    bpmApplied_ = -1.0f;
    bpm_ = 120.0f;
    w_ = 0;
    lastBlock_ = 0;
    clearHistory();
    applyParams(bpm_);
    d_ = static_cast<double>(dTarget_);
    g_ = gTarget_;
    wid_ = widTarget_;
}

void PingPong::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < base::kKnobs)
        v_[index] = value01;
}

void PingPong::setOption(int which, int value) noexcept
{
    if (which == kOptSync)
        sync_ = value != 0;
    else if (which == kOptMode)
        cross_ = value == 1;
    else if (which == kClearState && value != 0)
        init();
}

void PingPong::applyParams(float bpm) noexcept // control rate: only what moved
{
    const bool timeMoved = v_[0] != applied_[0] || sync_ != syncApplied_ || (sync_ && bpm != bpmApplied_);
    if (timeMoved)
    {
        applied_[0] = v_[0];
        syncApplied_ = sync_;
        bpmApplied_ = bpm;
        float s = timeMs(v_[0], sync_, bpm) * 0.001f * static_cast<float>(fs_);
        const float hi = static_cast<float>(maxDelay_ - 2u);
        dTarget_ = s < 1.0f ? 1.0f : (s > hi ? hi : s);
    }
    if (v_[1] != applied_[1])
    {
        applied_[1] = v_[1];
        gTarget_ = static_cast<float>(feedbackPct(v_[1])) * 0.01f;
    }
    if (v_[2] != applied_[2])
    {
        applied_[2] = v_[2];
        const double nyq = 0.45 * fs_;
        const double hz = static_cast<double>(hiCutHz(v_[2]));
        lpA_ = onePole(hz < nyq ? hz : nyq, fs_);
    }
    if (v_[3] != applied_[3])
    {
        applied_[3] = v_[3];
        hpA_ = onePole(static_cast<double>(loCutHz(v_[3])), fs_);
    }
    if (v_[4] != applied_[4])
    {
        applied_[4] = v_[4];
        widTarget_ = static_cast<float>(widthPct(v_[4])) * 0.01f;
    }
}

void PingPong::reset() noexcept // activation / type change: the stored values apply, no pre-reset audio
{
    for (auto& a : applied_)
        a = -1.0f;
    bpmApplied_ = -1.0f;
    applyParams(bpm_);
    d_ = static_cast<double>(dTarget_);
    g_ = gTarget_;
    wid_ = widTarget_;
    lastBlock_ = 0;
    clearHistory();
}

void PingPong::clearHistory() noexcept
{
    written_ = 0;
    lpL_ = lpR_ = hpL_ = hpR_ = 0.0f;
}

float PingPong::tap(const std::vector<float>& ring, std::uint32_t age) const noexcept
{
    return age <= written_ ? ring[(w_ - age) & mask_] : 0.0f; // older than the last reset: silence
}

void PingPong::process(float* left, float* right, const ProcessContext& ctx) noexcept
{
    // A fully muted strip skips its inserts. Discard repeats from before the gap
    // without touching the buffers or resetting the delay's settings.
    if (ctx.blockIndex - lastBlock_ > 1)
        clearHistory();
    lastBlock_ = ctx.blockIndex;
    bpm_ = static_cast<float>(ctx.bpm);
    applyParams(bpm_);
    // Land exactly on the requested tap, even on a downward glide where a
    // tiny leftover fraction can still put a trace into the next sample.
    if (std::abs(d_ - static_cast<double>(dTarget_)) < 1.0e-7)
        d_ = static_cast<double>(dTarget_);
    // A live mode change alters only the signal entering the two rings.
    // Fade the input routing over one block, leaving the feedback and
    // already recorded repeats intact. A new or cleared tap starts directly.
    const bool changing = written_ != 0 && previousCross_ != cross_;
    const bool stereoInput = cross_ || changing;
    previousCross_ = cross_;
    if (changing)
        fadeInput(left, right, cross_);
    float* rl = ringL_.data();
    float* rr = ringR_.data();
    // Once the oldest possible pair of taps is valid, no read can reach
    // pre-reset history. The rest of the power-of-two ring is padding.
    const std::uint32_t full = maxDelay_;
    // One sample. Steady (all reachable history written since the last reset): the taps' age check can never fire,
    // so the loop reads the rings directly — the same values tap() returns there.
    const auto step = [&](int i, auto steadyT) noexcept
    {
        constexpr bool steady = decltype(steadyT)::value;
        d_ += (static_cast<double>(dTarget_) - d_) * glide_;
        g_ += (gTarget_ - g_) * smooth_;
        wid_ += (widTarget_ - wid_) * smooth_;

        const auto whole = static_cast<std::uint32_t>(d_);
        const float frac = static_cast<float>(d_ - whole);
        float aL, bL, aR, bR;
        if constexpr (steady)
        {
            aL = ringL_[(w_ - whole) & mask_];
            bL = ringL_[(w_ - whole - 1u) & mask_];
            aR = ringR_[(w_ - whole) & mask_];
            bR = ringR_[(w_ - whole - 1u) & mask_];
        }
        else
        {
            aL = tap(ringL_, whole);
            bL = tap(ringL_, whole + 1u);
            aR = tap(ringR_, whole);
            bR = tap(ringR_, whole + 1u);
        }
        float yL = aL + frac * (bL - aL);
        float yR = aR + frac * (bR - aR);

        lpL_ += lpA_ * (yL - lpL_); // HI CUT
        lpR_ += lpA_ * (yR - lpR_);
        hpL_ += hpA_ * (lpL_ - hpL_); // LO CUT: the low part, subtracted
        hpR_ += hpA_ * (lpR_ - hpR_);
        yL = lpL_ - hpL_;
        yR = lpR_ - hpR_;

        const float fbL = saturate(g_ * yL), fbR = saturate(g_ * yR);
        const float inL = left[i], inR = right[i];
        const std::uint32_t wi = w_ & mask_;
        if (stereoInput)
        {
            rl[wi] = inL + fbR;
            rr[wi] = inR + fbL;
        }
        else
        {
            rl[wi] = 0.5f * (inL + inR) + fbR;
            rr[wi] = fbL;
        }
        ++w_;

        const float m = 0.5f * (yL + yR), s = 0.5f * (yL - yR) * wid_;
        left[i] = m + s;
        right[i] = m - s;
    };
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    if (neonMatchesVfp())
    {
        // L/R paired, including the first block after reset: every per-sample computation is L/R-independent given the state
        // (the feedback dependency is sample-to-sample, not channel-to-channel), so the two channels run
        // as the two lanes of one F32x2 with the same operations in the same per-sample order. The
        // feedback saturator uses the same bit seed and two reciprocal steps as saturate().
        using base::simd::F32x2;
        auto lp = F32x2::set(lpL_, lpR_), hp = F32x2::set(hpL_, hpR_);
        const auto smooth = F32x2::splat(smooth_);
        const auto goals = F32x2::set(gTarget_, widTarget_);
        auto controls = F32x2::set(g_, wid_);
        const auto processBlock = [&]<bool Moving>() {
            // At a fixed delay, the first tap of one frame is the
            // second tap of the following frame, including startup.
            F32x2 previous = F32x2::splat(0.0f);
            if constexpr (! Moving)
            {
                const auto age = static_cast<std::uint32_t>(d_) + 1u;
                if (age <= written_)
                {
                    const auto pos = (w_ - age) & mask_;
                    previous = F32x2::set(rl[pos], rr[pos]);
                }
            }
            for (int i = 0; i < base::kBlockFrames; ++i)
            {
                if constexpr (Moving)
                    d_ += (static_cast<double>(dTarget_) - d_) * glide_;
                controls = addProduct(controls, goals - controls, smooth);

                const auto whole = static_cast<std::uint32_t>(d_);
                const float frac = static_cast<float>(d_ - whole);
                // The age limit is shared by both channels. Include the frames
                // already recorded in this block and never read pre-reset audio.
                const auto available = written_ + static_cast<std::uint32_t>(i);
                const auto pair = [&](std::uint32_t age) noexcept
                {
                    if (age > available)
                        return F32x2::splat(0.0f);
                    const auto pos = (w_ - age) & mask_;
                    return F32x2::set(rl[pos], rr[pos]);
                };
                const auto a = pair(whole), b = Moving ? pair(whole + 1u) : previous;
                previous = a;
                F32x2 y = addProduct(a, b - a, F32x2::splat(frac));

                lp = addProduct(lp, y - lp, F32x2::splat(lpA_));
                hp = addProduct(hp, lp - hp, F32x2::splat(hpA_));
                y = lp - hp;

                const F32x2 x = min(max(y * controls.lo(), F32x2::splat(-3.0f)), F32x2::splat(3.0f));
                const F32x2 x2 = x * x;
                const auto c = F32x2::splat(27.0f), two = F32x2::splat(2.0f);
                const auto den = addProduct(c, x2, F32x2::splat(9.0f));
                const auto seed = vsub_u32(vdup_n_u32(0x7ef311f5u), vreinterpret_u32_f32(den.v));
                F32x2 inv{vreinterpret_f32_u32(seed)};
                inv = inv * (two - den * inv);
                inv = inv * (two - den * inv);
                const auto feedback = x * (c + x2) * inv;
                const float fbL = feedback.lo(), fbR = feedback.hi();
                const float inL = left[i], inR = right[i];
                const std::uint32_t wi = w_ & mask_;
                if (stereoInput)
                {
                    rl[wi] = inL + fbR;
                    rr[wi] = inR + fbL;
                }
                else
                {
                    rl[wi] = 0.5f * (inL + inR) + fbR;
                    rr[wi] = fbL;
                }
                ++w_;

                const float m = 0.5f * (y.lo() + y.hi());
                const float s = 0.5f * (y.lo() - y.hi()) * controls.hi();
                left[i] = m + s;
                right[i] = m - s;
            }
        };
        // Once the glide has landed, both tap ages and the fractional
        // weight are invariant. Keep the history check during warm-up.
        if (d_ == static_cast<double>(dTarget_))
            processBlock.template operator()<false>();
        else
            processBlock.template operator()<true>();
        g_ = controls.lo();
        wid_ = controls.hi();
        written_ = std::min(full, written_ + static_cast<std::uint32_t>(base::kBlockFrames));
        lpL_ = lp.lo();
        lpR_ = lp.hi();
        hpL_ = hp.lo();
        hpR_ = hp.hi();
        return;
    }
#endif
    int i = 0;
    for (; i < base::kBlockFrames && written_ < full; ++i)
    {
        step(i, std::false_type{});
        ++written_;
    }
    for (; i < base::kBlockFrames; ++i)
        step(i, std::true_type{});
}
} // namespace fx

namespace
{
constexpr std::string_view kPingPongOptions[] = {"fx.pingpong.sync", "fx.pingpong.type1"};
} // namespace

// Registration: every slot kind (a delay on the send is the classic), the shell's input fade, no wet high-pass (the
// LO CUT is in the loop), the delays' piecewise mix law of k5.
const fx::EffectDescriptor fx::effects::kPingPongEffect{
    .id = "pingpong",
    .name = "PING PONG DELAY",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.pingpong.time", "fx.pingpong.feedback", "fx.pingpong.hiCut", "fx.pingpong.loCut",
               "fx.pingpong.width", "fx.pingpong.mix"},
    .options = kPingPongOptions,
    .visual = "pingPongTaps",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::InputFade),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::DelayPiecewise),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::PingPong>,
    .featureFlag = {},
    .quietWindowMs = static_cast<int>(fx::PingPong::kMaxMs)};
