#include "engine/fx/XyOwn.h"

#include "base/IntMath.h"
#include "base/NearMath.h"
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
struct SvfCoef
{
    float a1, a2, a3, k;
};
SvfCoef svfCoef(double hz, float q, double sr) noexcept
{
    const double g = std::tan(kPi * std::clamp(hz, 20.0, 0.45 * sr) / sr);
    const double k = 1.0 / static_cast<double>(std::max(0.5f, q));
    const double a1 = 1.0 / (1.0 + g * (g + k));
    return {static_cast<float>(a1), static_cast<float>(g * a1), static_cast<float>(g * g * a1), static_cast<float>(k)};
}
enum class SvfMode { Band, High, Low };
template <SvfMode Mode> float svfTick(float& ic1, float& ic2, const SvfCoef& c, float v0) noexcept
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
    else if constexpr (Mode == SvfMode::Low)
        return v2;
    else
        return c.k * v1;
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

void XyOwnFx::prepare(double sampleRate)
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0; // lint-ok: a fallback rate
    const auto size = static_cast<std::size_t>(kDelaySeconds * sampleRate_);
    delayL_.assign(size, 0.0f);
    delayR_.assign(size, 0.0f);
    // The room's lines (Freeverb's tunings at 44.1 kHz, scaled); the right channel's 23 samples longer: width.
    const double scale = sampleRate_ / 44100.0;
    for (std::size_t ch = 0; ch < 2; ++ch)
    {
        const double spread = ch == 0 ? 0.0 : 23.0;
        for (std::size_t i = 0; i < 4; ++i)
            combs_[ch][i].buf.assign(static_cast<std::size_t>((kRoomCombs[i] + spread) * scale), 0.0f);
        for (std::size_t i = 0; i < 2; ++i)
            allpasses_[ch][i].buf.assign(static_cast<std::size_t>((kRoomAllpasses[i] + spread) * scale), 0.0f);
    }
    start(XyOwn::None);
}

