#include "engine/fx/XyOwn.h"

#include "base/IntMath.h"
#include "base/NearMath.h"
#include "base/simd/F32x2.h"
#include "base/simd/F32x4.h"
#include "engine/Block.h"

#include <algorithm>
#include <cmath>

namespace engine::fxbank
{
namespace
{
constexpr double kPi = 3.14159265358979;
constexpr double kDelaySeconds = 4.0; // the echo line: a beat at 15 BPM, or 4 at 60
float clamp01(float v) noexcept
{
    return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
}
// One sample of a TPT state-variable filter (Cytomic): band (normalised to unity at the peak), high- or low-pass.
XyFilterCoefficients svfCoef(double hz, float q, double sr) noexcept
{
    const double g = std::tan(kPi * std::clamp(hz, 20.0, 0.45 * sr) / sr);
    const double k = 1.0 / static_cast<double>(std::max(0.5f, q));
    const double a1 = 1.0 / (1.0 + g * (g + k));
    return {static_cast<float>(a1), static_cast<float>(g * a1), static_cast<float>(g * g * a1), static_cast<float>(k)};
}
// Step the coefficients together, once per stereo frame. The first frame of
// a new play uses its own cutoff. Each block starts from the exact last target.
struct Sweep
{
    XyFilterCoefficients current, step;
    Sweep(XyFilterCoefficients& previous, XyFilterCoefficients target) noexcept
        : current(previous.a1 > 0.0f ? previous : target),
          step{(target.a1 - current.a1) / kBlockFrames, (target.a2 - current.a2) / kBlockFrames,
               (target.a3 - current.a3) / kBlockFrames, (target.k - current.k) / kBlockFrames}
    {
        previous = target;
    }
    const XyFilterCoefficients& next() noexcept
    {
        current.a1 += step.a1;
        current.a2 += step.a2;
        current.a3 += step.a3;
        current.k += step.k;
        return current;
    }
};

enum class SvfMode { Band, High };
template <SvfMode Mode> float svfTick(float& ic1, float& ic2, const XyFilterCoefficients& c, float v0) noexcept
{
    const float v3 = v0 - ic2;
    const float v1 = c.a1 * ic1 + c.a2 * v3;
    const float v2 = ic2 + c.a2 * ic1 + c.a3 * v3;
    ic1 = 2.0f * v1 - ic1;
    ic2 = 2.0f * v2 - ic2;
    if (std::fabs(ic1) < 1e-20f)
        ic1 = 0.0f; // no denormals
    if (std::fabs(ic2) < 1e-20f)
        ic2 = 0.0f;
    if constexpr (Mode == SvfMode::High)
        return v0 - c.k * v1 - v2;
    else
        return c.k * v1;
}
// The same filter's low-pass, both channels at once; a: a1, a2, a3.
APP_ALWAYS_INLINE base::simd::F32x2 lowPass(base::simd::F32x2& ic1, base::simd::F32x2& ic2, base::simd::F32x4 a,
                                            base::simd::F32x2 v0) noexcept
{
    using namespace base::simd;
    const auto v3 = v0 - ic2;
    const auto v1 = mulLane<0>(ic1, a) + mulLane<1>(v3, a);
    const auto v2 = ic2 + mulLane<1>(ic1, a) + mulLane<2>(v3, a);
    const auto least = F32x2::splat(1e-20f);
    ic1 = zeroBelow(v1 + v1 - ic1, least);
    ic2 = zeroBelow(v2 + v2 - ic2, least);
    return v2;
}
// The beats a block covers: the transport's quarters while it plays, else time at the tempo.
double blockBeats(const XyOwnBlock& b) noexcept
{
    if (b.playing && b.ppqEnd > b.ppqStart)
        return b.ppqEnd - b.ppqStart;
    return static_cast<double>(kBlockFrames) * (b.bpm > 0.0 ? b.bpm : 120.0) / (60.0 * b.sampleRate);
}
// PolyBLEP: the step correction around a naive saw's or square's jump (t = phase 0–1, dt = its step).
float polyBlep(double t, double dt) noexcept
{
    if (t < dt)
    {
        t /= dt;
        return static_cast<float>(t + t - t * t - 1.0);
    }
    if (t > 1.0 - dt)
    {
        t = (t - 1.0) / dt;
        return static_cast<float>(t * t + t + t + 1.0);
    }
    return 0.0f;
}
// SPIRAL soft-clips every feedback sample. The [7/6] Padé approximant of
// tanh keeps the unity slope and stays within 3e-7 on [-2, 2] in float.
// Use the original curve outside that interval for hot inputs.
float spiralFeedback(float x) noexcept
{
    if (std::fabs(x) > 2.0f)
        return std::tanh(x);
    const float z = x * x;
    return x * (135135.0f + z * (17325.0f + z * (378.0f + z))) /
               (135135.0f + z * (62370.0f + z * (3150.0f + 28.0f * z)));
}
// The room: Freeverb's comb and all-pass lengths (samples at 44.1 kHz), a short decay, some damping, a little wet.
constexpr double kRoomCombs[] = {1116.0, 1188.0, 1277.0, 1356.0};
constexpr double kRoomAllpasses[] = {556.0, 441.0};
constexpr float kRoomFeedback = 0.78f, kRoomDamp = 0.35f, kRoomWet = 0.12f;
// SUPERSAW's seven saws: detune in semitones and pan (−1 left … 1 right); the centre one unspread.
constexpr float kDetune[] = {0.0f, -0.11f, 0.11f, -0.23f, 0.23f, -0.37f, 0.37f};
constexpr float kPan[] = {0.0f, -0.35f, 0.35f, -0.7f, 0.7f, -1.0f, 1.0f};
double beatFrames(const XyOwnBlock& b) noexcept
{
    return 60.0 / (b.bpm > 0.0 ? b.bpm : 120.0) * b.sampleRate;
}
} // namespace

float tapeStopSeconds(float v) noexcept
{
    return kTapeMinSeconds * std::pow(kTapeMaxSeconds / kTapeMinSeconds, clamp01(v));
}
float noiseSweepHz(float v) noexcept
{
    return 100.0f * std::pow(120.0f, clamp01(v));
}

float synthNote(float v) noexcept
{
    return 33.0f + 60.0f * clamp01(v);
}
float synthHz(float note) noexcept
{
    return 440.0f * std::exp2((note - 69.0f) / 12.0f);
}

// Away from the jump the correction is 0 and the phase cannot wrap, so whole runs need neither test: the values are
// those of the plain loop.
void sawBlock(double& phase, const float* hz, double highest, double invRate, float* out) noexcept
{
    const double most = highest * invRate * 1.000001, perStep = 1.0 / most; // rounded up: a run never reaches the jump
    double t = phase;
    for (int n = 0; n < kBlockFrames;)
    {
        const double room = 1.0 - most - t; // t > 1 - dt is where the jump begins
        if (t >= most && room >= 2.0 * most)
        {
            for (const int end = std::min(kBlockFrames, n + static_cast<int>(room * perStep)); n < end; ++n)
            {
                out[n] = static_cast<float>(t + t - 1.0);
                t += static_cast<double>(hz[n]) * invRate;
            }
            continue;
        }
        const double dt = static_cast<double>(hz[n]) * invRate;
        out[n++] = static_cast<float>(2.0 * t - 1.0) - polyBlep(t, dt);
        t += dt;
        if (t >= 1.0)
            t -= 1.0;
    }
    phase = t;
}

void XyOwnFx::prepare(double sampleRate)
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0; // lint-ok: a fallback rate
    gatePole_ = std::exp(-1.0f / (0.002f * static_cast<float>(sampleRate_)));
    const auto size = static_cast<std::size_t>(kDelaySeconds * sampleRate_);
    delayL_.assign(size, 0.0f);
    delayR_.assign(size, 0.0f);
    // The room's lines (Freeverb's tunings at 44.1 kHz, scaled); the right channel's 23 samples longer: width.
    const double scale = sampleRate_ / 44100.0;
    for (std::size_t ch = 0; ch < 2; ++ch)
    {
        const double spread = ch == 0 ? 0.0 : 23.0;
        const auto lineSize = [scale, spread](double tuning) {
            return std::max<std::size_t>(1, static_cast<std::size_t>((tuning + spread) * scale));
        };
        for (std::size_t i = 0; i < 4; ++i)
            combs_[ch][i].buf.assign(lineSize(kRoomCombs[i]), 0.0f);
        for (std::size_t i = 0; i < 2; ++i)
            allpasses_[ch][i].buf.assign(lineSize(kRoomAllpasses[i]), 0.0f);
    }
    for (std::size_t v = 0; v < ratios_.size(); ++v)
        ratios_[v] = std::exp2(kDetune[v] / 12.0f);
    start(XyOwn::None);
}

