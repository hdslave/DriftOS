#include "engine/fx/XyFx.h"

#include "engine/mix/OutputRouter.h"

#include "base/NearMath.h"
#include "base/simd/F32x4.h"
#include "dsp/Interp.h"
#include "dsp/kernels/xy_limiter_kernels.h"
#include "engine/fx/FxModel.h"
#include "engine/fx/XyFilter.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/Knobs.h"
#include "fx/effects/Effects.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace engine::fxbank
{
using base::xy::Gravity;
namespace
{
constexpr int kWrapFrames = 256;
constexpr float kGravity = 12.0f; // pad heights per second squared, about 410 ms from top to floor

float stereoPeak(const float* l, const float* r) noexcept
{
    using base::simd::F32x4;
    static_assert(kBlockFrames % 4 == 0);
    auto peak = F32x4::zero();
    for (int n = 0; n < kBlockFrames; n += 4)
        peak = max(peak, max(abs(F32x4::load(l + n)), abs(F32x4::load(r + n))));
    return horizontalMax(peak);
}

// Resolve the absolute anchor once per block. Offsets stay within one
// revolution, including the short pre-roll immediately before the anchor.
struct StereoRing
{
    const float* l;
    const float* r;
    std::size_t size;
    double start;

    void read(double pos, bool cubic, float& left, float& right) const noexcept
    {
        const auto i = static_cast<std::size_t>(pos);
        const float f = static_cast<float>(pos - static_cast<double>(i));
        const auto a = i >= size ? i - size : i;
        if (f == 0.0f) // normal-speed loops and repeats
        {
            left = l[a];
            right = r[a];
            return;
        }
        const auto b = a + 1 == size ? 0 : a + 1;
        if (cubic)
        {
            const auto prev = a == 0 ? size - 1 : a - 1;
            const auto next = b + 1 == size ? 0 : b + 1;
            // Catmull-Rom weights shared across the stereo pair.
            const float u = 1.0f - f, v = 0.5f * f * u;
            const float w0 = -u * v, w3 = -f * v;
            const float w1 = (u + w3) - 2.0f * w0, w2 = (f + w0) - 2.0f * w3;
            const auto interpolate = [&](const float* x) {
                return (x[prev] * w0 + x[a] * w1) + (x[b] * w2 + x[next] * w3);
            };
            left = interpolate(l);
            right = interpolate(r);
        }
        else
        {
            left = dsp::interp::linear(l[a], l[b], f);
            right = dsp::interp::linear(r[a], r[b], f);
        }
    }
};

float clamp01(float v) noexcept
{
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}
int roundInt(float v) noexcept
{
    return std::isfinite(v) ? static_cast<int>(std::lround(v)) : 0;
}
} // namespace

void XyFx::build(const ::fx::EffectRegistry& registry, Pad pad)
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
    // Keep the registered filter's controls, shell and switching behaviour.
    // Only XY creates the sweep filter. The slot registry stays untouched.
    static const auto padFilter = [] {
        auto d = ::fx::effects::kMultiModeFilterEffect;
        d.create = &::fx::make<XyFilter>;
        d.shell.wetHighPass = false; // XyFilter does the same 10 Hz stage in its stereo loop
        return d;
    }();
    for (auto& d : types[0])
        if (d->id == padFilter.id && d->create == ::fx::effects::kMultiModeFilterEffect.create)
            d = &padFilter;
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
                d.knobs[base + p.k] = pad == Pad::Master && id == "phaser" && p.key == "rate"
                                         ? ::fx::valueOfStep(50, p.free) // 0.50 Hz, unless an axis controls RATE
                                         : ::fx::defaultFor(p, ::fx::kSlotMaster);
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
    blockSeconds_ = static_cast<float>(kBlockFrames / sampleRate_);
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
    routedTracks_ = base::xy::kOutput;
    changingTracks_ = false;
    running_ = hardStopping_ = false;
    catchMarble();
    marbleSteps_ = 0;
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
    const auto disable = [](::fx::FxProcessor& p, bool disabled) {
        if (! disabled && p.disabled())
        {
            // XY's outer fade stopped calling process() before the shell's own stop
            // could finish. Do not play those last blocks into a new track group.
            if (auto* shell = p.shell(p.current()); shell != nullptr && shell->running())
            {
                if (p.current() == p.pending())
                    shell->activate();
                else
                    shell->clearNow();
            }
        }
        p.setDisabled(disabled);
    };
    disable(procs_[0], off);
    disable(procs_[1], off || ! pair());
}

