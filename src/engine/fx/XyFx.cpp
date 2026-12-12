#include "engine/fx/XyFx.h"

#include "engine/mix/OutputRouter.h"

#include "base/NearMath.h"
#include "dsp/BlockOps.h"
#include "dsp/kernels/xy_limiter_kernels.h"
#include "engine/fx/FxModel.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/Knobs.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace engine::fxbank
{
namespace
{
float clamp01(float v) noexcept
{
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}
int roundInt(float v) noexcept
{
    return std::isfinite(v) ? static_cast<int>(std::lround(v)) : 0;
}
} // namespace

void XyFx::build(const ::fx::EffectRegistry& registry)
{
    // Only the XY effects get an instance (the unit's memory): processor 0 holds the effects' (and the pairs' first)
    // Master types, processor 1 the pairs' second effects'.
    const auto all = ::fx::engineTypes(registry, ::fx::SlotKind::Master); // rt-ok: message thread, build()
    std::vector<const ::fx::EffectDescriptor*> types[2];                 // rt-ok: message thread, build()
    const auto add = [&](int kind, std::string_view id) {
        if (const int t = ::fx::typeIndexOf(all, id); t >= 0 && ::fx::typeIndexOf(types[kind], id) < 0)
            types[kind].push_back(all[static_cast<std::size_t>(t)]); // rt-ok: message thread, build()
    };
    for (const auto& e : kXyFxEffects)
        if (! e.looper)
        {
            add(0, e.id);
            if (! e.second.empty())
                add(1, e.second);
        }
    for (int kind = 0; kind < 2; ++kind)
        procs_[kind].build(::fx::SlotKind::Master, types[kind]);
    // One effect's Master defaults and options into d, its knobs from `base` and its options from `optBase`.
    const auto defaults = [&](int kind, std::string_view id, Defaults& d, int base, int optBase) {
        const int t = ::fx::typeIndexOf(types[kind], id);
        const auto* set = ::fx::effectParams(id, ::fx::kSlotMaster);
        if (set == nullptr || t < 0)
            return t;
        for (const auto& p : set->params)
            if (p.k >= 0 && p.k < base::kKnobs)
                d.knobs[base + p.k] = ::fx::defaultFor(p, ::fx::kSlotMaster);
        const auto* desc = types[kind][static_cast<std::size_t>(t)];
        for (const auto& o : set->options)
        {
            const int which = optionIndexOf(*desc, id, o.key);
            if (which < 0 || which >= kOptions / 2)
                continue;
            d.options[optBase + which] = static_cast<int>(std::lround(o.defMaster));
            d.optionCount = std::max(d.optionCount, optBase + which + 1);
        }
        return t;
    };
    for (int i = 0; i < kXyFxCount; ++i)
    {
        const auto& x = kXyFxEffects[i];
        auto& d = defaults_[static_cast<std::size_t>(i)];
        d = {};
        type_[static_cast<std::size_t>(i)] = type2_[static_cast<std::size_t>(i)] = -1;
        if (x.looper)
            continue;
        if (const auto* spec = ownSpec(x.own)) // XY FX's own effect: its knobs' defaults and options
        {
            for (int k = 0; k < 3; ++k)
                d.knobs[k] = spec->defaults[static_cast<std::size_t>(k)];
            for (int o = 0; o < spec->optionCount; ++o)
                d.options[o] = spec->options[static_cast<std::size_t>(o)].def;
            d.optionCount = spec->optionCount;
            continue;
        }
        type_[static_cast<std::size_t>(i)] = defaults(0, x.id, d, 0, 0);
        if (! x.second.empty())
            type2_[static_cast<std::size_t>(i)] = defaults(1, x.second, d, base::kKnobs, kOptions / 2);
        if (x.fullWet) // its own MIX at 100 % (a knob X / Y leaves returns here too)
            d.knobs[5] = 1.0f;
    }
}

bool XyFx::prepare(double sampleRate, int maxBlock)
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0; // lint-ok: a fallback rate
    gainStep_ = static_cast<float>(1.0 / (kFadeSeconds * sampleRate_));
    nudgeLength_ = static_cast<int>(kNudgeSeconds * sampleRate_);
    limRel_ = static_cast<float>(
        std::exp(-static_cast<double>(kBlockFrames) / (dsp::xy_limiter::kReleaseSeconds * sampleRate_)));
    limGain_ = 1.0f;
    bool ok = true;
    for (auto& p : procs_)
    {
        ok = p.prepare(sampleRate_, maxBlock) && ok;
        p.setDisabled(true);
    }
    const auto ring = static_cast<std::size_t>(kLooperSeconds * sampleRate_) / kBlockFrames * kBlockFrames;
    ringL_.assign(ring, 0.0f);
    ringR_.assign(ring, 0.0f);
    own_.prepare(sampleRate_);
    frame_ = anchor_ = historyStart_ = 0;
    routedOutput_ = 0;
    running_ = hardStopping_ = false;
    gain_ = 0.0f;
    onField(XyField::Release, releaseMs_);
    select(effect_);
    return ok;
}

