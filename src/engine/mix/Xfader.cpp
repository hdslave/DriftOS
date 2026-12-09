#include "engine/mix/Xfader.h"

#include <algorithm>
#include <cmath>

namespace engine::mix
{
namespace
{
constexpr float kHalfPi = 1.57079632679f;
float clamp01(float v) noexcept
{
    return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
}
} // namespace

float xfadeHpHz(float knob) noexcept
{
    if (! (knob >= 1.0f))
        return 0.0f;
    const float f = std::min(knob, 100.0f);
    return kXfadeHpMinHz * std::pow(kXfadeHpMaxHz / kXfadeHpMinHz, (f - 1.0f) / 99.0f);
}

void Xfader::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0; // lint-ok: a fallback rate
    for (auto& g : groups_)
        g.fill(kXfadeDefaultB);
    tracks_ = {}; // untouched until engaged (gain = 1); then one block's ramp to the groups' gains
    for (int i = 0; i < 2; ++i)
        updateHp(i);
    setPos(pos_);
    engaged_ = false;
}

void Xfader::setGroups(int scene, int pattern, std::uint16_t groupB) noexcept
{
    groups_[static_cast<std::size_t>(scene & (base::kScenes - 1))]
           [static_cast<std::size_t>(pattern & (base::kPatterns - 1))] = groupB;
}

float xfadeResQ(float knob) noexcept
{
    const float k = std::isfinite(knob) ? std::clamp(knob, 0.0f, 100.0f) : 0.0f;
    constexpr float kButterworth = 0.70710678f;
    return kButterworth * std::pow(kXfadeMaxQ / kButterworth, k / 100.0f);
}

void Xfader::updateHp(int group) noexcept
{
    hp_[group] = highPass(hpHz_[group], resQ_[group], sampleRate_);
}

Xfader::Biquad Xfader::highPass(float hz, float res, double sampleRate) noexcept
{
    if (hz <= 0.0f)
        return {};
    // RBJ high-pass, Q from RES (1/√2 = Butterworth, no peak).
    const double w = 2.0 * 3.14159265358979 * std::min(static_cast<double>(hz), 0.45 * sampleRate) / sampleRate;
    const double cs = std::cos(w), alpha = std::sin(w) / (2.0 * static_cast<double>(res));
    const double a0 = 1.0 + alpha;
    Biquad q;
    q.b0 = static_cast<float>((1.0 + cs) / 2.0 / a0);
    q.b1 = static_cast<float>(-(1.0 + cs) / a0);
    q.b2 = q.b0;
    q.a1 = static_cast<float>(-2.0 * cs / a0);
    q.a2 = static_cast<float>((1.0 - alpha) / a0);
    return q;
}

void xfadeGains(float pos, float& a, float& b) noexcept
{
    const float p = clamp01(pos);
    a = p <= 0.5f ? 1.0f : (p >= 1.0f ? 0.0f : std::cos((p - 0.5f) * 2.0f * kHalfPi));
    b = p >= 0.5f ? 1.0f : (p <= 0.0f ? 0.0f : std::cos((0.5f - p) * 2.0f * kHalfPi));
}

void Xfader::setPos(float p) noexcept
{
    pos_ = clamp01(p);
    xfadeGains(pos_, gainA_, gainB_);
}

void Xfader::onField(XfField field, float value) noexcept
{
    switch (field)
    {
    case XfField::Pos:
        engaged_ = true;
        auto_ = false; // a hand on the fader takes over
        setPos(value);
        break;
    case XfField::HpA:
    case XfField::HpB:
    {
        const int g = field == XfField::HpA ? 0 : 1;
        hpKnob_[g] = std::isfinite(value) ? value : 0.0f;
        hpHz_[g] = xfadeHpHz(hpKnob_[g]);
        updateHp(g);
        break;
    }
    case XfField::ResA:
    case XfField::ResB:
    {
        const int g = field == XfField::ResA ? 0 : 1;
        resQ_[g] = xfadeResQ(value);
        updateHp(g);
        break;
    }
    case XfField::AutoLen:
        autoLen_ = std::clamp(static_cast<int>(std::lround(std::isfinite(value) ? value : 0.0f)), 0,
                              static_cast<int>(std::size(kXfadeAutoLengths)) - 1);
        break;
    case XfField::Auto:
        if (value >= 0.5f && enabled_) // OFF: no AUTO
        {
            engaged_ = true;
            auto_ = true;
            autoFrom_ = pos_;
            autoTo_ = pos_ < 0.5f ? 1.0f : 0.0f; // to the far side
            autoProgress_ = 0.0f;
        }
        else
            auto_ = false;
        break;
    case XfField::Strip:
        strip_ = value >= 0.5f;
        if (! strip_)
            stripTouch_ = false;
        break;
    case XfField::Engage:
        engaged_ = engaged_ || value >= 0.5f;
        break;
    case XfField::Enable: // OFF: untouched (the gains ramp back to 1 over a block), AUTO and the strip stop
        enabled_ = value >= 0.5f;
        if (! enabled_)
        {
            auto_ = false;
            stripTouch_ = false;
        }
        break;
    case XfField::Count:
        break;
    }
}