bool XyFx::engaged() const noexcept
{
    return routedTracks_ != 0 && ! hardStopping_ &&
           (held() || nudgeFrames_ > 0 || (rolling_ && gravity_ == Gravity::Zero));
}

void XyFx::stop() noexcept
{
    catchMarble();
    latched_ = stripLatched_ = false;
    nudgeFrames_ = 0;
    hardStopping_ = running_ || touch_ || stripTouch_;
}

void XyFx::routeOutput(std::uint16_t available, std::uint16_t groupB) noexcept
{
    const int next = (available & (1u << output_)) != 0 ? output_ : -1;
    const int tracks = base::xy::resolve(tracks_, groupB);
    if (tracks != routedTracks_)
        catchMarble();
    if (tracks == 0)
        nudgeFrames_ = 0; // no process() while bypassed to count down a knob gesture
    // A track edit (including a pattern's A/B change) keeps the gesture. Fade to dry on the old
    // group, then start clean on the new one. Never pass a tail or a loop across groups.
    changingTracks_ = next == routedOutput_ && tracks != routedTracks_ && running_;
    if (next == routedOutput_)
    {
        if (! changingTracks_ && tracks != routedTracks_)
        {
            historyStart_ = frame_;
            routedTracks_ = tracks;
        }
        return;
    }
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
    routedTracks_ = tracks;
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
    // HOLD keeps a rolling marble in motion across the effect change; without
    // HOLD an effect change catches it and starts the release as before.
    if (! hold_)
        catchMarble();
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
    if (ky >= 0 && ky != kx)
        setKnob(ky, y_); // the same knob on both axes: X decides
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
            catchMarble();
            (field == XyField::X ? x_ : y_) = clamp01(value);
            if (! touch_ && ! stripTouch_ && ! hardStopping_) // a knob: it sounds for a moment
                nudgeFrames_ = nudgeLength_;
            pushXY();
            break;
        case XyField::Touch:
            // Pad-down and settings replay both send X/Y before the contact flag.
            // Those coordinates must not start a knob preview or delay RELEASE.
            nudgeFrames_ = 0;
            if (on)
                catchMarble();
            setContact(touch_, on);
            break;
        case XyField::Marble:
            marble_ = on;
            if (! on)
            {
                gravity_ = Gravity::Off;
                catchMarble();
            }
            break;
        case XyField::Gravity:
        {
            const auto next = marble_ ? base::xy::gravity(value) : Gravity::Off;
            if (rolling_ && next != gravity_)
            {
                coast_ = 1.0f;
                if (next == Gravity::Zero)
                {
                    // Keep the actual speed of a throw already slowing through RELEASE.
                    if (! held() && launchGain_ > 0.0f)
                    {
                        const float speed = gain_ / launchGain_;
                        dx_ *= speed;
                        dy_ *= speed;
                    }
                    if (dx_ == 0.0f && dy_ == 0.0f)
                        catchMarble(); // a settled drop must not latch the sound
                    else
                        wasOn_ = true; // continue this play without restarting a generator or loop
                }
                if (gravity_ == Gravity::Zero)
                    setLaunchGain(gain_); // start the normal fade from the current mix
                if (next == Gravity::On)
                    floorSpeed_ = std::sqrt(dy_ * dy_ + 2 * kGravity * y_);
            }
            gravity_ = next;
            break;
        }
        case XyField::Throw:
            if (marble_ && ! hardStopping_ && ! touch_ && ! stripTouch_ && routedOutput_ == output_ &&
                routedTracks_ != 0 && mix_ > 0.0f && std::isfinite(value))
            {
                coast_ = 1.0f;
                (b == 0 ? dx_ : dy_) = std::clamp(value, -5.0f, 5.0f);
                rolling_ = dx_ != 0.0f || dy_ != 0.0f || (gravity_ == Gravity::On && y_ > 0.0f);
                if (gravity_ == Gravity::On)
                    floorSpeed_ = std::sqrt(dy_ * dy_ + 2 * kGravity * y_);
                setLaunchGain(gain_);
            }
            break;
        case XyField::Hold:
            hold_ = on;
            if (! on)
            {
                if (latched_ && rolling_)
                    setLaunchGain(gain_);
                latched_ = false;
            }
            break;
        case XyField::Mix: mix_ = clamp01(value / 100.0f); break;
        case XyField::XParam:
        case XyField::YParam:
            (field == XyField::XParam ? xParam_ : yParam_) = std::clamp(roundInt(value), kXyAxisOff, kXyKnobs - 1);
            pushXY();
            break;
        case XyField::Strip:
            if (strip_ && ! on)
                releaseStrip();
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
        case XyField::Tracks: tracks_ = std::clamp(roundInt(value), base::xy::kGroupB, base::xy::kAllTracks); break;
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
        catchMarble();
        x_ = y_ = clamp01(static_cast<float>(position) / 127.0f); // along the diagonal
        pushXY();
    }
    else if (stripTouch_ && stripHold_ && ! hardStopping_)
        stripLatched_ = true;
    setContact(stripTouch_, contact);
}

