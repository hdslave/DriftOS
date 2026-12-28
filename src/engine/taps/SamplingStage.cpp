#include "engine/taps/SamplingStage.h"

#include "engine/seq/Sequencer.h"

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
    tempo_.clear();
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& l = lanes_[static_cast<std::size_t>(t)];
        l.prepare(sampleRate_);
        l.bind(t, &liveSeq_, &tempo_);
    }
    state_ = RecState::Idle;
    start_ = end_ = cap_ = -1;
    stopRequested_ = false;
}

void SamplingStage::setSource(int code) noexcept
{
    sentSource_ = static_cast<Source>(model::input::clampSamplerCode(code));
    takeSentSource();
}

bool SamplingStage::ringLocked() const noexcept
{
    if (busy())
        return true;
    for (const auto& l : lanes_)
        if (l.inFlight())
            return true;
    return false;
}

bool SamplingStage::otherPairInFlight(int code, int except) const noexcept
{
    const int pair = model::input::pairOf(code);
    for (const auto& l : lanes_)
        if (l.track() != except && l.inFlight() && model::input::pairOf(l.takeInput()) != pair)
            return true;
    return false;
}

Source SamplingStage::ringFor(Source s) const noexcept
{
    return liveMode_ ? static_cast<Source>(model::input::pairOf(s)) : s;
}

// SOURCE is fixed while the ring's is (a take waits, records or overdubs, a live take is armed); in live mode a SOURCE
// of the ring's pair still moves the monitor (another track's input, LINE IN R beside LINE IN L).
void SamplingStage::takeSentSource() noexcept
{
    if (sentSource_ != source_ && (! ringLocked() || (liveMode_ && ! busy() && ringFor(sentSource_) == ringSource_)))
    {
        source_ = sentSource_;
        sourceTaken_ = true;
    }
}

// Select the tap and mark the first valid history frame together, before computing any latency. Several source
// messages drained before the same block are one transition. Nothing has been recorded between them. A SOURCE taken
// before a REC of the same drain moves the ring too; a take on its way keeps its ring through a LIVE mode change.
void SamplingStage::selectRingSource() noexcept
{
    takeSentSource();
    if (hub_ == nullptr)
        return;
    // Only a change needs permission from the lanes holding the current input.
    const auto want = ringFor(source_);
    if (want != ringSource_ && (sourceTaken_ || ! ringLocked()))
        switchRing(want);
    sourceTaken_ = false;
}

void SamplingStage::switchRing(Source want) noexcept
{
    if (ringSource_ == want)
        return;
    ringSource_ = want;
    if (hub_ != nullptr)
        hub_->status.changeSource(hub_->ring.head());
}

// The first take in flight sets the input: SOURCE (the monitor) and the ring take it now, before its boundary.
void SamplingStage::takeInputOf(const LiveSampler& l) noexcept
{
    sentSource_ = source_ = static_cast<Source>(model::input::clampSamplerCode(l.input()));
    switchRing(ringFor(source_));
}

void SamplingStage::setLiveMode(bool on) noexcept
{
    liveMode_ = on;
    for (auto& l : lanes_)
        l.setMode(on);
}

void SamplingStage::setLiveLength(int index) noexcept
{
    for (auto& l : lanes_)
        l.setLengthIndex(index);
}

void SamplingStage::setLiveLoopAfterRec(bool on) noexcept
{
    for (auto& l : lanes_)
        l.setLoopAfterRec(on);
}

void SamplingStage::setLiveRetro(bool on) noexcept
{
    for (auto& l : lanes_)
        l.setRetro(on);
}

void SamplingStage::setLiveInput(int track, int code) noexcept { lane(track).setInput(code); }

void SamplingStage::setLiveStart(int index) noexcept
{
    liveStart_ = static_cast<LiveStart>(std::clamp(index, 0, base::capture::kLiveLastStart));
}

