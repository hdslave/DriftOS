#include "engine/taps/SamplingStage.h"

#include "dsp/BlockOps.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "engine/taps/Threshold.h"
#include "model/MusicTime.h"

#include <algorithm>

namespace engine::taps
{
namespace
{
constexpr auto rx = std::memory_order_relaxed;
constexpr double kFallbackBpm = 120.0;
constexpr double kMsPerSecond = 1000.0;
} // namespace

void SamplingStage::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    live_.prepare(sampleRate_);
    state_ = RecState::Idle;
    start_ = end_ = cap_ = -1;
    stopRequested_ = false;
}

void SamplingStage::setSource(int code) noexcept
{
    sentSource_ = static_cast<Source>(model::input::clampCode(code));
    takeSentSource();
}

// Lock SOURCE as soon as RETRO is armed. Forward recording can still change it up to the boundary.
void SamplingStage::takeSentSource() noexcept
{
    const bool retroArmed = live_.state() == LiveState::Armed && live_.retro();
    if (! busy() && live_.state() != LiveState::Recording && ! live_.capturingOverdub() && ! retroArmed)
        source_ = sentSource_;
}

// Select the tap and mark the first valid history frame together, before computing any latency. Several source
// messages drained before the same block are one transition. Nothing has been recorded between them.
void SamplingStage::selectRingSource() noexcept
{
    takeSentSource();
    if (hub_ != nullptr && ringSource_ != source_)
    {
        ringSource_ = source_;
        hub_->status.changeSource(hub_->ring.head());
    }
}

void SamplingStage::install(CaptureHub* hub) noexcept
{
    if (hub == hub_)
        return;
    // A meter-only hub has no take to cancel. As with the first install, its upgrade can arrive with REC.
    const bool replaced = hub_ != nullptr && hub_->ring.capacity() > 0;
    hub_ = hub;
    inputValidFrom_ = 0;
    if (replaced || hub == nullptr)
    {
        state_ = busy() ? RecState::Cancelled : state_;
        start_ = end_ = cap_ = -1;
        stopRequested_ = false;
        live_.reset();
    }
    statusDirty_ = true;
}

void SamplingStage::newProject() noexcept
{
    if (hub_ == nullptr)
        return;
    // Keep the allocated ring. No take, preview or edit margin may read across this block.
    const auto head = hub_->ring.head();
    inputValidFrom_ = head + latencyFor(kSourceLineIn);
    hub_->status.changeSource(head);
    state_ = RecState::Idle;
    start_ = end_ = cap_ = -1;
    stopRequested_ = false;
    statusDirty_ = true;
    live_.reset();
}

void SamplingStage::rec(bool on, int scene, int track) noexcept
{
    if (on)
    {
        if (busy() || live_.capturingOverdub())
            return; // (without a hub the take waits in standby: the services post the hub first, same drain)
        ++seq_;
        takeSentSource();
        takeSource_ = source_;
        takeThreshold_ = threshold_;
        takeBars_ = lengthBars_;
        takeBeats_ = kQuantizeBeats[static_cast<std::size_t>(quantize_)];
        takeScene_ = scene & (kScenes - 1);
        takeTrack_ = track & (kTracks - 1);
        start_ = end_ = cap_ = -1;
        stopRequested_ = false;
        state_ = RecState::Standby;
        statusDirty_ = true;
        return;
    }
    if (state_ == RecState::Standby)
    {
        state_ = RecState::Cancelled;
        statusDirty_ = true;
    }
    else if (state_ == RecState::Recording)
        stopRequested_ = true;
}

void SamplingStage::overdub(bool on, int scene, int track) noexcept
{
    if (! on || (! busy() && ! isResample(source_)))
        live_.setOverdub(on, scene, track);
}

void SamplingStage::drop(int scene, int track) noexcept
{
    if (! busy() || (scene & (kScenes - 1)) != takeScene_ || (track & (kTracks - 1)) != takeTrack_)
        return; // a take that already ended (Done) is kept: the drop came too late
    state_ = RecState::Cancelled;
    stopRequested_ = false;
    statusDirty_ = true;
}

void SamplingStage::publishTake() noexcept
{
    if (hub_ == nullptr)
        return;
    auto& s = hub_->status;
    s.takeStart.store(start_, rx);
    s.takeEnd.store(end_, rx);
    s.takeChannels.store(isMonoSource(takeSource_) ? 1 : 2, rx);
    s.takeTrack.store(takeTrack_, rx);
    s.takeScene.store(takeScene_, rx);
    s.takeBars.store(takeBars_, rx);
    s.takeQuantize.store(takeBeats_, rx);
    s.takeSeq.store(seq_, rx);
    s.state.store(static_cast<std::int32_t>(state_), std::memory_order_release);
    statusDirty_ = false;
}