void XyFx::setStripHold(bool on) noexcept
{
    stripHold_ = on;
    if (! on)
        dropStripLatch();
}

void XyFx::releaseStrip() noexcept
{
    dropStripLatch();
    setContact(stripTouch_, false);
}

void XyFx::dropStripLatch() noexcept
{
    if (stripLatched_ && rolling_)
        setLaunchGain(gain_);
    stripLatched_ = false;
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
        tapeGain_ = 1.0f;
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
    const double total = static_cast<double>(tapeStopSeconds(ownKnob(0))) * sampleRate_;
    const double power = 1.0 + 2.0 * static_cast<double>(ownKnob(1));
    double elapsed = base::toDouble(tapeElapsed_);
    tapeElapsed_ += kBlockFrames;
    if (elapsed >= total && tapeGain_ == 0.0f)
    {
        std::fill_n(l, kBlockFrames, 0.0f);
        std::fill_n(r, kBlockFrames, 0.0f);
        return;
    }
    // Fit the speed at the start, middle and end of the remaining span of this
    // block. Second differences advance that curve at audio rate with two adds.
    const double span = std::clamp(total - elapsed, 1.0, static_cast<double>(kBlockFrames));
    const auto speed = [total, power](double t) {
        return t >= total ? 0.0 : std::pow(1.0 - t / total, power);
    };
    double rate = speed(elapsed);
    const double mid = speed(elapsed + 0.5 * span), end = speed(elapsed + span);
    const double bend = 2.0 * (rate + end - 2.0 * mid);
    const double curvature = bend / (span * span);
    double delta = (end - rate - bend) / span + curvature;
    const double fade = 0.004 * sampleRate_;
    const float step = static_cast<float>(1.0 / fade);
    const bool taper = tapeGain_ < 1.0f || elapsed + kBlockFrames >= total - fade;
    const auto size = static_cast<std::int64_t>(ringL_.size());
    const StereoRing ring{ringL_.data(), ringR_.data(), ringL_.size(), base::toDouble(ringPlace_.wrap(anchor_, size))};
    for (int n = 0; n < kBlockFrames; ++n, ++elapsed)
    {
        // The outer cubic taps must be part of this touch's recorded audio.
        ring.read(ring.start + head_, head_ >= 1.0 && head_ + 2.0 <= elapsed, l[n], r[n]);
        if (taper)
        {
            tapeGain_ = elapsed >= total - fade ? std::max(0.0f, tapeGain_ - step) : std::min(1.0f, tapeGain_ + step);
            l[n] *= tapeGain_;
            r[n] *= tapeGain_;
        }
        if (elapsed < total)
            head_ += std::max(0.0, rate);
        rate += delta;
        delta += 2.0 * curvature;
    }
}