int XyFx::knobX() const noexcept
{
    return xParam_ == -1 ? kXyFxEffects[effect_].kx : xParam_;
}
int XyFx::knobY() const noexcept
{
    return yParam_ == -1 ? kXyFxEffects[effect_].ky : yParam_;
}

void XyFx::setKnob(int k, float v) noexcept
{
    if (k >= 0 && k < base::kKnobs && type() >= 0)
        procs_[0].setParam(type(), k, v);
    else if (k >= base::kKnobs && k < kXyKnobs && pair())
        procs_[1].setParam(type2(), k - base::kKnobs, v);
}

void XyFx::setDisabled(bool off) noexcept
{
    procs_[0].setDisabled(off);
    procs_[1].setDisabled(off || ! pair());
}

bool XyFx::engaged() const noexcept
{
    return ! hardStopping_ && (touch_ || stripTouch_ || nudgeFrames_ > 0 || (hold_ && latched_));
}

void XyFx::stop() noexcept
{
    latched_ = false;
    nudgeFrames_ = 0;
    hardStopping_ = running_ || touch_ || stripTouch_;
}

void XyFx::routeOutput(std::uint16_t available) noexcept
{
    const int next = (available & (1u << output_)) != 0 ? output_ : -1;
    if (next == routedOutput_)
        return;
    stop();
    if (running_ && routedOutput_ >= 0 && (available & (1u << routedOutput_)) != 0)
        return; // finish the short fade on the previous output before moving the processor
    if (running_ && ! processorless())
        setDisabled(true);
    running_ = wasOn_ = false;
    hardStopping_ = touch_ || stripTouch_;
    gain_ = 0.0f;
    historyStart_ = frame_;
    routedOutput_ = next;
}

void XyFx::setContact(bool& contact, bool on) noexcept
{
    if (on)
        latched_ = false;
    else if (contact && hold_ && ! hardStopping_)
        latched_ = true;
    contact = on;
    if (! running_ && ! touch_ && ! stripTouch_)
        hardStopping_ = false;
}