void XyOwnFx::start(XyOwn kind) noexcept
{
    write_ = 0; // the line is not cleared (megabytes, on the audio thread): reads past elapsed_ are silence

    echoLength_ = echoFrames_ = 0;
    echoPrimed_ = false;
    generatorGain_ = 1.0f;
    lenNow_ = 0.0;
    lastTone_ = -1.0f;
    elapsed_ = 0;
    hp_[0] = hp_[1] = hpIn_[0] = hpIn_[1] = lp_[0] = lp_[1] = 0.0f;
    capture_ = 1.0f;
    gatePhase_ = 0.0;
    gate_ = 1.0f;
    if (kind != XyOwn::NoiseSweep && kind != XyOwn::Synth && kind != XyOwn::None)
        return; // gate and echo touches never use the generators' room
    level_ = -1.0f;
    cutoff_ = {};
    svf_[0] = svf_[1] = {};
    if (kind != XyOwn::Synth)
        pink_ = {};
    if (kind != XyOwn::NoiseSweep)
    {
        for (std::size_t v = 0; v < phase_.size(); ++v) // spread starts to avoid a unison transient
            phase_[v] = std::fmod(static_cast<double>(v) * 0.618034, 1.0);
        synthHz_ = 0.0f;
    }
    // Each room line ignores samples predating this touch until it has wrapped.
    for (auto& ch : combs_)
        for (auto& c : ch)
        {
            c.pos = 0;
            c.lp = 0.0f;
        }
    for (auto& ch : allpasses_)
        for (auto& a : ch)
            a.pos = 0;
}