int XyFx::loopLength(double beats) const noexcept
{
    const double bpm = block_ != nullptr && block_->bpm > 0.0 ? block_->bpm : 120.0;
    double len = beats * 60.0 / bpm * sampleRate_;
    const double room = static_cast<double>(ringL_.size()) - kWrapFrames - kBlockFrames;
    while (len > room && len > 1.0)
        len *= 0.5;
    return std::max(1, static_cast<int>(len));
}

void XyFx::startLoop() noexcept
{
    anchor_ = frame_;
    head_ = 0.0;
    repeatGain_ = 1.0f;
    loopLen_ = 0;
    if (block_ != nullptr && block_->playing && block_->ppqEnd > block_->ppqStart)
    {
        // The nearest beat (a past one is in the ring, a coming one plays live until it).
        const double ppqPerFrame = (block_->ppqEnd - block_->ppqStart) / kBlockFrames;
        const double nearest = std::round(block_->ppqStart);
        const auto offset = static_cast<std::int64_t>(std::llround((nearest - block_->ppqStart) / ppqPerFrame));
        const auto history = static_cast<std::int64_t>(ringL_.size()) - kWrapFrames - kBlockFrames;
        anchor_ = std::max(historyStart_, frame_ + std::max(offset, -history));
    }
    preRoll_ = static_cast<int>(std::min<std::int64_t>(kWrapFrames, anchor_ - historyStart_));
}

bool XyFx::loopBlock(float* l, float* r, int length, float speed, float decay) noexcept
{
    const auto size = static_cast<std::int64_t>(ringL_.size());
    // Changing division under the read head can skip an entire slice, or interrupt
    // the wrap blend. Bridge that jump without running a second play head.
    const bool jump = loopLen_ != 0 && length != loopLen_ &&
                      (head_ >= length || head_ > loopLen_ - std::min(kWrapFrames, loopLen_ / 4));
    loopLen_ = length;
    const double len = loopLen_;
    // Crossfade into the next repeat at its new gain, including the first pass (still
    // playing live). Right after a route change there may be no pre-roll to blend in.
    const int pre = std::min(preRoll_, loopLen_ / 4);
    const int fade = pre > 0 ? pre : std::min(kBlockFrames, loopLen_ / 4);
    const float nextGain = 1.0f - 0.5f * decay;
    const StereoRing ring{ringL_.data(), ringR_.data(), ringL_.size(), base::toDouble(ringPlace_.wrap(anchor_, size))};
    const double elapsed = base::toDouble(frame_ - anchor_);
    if (head_ >= len) // the division was shortened
    {
        head_ -= len * base::floorExact(head_ / len);
        repeatGain_ *= nextGain;
    }
    // Most blocks are wholly inside the recorded slice. Check both ends once,
    // including reverse playback, the outer cubic taps and the wrap crossfade.
    const double end = head_ + static_cast<double>(speed) * kBlockFrames;
    const double high = std::max(head_, end);
    if (std::min(head_, end) >= 1.0 && high <= len - std::max(2, fade) && high + 2.0 <= elapsed)
    {
        double pos = ring.start + head_;
        for (int n = 0; n < kBlockFrames; ++n)
        {
            ring.read(pos, true, l[n], r[n]);
            l[n] *= repeatGain_;
            r[n] *= repeatGain_;
            pos += static_cast<double>(speed);
        }
        head_ = end;
        return jump;
    }
    for (int n = 0; n < kBlockFrames; ++n)
    {
        const double now = elapsed + n;
        if (now < 0.0)
            continue; // a coming beat: live until it
        if (head_ < now)
            ring.read(ring.start + head_, head_ >= 1.0 && head_ + 2.0 <= std::min(now, len), l[n], r[n]);
        const double toEnd = len - head_;
        if (toEnd < fade)
        {
            float left, right;
            double pos = pre > 0 ? ring.start - toEnd : ring.start;
            if (pos < 0.0)
                pos += static_cast<double>(ring.size);
            ring.read(pos, false, left, right);
            const float w = static_cast<float>(toEnd / fade);
            const float next = (1.0f - w) * nextGain;
            l[n] = l[n] * w + left * next;
            r[n] = r[n] * w + right * next;
        }
        l[n] *= repeatGain_;
        r[n] *= repeatGain_;
        head_ += static_cast<double>(speed);
        const bool wrapped = head_ >= len || head_ < 0.0;
        if (head_ >= len)
            head_ -= len * base::floorExact(head_ / len);
        else if (head_ < 0.0)
            head_ += len * base::ceilExact(-head_ / len);
        if (wrapped && decay > 0.0f) // BEAT REPEAT's DECAY: each repeat quieter
            repeatGain_ *= nextGain;
    }
    return jump;
}