void XyFx::select(int effect) noexcept
{
    const int next = std::clamp(effect, 0, kXyFxCount - 1);
    const auto& a = kXyFxEffects[effect_];
    const auto& b = kXyFxEffects[next];
    const bool aOwn = a.looper || a.own != XyOwn::None, bOwn = b.looper || b.own != XyOwn::None;
    if (running_ && (aOwn != bOwn || a.looper != b.looper || a.own != b.own || a.second.empty() != b.second.empty()))
    {
        if (! aOwn)
            setDisabled(true); // the LOOPER (or a pair / a single effect) takes over: this one stops
        running_ = false;
        gain_ = 0.0f;
    }
    effect_ = next;
    if (bOwn)
    {
        procs_[0].requestType(-1);
        procs_[1].requestType(-1);
        return; // no processor: X and Y are read in the effect's own block
    }
    const int type = this->type();
    procs_[0].requestType(type);
    procs_[1].requestType(b.second.empty() ? -1 : type2());
    if (running_)
        procs_[1].setDisabled(! pair());
    if (type < 0)
        return;
    const auto& d = defaults_[static_cast<std::size_t>(effect_)];
    for (int k = 0; k < kXyKnobs; ++k)
        setKnob(k, d.knobs[k]);
    for (int i = 0; i < kOptions / 2; ++i)
    {
        if (i < d.optionCount)
            procs_[0].setOption(type, i, d.options[i]);
        if (pair() && kOptions / 2 + i < d.optionCount)
            procs_[1].setOption(type2(), i, d.options[kOptions / 2 + i]);
    }
    appliedKx_ = appliedKy_ = -1;
    pushXY();
}

void XyFx::restoreKnob(int k) noexcept
{
    if (k >= 0 && k < kXyKnobs)
        setKnob(k, defaults_[static_cast<std::size_t>(effect_)].knobs[k]);
}

void XyFx::pushXY() noexcept
{
    if (type() < 0)
        return;
    const int kx = knobX(), ky = knobY(); // kXyAxisOff: that axis moves nothing
    if (appliedKx_ >= 0 && appliedKx_ != kx && appliedKx_ != ky)
        restoreKnob(appliedKx_);
    if (appliedKy_ >= 0 && appliedKy_ != kx && appliedKy_ != ky)
        restoreKnob(appliedKy_);
    if (kx >= 0)
        setKnob(kx, x_);
    if (ky >= 0)
        setKnob(ky, ky == kx ? x_ : y_); // the same knob on both axes: X decides
    appliedKx_ = kx;
    appliedKy_ = ky;
}

void XyFx::onField(XyField field, float value, int b) noexcept
{
    const bool on = value >= 0.5f;
    switch (field)
    {
        case XyField::Effect:
            if (roundInt(value) != effect_)
                select(roundInt(value));
            break;
        case XyField::X:
        case XyField::Y:
            (field == XyField::X ? x_ : y_) = clamp01(value);
            if (! touch_ && ! stripTouch_ && ! hardStopping_) // a knob: it sounds for a moment
                nudgeFrames_ = nudgeLength_;
            pushXY();
            break;
        case XyField::Touch: setContact(touch_, on); break;
        case XyField::Hold:
            hold_ = on;
            if (! on)
                latched_ = false;
            break;
        case XyField::Mix: mix_ = clamp01(value / 100.0f); break;
        case XyField::XParam:
        case XyField::YParam:
            (field == XyField::XParam ? xParam_ : yParam_) = std::clamp(roundInt(value), kXyAxisOff, kXyKnobs - 1);
            pushXY();
            break;
        case XyField::Strip:
            if (! on && stripTouch_)
                onStrip(0, false);
            strip_ = on;
            break;
        case XyField::Release:
            releaseMs_ = std::clamp(std::isfinite(value) ? value : 0.0f, 0.0f, kXyReleaseMaxMs);
            // The fall from the full share to dry over RELEASE (never faster than the engage fade).
            releaseStep_ = std::min(
                gainStep_, static_cast<float>(1000.0 / (static_cast<double>(releaseMs_) * sampleRate_ + 1.0)));
            break;
        case XyField::Option:
        {
            const int e = b / kOptions, which = b % kOptions;
            if (e < 0 || e >= kXyFxCount)
                break;
            auto& d = defaults_[static_cast<std::size_t>(e)];
            d.options[which] = roundInt(value);
            d.optionCount = std::max(d.optionCount, which + 1);
            if (e == effect_ && which < kOptions / 2 && type() >= 0)
                procs_[0].setOption(type(), which, d.options[which]);
            else if (e == effect_ && which >= kOptions / 2 && pair())
                procs_[1].setOption(type2(), which - kOptions / 2, d.options[which]);
            break;
        }
        case XyField::Reverse: reverse_ = value >= 0.5f; break;
        case XyField::Output: output_ = std::clamp(roundInt(value), 0, mix::kOutAssigns - 1); break;
        case XyField::Limiter:
            limiter_ = on;
            if (! on)
                limGain_ = 1.0f; // off: the wet signal passes untouched from this block on
            break;
        case XyField::Count: break;
    }
}