void Xfader::onStrip(int position, bool contact) noexcept
{
    stripTouch_ = contact;
    if (contact)
    {
        engaged_ = true;
        auto_ = false;
        setPos(static_cast<float>(position) / 127.0f);
    }
}

void Xfader::beginBlock(int scene, int pattern, const BlockContext& ctx, double patternQuarters) noexcept
{
    groupB_ = groups_[static_cast<std::size_t>(scene & (base::kScenes - 1))]
                     [static_cast<std::size_t>(pattern & (base::kPatterns - 1))];
    if (auto_)
        advanceAuto(ctx, patternQuarters);
    // A track that did not sound last block starts at its gain (no ramp from an old one when it comes in).
    for (int t = 0; t < kTracks; ++t)
    {
        auto& tr = tracks_[static_cast<std::size_t>(t)];
        if (! tr.processed)
            tr.gain = gain(t);
        tr.processed = false;
    }
}

void Xfader::advanceAuto(const BlockContext& ctx, double patternQuarters) noexcept
{
    // AUTO: the share of its length this block covers — the transport's quarters while it plays, else time.
    const double total = std::max(1e-6, patternQuarters * kXfadeAutoLengths[autoLen_]);
    const double quarters =
        ctx.playing ? ctx.ppqEnd - ctx.ppqStart
                    : static_cast<double>(kBlockFrames) * (ctx.bpm > 0.0 ? ctx.bpm : 120.0) / (60.0 * sampleRate_);
    autoProgress_ = static_cast<float>(std::min(1.0, static_cast<double>(autoProgress_) + quarters / total));
    const float p = autoFrom_ + (autoTo_ - autoFrom_) * autoProgress_;
    pos_ = clamp01(p);
    xfadeGains(pos_, gainA_, gainB_);
    if (autoProgress_ >= 1.0f)
    {
        auto_ = false;
        setPos(autoTo_);
    }
}

// The first half of a track's block: whether the crossfader touches it at all, and its group's high-pass when that
// runs (the state cleared when it comes back on: no old ringing).
Xfader::Pass Xfader::begin(std::size_t t) noexcept
{
    auto& tr = tracks_[t];
    tr.processed = true; // per track: the parallel render writes its own tracks only
    if (! active() && tr.gain == 1.0f)
        return {}; // untouched (gain stays 1: the first engaged block ramps from there)
    const int g = ((groupB_ >> t) & 1u) != 0 ? 1 : 0;
    if (active() && hpHz_[g] > 0.0f)
    {
        if (! tr.filtering)
        {
            tr.state = {};
            tr.filtering = true;
        }
        return {true, &hp_[g]};
    }
    tr.filtering = false;
    return {true, nullptr};
}

// The second half: the group's gain, ramped from the last block's over this one.
void Xfader::finish(std::size_t t, float* l, float* r) noexcept
{
    auto& tr = tracks_[t];
    const int g = ((groupB_ >> t) & 1u) != 0 ? 1 : 0;
    const float to = ! active() ? 1.0f : (g == 1 ? gainB_ : gainA_), from = tr.gain;
    tr.gain = to;
    if (from == 1.0f && to == 1.0f)
        return;
    xfk::vector::ramp(from, (to - from) / static_cast<float>(kBlockFrames), l, r, kBlockFrames);
}

void Xfader::process(int track, float* l, float* r) noexcept
{
    const auto t = static_cast<std::size_t>(track & (kTracks - 1));
    const Pass p = begin(t);
    if (! p.touched)
        return;
    if (p.hp != nullptr)
        xfk::vector::highPass(*p.hp, tracks_[t].state, l, r, kBlockFrames);
    finish(t, l, r);
}

void Xfader::processPair(int trackA, float* la, float* ra, int trackB, float* lb, float* rb) noexcept
{
    const auto a = static_cast<std::size_t>(trackA & (kTracks - 1)), b = static_cast<std::size_t>(trackB & (kTracks - 1));
    const Pass pa = begin(a), pb = begin(b);
    if (pa.hp != nullptr && pb.hp != nullptr && a != b)
        xfk::vector::highPassPair(*pa.hp, tracks_[a].state, la, ra, *pb.hp, tracks_[b].state, lb, rb, kBlockFrames);
    else
    {
        if (pa.hp != nullptr)
            xfk::vector::highPass(*pa.hp, tracks_[a].state, la, ra, kBlockFrames);
        if (pb.hp != nullptr)
            xfk::vector::highPass(*pb.hp, tracks_[b].state, lb, rb, kBlockFrames);
    }
    if (pa.touched)
        finish(a, la, ra);
    if (pb.touched)
        finish(b, lb, rb);
}
} // namespace engine::mix