void XyOwnFx::start(XyOwn) noexcept
{
    svf_[0] = svf_[1] = {};
    pink_ = {};
    gatePhase_ = 0.0;
    for (std::size_t v = 0; v < phase_.size(); ++v) // spread starts: no phasing swoosh as the saws begin together
        phase_[v] = std::fmod(static_cast<double>(v) * 0.618034, 1.0);
    synthHz_ = 0.0f;
    gate_ = 1.0f;
    for (auto& ch : combs_) // the room is small (≈ 30 k samples): a new play starts it empty
        for (auto& c : ch)
        {
            std::fill(c.buf.begin(), c.buf.end(), 0.0f);
            c.pos = 0;
            c.lp = 0.0f;
        }
    for (auto& ch : allpasses_)
        for (auto& a : ch)
        {
            std::fill(a.buf.begin(), a.buf.end(), 0.0f);
            a.pos = 0;
        }
    write_ = 0; // the line is not cleared (megabytes, on the audio thread): reads past elapsed_ are silence

    lenNow_ = 0.0;
    elapsed_ = 0;
    hp_[0] = hp_[1] = hpIn_[0] = hpIn_[1] = lp_[0] = lp_[1] = 0.0f;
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
    const auto c = svfCoef(static_cast<double>(to) * std::pow(48.0, static_cast<double>(y)), 1.6f, b.sampleRate);
    const float level = 0.35f * clamp01(b.knob[2]) * clamp01(b.knob[2]);
    const int voices = wave == 0 ? kVoices : 1;
    const float norm = wave == 0 ? 0.42f : 1.0f; // seven saws' sum at about one saw's level
    float gl[kBlockFrames], gr[kBlockFrames];
    float ratio[kVoices]; // each saw's detune as a ratio: the same every frame, so once a block (a library call each)
    for (int v = 0; v < voices; ++v)
        ratio[v] = std::exp2(kDetune[v] / 12.0f);
    for (int n = 0; n < kBlockFrames; ++n)
    {
        const float hz = from + (to - from) * static_cast<float>(n + 1) / static_cast<float>(kBlockFrames);
        float sl = 0.0f, sr = 0.0f;
        for (int v = 0; v < voices; ++v)
        {
            auto& t = phase_[static_cast<std::size_t>(v)];
            const double dt = static_cast<double>(hz * ratio[v]) / b.sampleRate;
            float o = 0.0f;
            if (wave == 2) // SQUARE: two steps a cycle
            {
                o = t < 0.5 ? 1.0f : -1.0f;
                o += polyBlep(t, dt);
                o -= polyBlep(base::fmodNear(t + 0.5, 1.0), dt); // std::fmod's value, no call (base/NearMath.h)
            }
            else
                o = static_cast<float>(2.0 * t - 1.0) - polyBlep(t, dt);
            t += dt;
            if (t >= 1.0)
                t -= 1.0;
            const float pan = kPan[v]; // equal-ish power: the centre at 0.71 each side
            sl += o * (0.5f - 0.5f * pan) * 1.41f;
            sr += o * (0.5f + 0.5f * pan) * 1.41f;
        }
        sl = svfTick<SvfMode::Low>(svf_[0].ic1, svf_[0].ic2, c, sl * norm);
        sr = svfTick<SvfMode::Low>(svf_[1].ic1, svf_[1].ic2, c, sr * norm);
        gl[n] = level * sl;
        gr[n] = level * sr;
    }
    addWithRoom(l, r, gl, gr);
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
    float* out[2] = {l, r};
    const float* in[2] = {gl, gr};
    for (std::size_t ch = 0; ch < 2; ++ch)
        for (int n = 0; n < kBlockFrames; ++n)
        {
            const float x = in[ch][n] * 0.25f; // into four combs in parallel
            float y = 0.0f;
            for (auto& c : combs_[ch])
            {
                const float o = c.buf[c.pos];
                c.lp = o + (c.lp - o) * kRoomDamp;
                c.buf[c.pos] = x + c.lp * kRoomFeedback;
                c.pos = c.pos + 1 < c.buf.size() ? c.pos + 1 : 0;
                y += o;
            }
            for (auto& a : allpasses_[ch])
            {
                const float o = a.buf[a.pos];
                a.buf[a.pos] = y + o * 0.5f;
                a.pos = a.pos + 1 < a.buf.size() ? a.pos + 1 : 0;
                y = o - y;
            }
            out[ch][n] += in[ch][n] + kRoomWet * y;
        }
}

float XyOwnFx::readDelay(const std::vector<float>& buf, double back) const noexcept
{
    if (back + 1.0 > base::toDouble(elapsed_))
        return 0.0f; // before this play: silence (the line holds an earlier play's audio)
    const auto size = static_cast<double>(buf.size());
    double pos = static_cast<double>(write_) - back;
    while (pos < 0.0)
        pos += size;
    const auto i = static_cast<std::size_t>(pos);
    const float f = static_cast<float>(pos - static_cast<double>(i));
    // i % size and (i + 1) % size: i is inside the line or at its end, so no division (base/IntMath.h)
    const float a = buf[base::modNear(i, buf.size())], c = buf[base::modNear(i + 1, buf.size())];
    return a + (c - a) * f;
}