void SamplingStage::input(BlockBuffers& b) noexcept
{
    input_.process(b);
    // The monitored input (INPUT MONITOR and BPM detection): the SOURCE's channels, the unit's LINE IN
    // while it resamples. A mono SOURCE is heard on both sides; a missing channel = no input.
    const auto c = model::input::decode(isResample(source_) ? kSourceLineIn : source_);
    monitorL_ = c.left;
    monitorR_ = c.right;
    b.inputL = b.inputs[static_cast<std::size_t>(c.left)];
    b.inputR = b.inputs[static_cast<std::size_t>(c.right)];
    if (b.inputL == nullptr || b.inputR == nullptr)
        b.inputL = b.inputR = nullptr;
}

void SamplingStage::schedule(const BlockContext& ctx, const BlockBuffers::Timing& timing,
                             const seq::ScenePatternSwitcher& switcher, notes::NoteRouter* router) noexcept
{
    if (hub_ == nullptr || hub_->ring.capacity() == 0)
        return;
    if (live_.capturingOverdub() && (timing.scene != live_.scene() || timing.sceneChanged))
        live_.setOverdub(false, live_.scene(), live_.take().track);
    const auto unit = switcher.unit();
    const int steps = switcher.currentLength();
    const auto head = hub_->ring.head();
    selectRingSource();
    const int latency = latencyFor(ringSource_);
    const int frame = boundaryFrame(ctx, timing, unit, steps);
    const double boundary = unit == seq::SwitchUnit::Off && ! timing.boundary.has && frame >= 0
                                ? -1.0 : nextBoundaryPpq(ctx, timing, unit, steps);
    // The tempo a take starting at this block's switch, or at the queued one, lasts its bars at (0 = the block's).
    const double here = timing.boundary.has ? timing.boundary.barBpm : 0.0;
    const bool atQueued = ! timing.boundary.has && boundary >= timing.nextSwitchPpq - 1e-9;
    const auto validFrom = std::max(hub_->ring.oldest(), hub_->status.sourceStart.load(rx));
    const auto rolling = live_.rollingRetro(ctx, head, validFrom);
    live_.schedule(ctx, frame, head, latency, router, &hub_->status, boundary, here, rolling);
    live_.publishNext(ctx, boundary, head, latency, &hub_->status, frame,
                      timing.boundary.has ? here : (atQueued ? timing.nextSwitchBarBpm : 0.0), rolling);
    // REC QUANTIZE: the take's boundary in this block (capture() starts it there) and the countdown for the UI.
    gridFrame_ = -1;
    if (state_ == RecState::Standby && takeBeats_ > 0)
    {
        double left = -1.0;
        gridFrame_ = gridFrame(ctx, timing, static_cast<double>(takeBeats_), switcher.currentLength(), left);
        hub_->status.startInBeats.store(static_cast<float>(left), rx);
    }
}