float XyOwnFx::noise() noexcept
{
    seed_ ^= seed_ << 13; // xorshift32
    seed_ ^= seed_ >> 17;
    seed_ ^= seed_ << 5;
    return static_cast<float>(static_cast<std::int32_t>(seed_)) * (1.0f / 2147483648.0f);
}

float XyOwnFx::pink(int ch, float w) noexcept // Paul Kellet's refined filter
{
    auto& b = pink_[static_cast<std::size_t>(ch)];
    b[0] = 0.99886f * b[0] + w * 0.0555179f;
    b[1] = 0.99332f * b[1] + w * 0.0750759f;
    b[2] = 0.96900f * b[2] + w * 0.1538520f;
    b[3] = 0.86650f * b[3] + w * 0.3104856f;
    b[4] = 0.55000f * b[4] + w * 0.5329522f;
    b[5] = -0.7616f * b[5] - w * 0.0168980f;
    const float out = b[0] + b[1] + b[2] + b[3] + b[4] + b[5] + b[6] + w * 0.5362f; // lint-ok: Kellet's seventh term
    b[6] = w * 0.115926f; // lint-ok: Kellet's seventh term
    return out * 0.11f; // about the white noise's level
}

void XyOwnFx::synthBlock(float* l, float* r, const XyOwnBlock& b) noexcept
{
    const int wave = b.option[0]; // SUPERSAW, SAW, SQUARE
    float note = synthNote(b.knob[0]);
    if (b.option[1] == 1) // STEP SEMITONE
        note = std::round(note);
    const float target = synthHz(note);
    // The glide: 40 ms towards the pad's pitch, per block (the first block of a play jumps there).
    const float glide = 1.0f - std::exp(-static_cast<float>(kBlockFrames) / (0.04f * static_cast<float>(b.sampleRate)));
    const float from = synthHz_ > 0.0f ? synthHz_ : target;
    const float to = from + (target - from) * glide;
    synthHz_ = to;
    // CUTOFF: from the fundamental to 48 harmonics, following the pitch, so every note is heard at every Y.
    const float y = clamp01(b.knob[1]);
    const Sweep sweep(cutoff_, svfCoef(static_cast<double>(to) * std::pow(48.0, static_cast<double>(y)), 1.6f, b.sampleRate));
    const float level = 0.35f * clamp01(b.knob[2]) * clamp01(b.knob[2]);
    const int voices = wave == 0 ? kVoices : 1;
    const float norm = wave == 0 ? 0.42f : 1.0f; // seven saws' sum at about one saw's level
    using base::simd::F32x2;
    using base::simd::F32x4;
    alignas(16) float gl[kBlockFrames], gr[kBlockFrames], hz[kBlockFrames], own[kBlockFrames], osc[kVoices][kBlockFrames];
    const double invRate = 1.0 / b.sampleRate;
    const auto start = F32x4::splat(from), way = F32x4::splat(to - from), part = F32x4::splat(1.0f / kBlockFrames);
    auto place = F32x4::set(1.0f, 2.0f, 3.0f, 4.0f);
    for (int n = 0; n < kBlockFrames; n += 4, place = place + F32x4::splat(4.0f))
        (start + way * place * part).store(hz + n);
    for (int v = 0; v < voices; ++v)
    {
        const auto ratio = F32x4::splat(ratios_[static_cast<std::size_t>(v)]);
        for (int n = 0; n < kBlockFrames; n += 4)
            (F32x4::load(hz + n) * ratio).store(own + n);
        auto& t = phase_[static_cast<std::size_t>(v)];
        if (wave != 2)
        {
            sawBlock(t, own, static_cast<double>(std::max(own[0], own[kBlockFrames - 1])), invRate, osc[v]);
            continue;
        }
        for (int n = 0; n < kBlockFrames; ++n) // SQUARE: two steps a cycle
        {
            const double dt = static_cast<double>(own[n]) * invRate;
            float o = t < 0.5 ? 1.0f : -1.0f;
            o += polyBlep(t, dt);
            o -= polyBlep(base::fmodNear(t + 0.5, 1.0), dt); // std::fmod's value, no call (base/NearMath.h)
            osc[v][n] = o;
            t += dt;
            if (t >= 1.0)
                t -= 1.0;
        }
    }
    const float before = level_ < 0.0f ? level : level_;
    auto gain = F32x2::splat(before);
    const auto increment = F32x2::splat((level - before) / kBlockFrames);
    level_ = level;
    auto a = F32x4::set(sweep.current.a1, sweep.current.a2, sweep.current.a3, 0.0f);
    const auto aStep = F32x4::set(sweep.step.a1, sweep.step.a2, sweep.step.a3, 0.0f);
    auto low = F32x2::set(svf_[0].ic1, svf_[1].ic1), high = F32x2::set(svf_[0].ic2, svf_[1].ic2);
    for (int n = 0; n < kBlockFrames; n += 4)
    {
        auto left = F32x4::zero(), right = F32x4::zero();
        for (int v = 0; v < voices; ++v)
        {
            const auto o = F32x4::load(osc[v] + n); // equal-ish power: the centre at 0.71 each side
            left = left + o * (0.5f - 0.5f * kPan[v]) * 1.41f;
            right = right + o * (0.5f + 0.5f * kPan[v]) * 1.41f;
        }
        alignas(16) float pairs[8];
        base::simd::storePairs(pairs, left * norm, right * norm);
        for (int i = 0; i < 4; ++i)
        {
            a = a + aStep;
            gain = gain + increment;
            (lowPass(low, high, a, F32x2::load(pairs + 2 * i)) * gain).store(pairs + 2 * i);
        }
        base::simd::loadPairs(pairs, left, right);
        left.store(gl + n);
        right.store(gr + n);
    }
    svf_[0] = {low.lo(), high.lo()};
    svf_[1] = {low.hi(), high.hi()};
    generatorEcho(l, r, gl, gr, b);
}