void XyFx::onStrip(int position, bool contact) noexcept
{
    if (contact)
    {
        x_ = y_ = clamp01(static_cast<float>(position) / 127.0f); // along the diagonal
        pushXY();
    }
    setContact(stripTouch_, contact);
}

float XyFx::looperAxis(int knob, float otherwise) const noexcept
{
    if (knobX() == knob)
        return x_;
    if (knobY() == knob)
        return y_;
    return otherwise; // no axis on that knob
}

float XyFx::ownKnob(int k) const noexcept
{
    return looperAxis(k, defaults_[static_cast<std::size_t>(effect_)].knobs[k]);
}

void XyFx::startOwn() noexcept
{
    switch (own())
    {
    case XyOwn::Repeat: // from the nearest beat, as the LOOPER
        startLoop();
        break;
    case XyOwn::TapeStop: // from the touch
        anchor_ = frame_;
        head_ = 0.0;
        tapeElapsed_ = 0;
        break;
    default:
        if (looper())
            startLoop();
        else
            own_.start(own());
        break;
    }
}

void XyFx::tapeBlock(float* l, float* r) noexcept
{
    const auto size = static_cast<std::int64_t>(ringL_.size());
    const double total = static_cast<double>(tapeStopSeconds(ownKnob(0))) * sampleRate_;
    const double power = 1.0 + 2.0 * static_cast<double>(ownKnob(1)); // CURVE: 1 = linear … 3 = late and sudden
    for (int n = 0; n < kBlockFrames; ++n)
    {
        const double t = base::toDouble(tapeElapsed_++) / total;
        if (t >= 1.0)
        {
            l[n] = r[n] = 0.0f; // stopped
            continue;
        }
        const double pos = base::toDouble(anchor_) + head_; // never ahead of now: the speed is ≤ 1
        // floor(pos) and its two places in the ring, without the library's floor, the 64-bit conversion and the
        // four 64-bit remainders a frame they were (base/NearMath.h, base/IntMath.h): the values are the same.
        const auto i = base::floorToInt64(pos);
        const float f = static_cast<float>(pos - base::toDouble(i));
        const auto a = static_cast<std::size_t>(ringPlace_.wrap(i, size));
        const auto b = static_cast<std::size_t>(ringPlace_.wrap(i + 1, size));
        l[n] = ringL_[a] + (ringL_[b] - ringL_[a]) * f;
        r[n] = ringR_[a] + (ringR_[b] - ringR_[a]) * f;
        head_ += std::pow(1.0 - t, power);
    }
}

int XyFx::loopLength(double beats) const noexcept
{
    const double bpm = block_ != nullptr && block_->bpm > 0.0 ? block_->bpm : 120.0;
    double len = beats * 60.0 / bpm * sampleRate_;
    const double room = static_cast<double>(ringL_.size()) - 2.0 * kBlockFrames; // the history the loop reads back
    while (len > room && len > 1.0)
        len *= 0.5;
    return std::max(1, static_cast<int>(len));
}

void XyFx::startLoop() noexcept
{
    anchor_ = frame_;
    head_ = 0.0;
    repeatGain_ = 1.0f;
    if (block_ == nullptr || ! block_->playing || block_->ppqEnd <= block_->ppqStart)
        return; // stopped: the loop starts at the touch
    // The nearest beat on the transport's grid (a past one is in the ring; a coming one plays live until it).
    const double ppqPerFrame = (block_->ppqEnd - block_->ppqStart) / kBlockFrames;
    const double nearest = std::round(block_->ppqStart);
    const auto offset = static_cast<std::int64_t>(std::llround((nearest - block_->ppqStart) / ppqPerFrame));
    const auto history = static_cast<std::int64_t>(ringL_.size()) - 2 * kBlockFrames;
    anchor_ = std::max(historyStart_, frame_ + std::max(offset, -history));
}