float XyFx::limitBlock(float* l, float* r) noexcept
{
    namespace xl = dsp::xy_limiter;
    const float peak = stereoPeak(l, r);
    const float target = xl::targetFor(peak);
    const float g0 = std::min(limGain_, target);
    if (g0 == 1.0f)
        return peak; // no change, also the output peak when fully wet
    // Apply a new peak's gain to both channels from sample zero. A sustained peak holds that gain.
    const float g1 = std::min(target, xl::releaseBlock(g0, limRel_));
    xl::vec::applyRamp(l, r, kBlockFrames, g0, (g1 - g0) / static_cast<float>(kBlockFrames));
    limGain_ = g1;
    return -1.0f;
}

void XyFx::setLaunchGain(float gain) noexcept
{
    launchGain_ = gain;
    releaseSeconds_ = gain > 0.0f ? blockSeconds_ / gain : blockSeconds_;
}

void XyFx::roll() noexcept
{
    // With gravity OFF, HOLD latches the effect but the throw still loses
    // speed over RELEASE. Scale the actual velocity so changing gravity or
    // lifting HOLD halfway through cannot restore the original launch speed.
    const bool held = latched() || gravity_ == Gravity::Zero;
    if (held && gravity_ == Gravity::Off)
    {
        const float next = coast_ - releaseStep_ * kBlockFrames;
        if (next <= 0.0f)
            return catchMarble();
        const float ratio = next / coast_;
        dx_ *= ratio;
        dy_ *= ratio;
        coast_ = next;
    }
    const float oldX = x_, oldY = y_;
    const float dt = held || launchGain_ == 0.0f ? blockSeconds_ : gain_ * releaseSeconds_;
    const float bounce = held && gravity_ != Gravity::Off ? 1.0f : 0.91f;
    const auto advance = [dt, bounce](float& position, float& velocity) {
        position += velocity * dt;
        if (position < 0.0f || position > 1.0f)
        {
            // Reflect the unused part of the step too, even at a corner.
            const float wall = position < 0.0f ? 0.0f : 1.0f;
            position = clamp01(wall - (position - wall) * bounce);
            velocity *= -bounce;
        }
    };
    advance(x_, dx_);
    if (gravity_ != Gravity::On)
        advance(y_, dy_);
    else
    {
        // A ballistic arc has constant v² + 2gh. Reflect velocity at impact
        // and carry the rest of this block through the next arc. This keeps
        // HOLD at the same height even through thousands of floor bounces.
        dy_ -= kGravity * dt;
        if (dy_ < -floorSpeed_)
        {
            const float excess = dy_ + floorSpeed_;
            if (! held)
                floorSpeed_ *= 0.78f;
            dy_ = floorSpeed_ + excess;
            if (floorSpeed_ < 0.22f) // rebounds shorter than a display pixel
                floorSpeed_ = dy_ = 0.0f;
        }
        else if (dy_ > 0.0f && floorSpeed_ * floorSpeed_ - dy_ * dy_ > 2 * kGravity)
        {
            const float ceiling = std::sqrt(floorSpeed_ * floorSpeed_ - 2 * kGravity);
            dy_ -= (1.0f + bounce) * ceiling;
            if (! held)
                floorSpeed_ = std::sqrt(2 * kGravity + bounce * bounce * ceiling * ceiling);
        }
        y_ = clamp01((floorSpeed_ * floorSpeed_ - dy_ * dy_) * (0.5f / kGravity));
    }
    // Only assignment edits need pushXY's mapping and restore work. During
    // flight write each moving knob once, including when the axes share it.
    if (oldX == x_ && oldY == y_)
        return;
    ++marbleSteps_;
    if (type() >= 0)
    {
        if (oldX != x_ && appliedKx_ >= 0)
            setKnob(appliedKx_, x_);
        if (oldY != y_ && appliedKy_ >= 0 && appliedKy_ != appliedKx_)
            setKnob(appliedKy_, y_);
    }
}