void XyOwnFx::addWithRoom(float* l, float* r, const float* gl, const float* gr) noexcept
{
    if (combs_[0][0].buf.empty()) // not prepared: dry
    {
        for (int n = 0; n < kBlockFrames; ++n)
        {
            l[n] += gl[n];
            r[n] += gr[n];
        }
        return;
    }
    using base::simd::F32x4;
    // Work up to the first line that wraps. The combs advance together so
    // their independent damping filters can run in parallel. On the first
    // lap of each line, read silence instead of the preceding play's tail.
    static constexpr float silence[kBlockFrames] {};
    float* out[2] = {l, r};
    const float* in[2] = {gl, gr};
    for (std::size_t ch = 0; ch < 2; ++ch)
    {
        auto& comb = combs_[ch];
        auto& pass = allpasses_[ch];
        Line* lines[] = {&comb[0], &comb[1], &comb[2], &comb[3], &pass[0], &pass[1]};
        float lp[] = {comb[0].lp, comb[1].lp, comb[2].lp, comb[3].lp};
        auto damped = F32x4::load(lp);
        int first = 0;
        while (first < kBlockFrames)
        {
            int count = kBlockFrames - first;
            const float* src[std::size(lines)];
            float* dst[std::size(lines)];
            for (std::size_t j = 0; j < std::size(lines); ++j)
            {
                auto& line = *lines[j];
                const auto size = line.buf.size();
                count = std::min(count, static_cast<int>(size - line.pos));
                dst[j] = line.buf.data() + line.pos;
                src[j] = elapsed_ + first < static_cast<std::int64_t>(size) ? silence : dst[j];
            }
            int i = 0;
            for (; i + 4 <= count; i += 4)
            {
                const auto dry = F32x4::load(in[ch] + first + i);
                const auto x = dry * 0.25f;
                F32x4 o[] = {F32x4::load(src[0] + i), F32x4::load(src[1] + i), F32x4::load(src[2] + i), F32x4::load(src[3] + i)};
                auto y = F32x4::zero() + o[0] + o[1] + o[2] + o[3];
                // Each comb's damping goes from frame to frame: the four combs side by side, a frame at a time.
                base::simd::transpose4(o[0], o[1], o[2], o[3]);
                for (auto& frame : o)
                    frame = damped = frame + (damped - frame) * kRoomDamp;
                base::simd::transpose4(o[0], o[1], o[2], o[3]);
                for (std::size_t j = 0; j < std::size(o); ++j)
                    (x + o[j] * kRoomFeedback).store(dst[j] + i);
                for (std::size_t j = std::size(o); j < std::size(lines); ++j)
                {
                    const auto late = F32x4::load(src[j] + i);
                    (y + late * 0.5f).store(dst[j] + i);
                    y = late - y;
                }
                (F32x4::load(out[ch] + first + i) + (dry + y * kRoomWet)).store(out[ch] + first + i);
            }
            damped.store(lp);
            for (; i < count; ++i)
            {
                const float x = in[ch][first + i] * 0.25f;
                float y = 0.0f;
                for (std::size_t j = 0; j < std::size(lp); ++j)
                {
                    const float o = src[j][i];
                    lp[j] = o + (lp[j] - o) * kRoomDamp;
                    dst[j][i] = x + lp[j] * kRoomFeedback;
                    y += o;
                }
                for (std::size_t j = std::size(lp); j < std::size(lines); ++j)
                {
                    const float o = src[j][i];
                    dst[j][i] = y + o * 0.5f;
                    y = o - y;
                }
                out[ch][first + i] += in[ch][first + i] + kRoomWet * y;
            }
            damped = F32x4::load(lp);
            first += count;
            for (auto* line : lines)
            {
                line->pos += static_cast<std::size_t>(count);
                if (line->pos == line->buf.size())
                    line->pos = 0;
            }
        }
        for (std::size_t j = 0; j < std::size(lp); ++j)
            comb[j].lp = lp[j];
    }
    elapsed_ += kBlockFrames;
}