void XyOwnFx::process(XyOwn kind, float* l, float* r, const XyOwnBlock& b) noexcept
{
    switch (kind)
    {
    case XyOwn::NoiseSweep:
    {
        const auto c = svfCoef(static_cast<double>(noiseSweepHz(b.knob[0])), 0.7f + 7.3f * clamp01(b.knob[2]), b.sampleRate);
        const float level = 0.5f * clamp01(b.knob[1]) * clamp01(b.knob[1]);
        const bool high = b.option[0] == 0, pinkNoise = b.option[1] == 1;
        float gl[kBlockFrames], gr[kBlockFrames];
        for (int n = 0; n < kBlockFrames; ++n)
        {
            float w[2] = {noise(), noise()};
            if (pinkNoise)
                for (int ch = 0; ch < 2; ++ch)
                    w[ch] = pink(ch, w[ch]);
            const float sl = high ? svfTick<SvfMode::High>(svf_[0].ic1, svf_[0].ic2, c, w[0])
                                  : svfTick<SvfMode::Band>(svf_[0].ic1, svf_[0].ic2, c, w[0]);
            const float sr = high ? svfTick<SvfMode::High>(svf_[1].ic1, svf_[1].ic2, c, w[1])
                                  : svfTick<SvfMode::Band>(svf_[1].ic1, svf_[1].ic2, c, w[1]);
            gl[n] = level * sl;
            gr[n] = level * sr;
        }
        addWithRoom(l, r, gl, gr);
        break;
    }
    case XyOwn::Synth: synthBlock(l, r, b); break;
    case XyOwn::Gate:
    {
        const double div = kRepeatBeats[stepOf<std::size(kRepeatBeats)>(b.knob[0])];
        const float depth = clamp01(b.knob[1]);
        const float a = std::exp(-1.0f / (0.002f * static_cast<float>(b.sampleRate))); // 2 ms edges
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
    const float y = clamp01(b.knob[1]);
    const auto window = static_cast<std::int64_t>(target); // ECHO OUT: one echo's worth of the master goes in
    // SPIRAL's high-pass and PING-PONG's low-pass in the loop (one-pole), TONE on the third knob.
    const float hpA = std::exp(-2.0f * static_cast<float>(kPi) * 100.0f * std::pow(20.0f, clamp01(b.knob[2])) /
                               static_cast<float>(b.sampleRate));
    const float lpA = std::exp(-2.0f * static_cast<float>(kPi) * 1000.0f * std::pow(16.0f, clamp01(b.knob[2])) /
                               static_cast<float>(b.sampleRate));
    const auto size = delayL_.size();
    for (int n = 0; n < kBlockFrames; ++n)
    {
        lenNow_ += (target - lenNow_) * 0.0005; // a new TIME glides (a tape-like slur, no click)
        const float dl = readDelay(delayL_, lenNow_), dr = readDelay(delayR_, lenNow_);
        const float inL = l[n], inR = r[n];
        float wl = 0.0f, wr = 0.0f;
        switch (kind)
        {
        case XyOwn::EchoOut:
        {
            const float fb = 0.3f + 0.65f * y;
            const bool open = elapsed_ < window; // then the master is cut: only the echoes remain
            const float gl = open ? inL : 0.0f, gr = open ? inR : 0.0f;
            wl = gl + dl * fb;
            wr = gr + dr * fb;
            l[n] = gl + dl;
            r[n] = gr + dr;
            break;
        }
        case XyOwn::Spiral:
        {
            const float fb = 0.5f + 0.55f * y; // up to 1.05: the soft clip holds it
            float h[2] = {dl, dr};
            for (int ch = 0; ch < 2; ++ch) // one-pole high-pass: each repeat thinner
            {
                hp_[ch] = hpA * (hp_[ch] + h[ch] - hpIn_[ch]);
                hpIn_[ch] = h[ch];
                h[ch] = std::tanh(hp_[ch] * fb);
            }
            wl = inL + h[0];
            wr = inR + h[1];
            l[n] = inL + dl;
            r[n] = inR + dr;
            break;
        }
        case XyOwn::PingPong:
        {
            const float fb = 0.9f * y;
            lp_[0] = dl + (lp_[0] - dl) * lpA;
            lp_[1] = dr + (lp_[1] - dr) * lpA;
            wl = 0.5f * (inL + inR) + lp_[1] * fb; // the input into the left, the left's echo into the right …
            wr = lp_[0] * fb;                       // … and back
            l[n] = inL + dl;
            r[n] = inR + dr;
            break;
        }
        default: break;
        }
        delayL_[write_] = std::isfinite(wl) ? wl : 0.0f;
        delayR_[write_] = std::isfinite(wr) ? wr : 0.0f;
        write_ = base::modNear(write_ + 1, size);
        ++elapsed_;
    }
}
} // namespace engine::fxbank
