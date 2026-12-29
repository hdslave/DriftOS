#include "engine/afs/AnalogFilterSlot.h"

#include "dsp/BlockOps.h"
#include "dsp/Vec.h"
#include "engine/ExchangeBits.h"
#include "engine/Topology.h"

#include <algorithm>
#include <bit>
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
    const bool measuring = pinging() && ! quiet_; // a MEASURE in progress fails; otherwise the readout clears
    if (pinging())
        failPing();
    if (! measuring)
        latency_.store(0, std::memory_order_release);
}

void ExternalLoop::startPing(bool quiet) noexcept
{
    ping_ = Ping::Flush;
    flushed_ = 0;
    captured_ = 0;
    clickSent_ = false;
    quiet_ = quiet;
}

void ExternalLoop::failPing() noexcept
{
    ping_ = Ping::Idle;
    if (quiet_)
    {
        quiet_ = false;
        return;
    }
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
    if (quiet_)
    {
        quiet_ = false;
        return;
    }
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
    dipCount_.fill(kDipSamples);
    for (auto& gain : dipGain_)
        std::fill(std::begin(gain), std::end(gain), 1.0f);
}

void AnalogFilterSlot::prepare(double sampleRate) noexcept
{
    const double fs = sampleRate > 0.0 ? sampleRate : 44100.0;
    loop_.prepare();
    calibrateWait_ = kCalibrateDelayBlocks;
    calibrateTries_ = 0;
    overHoldSamples_ = static_cast<int>(0.5 * fs + 0.5);
    fxDrive_ = fxActive_ = -1;
    cur_ = target_ = wanted(); // no dip across a prepare
    phase_ = Dip::None;
    dipCount_.fill(kDipSamples);
    dipPaths_ = 0;
    dipBlock_ = false;
    driveCur_ = driveTarget_ = driveGain(drive_);
    driveLeft_ = 0;
    overPeak_ = 0.0f;
    overHold_ = 0;
    overLevel_.store(0.0f, std::memory_order_relaxed);
    sent_ = visited_ = driveRan_ = overRan_ = false;
    cancelCrossfade();
    xfBlock_ = false;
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
    if (loop_.quietPinging())
        loop_.failPing(); // MEASURE takes over (and reports)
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
        if (! w.active && ! sounds())
        {
            cur_ = w; // nothing sounds through the slot before or after (the master stays at unity)
            return;
        }
        phase_ = Dip::Down; // a running crossfade goes on under the dip; switchPoint() ends it
        dipPaths_ = 0;
        break;
    case Dip::Down: break;
    case Dip::Up:
        if (! w.active && ! sounds())
        {
            cur_ = w; // as outside a dip: nothing sounds through the slot before or after (the up ramp goes on)
            return;
        }
        phase_ = Dip::Down; // the paths dipped so far turn down from the gain they reached
        break;
    }
    // Only where the slot's sound changes: the current point if it sounds there (before the switch, or after it while
    // the dip rises), the new one if it will. A path that joins ramps down from its full level; the switch waits for it.
    const std::uint32_t join = (sounds() ? pathBit(cur_) : 0u) | (w.active ? pathBit(w) : 0u);
    for (std::uint32_t m = join & ~dipPaths_; m != 0; m &= m - 1)
        dipCount_[static_cast<std::size_t>(std::countr_zero(m))] = kDipSamples;
    dipPaths_ |= join;
}

bool AnalogFilterSlot::dipSilent() const noexcept
{
    for (std::uint32_t m = dipPaths_; m != 0; m &= m - 1)
        if (dipCount_[static_cast<std::size_t>(std::countr_zero(m))] > 0)
            return false;
    return true;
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
    xfDrivenDry_ = false;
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
        calibrateWait_ = kCalibrateDelayBlocks; // a new connection: calibrate again once it settles
        calibrateTries_ = 0;
        sendPort_ = sendPort;
        returnPort_ = ret;
        loopSeen_.store(sendPort && ret, std::memory_order_relaxed);
        request(); // the loop may come or go, with the dip
    }

    // AFS-006: the switch at the block boundary where every dipped path reached 0, then this block's gain curves.
    if (phase_ == Dip::Down && dipSilent())
    {
        switchPoint();
        phase_ = Dip::Up;
    }
    dipBlock_ = phase_ != Dip::None;
    if (dipBlock_)
    {
        const bool up = phase_ == Dip::Up;
        bool full = true;
        for (std::uint32_t m = dipPaths_; m != 0; m &= m - 1)
        {
            const auto p = static_cast<std::size_t>(std::countr_zero(m));
            int count = dipCount_[p];
            for (int i = 0; i < kBlockFrames; ++i)
            {
                count = up ? std::min(count + 1, kDipSamples) : std::max(count - 1, 0);
                dipGain_[p][i] = static_cast<float>(count) * (1.0f / kDipSamples);
            }
            dipCount_[p] = count;
            full = full && count == kDipSamples;
        }
        if (up && full)
            phase_ = Dip::None; // this block's curves still apply to dipPaths_
    }
    else
        dipPaths_ = 0;
    crossfadeCurves(); // the primed crossfade's ramps of this block (or its end)
    calibrate();
}