// The source and its room go to the delay, never the bus underneath. During
// RELEASE fade the source into the line, then run just the return for eight
// repeats (below -70 dB). A one-block ramp closes a live toggle without a click.
void XyOwnFx::generatorEcho(float* l, float* r, const float* gl, const float* gr, const XyOwnBlock& b) noexcept
{
    const bool enabled = b.option[kSweepEchoOption] != 0;
    if ((! enabled && ! echoRinging()) || delayL_.empty())
    {
        addWithRoom(l, r, gl, gr);
        return;
    }
    const bool opening = echoLength_ == 0;
    if (opening)
    {
        // Latch the tempo on entry. A sync correction cannot pitch-bend a held note.
        const auto frames = std::clamp(0.5 * beatFrames(b) + 0.5, 1.0, static_cast<double>(delayL_.size()));
        echoLength_ = static_cast<std::size_t>(frames);
    }
    StereoBlock source {};
    if (gl != nullptr)
    {
        addWithRoom(source.l, source.r, gl, gr);
        echoFrames_ = 8 * echoLength_;
    }
    else
        echoFrames_ -= std::min<std::size_t>(echoFrames_, kBlockFrames);

    // A lap of this short ring is one repeat. Before the first wrap, ignore
    // old contents. Each contiguous span needs only loads, adds and multiplies.
    constexpr float feedback = 0.35f; // the same level on the first and subsequent sends
    float level = generatorGain_;
    const float step = gl != nullptr ? b.releaseStep : 0.0f;
    const bool closing = ! enabled || echoFrames_ == 0;
    const float wetStep = closing ? feedback / kBlockFrames : 0.0f;
    float mix = feedback;
    std::size_t first = 0;
    while (first < kBlockFrames)
    {
        const auto count = std::min(kBlockFrames - first, echoLength_ - write_);
        std::size_t i = 0;
        if (! opening && ! closing && (gl == nullptr || (level == 1.0f && step == 0.0f)))
        {
            using base::simd::F32x4;
            for (; i + 4 <= count; i += 4)
            {
                const auto process = [&](float* out, const float* input, float* line) {
                    const auto delay = echoPrimed_ ? F32x4::load(line + write_ + i) : F32x4::zero();
                    const auto sum = F32x4::load(input + first + i) + delay * F32x4::splat(feedback);
                    sum.store(line + write_ + i);
                    (F32x4::load(out + first + i) + sum).store(out + first + i);
                };
                process(l, source.l, delayL_.data());
                process(r, source.r, delayR_.data());
            }
        }
        for (; i < count; ++i)
        {
            const auto n = first + i, at = write_ + i;
            const float dl = echoPrimed_ ? delayL_[at] : 0.0f, dr = echoPrimed_ ? delayR_[at] : 0.0f;
            level = std::max(0.0f, level - step);
            mix -= wetStep;
            const float sl = source.l[n] * level, sr = source.r[n] * level;
            const float send = opening ? static_cast<float>(n) / kBlockFrames : 1.0f;
            delayL_[at] = sl * send + dl * feedback;
            delayR_[at] = sr * send + dr * feedback;
            l[n] += sl + dl * mix;
            r[n] += sr + dr * mix;
        }
        first += count;
        write_ += count;
        if (write_ == echoLength_)
        {
            write_ = 0;
            echoPrimed_ = true;
        }
    }
    generatorGain_ = level;
    if (closing)
    {
        write_ = echoLength_ = echoFrames_ = 0;
        echoPrimed_ = false;
    }
}