void SamplingStage::capture(const BlockContext& ctx, const BlockBuffers& b, const float* tapL, const float* tapR,
                            int startFrame) noexcept
{
    selectRingSource(); // also handles capture without schedule (standalone SAMPLING/EDIT)
    if (hub_ == nullptr)
        return;
    auto& status = hub_->status;
    const auto publishMeter = [&] {
        const bool resampling = isResample(ringSource_);
        float peakL = input_.peak(monitorL_), peakR = input_.peak(monitorR_);
        bool clipped = input_.clipped(monitorL_) || input_.clipped(monitorR_);
        if (resampling)
        {
            peakL = tapL != nullptr ? dsp::peakAbs(tapL, kBlockFrames) : 0.0f;
            peakR = tapR != nullptr && tapL != nullptr ? dsp::peakAbs(tapR, kBlockFrames) : peakL;
            clipped = std::max(peakL, peakR) > 1.0f;
        }
        status.addPeaks(peakL, peakR);
        if (clipped)
            status.clips.store(status.clips.load(rx) + 1, rx);
        status.blocks.store(status.blocks.load(rx) + 1, std::memory_order_release);
    };
    auto& ring = hub_->ring;
    if (ring.capacity() == 0)
    {
        publishMeter();
        return;
    }
    const float* l = zeros_.data();
    const float* r = zeros_.data();
    if (isResample(ringSource_))
    {
        if (tapL != nullptr)
        {
            l = tapL;
            r = tapR != nullptr ? tapR : tapL;
        }
    }
    else
    {
        // The SOURCE's channels (both the same for a mono one); a missing channel records silence.
        const auto c = model::input::decode(ringSource_);
        const float* inL = b.inputs[static_cast<std::size_t>(c.left)];
        const float* inR = b.inputs[static_cast<std::size_t>(c.right)];
        if (inL != nullptr && inR != nullptr)
        {
            l = inL;
            r = inR;
        }
    }
    const std::int64_t head = ring.head(); // ring index of this block's frame 0
    // The first input arriving after a project switch can still belong to the previous project.
    // RESAMPLE has no input delay. Preserve the valid suffix of a partial block.
    std::array<float, kBlockFrames> cleanL, cleanR;
    if (head < inputValidFrom_ && ! isResample(ringSource_))
    {
        const auto skip = static_cast<std::size_t>(std::min<std::int64_t>(inputValidFrom_ - head, kBlockFrames));
        std::fill_n(cleanL.data(), skip, 0.0f);
        std::fill_n(cleanR.data(), skip, 0.0f);
        std::copy_n(l + skip, kBlockFrames - skip, cleanL.data() + skip);
        std::copy_n(r + skip, kBlockFrames - skip, cleanR.data() + skip);
        l = cleanL.data();
        r = cleanR.data();
    }
    ring.write(l, r, kBlockFrames);
    const std::int64_t after = head + kBlockFrames;
    // A followed clock's without its steer; from a switch in this block that sets a tempo, that one.
    const double bars = b.timing.boundary.has && b.timing.boundary.barBpm > 0.0 ? b.timing.boundary.barBpm
                                                                                : ctx.barTempo();
    const double bpm = bars > 0.0 ? bars : kFallbackBpm;

    if (state_ == RecState::Standby)
    {
        std::int64_t start = -1;
        if (takeBeats_ > 0)
        {
            if (gridFrame_ >= 0)
                start = head + gridFrame_ + latencyFor(takeSource_);
        }
        else if (takeThreshold_ == kThresholdOff)
            start = head;
        else if (takeThreshold_ == kThresholdPlay)
        {
            if (ctx.startedThisBlock && ctx.playing)
                start = head + startFrame + latencyFor(takeSource_);
        }
        else if (const int f = firstAbove(l, r, kBlockFrames, thresholdGain(takeThreshold_)); f >= 0)
        {
            const auto pre = static_cast<std::int64_t>(preRollMs_ * sampleRate_ / kMsPerSecond + 0.5);
            start = head + f - pre;
            const auto oldest = std::max(ring.oldest(), hub_->status.sourceStart.load(rx));
            start = start < oldest ? oldest : start;
        }
        if (start >= 0)
        {
            start_ = start;
            state_ = RecState::Recording;
            const auto maxEnd = start_ + static_cast<std::int64_t>(kMaxTakeSeconds * sampleRate_);
            if (takeBars_ > 0)
            {
                const double beats = takeBars_ * model::musictime::kQuartersPerBar;
                end_ = start_ + beatsToFrames(beats, bpm, sampleRate_);
                end_ = end_ < maxEnd ? end_ : maxEnd;
                cap_ = end_;
            }
            else
                cap_ = start_ + static_cast<std::int64_t>(kOffSeconds * sampleRate_);
            hub_->status.takeBpm.store(static_cast<float>(bpm), rx);
            statusDirty_ = true;
        }
    }
    if (state_ == RecState::Recording)
    {
        if (stopRequested_)
        {
            const bool synced = takeThreshold_ == kThresholdPlay || takeBeats_ > 0; // a synced start's latency
            const std::int64_t now = head + (synced ? latencyFor(takeSource_) : 0);
            const std::int64_t end = now > start_ ? now : start_ + 1;
            end_ = end_ >= 0 && end_ < end ? end_ : end;
            stopRequested_ = false;
            statusDirty_ = true;
        }
        if (end_ < 0 && cap_ >= 0 && after >= cap_) // REC LENGTH OFF ran to its limit
        {
            end_ = cap_;
            statusDirty_ = true;
        }
        if (end_ >= 0 && after >= end_)
        {
            state_ = RecState::Done;
            statusDirty_ = true;
        }
    }
    if (statusDirty_)
        publishTake();
    const int channels = isMonoSource(ringSource_) ? 1 : 2;
    live_.afterWrite(after, channels, &hub_->status);
    takeSentSource(); // a deferred change must be available even if the next drain immediately arms RETRO

    status.latency.store(latencyFor(ringSource_), rx);
    status.ringChannels.store(channels, rx);
    publishMeter();
}
} // namespace engine::taps