void XyFx::loopBlock(float* l, float* r, int length, float speed, float decay) noexcept
{
    const auto size = static_cast<std::int64_t>(ringL_.size());
    loopLen_ = length;
    const double len = loopLen_;
    // The wrap blends only as much pre-roll as this output has recorded.
    const int fade = static_cast<int>(std::min<std::int64_t>({256, loopLen_ / 4, anchor_ - historyStart_}));
    const auto at = [&](const std::vector<float>& ring, double pos) // pos: absolute frames, linear interpolation
    {
        const auto i = base::floorToInt64(pos); // as in tapeBlock: no library call, no division
        const float f = static_cast<float>(pos - base::toDouble(i));
        const float a = ring[static_cast<std::size_t>(ringPlace_.wrap(i, size))];
        const float b = ring[static_cast<std::size_t>(ringPlace_.wrap(i + 1, size))];
        return a + (b - a) * f;
    };
    for (int n = 0; n < kBlockFrames; ++n)
    {
        const std::int64_t now = frame_ + n;
        if (now < anchor_)
            continue; // a coming beat: live until it
        const double pos = base::toDouble(anchor_) + head_;
        if (pos < base::toDouble(now)) // written (the first pass at a speed over 1× would read ahead: live)
        {
            float vl = at(ringL_, pos), vr = at(ringR_, pos);
            const double toEnd = len - head_;
            if (fade > 0 && toEnd < fade)
            {
                const float w = static_cast<float>(toEnd / fade);
                vl = vl * w + at(ringL_, pos - len) * (1.0f - w);
                vr = vr * w + at(ringR_, pos - len) * (1.0f - w);
            }
            l[n] = vl * repeatGain_;
            r[n] = vr * repeatGain_;
        }
        head_ += static_cast<double>(speed);
        const bool wrapped = head_ >= len || head_ < 0.0;
        if (head_ >= len)
            head_ -= len * std::floor(head_ / len);
        else if (head_ < 0.0)
            head_ += len * std::ceil(-head_ / len);
        if (wrapped && decay > 0.0f) // BEAT REPEAT's DECAY: each repeat quieter
            repeatGain_ *= 1.0f - 0.5f * decay;
    }
}

void XyFx::limitBlock(float* l, float* r) noexcept
{
    namespace xl = dsp::xy_limiter;
    const float peak = std::max(dsp::peakAbs(l, kBlockFrames), dsp::peakAbs(r, kBlockFrames));
    const float target = xl::targetFor(peak);
    const float g0 = std::min(limGain_, target);
    if (g0 == 1.0f)
        return; // under the ceiling at unity gain: bit-transparent, nothing to do
    // Apply a new peak's gain to both channels from sample zero. A sustained peak holds that gain.
    const float g1 = std::min(target, xl::releaseBlock(g0, limRel_));
    xl::vec::applyRamp(l, r, kBlockFrames, g0, (g1 - g0) / static_cast<float>(kBlockFrames));
    limGain_ = g1;
}