void XyOwnFx::readDelay(float& left, float& right) const noexcept
{
    // Both channels share one read head. Sample zero is the silent start of the capture
    // ramp, so fractional reads just before it are also silent, even after a retrigger.
    if (lenNow_ > base::toDouble(elapsed_))
    {
        left = right = 0.0f;
        return;
    }
    double pos = static_cast<double>(write_) - lenNow_;
    if (pos < 0.0)
        pos += static_cast<double>(delayL_.size());
    const auto i = static_cast<std::size_t>(pos);
    const auto a = i == delayL_.size() ? 0 : i; // a negative fraction can round up to size
    const auto b = a + 1 == delayL_.size() ? 0 : a + 1;
    const float f = static_cast<float>(pos - static_cast<double>(i));
    left = delayL_[a] + (delayL_[b] - delayL_[a]) * f;
    right = delayR_[a] + (delayR_[b] - delayR_[a]) * f;
}

void XyOwnFx::process(XyOwn kind, float* l, float* r, const XyOwnBlock& b) noexcept
{
    if (generatorGain_ == 0.0f && (kind == XyOwn::NoiseSweep || kind == XyOwn::Synth))
    {
        if (echoRinging())
            generatorEcho(l, r, nullptr, nullptr, b);
        return;
    }
    switch (kind)
    {
    case XyOwn::NoiseSweep:
    {
        const float q = 0.7f + 7.3f * clamp01(b.knob[2]);
        Sweep sweep(cutoff_, svfCoef(static_cast<double>(noiseSweepHz(b.knob[0])), q, b.sampleRate));
        const float level = 0.5f * clamp01(b.knob[1]) * clamp01(b.knob[1]);
        float gain = level_ < 0.0f ? level : level_;
        const float increment = (level - gain) / kBlockFrames;
        level_ = level;
        const bool high = b.option[0] == 0, pinkNoise = b.option[1] == 1;
        float gl[kBlockFrames], gr[kBlockFrames];
        for (int n = 0; n < kBlockFrames; ++n)
        {
            float w[2] = {noise(), noise()};
            if (pinkNoise)
                for (int ch = 0; ch < 2; ++ch)
                    w[ch] = pink(ch, w[ch]);
            const auto& c = sweep.next();
            const float sl = high ? svfTick<SvfMode::High>(svf_[0].ic1, svf_[0].ic2, c, w[0])
                                  : svfTick<SvfMode::Band>(svf_[0].ic1, svf_[0].ic2, c, w[0]);
            const float sr = high ? svfTick<SvfMode::High>(svf_[1].ic1, svf_[1].ic2, c, w[1])
                                  : svfTick<SvfMode::Band>(svf_[1].ic1, svf_[1].ic2, c, w[1]);
            gain += increment;
            gl[n] = gain * sl;
            gr[n] = gain * sr;
        }
        generatorEcho(l, r, gl, gr, b);
        break;
    }
    case XyOwn::Synth: synthBlock(l, r, b); break;
    case XyOwn::Gate:
    {
        const double div = kRepeatBeats[stepOf<std::size(kRepeatBeats)>(b.knob[0])];
        const float depth = clamp01(b.knob[1]);
        const float a = b.sampleRate == sampleRate_ ? gatePole_ :
                        std::exp(-1.0f / (0.002f * static_cast<float>(b.sampleRate))); // 2 ms edges
        // On the transport's grid while it plays (the gate opens on each division), else free from the touch.
        double phase = b.playing && b.ppqEnd > b.ppqStart ? std::fmod(b.ppqStart / div, 1.0) : gatePhase_;
        const double step = blockBeats(b) / div / kBlockFrames;
        for (int n = 0; n < kBlockFrames; ++n)
        {
            const float target = phase < 0.5 ? 1.0f : 1.0f - depth;
            gate_ = target + (gate_ - target) * a;
            l[n] *= gate_;
            r[n] *= gate_;
            phase += step;
            if (phase >= 1.0)
                phase -= 1.0;
        }
        gatePhase_ = phase;
        break;
    }
    case XyOwn::EchoOut:
    case XyOwn::Spiral:
    case XyOwn::PingPong: echoBlock(kind, l, r, b); break;
    default: break;
    }
}