void XyFx::process(float* l, float* r) noexcept
{
    if (hardStopping_ && ! running_ && ! touch_ && ! stripTouch_)
        hardStopping_ = false;
    inPeak_ = stereoPeak(l, r);
    // The panel can deliver a whole flick between two blocks. Give that
    // throw the usual attack before starting its release from silence.
    const bool startingThrow = rolling() && launchGain_ == 0.0f;
    const bool on = (engaged() || startingThrow) && ! changingTracks_;
    // Preserve the original phrase for a long HOLD. A new touch during release starts
    // recording again immediately, and cannot pick a beat from the gap in the history.
    if (running_ && (looper() || own() == XyOwn::Repeat) && (wasOn_ || ! on) &&
        frame_ + kBlockFrames > anchor_ + static_cast<std::int64_t>(ringL_.size()) - preRoll_)
        historyStart_ = frame_ + kBlockFrames;
    else if (! ringL_.empty())
    {
        // frame_ % size (the ring is a whole number of blocks): a block on from the last one, without the 64-bit
        // division (base/IntMath.h).
        const auto size = static_cast<std::int64_t>(ringL_.size());
        const auto at = static_cast<std::size_t>(ringPlace_.at(frame_, size, kBlockFrames));
        std::memcpy(&ringL_[at], l, sizeof(float) * kBlockFrames);
        std::memcpy(&ringR_[at], r, sizeof(float) * kBlockFrames);
    }
    nudgeFrames_ = nudgeFrames_ > kBlockFrames ? nudgeFrames_ - kBlockFrames : 0;
    // A short tap must still reach the first repeat. Fade the generator at
    // RELEASE speed inside the echo while leaving its return at the current
    // mix. Throws keep their shared motion/sound fade. STOP and route changes
    // always take the normal fast path back to dry.
    const bool tail = ! on && ! rolling_ && ! hardStopping_ && ! changingTracks_ && running_ &&
                      own_.echoRinging() && (own() == XyOwn::Synth || own() == XyOwn::NoiseSweep);
    const float target = on && playable() ? mix_ : (tail ? std::min(gain_, mix_) : 0.0f);
    bool bridge = false;
    if (! running_)
    {
        if (target <= 0.0f || ctx_ == nullptr)
        {
            if (startingThrow)
                catchMarble();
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
    {
        startOwn();
        bridge = true;
    }
    wasOn_ = on;
    if (rolling())
        roll();
    const bool fullWet = gain_ == 1.0f && target == 1.0f;
    if (! fullWet)
    {
        std::memcpy(dryL_, l, sizeof dryL_);
        std::memcpy(dryR_, r, sizeof dryR_);
    }
    if (looper())
    {
        // SPEED only from an axis set to it (else 1×); backwards by DIRECTION's upper half or the REVERSE button.
        const float rate = looperSpeed(looperAxis(kLooperSpeed, 0.5f));
        const bool back = reverse_ || looperReverse(looperAxis(kLooperDirection, 0.0f));
        const double beats = kLooperBeats[looperStep(looperAxis(kLooperLength, kLooperDefaultLength))];
        bridge |= loopBlock(l, r, loopLength(beats), back ? -rate : rate, 0.0f);
    }
    else if (own() == XyOwn::Repeat)
    {
        const auto division = stepOf<std::size(kRepeatBeats)>(ownKnob(0));
        bridge |= loopBlock(l, r, loopLength(kRepeatBeats[division]), 1.0f, ownKnob(1));
    }
    else if (own() == XyOwn::TapeStop)
        tapeBlock(l, r);
    else if (own() != XyOwn::None)
    {
        XyOwnBlock b;
        for (int k = 0; k < 3; ++k)
            b.knob[k] = ownKnob(k);
        const auto& d = defaults_[static_cast<std::size_t>(effect_)];
        std::copy_n(d.options, std::size(b.option), b.option);
        if (tail && gain_ > 0.0f)
            b.releaseStep = releaseStep_ / gain_;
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
    using base::simd::F32x4;
    if (bridge)
    {
        // The previous play can still be almost fully wet at the next touch.
        // Join the two without a second effect instance or delaying the beat.
        const auto a = F32x4::splat(lastWetL_), b = F32x4::splat(lastWetR_);
        constexpr float step = 1.0f / kBlockFrames;
        auto w = F32x4::set(step, 2 * step, 3 * step, 4 * step);
        for (int n = 0; n < kBlockFrames; n += 4)
        {
            (a + (F32x4::load(l + n) - a) * w).store(l + n);
            (b + (F32x4::load(r + n) - b) * w).store(r + n);
            w = w + F32x4::splat(4 * step);
        }
    }
    lastWetL_ = l[kBlockFrames - 1];
    lastWetR_ = r[kBlockFrames - 1];
    const float wetPeak = limiter_ ? limitBlock(l, r) : -1.0f;
    if (fullWet)
        outPeak_ = wetPeak >= 0.0f ? wetPeak : stereoPeak(l, r);
    else
    {
        // Keep sample-accurate fades, sharing one gain across both channels. A
        // settled DRY / WET needs only a constant vector, including on the unit.
        auto peak = F32x4::zero();
        alignas(16) float ramp[kBlockFrames];
        const bool moving = gain_ != target;
        if (gain_ < target)
            for (auto& g : ramp)
                g = gain_ = std::min(target, gain_ + gainStep_);
        else if (moving)
        {
            // Start the throw's full RELEASE at the current mix, including a
            // partial DRY / WET setting or a lift during the attack.
            const float fall = rolling() ? releaseStep_ * launchGain_ : releaseStep_;
            const float down = on || hardStopping_ || changingTracks_ ? gainStep_ : fall;
            // Most release blocks cannot reach zero. Keep the same sequence
            // of float subtractions but skip 64 serial clamps until the end.
            if (target == 0.0f && gain_ > (kBlockFrames + 1) * down)
            {
                for (auto& g : ramp)
                    g = gain_ -= down;
            }
            else
            {
                for (auto& g : ramp)
                    g = gain_ = std::max(target, gain_ - down);
            }
        }
        for (int n = 0; n < kBlockFrames; n += 4)
        {
            const auto g = moving ? F32x4::load(ramp + n) : F32x4::splat(target);
            const auto dl = F32x4::load(dryL_ + n), dr = F32x4::load(dryR_ + n);
            const auto left = dl + (F32x4::load(l + n) - dl) * g;
            const auto right = dr + (F32x4::load(r + n) - dr) * g;
            left.store(l + n);
            right.store(r + n);
            peak = max(peak, max(abs(left), abs(right)));
        }
        outPeak_ = horizontalMax(peak);
    }
    if (tail && ! own_.echoRinging())
        gain_ *= own_.takeGeneratorGain();
    if (gain_ <= 0.0f)
        catchMarble();
    else if (startingThrow && gain_ == target)
        setLaunchGain(gain_);
    if (! on && gain_ <= 0.0f) // released and faded out: stop the effect (its tails go with it)
    {
        if (! processorless())
            setDisabled(true);
        running_ = false;
        wasOn_ = false;
    }
    frame_ += kBlockFrames;
}
} // namespace engine::fxbank
