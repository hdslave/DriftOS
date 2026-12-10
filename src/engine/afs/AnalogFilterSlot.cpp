#include "engine/afs/AnalogFilterSlot.h"

#include "dsp/BlockOps.h"
#include "dsp/Vec.h"
#include "engine/ExchangeBits.h"
#include "engine/Topology.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace engine::afs
{
// ============================================================================================ ExternalLoop ====

namespace
{
struct Click
{
    float v[ExternalLoop::kClickLength];
    float centered[ExternalLoop::kClickLength];
    float energy = 0.0f;

    Click() noexcept // −20 dBFS Hann burst (peak 0.1)
    {
        float sum = 0.0f;
        for (int j = 0; j < ExternalLoop::kClickLength; ++j)
        {
            v[j] = static_cast<float>(0.1 * (0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * (j + 1) /
                                                                 (ExternalLoop::kClickLength + 1))));
            sum += v[j];
        }
        // Reject a constant return or a DC offset while matching the shape of the burst.
        const float mean = sum / ExternalLoop::kClickLength;
        for (int j = 0; j < ExternalLoop::kClickLength; ++j)
        {
            centered[j] = v[j] - mean;
            energy += centered[j] * centered[j];
        }
    }
};
const Click kClick;
constexpr auto kBlockBytes = sizeof(float) * kBlockFrames;
} // namespace

const float* ExternalLoop::click() noexcept
{
    return kClick.v;
}

void ExternalLoop::prepare() noexcept
{
    healthMix_ = kHealthFade;
    healthy_ = true;
    badBlocks_ = goodFrames_ = 0;
    forgetLatency();
    reset(false);
}

void ExternalLoop::reset(bool fadeSend) noexcept
{
    send_.clear();
    sendRamp_ = fadeSend ? 0 : kSendFade;
    if (ping_ != Ping::Idle)
        failPing(); // a change of the point interrupted the measurement
}

void ExternalLoop::transportHealth(bool healthy, int loopDelayFrames) noexcept
{
    if (! healthy)
    {
        goodFrames_ = 0;
        badBlocks_ = std::min(badBlocks_ + 1, 2);
        if (badBlocks_ == 2)
        {
            healthy_ = false;
            if (pinging())
                failPing();
        }
        return;
    }
    badBlocks_ = 0;
    if (! healthy_)
    {
        // Keep sending program while dry. Allow the round trip to fill before bringing wet back.
        goodFrames_ += kBlockFrames;
        healthy_ = goodFrames_ >= std::max(1024, std::max(loopDelayFrames, lastGoodLatency_) + kBlockFrames);
    }
}

void ExternalLoop::forgetLatency() noexcept
{
    lastGoodLatency_ = 0;
    if (pinging())
        failPing();
    else
        latency_.store(0, std::memory_order_release);
}

void ExternalLoop::startPing() noexcept
{
    ping_ = Ping::Flush;
    flushed_ = 0;
    captured_ = 0;
    clickSent_ = false;
}