void XyOwnFx::echoBlock(XyOwn kind, float* l, float* r, const XyOwnBlock& b) noexcept
{
    if (delayL_.empty())
        return;
    const double maxLen = static_cast<double>(delayL_.size()) - 2.0;
    const double beats = kEchoBeats[stepOf<std::size(kEchoBeats)>(b.knob[0])];
    const double target = std::clamp(beats * beatFrames(b), 64.0, maxLen);
    if (lenNow_ <= 0.0)
        lenNow_ = target; // a new play starts at its time (no glide from nothing)
    // A large TIME jump stays at the slew limit throughout this block.
    // Recompute the step only when the head could enter its exponential glide.
    constexpr double glide = 0.0005, faster = -1.0, slower = 0.75;
    const double distance = target - lenNow_;
    const bool moving = distance != 0.0 && distance > faster * (1.0 / glide + kBlockFrames) &&
                        distance < slower * (1.0 / glide + kBlockFrames);
    const double stepNow = std::clamp(distance * glide, faster, slower);
    const float y = clamp01(b.knob[1]);
    const auto window = static_cast<std::int64_t>(target); // ECHO OUT: one echo's worth of the master goes in
    // Once the input starts closing, a change of TIME must not reopen it.
    int closeAt = kBlockFrames;
    if (kind == XyOwn::EchoOut && capture_ > 0.0f)
        closeAt = capture_ < 1.0f ? 0 : static_cast<int>(std::clamp<std::int64_t>(window - elapsed_, 0, kBlockFrames));
    // SPIRAL's high-pass and PING-PONG's low-pass in the loop (one-pole), TONE on the third knob.
    const float tone = clamp01(b.knob[2]);
    if (kind != XyOwn::EchoOut && (tone != lastTone_ || b.sampleRate != sampleRate_))
    {
        const bool spiral = kind == XyOwn::Spiral;
        const float scale = -2.0f * static_cast<float>(kPi) * (spiral ? 100.0f : 1000.0f);
        pole_ = std::exp(scale * std::pow(spiral ? 20.0f : 16.0f, tone) / static_cast<float>(b.sampleRate));
        lastTone_ = b.sampleRate == sampleRate_ ? tone : -1.0f;
    }
    const float pole = pole_;
    float fb = 0.3f + 0.65f * y;
    if (kind == XyOwn::Spiral)
        fb = 0.5f + 0.55f * y; // up to 1.05, held by the soft clip
    else if (kind == XyOwn::PingPong)
        fb = 0.9f * y;
    float gain = elapsed_ == 0 ? fb : feedback_;
    const float increment = (fb - gain) / kBlockFrames;
    feedback_ = fb;
    constexpr float step = 1.0f / kBlockFrames;
    float record = elapsed_ == 0 ? 0.0f : 1.0f;
    const float recordStep = elapsed_ == 0 ? step : 0.0f;
    const auto size = delayL_.size();
    for (int n = 0; n < kBlockFrames; ++n)
    {
        // Keep the tape glide, but a large TIME sweep must not reverse the read head
        // or race through the feedback buffer. Playback stays between 1/4 and 2x.
        lenNow_ += moving ? std::clamp((target - lenNow_) * glide, faster, slower) : stepNow;
        float dl, dr;
        readDelay(dl, dr);
        gain += increment;
        const float inL = l[n], inR = r[n];
        float wl = 0.0f, wr = 0.0f;
        switch (kind)
        {
        case XyOwn::EchoOut:
        {
            // Crossfade the live input into the first repeat. Record the overlap in
            // the feedback loop too, so the seam stays smooth on every later pass.
            if (n >= closeAt)
                capture_ = std::max(0.0f, capture_ - step);
            const float gl = inL * capture_, gr = inR * capture_;
            wl = gl * record + dl * gain;
            wr = gr * record + dr * gain;
            l[n] = gl + dl;
            r[n] = gr + dr;
            break;
        }
        case XyOwn::Spiral:
        {
            float h[2] = {dl, dr};
            for (int ch = 0; ch < 2; ++ch) // one-pole high-pass: each repeat thinner
            {
                hp_[ch] = pole * (hp_[ch] + h[ch] - hpIn_[ch]);
                hpIn_[ch] = h[ch];
                h[ch] = spiralFeedback(hp_[ch] * gain);
            }
            wl = inL * record + h[0];
            wr = inR * record + h[1];
            l[n] = inL + dl;
            r[n] = inR + dr;
            break;
        }
        case XyOwn::PingPong:
        {
            lp_[0] = dl + (lp_[0] - dl) * pole;
            lp_[1] = dr + (lp_[1] - dr) * pole;
            wl = 0.5f * (inL + inR) * record + lp_[1] * gain; // the input into the left, the left's echo into the right …
            wr = lp_[0] * gain;                       // … and back
            l[n] = inL + dl;
            r[n] = inR + dr;
            break;
        }
        default: break;
        }
        record += recordStep;
        delayL_[write_] = std::isfinite(wl) ? wl : 0.0f;
        delayR_[write_] = std::isfinite(wr) ? wr : 0.0f;
        if (++write_ == size)
            write_ = 0;
        ++elapsed_;
    }
}
} // namespace engine::fxbank