void SamplingStage::liveArm(int scene, int track, std::uint32_t id, bool now) noexcept
{
    auto& l = lane(track);
    if (otherPairInFlight(l.input(), l.track()) || (busy() && ringFor(static_cast<Source>(l.input())) != ringSource_))
    {
        l.refuseArm(id);
        return;
    }
    const bool alone = ! ringLocked();
    l.arm(scene, track, id, now, liveStart_);
    if (alone && l.state() == LiveState::Armed)
        takeInputOf(l);
}

void SamplingStage::liveDisarm(int track, bool all) noexcept
{
    if (! all)
    {
        lane(track).disarm();
        return;
    }
    for (auto& l : lanes_)
        if (l.state() == LiveState::Armed || l.state() == LiveState::Recording)
            l.disarm();
}

void SamplingStage::liveNudge(int track, std::int32_t frames) noexcept { lane(track).setNudge(frames); }

void SamplingStage::stopLivePlayback(bool paused) noexcept
{
    for (auto& l : lanes_)
        l.stopPlayback(paused);
}

bool SamplingStage::liveLooping(int scene, int track) const noexcept
{
    const auto& l = lane(track);
    return l.scene() == scene && l.state() == LiveState::Looping;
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
        tempo_.clear();
        for (auto& l : lanes_)
            l.reset();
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
    for (auto& l : lanes_)
        l.reset();
}

