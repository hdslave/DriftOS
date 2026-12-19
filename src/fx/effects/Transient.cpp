// TRANSIENT — see Transient.h. Ported from tristantinus's SP-16 APP.
#include "fx/effects/Transient.h"

#include "base/NearMath.h"

#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <cmath>

namespace fx
{
namespace
{
constexpr int kCtl = 8; // the gain is computed every 8 frames

float coef(float ms, float fs) noexcept
{
    return 1.0f - std::exp(-1.0f / (ms * 0.001f * fs));
}
float bipolar(float v) noexcept // the stored fraction of a −100 … +100 grid → −1 … +1 (exactly 0 at the centre)
{
    v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
    return -1.0f + 2.0f * v;
}
} // namespace

void Transient::prepare(double sampleRate, int)
{
    fs_ = static_cast<float>(sampleRate);
    times();
    clearState();
}

void Transient::times() noexcept
{
    const float speed = v_[2] < 0.0f ? 0.0f : (v_[2] > 1.0f ? 1.0f : v_[2]);
    const float ts = 30.0f * std::pow(10.0f, -speed), rs = 2.0f * ts + 5.0f;
    holdN_ = static_cast<int>(0.012f * fs_);
    aFast_ = coef(0.2f, fs_);
    aSlow_ = coef(ts, fs_);
    rShort_ = coef(rs, fs_);
    rLong_ = coef(8.0f * rs, fs_);
}

float Transient::outTarget() const noexcept // OUTPUT GAIN −15 … +15 dB; the centre is exactly unity
{
    const float db = 15.0f * bipolar(v_[3]);
    return db == 0.0f ? 1.0f : dsp::strip::dbToGain(db);
}

void Transient::clearState() noexcept
{
    e1_ = e2_ = e3_ = pk_ = 0.0f;
    hold_ = 0;
    g_ = 1.0f;
    out_.snap(outTarget());
}

void Transient::reset() noexcept
{
    clearState();
}

void Transient::setParam(int index, float value01) noexcept
{
    if (index < 0 || index >= base::kKnobs || v_[index] == value01)
        return;
    v_[index] = value01;
    if (index == 2)
        times();
    else if (index == 3)
        out_.target = outTarget();
}

void Transient::setOption(int which, int value) noexcept
{
    if (which == kOptClip)
        clip_ = value != 0;
    else if (which == kClearState && value != 0)
        clearState();
}

float Transient::soft(float x) noexcept // rational tanh-like, |y| ≤ 1
{
    if (x > 3.0f)
        return 1.0f;
    if (x < -3.0f)
        return -1.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

void Transient::process(float* left, float* right, const ProcessContext&) noexcept
{
    constexpr int n = base::kBlockFrames;
    if (dsp::strip::silent(left, right, n) && pk_ < 1.0e-9f && e1_ < 1.0e-9f && e2_ < 1.0e-9f && e3_ < 1.0e-9f)
    {
        e1_ = e2_ = e3_ = pk_ = 0.0f; // idle: nothing left to shape
        hold_ = 0;
        g_ = 1.0f;
        out_.snap(out_.target);
        return;
    }
    const float ka = bipolar(v_[0]), ks = bipolar(v_[1]);
    const bool shape = ka != 0.0f || ks != 0.0f || g_ != 1.0f;
    for (int s = 0; s < n; s += kCtl)
    {
        float* l = left + s;
        float* r = right + s;
        for (int i = 0; i < kCtl; ++i) // the detector
        {
            const float in = base::fmaxExact(std::fabs(l[i]), std::fabs(r[i])); // std::fmax, no call per sample
            if (in >= pk_) // peak hold: only real level changes count as attack or sustain
            {
                pk_ = in;
                hold_ = holdN_;
            }
            else if (hold_ > 0)
                --hold_;
            else
                pk_ += rShort_ * (in - pk_);
            const float x = pk_;
            e1_ += (x > e1_ ? aFast_ : rShort_) * (x - e1_);
            e2_ += (x > e2_ ? aSlow_ : rShort_) * (x - e2_);
            e3_ += (x > e3_ ? aFast_ : rLong_) * (x - e3_);
        }
        if (! shape)
            continue;
        float gt = 1.0f;
        if (ka != 0.0f || ks != 0.0f)
        {
            constexpr float eps = 1.0e-7f;
            float db = 0.0f;
            // Each dB term is skipped when provably zero: with e2_ >= e1_ the ratio rounds to <= 1 (division is
            // monotonic), so 20·log10 is <= 0 and fmaxExact(…, 0) is exactly +0 — the same value ka·+0 contributes.
            // Same for the sustain term when e3_ <= e1_. When both terms are skipped, db is ±0 and dbToGain(±0)
            // is exactly 1 (pow(10, ±0) == 1), so the pow is skipped too.
            if (ka != 0.0f && e2_ < e1_)
                db += ka * base::fmaxExact(20.0f * std::log10((e1_ + eps) / (e2_ + eps)), 0.0f);
            // sustain ×1.5: tails differ by fewer dB than onsets
            // (fmax: 20·log10 is never −0, the one value the helper could answer differently)
            if (ks != 0.0f && e1_ < e3_)
                db += ks * 1.5f * base::fmaxExact(20.0f * std::log10((e3_ + eps) / (e1_ + eps)), 0.0f);
            db = db > 24.0f ? 24.0f : (db < -24.0f ? -24.0f : db);
            gt = db == 0.0f ? 1.0f : dsp::strip::dbToGain(db);
        }
        const float d = (gt - g_) / static_cast<float>(kCtl);
        float g = g_;
        for (int i = 0; i < kCtl; ++i)
        {
            g += d;
            l[i] *= g;
            r[i] *= g;
        }
        g_ = gt;
    }
    out_.apply(left, right, n);
    if (clip_)
        for (int i = 0; i < n; ++i)
        {
            left[i] = soft(left[i]);
            right[i] = soft(right[i]);
        }
    if (e1_ < dsp::strip::kTiny)
        e1_ = 0.0f;
    if (e2_ < dsp::strip::kTiny)
        e2_ = 0.0f;
    if (e3_ < dsp::strip::kTiny)
        e3_ = 0.0f;
    if (pk_ < dsp::strip::kTiny)
        pk_ = 0.0f;
}
} // namespace fx

namespace
{
constexpr std::string_view kTransientOptions[] = {"fx.transient.type1"};
} // namespace

const fx::EffectDescriptor fx::effects::kTransientEffect{
    .id = "transient",
    .name = "TRANSIENT",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.transient.attack", "fx.transient.sustain", "fx.transient.speed", "fx.transient.output", "",
               "fx.transient.mix"},
    .options = kTransientOptions,
    .visual = "none",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::Transient>,
    .featureFlag = {}};