// The quiet calibration of the unit's internal loop when no lag is configured. Until MEASURE is pressed the lag is
// unknown, and then ACTIVE switches with a dip and the looped master is heard later than the MIDI out and a followed
// clock say (Engine::nextSyncLead). While ACTIVE is off the loop is unused and MAIN does not pass it
// (Imx6AnalogLoop: the filter board's output goes to the return only), so the slot measures it as MEASURE does, with
// a click on FILTER SEND and nothing else there. Its result is lastGoodLatency only: the primed crossfade and the
// lead use it; MEASURE's readout, count and AUDIO IN's round trip stay MEASURE's. The first try comes once the ports
// have been there kCalibrateDelayBlocks, a failed one is tried again after kCalibrateRetryBlocks, kCalibrateTries per
// connection; ACTIVE on, a dip or a crossfade cancels a try.
void AnalogFilterSlot::calibrate() noexcept
{
    const bool idle = useMeasuredLatency_ && loopLatencyFrames_ == 0 && sendPort_ && returnPort_ && ! cur_.active &&
                      ! target_.active && phase_ == Dip::None && xf_ == Xfade::None;
    if (! idle)
    {
        if (loop_.quietPinging())
            loop_.failPing();
        return;
    }
    if (loop_.lastGoodLatency() > 0 && ! loop_.pinging())
        return;
    if (! loop_.pinging())
    {
        if (calibrateWait_ > 0)
        {
            --calibrateWait_;
            return;
        }
        if (calibrateTries_ >= kCalibrateTries)
            return;
        ++calibrateTries_;
        calibrateWait_ = kCalibrateRetryBlocks;
        loop_.startPing(true);
    }
    calibrateIn_.clear(); // the program stays off the send: only the click goes out
    loop_.process(calibrateIn_.l, calibrateIn_.r);
    sent_ = true;
}

bool AnalogFilterSlot::calibrationDue() const noexcept
{
    return useMeasuredLatency_ && loopLatencyFrames_ == 0 && sendPort_ && returnPort_ &&
           loop_.lastGoodLatency() <= 0 && calibrateTries_ < kCalibrateTries;
}

bool AnalogFilterSlot::loopInUse() const noexcept
{
    return cur_.active || target_.active || phase_ != Dip::None || xf_ != Xfade::None || loop_.pinging() ||
           calibrationDue();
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
    for (std::uint32_t m = need; m != 0; m &= m - 1)
    {
        const auto t = static_cast<std::size_t>(std::countr_zero(m));
        auto& hook = hooks_[t];
        hook.mixer = &mixer;
        hook.inner = h.insert[t];
        h.insert[t] = &hook;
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

void AnalogFilterSlot::processAt(Route route, int track, float* l, float* r, const float* masterPeaks) noexcept
{
    const bool point = route == cur_.route && (route == Route::Master || track == cur_.track);
    const int path = route == Route::Master ? kMasterPath : track & (kTracks - 1);
    const bool dipped = dipBlock_ && (route == Route::Master || track >= 0) && ((dipPaths_ >> path) & 1u) != 0;
    if (point)
    {
        visited_ = true;
        // The dip comes after a track's FX: under it a PRE FX point's output moves from its input to what the slot makes
        // of it with the path's gain, so the FX after the point see no step at the switch.
        const bool blend = dipped && route == Route::TrackPreFx && (xfBlock_ || cur_.active);
        if (blend)
        {
            std::memcpy(pointIn_.l, l, kBlockBytes);
            std::memcpy(pointIn_.r, r, kBlockBytes);
        }
        if (xfBlock_)
            crossfade(l, r);
        else if (cur_.active)
            run(l, r);
        if (blend)
        {
            const float* g = dipGain_[static_cast<std::size_t>(path)];
            for (int i = 0; i < kBlockFrames; ++i)
            {
                l[i] = pointIn_.l[i] * (1.0f - g[i]) + l[i] * g[i];
                r[i] = pointIn_.r[i] * (1.0f - g[i]) + r[i] * g[i];
            }
        }
    }
    if (route == Route::Master)
    {
        // DRIVE acts only where the filter is ACTIVE: the master passes at unity with ACTIVE off and while a track
        // point is used or crossfades. OVER watches the master with ACTIVE off, and while a track point crossfades
        // without having metered this block (a MASTER crossfade drives and meters at the point above).
        if (xfBlock_ ? cur_.route != Route::Master && ! overRan_ : ! cur_.active)
        {
            if (masterPeaks != nullptr)
                holdOver(std::max(masterPeaks[0], masterPeaks[1]));
            else
                meterOver(l, r);
        }
    }
    if (dipped && route != Route::TrackPreFx)
        applyDip(path, l, r); // the master, or a track after its FX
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
    if (xfDrivenDry_)
    {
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
    holdOver(std::max(dsp::peakAbs(l, kBlockFrames), dsp::peakAbs(r, kBlockFrames)));
}

void AnalogFilterSlot::holdOver(float peak) noexcept
{
    overRan_ = true;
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

void AnalogFilterSlot::applyDip(int path, float* l, float* r) const noexcept
{
    const float* g = dipGain_[static_cast<std::size_t>(path)];
    dsp::vec::mulv(l, g, kBlockFrames);
    dsp::vec::mulv(r, g, kBlockFrames);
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
    std::swap(dipCount_[static_cast<std::size_t>(a)], dipCount_[static_cast<std::size_t>(b)]);
    std::swap(dipGain_[a], dipGain_[b]);
}

} // namespace engine::afs