void XyFx::process(float* l, float* r) noexcept
{
    if (hardStopping_ && ! running_ && ! touch_ && ! stripTouch_)
        hardStopping_ = false;
    inPeak_ = std::max(dsp::peakAbs(l, kBlockFrames), dsp::peakAbs(r, kBlockFrames));
    if (! ringL_.empty()) // LOOPER: keep the selected bus's history before a touch arrives
    {
        // frame_ % size (the ring is a whole number of blocks): a block on from the last one, without the 64-bit
        // division (base/IntMath.h).
        const auto size = static_cast<std::int64_t>(ringL_.size());
        const auto at = static_cast<std::size_t>(ringPlace_.at(frame_, size, kBlockFrames));
        std::memcpy(&ringL_[at], l, sizeof(float) * kBlockFrames);
        std::memcpy(&ringR_[at], r, sizeof(float) * kBlockFrames);
    }
    const bool on = engaged();
    nudgeFrames_ = nudgeFrames_ > kBlockFrames ? nudgeFrames_ - kBlockFrames : 0;
    const float target = on && playable() ? mix_ : 0.0f;
    if (! running_)
    {
        if (target <= 0.0f || ctx_ == nullptr)
        {
            outPeak_ = inPeak_;
            frame_ += kBlockFrames;
            return;
        }
        limGain_ = 1.0f; // a new play starts after a complete fade to dry or a routing change
        if (processorless())
            startOwn();
        else
            setDisabled(false); // starts from a cleared effect (no tails of an earlier play)
        running_ = true;
    }
    else if (processorless() && on && ! wasOn_) // played again during the RELEASE: a new play (a loop's new beat)
        startOwn();
    wasOn_ = on;
    std::memcpy(dryL_, l, sizeof dryL_);
    std::memcpy(dryR_, r, sizeof dryR_);
    if (looper())
    {
        // SPEED only from an axis set to it (else 1×); backwards by DIRECTION's upper half or the REVERSE button.
        const float rate = looperSpeed(looperAxis(kLooperSpeed, 0.5f));
        const bool back = reverse_ || looperReverse(looperAxis(kLooperDirection, 0.0f));
        const double beats = kLooperBeats[looperStep(looperAxis(kLooperLength, kLooperDefaultLength))];
        loopBlock(l, r, loopLength(beats), back ? -rate : rate, 0.0f);
    }
    else if (own() == XyOwn::Repeat)
        loopBlock(l, r, loopLength(kRepeatBeats[stepOf<std::size(kRepeatBeats)>(ownKnob(0))]), 1.0f, ownKnob(1));
    else if (own() == XyOwn::TapeStop)
        tapeBlock(l, r);
    else if (own() != XyOwn::None)
    {
        XyOwnBlock b;
        for (int k = 0; k < 3; ++k)
            b.knob[k] = ownKnob(k);
        const auto& d = defaults_[static_cast<std::size_t>(effect_)];
        b.option[0] = d.options[0];
        b.option[1] = d.options[1];
        b.sampleRate = sampleRate_;
        if (block_ != nullptr)
        {
            b.bpm = block_->bpm;
            b.playing = block_->playing;
            b.ppqStart = block_->ppqStart;
            b.ppqEnd = block_->ppqEnd;
        }
        own_.process(own(), l, r, b);
    }
    else
    {
        procs_[0].process(l, r, *ctx_);
        if (pair()) // FILTER / REVERB, FILTER / DELAY: the second effect after the first
            procs_[1].process(l, r, *ctx_);
    }
    if (limiter_)
        limitBlock(l, r); // the safety limiter on the wet signal, before the dry/wet crossfade
    float g = gain_;
    const float down = on || hardStopping_ ? gainStep_ : releaseStep_;
    for (int n = 0; n < kBlockFrames; ++n)
    {
        g = g < target ? std::min(target, g + gainStep_) : std::max(target, g - down);
        l[n] = dryL_[n] + (l[n] - dryL_[n]) * g;
        r[n] = dryR_[n] + (r[n] - dryR_[n]) * g;
    }
    gain_ = g;
    if (! on && gain_ <= 0.0f) // released and faded out: stop the effect (its tails go with it)
    {
        if (! processorless())
            setDisabled(true);
        running_ = false;
        wasOn_ = false;
    }
    outPeak_ = std::max(dsp::peakAbs(l, kBlockFrames), dsp::peakAbs(r, kBlockFrames));
    frame_ += kBlockFrames;
}
} // namespace engine::fxbank