void SamplingStage::rec(bool on, int scene, int track) noexcept
{
    if (on)
    {
        bool overdubbing = false;
        for (const auto& l : lanes_)
            overdubbing |= l.capturingOverdub();
        if (busy() || overdubbing)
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
    auto& l = lane(track);
    if (! on)
    {
        l.setOverdub(false, scene, track);
        return;
    }
    // Not of RESAMPLE or the take's own track (it would record the playing loop again), one at a time, and from the
    // ring's pair: the ring takes the track's input when nothing else is in flight.
    const auto input = static_cast<Source>(model::input::clampSamplerCode(l.input()));
    bool other = false;
    for (const auto& o : lanes_)
        other |= &o != &l && o.capturingOverdub();
    if (busy() || isResample(input) || model::input::trackOf(input) == l.track() || other ||
        otherPairInFlight(input, track))
        return;
    const bool alone = ! ringLocked();
    l.setOverdub(true, scene, track);
    if (alone && l.capturingOverdub())
        takeInputOf(l);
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
    s.takeSide.store(model::input::sideOf(takeSource_), rx);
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
    // while it resamples or records a track. A mono SOURCE is heard on both sides; a missing channel = no input.
    const auto c = model::input::decode(isInternal(source_) ? kSourceLineIn : source_);
    monitorL_ = c.left;
    monitorR_ = c.right;
    b.inputL = b.inputs[static_cast<std::size_t>(c.left)];
    b.inputR = b.inputs[static_cast<std::size_t>(c.right)];
    if (b.inputL == nullptr || b.inputR == nullptr)
        b.inputL = b.inputR = nullptr;
}

void SamplingStage::schedule(const BlockContext& ctx, const BlockBuffers::Timing& timing,
                             const seq::ScenePatternSwitcher& switcher, notes::NoteRouter* router,
                             const seq::Sequencer* sequencer) noexcept
{
    if (hub_ == nullptr || hub_->ring.capacity() == 0)
        return;
    const bool previewCycle = sequencer != nullptr && liveMode_ && lanes_.front().trackCycleMode();
    constexpr unsigned allTracks = (1u << kTracks) - 1;
    unsigned captureOnCycle = 0;
    for (auto& l : lanes_)
    {
        if (l.capturingOverdub() && (timing.scene != l.scene() || timing.sceneChanged))
            l.setOverdub(false, l.scene(), l.track());
        const auto state = l.state();
        const bool cycle = sequencer != nullptr && l.needsTrackCycleBoundary();
        if (state == LiveState::Armed && l.scene() != timing.scene && (cycle || l.armedStart() != LiveStart::Follow))
            l.disarm(); // A pending take belongs to the track in the scene where it was armed.
        else if (cycle && (state == LiveState::Armed || state == LiveState::LoopPending ||
                          (state == LiveState::Looping && ctx.startedThisBlock)))
            captureOnCycle |= 1u << l.track();
    }
    const unsigned cycleTracks = previewCycle ? allTracks : captureOnCycle;
    std::array<seq::Sequencer::CaptureCycle, kTracks> cycles;
    if (sequencer != nullptr && cycleTracks != 0)
        sequencer->captureCycles(ctx, timing, cycleTracks, cycles);
    const auto unit = switcher.unit();
    const int steps = switcher.currentLength();
    const auto head = hub_->ring.head();
    selectRingSource();
    const int latency = latencyFor(ringSource_);
    tempo_.remember(ctx, head, sampleRate_, static_cast<std::int64_t>(kMaxLiveSeconds * sampleRate_));
    const int frame = boundaryFrame(ctx, timing, unit, steps);
    const double boundary = unit == seq::SwitchUnit::Off && ! timing.boundary.has && frame >= 0
                                ? -1.0 : nextBoundaryPpq(ctx, timing, unit, steps);
    // A pad's arm while stopped: that track's take starts now (LiveSampler::arm), its length at this tempo.
    const bool now = frame < 0 && ! ctx.playing && ! timing.preCount;
    bool startedNow = false;
    bool sharedPreviewPublished = false;
    const auto previewStart = liveMode_ && ! lanes_.front().retro() ? liveStart_ : LiveStart::Follow;
    const LiveStartPoint pattern {frame, boundary};
    const auto preview = previewStart == LiveStart::Follow ? pattern : forwardLiveStart(ctx, timing, steps, previewStart);
    // The tempo a take starting at this block's switch, or at the queued one, lasts its bars at (0 = the block's).
    const double here = timing.boundary.has ? timing.boundary.barBpm : 0.0;
    const bool atQueued = ! timing.boundary.has && boundary >= timing.nextSwitchPpq - 1e-9;
    const auto validFrom = std::max(hub_->ring.oldest(), hub_->status.sourceStart.load(rx));
    // The grid, REC LENGTH and ring history are shared by all lanes.
    constexpr RetroBoundary noRetro {};
    const auto rolling = lanes_.front().rollingRetro(ctx, head, validFrom);
    const bool playing = ctx.playing && ! timing.preCount && ctx.ppqEnd > ctx.ppqStart;
    const double ppf = cycleTracks != 0 && playing
                           ? (ctx.ppqEnd - ctx.ppqStart) / (ctx.frames > 0 ? ctx.frames : kBlockFrames) : 0.0;
    for (auto& l : lanes_)
    {
        // TRACK CYCLE shows each track's next take even when no pad is armed.
        if (! previewCycle && ! l.needsSchedule())
            continue;
        const unsigned trackBit = 1u << l.track();
        const auto state = l.state();
        const bool armed = state == LiveState::Armed;
        const auto start = armed ? l.armedStart() : LiveStart::Follow;
        auto edge = pattern;
        double cycleBeats = 0.0;
        const bool onCycle = (captureOnCycle & trackBit) != 0;
        if ((cycleTracks & trackBit) != 0)
        {
            const auto& next = cycles[static_cast<std::size_t>(l.track())];
            cycleBeats = next.beats;
            const int cycleFrame = playing && next.nextPpq < ctx.ppqEnd - 1e-9
                                       ? std::max<int>(ctx.startFrame, seq::frameAt(next.nextPpq, ctx.ppqStart, ppf)) : -1;
            const LiveStartPoint cycle {cycleFrame, next.nextPpq};
            if (onCycle)
                edge = cycle;
            if (previewCycle && ! armed)
            {
                const auto nextEdge = previewStart == LiveStart::Follow ? cycle : preview;
                l.publishNext(ctx, nextEdge.ppq, head, latency, &hub_->status, nextEdge.frame, here, noRetro, cycleBeats);
            }
        }
        if (start != LiveStart::Follow)
            edge = start == previewStart ? preview : forwardLiveStart(ctx, timing, steps, start);
        else if (now && ! onCycle && ! l.retro() && l.startsNow())
        {
            edge = {0, -1.0};
            startedNow = true;
        }
        const auto& retro = onCycle ? noRetro : rolling;
        l.schedule(ctx, edge.frame, head, latency, router, &hub_->status, edge.ppq, here, retro, cycleBeats);
        if (armed)
        {
            const double nextTempo = atQueued && start == LiveStart::Follow && ! onCycle ? timing.nextSwitchBarBpm : here;
            l.publishNext(ctx, edge.ppq, head, latency, &hub_->status, edge.frame, nextTempo, retro, cycleBeats, true);
            if (! sharedPreviewPublished && start == previewStart && start != LiveStart::Follow && ! l.trackCycleMode())
            {
                // An armed lane and the shared preview can describe the same forward window.
                auto& status = hub_->status;
                const auto& next = status.lane(l.track()).next;
                status.liveNextAt.store(next.at.load(rx), rx);
                status.liveNextLength.store(next.length.load(rx), rx);
                status.liveNextCompleted.store(next.completed.load(rx), rx);
                status.liveNextBars.store(next.bars.load(rx), rx);
                sharedPreviewPublished = true;
            }
        }
    }
    if (! sharedPreviewPublished && ! lanes_.front().trackCycleMode())
    {
        const double nextTempo = atQueued && previewStart == LiveStart::Follow ? timing.nextSwitchBarBpm : here;
        lanes_.front().publishNext(ctx, startedNow ? -1.0 : preview.ppq, head, latency, &hub_->status,
                                  startedNow ? 0 : preview.frame, nextTempo, rolling);
    }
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
                            int startFrame, std::uint16_t tracks) noexcept
{
    selectRingSource(); // also handles capture without schedule (standalone SAMPLING/EDIT)
    if (hub_ == nullptr)
        return;
    const bool internal = isInternal(ringSource_);
    if (const int t = model::input::trackOf(ringSource_); t >= 0)
    {
        // The track in the master tap's place. One that gave nothing this block still holds an older one.
        const auto& track = b.track[static_cast<std::size_t>(t)];
        const bool plays = ((tracks >> t) & 1u) != 0;
        tapL = plays ? track.l : nullptr;
        tapR = plays ? track.r : nullptr;
    }
    auto& status = hub_->status;
    const auto publishMeter = [&] {
        float peakL = input_.peak(monitorL_), peakR = input_.peak(monitorR_);
        bool clipped = input_.clipped(monitorL_) || input_.clipped(monitorR_);
        if (internal)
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
    if (internal)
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
    // RESAMPLE and a track have no input delay. Preserve the valid suffix of a partial block.
    std::array<float, kBlockFrames> cleanL, cleanR;
    if (head < inputValidFrom_ && ! internal)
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
        // A mono SOURCE's channel of the ring (0 L, 1 R; −1 stereo): the threshold listens to it alone.
        const int mono = isMonoSource(takeSource_) ? model::input::sideOf(takeSource_) : -1;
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
        else if (const int f = firstAbove(mono == 1 ? r : l, mono == 0 ? l : r, kBlockFrames,
                                          thresholdGain(takeThreshold_));
                 f >= 0)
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
    for (auto& lane : lanes_)
        lane.afterWrite(after, &hub_->status);
    takeSentSource(); // a deferred change must be available even if the next drain immediately arms RETRO

    status.latency.store(latencyFor(ringSource_), rx);
    status.ringChannels.store(channels, rx);
    publishMeter();
}
} // namespace engine::taps