void ExternalLoop::failPing() noexcept
{
    ping_ = Ping::Idle;
    latency_.store(-1, std::memory_order_release);
    pings_.store(pings_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
}

void ExternalLoop::process(float* l, float* r) noexcept
{
    if (ping_ == Ping::Flush || ping_ == Ping::Capture)
    {
        send_.clear(); // the program is muted on the send while the loop empties and the click travels
        if (ping_ == Ping::Capture && ! clickSent_)
        {
            std::memcpy(send_.l, kClick.v, sizeof kClick.v);
            std::memcpy(send_.r, kClick.v, sizeof kClick.v);
            clickSent_ = true;
        }
    }
    else if (sendRamp_ < kSendFade)
    {
        for (int i = 0; i < kBlockFrames; ++i)
        {
            if (sendRamp_ < kSendFade)
                ++sendRamp_;
            const float g = static_cast<float>(sendRamp_) * (1.0f / kSendFade);
            send_.l[i] = l[i] * g;
            send_.r[i] = r[i] * g;
        }
    }
    else
    {
        std::memcpy(send_.l, l, kBlockBytes);
        std::memcpy(send_.r, r, kBlockBytes);
    }
    if (retL_ != nullptr && (! healthy_ || healthMix_ < kHealthFade))
    {
        // The send was captured above, before the blend. Flat, calibrated wet and dry have the same gain.
        const int target = healthy_ ? kHealthFade : 0;
        if (healthMix_ != 0 || target != 0)
        {
            const float sign = invertReturn_ ? -1.0f : 1.0f;
            for (int i = 0; i < kBlockFrames; ++i)
            {
                healthMix_ += (healthMix_ < target) - (healthMix_ > target);
                const float wet = static_cast<float>(healthMix_) / kHealthFade;
                l[i] = l[i] * (1.0f - wet) + sign * retL_[i] * wet;
                r[i] = r[i] * (1.0f - wet) + sign * retR_[i] * wet;
            }
        }
    }
    else if (retL_ != nullptr)
    {
        if (invertReturn_)
        {
            for (int i = 0; i < kBlockFrames; ++i)
            {
                l[i] = -retL_[i];
                r[i] = -retR_[i];
            }
        }
        else
        {
            std::memcpy(l, retL_, kBlockBytes);
            std::memcpy(r, retR_, kBlockBytes);
        }
    }
    else
    {
        std::memset(l, 0, kBlockBytes);
        std::memset(r, 0, kBlockBytes);
    }
    advance();
}

void ExternalLoop::scaleSend(const float* gain) noexcept
{
    dsp::vec::mulv(send_.l, gain, kBlockFrames);
    dsp::vec::mulv(send_.r, gain, kBlockFrames);
}

void ExternalLoop::advance() noexcept
{
    // Once per block: called by process() and, for a block without it, by the slot's endBlock(); setReturn() re-arms
    // it at every block start.
    if (ticked_)
        return;
    ticked_ = true;
    switch (ping_)
    {
    case Ping::Idle: break;
    case Ping::Flush:
        flushed_ += kBlockFrames;
        if (flushed_ >= kFlushFrames)
            ping_ = Ping::Capture; // the click goes out with the next processed block
        break;
    case Ping::Capture:
        if (! clickSent_)
            break;
        if (captured_ + kBlockFrames <= kPingFrames)
        {
            if (retL_ != nullptr)
                std::memcpy(capture_ + captured_, retL_, kBlockBytes);
            else
                std::memset(capture_ + captured_, 0, kBlockBytes);
            captured_ += kBlockFrames;
        }
        if (captured_ >= kPingFrames)
        {
            ping_ = Ping::Analyse;
            nextLag_ = kBlockFrames; // the return is at least one engine input block behind the send
            best_ = 0.0f;
            bestLag_ = -1;
        }
        break;
    case Ping::Analyse:
    {
        const int last = kPingFrames - kClickLength; // inclusive
        const int to = std::min(nextLag_ + kLagsPerBlock, last + 1);
        correlate(capture_, kPingFrames, kClick.centered, kClickLength, nextLag_, to, best_, bestLag_);
        nextLag_ = to;
        if (nextLag_ > last)
            finishAnalysis();
        break;
    }
    }
}

void ExternalLoop::correlate(const float* captured, int n, const float* clk, int clickLen, int fromLag, int toLag,
                             float& bestValue, int& bestLag) noexcept
{
    for (int lag = fromLag; lag < toLag && lag + clickLen <= n; ++lag)
    {
        float acc = 0.0f;
        for (int j = 0; j < clickLen; ++j)
            acc += captured[lag + j] * clk[j];
        const float a = std::fabs(acc);
        if (a > bestValue)
        {
            bestValue = a;
            bestLag = lag;
        }
    }
}

void ExternalLoop::finishAnalysis() noexcept
{
    // Nothing above −60 dB of the click came back: failed. The lag includes the engine's input block.
    const int result = best_ >= 1.0e-3f * kClick.energy && bestLag_ >= kBlockFrames ? bestLag_ : -1;
    if (result > 0)
        lastGoodLatency_ = result;
    ping_ = Ping::Idle;
    latency_.store(result, std::memory_order_release);
    pings_.store(pings_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
}

// ======================================================================================== AnalogFilterSlot ====

AnalogFilterSlot::AnalogFilterSlot() noexcept
{
    for (int t = 0; t < kTracks; ++t)
    {
        hooks_[static_cast<std::size_t>(t)].slot = this;
        hooks_[static_cast<std::size_t>(t)].track = t;
    }
    std::fill(std::begin(dipGain_), std::end(dipGain_), 1.0f);
}

void AnalogFilterSlot::prepare(double sampleRate) noexcept
{
    const double fs = sampleRate > 0.0 ? sampleRate : 44100.0;
    loop_.prepare();
    overHoldSamples_ = static_cast<int>(0.5 * fs + 0.5);
    fxDrive_ = fxActive_ = -1;
    cur_ = target_ = wanted(); // no dip across a prepare
    phase_ = Dip::None;
    count_ = kDipSamples;
    dipPaths_ = 0;
    dipBlock_ = false;
    std::fill(std::begin(dipGain_), std::end(dipGain_), 1.0f);
    driveCur_ = driveTarget_ = driveGain(drive_);
    driveLeft_ = 0;
    overPeak_ = 0.0f;
    overHold_ = 0;
    overLevel_.store(0.0f, std::memory_order_relaxed);
    sent_ = visited_ = driveRan_ = overRan_ = false;
    cancelCrossfade();
    xfBlock_ = settleBlock_ = false;
}

void AnalogFilterSlot::setLoopLatencyFrames(int frames, bool useMeasuredLatency) noexcept
{
    loopLatencyFrames_ = std::clamp(frames, 0, 65536);
    useMeasuredLatency_ = useMeasuredLatency;
}

void AnalogFilterSlot::setConfig(const AfsConfig& c) noexcept
{
    config_ = c;
    config_.track = static_cast<std::int8_t>(c.track < 0 ? -1 : std::min<int>(c.track, kTracks - 1));
    request();
}

void AnalogFilterSlot::setDrive(int index1023) noexcept
{
    drive_ = std::clamp(index1023, 0, 1023);
    if (fxDrive_ < 0)
        rampDriveTo(drive_);
}

void AnalogFilterSlot::setFxControls(int drive, int active) noexcept
{
    if (drive != fxDrive_)
    {
        fxDrive_ = drive;
        rampDriveTo(drive < 0 ? drive_ : drive);
    }
    if (active != fxActive_)
    {
        fxActive_ = active;
        request();
    }
}

void AnalogFilterSlot::rampDriveTo(int index1023) noexcept
{
    driveTarget_ = driveGain(index1023);
    driveStep_ = (driveTarget_ - driveCur_) / 100.0f; // F107: the 100-sample linear ramp
    driveLeft_ = 100;
}

void AnalogFilterSlot::ping() noexcept
{
    if (looping() && phase_ == Dip::None && xf_ == Xfade::None)
        loop_.startPing();
    else
        loop_.failPing();
}

AnalogFilterSlot::Point AnalogFilterSlot::wanted() const noexcept
{
    Point p;
    if (config_.track < 0)
        p.route = Route::Master;
    else
    {
        p.route = config_.postFx ? Route::TrackPostFx : Route::TrackPreFx;
        p.track = config_.track;
    }
    p.active = fxActive_ < 0 ? config_.active : fxActive_ != 0;
    p.loop = sendPort_ && returnPort_;
    return p;
}

void AnalogFilterSlot::request() noexcept
{
    const Point w = wanted();
    if (w == target_)
        return;
    target_ = w;
    if (phase_ == Dip::None && crossfades(w))
    {
        steer(w.active); // no dip: the primed crossfade (or its reversal)
        return;
    }
    switch (phase_)
    {
    case Dip::None:
        if (w == cur_ && ! xfDrivenDry_) // a prime after a dip keeps cur_ off until it ends: ACTIVE off there dips
            return;
        if (! w.active && ! cur_.active && xf_ == Xfade::None)
        {
            cur_ = w; // nothing sounds through the slot before or after (the master stays at unity)
            return;
        }
        phase_ = Dip::Down; // a running crossfade goes on under the dip; switchPoint() ends it
        dipPaths_ = pathBit(cur_) | pathBit(w);
        break;
    case Dip::Down: dipPaths_ |= pathBit(w); break;
    case Dip::Up:
        phase_ = Dip::Down; // from the gain reached so far
        dipPaths_ |= pathBit(cur_) | pathBit(w);
        break;
    }
}

int AnalogFilterSlot::primeLatencyFrames() const noexcept
{
    if (loopLatencyFrames_ > 0)
        return loopLatencyFrames_ + kBlockFrames;
    return useMeasuredLatency_ ? loop_.lastGoodLatency() : 0;
}

bool AnalogFilterSlot::crossfades(const Point& w) const noexcept
{
    // Only an ACTIVE toggle at the same point with the loop present before and after (its lag known) crossfades; the
    // rest (a point change, the loop coming or going, lag 0) keeps the AFS-006 dip, as does any change during the
    // crossfade of a prime after a dip (its dry is driven: blending back to ACTIVE off's level would end in a step).
    return ! xfDrivenDry_ && w.loop && cur_.loop && w.samePoint(cur_) &&
           (xf_ != Xfade::None || (w.active != cur_.active && primeLatencyFrames() > 0));
}

void AnalogFilterSlot::steer(bool on) noexcept
{
    if (xf_ == Xfade::None)
    {
        if (loop_.pinging())
            loop_.failPing(); // the measurement needs a steady loop
        // From the steady state: OFF has neither wet nor send, ON has both at 1.
        mix_ = cur_.active ? kCrossfadeSamples : 0;
        sendLevel_ = cur_.active ? ExternalLoop::kSendFade : 0;
    }
    if (on)
    {
        if (xf_ == Xfade::Out && mix_ > 0)
            xf_ = Xfade::In; // the loop is still fed at full level
        else if (xf_ == Xfade::None || xf_ == Xfade::Out)
        {
            // Wait for the round trip and the full send ramp before listening to the return.
            xf_ = Xfade::Prime;
            primeLeft_ = (primeLatencyFrames() + ExternalLoop::kSendFade + kBlockFrames - 1) / kBlockFrames;
        }
    }
    else if (xf_ != Xfade::Out)
        xf_ = Xfade::Out; // from the wet weight and the send level reached so far
}

void AnalogFilterSlot::cancelCrossfade() noexcept
{
    xf_ = Xfade::None;
    primeLeft_ = mix_ = sendLevel_ = 0;
    xfDrivenDry_ = xfFromDriven_ = false;
    settleW_ = settleG_ = 1.0f;
}

void AnalogFilterSlot::crossfadeCurves() noexcept
{
    xfBlock_ = false;
    if (xf_ == Xfade::None)
        return;
    // The end, at the block boundary after the ramps reached it (never under a dip: its switch ends the crossfade).
    if (phase_ == Dip::None && ((xf_ == Xfade::In && mix_ == kCrossfadeSamples) ||
                                (xf_ == Xfade::Out && mix_ == 0 && sendLevel_ == 0)))
    {
        cur_ = target_;
        cancelCrossfade();
        return;
    }
    if (xf_ == Xfade::Prime && primeLeft_ == 0 && mix_ == 0)
        xf_ = Xfade::In;
    // By the time the wet weight reaches zero, a short loop can already have returned an early send fade.
    const int sendStep = xf_ != Xfade::Out ? 1 : (mix_ == 0 ? -1 : 0);
    const int mixStep = xf_ == Xfade::In ? 1 : -1;
    sendFull_ = true;
    wetZero_ = true;
    wetFull_ = true;
    for (int i = 0; i < kBlockFrames; ++i)
    {
        sendLevel_ = std::clamp(sendLevel_ + sendStep, 0, ExternalLoop::kSendFade);
        mix_ = std::clamp(mix_ + mixStep, 0, kCrossfadeSamples);
        sendGain_[i] = static_cast<float>(sendLevel_) * (1.0f / ExternalLoop::kSendFade);
        mixGain_[i] = static_cast<float>(mix_) * (1.0f / kCrossfadeSamples);
        sendFull_ = sendFull_ && sendLevel_ == ExternalLoop::kSendFade;
        wetZero_ = wetZero_ && mix_ == 0;
        wetFull_ = wetFull_ && mix_ == kCrossfadeSamples;
    }
    if (xf_ == Xfade::Prime && primeLeft_ > 0)
        --primeLeft_;
    xfBlock_ = true;
}

void AnalogFilterSlot::switchPoint() noexcept
{
    const bool toLoop = target_.active && target_.loop;
    const bool sameLoop = cur_.active && cur_.loop && cur_.samePoint(target_) && xf_ == Xfade::None;
    // ACTIVE's driven signal already sounded at the new point (passing through without the loop, or as the dry of a
    // prime there; a same-point toggle crossfade counts as the state it left).
    const bool fromDriven = (cur_.active || xfDrivenDry_) && cur_.samePoint(target_);
    cancelCrossfade(); // the dip reached 0: a running crossfade ends silent
    cur_ = target_;
    if (toLoop && ! sameLoop)
    {
        const bool prime = primeLatencyFrames() > 0;
        loop_.reset(! prime); // a primed switch applies its own send ramp
        if (prime)
        {
            // Fade the new point up dry until audio sent by the previous point has cleared the loop. Dry is the driven
            // signal (crossfade()): the point comes up at ACTIVE on's level, as the return will.
            cur_.active = false;
            steer(true);
            xfDrivenDry_ = true;
            xfFromDriven_ = fromDriven;
        }
    }
}

void AnalogFilterSlot::beginBlock(bool sendPort, const float* returnL, const float* returnR,
                                  bool transportHealthy) noexcept
{
    loop_.transportHealth(transportHealthy, loopLatencyFrames_);
    const bool ret = returnL != nullptr && returnR != nullptr;
    loop_.setReturn(ret ? returnL : nullptr, ret ? returnR : nullptr);
    if (sendPort != sendPort_ || ret != returnPort_)
    {
        if (sendPort_ && returnPort_ && useMeasuredLatency_)
            loop_.forgetLatency();
        sendPort_ = sendPort;
        returnPort_ = ret;
        loopSeen_.store(sendPort && ret, std::memory_order_relaxed);
        request(); // the loop may come or go, with the dip
    }

    // AFS-006: the switch at the block boundary where the gain reached 0, then this block's gain curve.
    if (phase_ == Dip::Down && count_ == 0)
    {
        switchPoint();
        phase_ = Dip::Up;
    }
    dipBlock_ = phase_ != Dip::None;
    if (dipBlock_)
    {
        for (int i = 0; i < kBlockFrames; ++i)
        {
            if (phase_ == Dip::Down)
                count_ = count_ > 0 ? count_ - 1 : 0;
            else if (count_ < kDipSamples)
                ++count_;
            dipGain_[i] = static_cast<float>(count_) * (1.0f / kDipSamples);
        }
        if (phase_ == Dip::Up && count_ == kDipSamples)
            phase_ = Dip::None; // this block's curve still applies to dipPaths_
    }
    else
        dipPaths_ = 0;
    crossfadeCurves(); // the primed crossfade's ramps of this block (or its end)
    settleCurve();     // every block, also where the point does not run (a muted track)
}

std::uint32_t AnalogFilterSlot::keepAliveMask() const noexcept
{
    if (cur_.route == Route::Master || cur_.track < 0)
        return 0;
    if (! looping() && ! xfBlock_ && xf_ == Xfade::None)
        return 0;
    return 1u << cur_.track; // a silent source: the return still sounds (also while it primes / crossfades)
}

std::uint32_t AnalogFilterSlot::wrapHooks(mix::Hooks& h, mix::Mixer& mixer) noexcept
{
    std::uint32_t need = dipBlock_ ? (dipPaths_ & 0xFFFFu) : 0u;
    if (cur_.route != Route::Master && cur_.track >= 0)
        need |= 1u << cur_.track; // whatever ACTIVE says: Prime / CrossfadeIn / CrossfadeOut run in this hook too
    for (int t = 0; t < kTracks; ++t)
        if ((need >> t) & 1u)
        {
            auto& hook = hooks_[static_cast<std::size_t>(t)];
            hook.mixer = &mixer;
            hook.inner = h.insert[static_cast<std::size_t>(t)];
            h.insert[static_cast<std::size_t>(t)] = &hook;
        }
    return need;
}

void AnalogFilterSlot::TrackHook::process(float* l, float* r) noexcept
{
    slot->processAt(Route::TrackPreFx, track, l, r);
    if (inner != nullptr)
    {
        inner->process(l, r);
        // This physical send can consume the insert before control returns to the mixer's strip guard.
        if (slot->cur_.route == Route::TrackPostFx && (slot->cur_.active || slot->xfBlock_))
            mixer->guardTrack(track, l, r);
    }
    slot->processAt(Route::TrackPostFx, track, l, r);
}

void AnalogFilterSlot::processAt(Route route, int track, float* l, float* r) noexcept
{
    const bool point = route == cur_.route && (route == Route::Master || track == cur_.track);
    if (point)
    {
        visited_ = true;
        if (xfBlock_)
            crossfade(l, r);
        else if (cur_.active)
            run(l, r);
    }
    if (route == Route::Master)
    {
        // DRIVE acts only where the filter is ACTIVE: the master passes at unity with ACTIVE off and while a track
        // point is used or crossfades. OVER watches the master with ACTIVE off, and while a track point crossfades
        // without having metered this block (a MASTER crossfade drives and meters at the point above).
        if (xfBlock_ ? cur_.route != Route::Master && ! overRan_ : ! cur_.active)
            meterOver(l, r);
    }
    if (dipBlock_)
    {
        const bool master = route == Route::Master && ((dipPaths_ >> kMasterPath) & 1u) != 0;
        const bool trackPath =
            route == Route::TrackPostFx && track >= 0 && ((dipPaths_ >> (track & (kTracks - 1))) & 1u) != 0;
        if (master || trackPath)
            applyDip(l, r);
    }
}

void AnalogFilterSlot::run(float* l, float* r) noexcept
{
    drive(l, r);
    meterOver(l, r);
    if (cur_.loop)
    {
        loop_.process(l, r);
        sent_ = true;
    }
}

void AnalogFilterSlot::crossfade(float* l, float* r) noexcept
{
    // The loop is live (both ports at this point): the send and the return run all along. Dry is the undriven signal
    // at the point (ACTIVE off's output) for an ACTIVE toggle, the driven one (ACTIVE on's level) for a prime after a
    // dip.
    std::memcpy(dry_.l, l, kBlockBytes);
    std::memcpy(dry_.r, r, kBlockBytes);
    drive(l, r);
    meterOver(l, r); // the filter input
    // For a prime after a dip, under a dip (every dip includes the current point) the whole output is blended with the
    // undriven signal at the point (settleCurve()): the dip comes after a track's FX, so FX after a PRE FX point would
    // otherwise see a step at a switch to or from the undriven signal there.
    const bool dipped = settleBlock_;
    if (xfDrivenDry_)
    {
        if (dipped)
        {
            std::memcpy(undriven_.l, dry_.l, kBlockBytes);
            std::memcpy(undriven_.r, dry_.r, kBlockBytes);
        }
        std::memcpy(dry_.l, l, kBlockBytes);
        std::memcpy(dry_.r, r, kBlockBytes);
    }
    loop_.process(l, r); // send ← driven signal, l / r ← the return (inverted when invertReturn)
    if (! sendFull_)
        loop_.scaleSend(sendGain_);
    sent_ = true;
    if (wetZero_)
    {
        std::memcpy(l, dry_.l, kBlockBytes);
        std::memcpy(r, dry_.r, kBlockBytes);
    }
    else if (! wetFull_)
    {
        for (int i = 0; i < kBlockFrames; ++i)
        {
            const float a = mixGain_[i];
            l[i] = dry_.l[i] * (1.0f - a) + l[i] * a;
            r[i] = dry_.r[i] * (1.0f - a) + r[i] * a;
        }
    }
    if (dipped)
    {
        for (int i = 0; i < kBlockFrames; ++i)
        {
            const float w = settleGain_[i];
            l[i] = undriven_.l[i] * (1.0f - w) + l[i] * w;
            r[i] = undriven_.r[i] * (1.0f - w) + r[i] * w;
        }
    }
}

void AnalogFilterSlot::settleCurve() noexcept
{
    // The output's weight w against the undriven signal ends at the switch (dip gain 0) on what the point carries on
    // the other side of it: ACTIVE's driven signal (w = 1: the loop ports going or coming back at an ACTIVE point,
    // ACTIVE off and on again) or the undriven one (w = 0: the point was elsewhere or undriven before, or will be
    // after, or ACTIVE goes off). Up from the switch, w rises from that end to 1 with the dip's gain. Down, w moves
    // from where it is to its end in step with the gain, so a later change during the dip bends w rather than
    // stepping it.
    settleBlock_ = xfBlock_ && xfDrivenDry_ && dipBlock_;
    if (! settleBlock_)
    {
        settleW_ = settleG_ = 1.0f;
        return;
    }
    const bool down = phase_ == Dip::Down;
    const bool driven = down ? target_.active && target_.samePoint(cur_) : xfFromDriven_;
    const float end = driven ? 1.0f : 0.0f;
    const float scale = ! down ? 1.0f - end : (settleG_ > 0.0f ? (settleW_ - end) / settleG_ : 0.0f);
    for (int i = 0; i < kBlockFrames; ++i)
        settleGain_[i] = end + scale * dipGain_[i];
    settleG_ = dipGain_[kBlockFrames - 1];
    settleW_ = settleGain_[kBlockFrames - 1];
}

void AnalogFilterSlot::fillDriveGain() noexcept
{
    driveRan_ = true;
    for (int i = 0; i < kBlockFrames; ++i)
    {
        if (driveLeft_ > 0)
        {
            driveCur_ += driveStep_;
            if (--driveLeft_ == 0)
                driveCur_ = driveTarget_;
        }
        driveGain_[i] = driveCur_;
    }
}

void AnalogFilterSlot::meterOver(const float* l, const float* r) noexcept
{
    // OVER (AFS-011): peak of the drive output (the filter input; with ACTIVE off the undriven master), held 0.5 s.
    overRan_ = true;
    const float peak = std::max(dsp::peakAbs(l, kBlockFrames), dsp::peakAbs(r, kBlockFrames));
    if (peak >= overPeak_ || overHold_ <= 0)
    {
        overPeak_ = peak;
        overHold_ = overHoldSamples_;
    }
    else
        overHold_ -= kBlockFrames;
}

void AnalogFilterSlot::drive(float* l, float* r) noexcept
{
    driveRan_ = true;
    if (driveLeft_ > 0)
    {
        fillDriveGain();
        dsp::vec::mulv(l, driveGain_, kBlockFrames);
        dsp::vec::mulv(r, driveGain_, kBlockFrames);
    }
    else if (driveCur_ != 1.0f)
    {
        dsp::vec::mul(l, driveCur_, kBlockFrames);
        dsp::vec::mul(r, driveCur_, kBlockFrames);
    }
}

void AnalogFilterSlot::applyDip(float* l, float* r) const noexcept
{
    dsp::vec::mulv(l, dipGain_, kBlockFrames);
    dsp::vec::mulv(r, dipGain_, kBlockFrames);
}

void AnalogFilterSlot::routeOutputs(BlockBuffers& b) const noexcept
{
    constexpr int fsPort = static_cast<int>(OutPort::FilterSend);
    if (sent_)
    {
        b.port[2 * fsPort] = loop_.sendL();
        b.port[2 * fsPort + 1] = loop_.sendR();
    }
}

void AnalogFilterSlot::endBlock() noexcept
{
    if (! visited_ || ! cur_.active)
    {
        // The point was not processed (a silent or muted track, ACTIVE off): the drive ramp (unless a crossfade ran it)
        // and the OVER hold keep time.
        if (driveLeft_ > 0 && ! driveRan_)
        {
            const int n = std::min(driveLeft_, kBlockFrames);
            driveCur_ += driveStep_ * static_cast<float>(n);
            driveLeft_ -= n;
            if (driveLeft_ == 0)
                driveCur_ = driveTarget_;
        }
        if (! overRan_)
        {
            overHold_ -= kBlockFrames;
            if (overHold_ <= 0)
                overPeak_ = 0.0f;
        }
    }
    loop_.advance(); // once per block: a measurement keeps time / captures / analyses (no-op otherwise)
    overLevel_.store(overPeak_, std::memory_order_relaxed);
    visited_ = sent_ = driveRan_ = overRan_ = false;
}
void AnalogFilterSlot::exchangeTracks(int a, int b) noexcept
{
    if (a < 0 || a >= kTracks || b < 0 || b >= kTracks || a == b)
        return;
    for (auto* t : {&config_.track, &cur_.track, &target_.track})
        if (*t >= 0)
            *t = static_cast<std::int8_t>(exchangedTrack(*t, a, b));
    dipPaths_ = exchangeBits(dipPaths_, a, b);
}

} // namespace engine::afs
