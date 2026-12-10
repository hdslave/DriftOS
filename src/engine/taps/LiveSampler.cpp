#include "engine/taps/LiveSampler.h"

#include "engine/notes/NoteRouter.h"
#include "engine/voice/PlaybackParams.h"
#include "model/MusicTime.h"

namespace engine::taps
{
using base::capture::OverdubState;
namespace mt = model::musictime;
namespace
{
constexpr double kEps = 1e-9;
constexpr double kSecondsPerMinute = 60.0;
constexpr double kFallbackBpm = 120.0; // a context without a tempo (tests)
constexpr std::uint32_t kSeqMask = 0xFFFFFFu; // a take's seq travels as a float-exact 24-bit value

double ceilTo(double x, double unit) noexcept // smallest multiple of unit ≥ x (x ≥ −unit)
{
    const double q = x / unit;
    auto i = static_cast<std::int64_t>(q);
    if (static_cast<double>(i) < q - kEps)
        ++i;
    return static_cast<double>(i) * unit;
}

int frameIn(const BlockContext& ctx, double at) noexcept // the block frame of PPQ `at`, −1 = not in this block
{
    const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
    if (at >= p1)
        return -1;
    const double ppf = (p1 - p0) / static_cast<double>(ctx.frames > 0 ? ctx.frames : kBlockFrames);
    const double f = (at - p0) / ppf + 1e-6;
    const int frame = f <= 0.0 ? 0 : static_cast<int>(f);
    return frame < kBlockFrames ? frame : -1;
}

double passQuarters(int patternSteps) noexcept
{
    return static_cast<double>(patternSteps > 0 ? patternSteps : seq::kDefaultLength) * seq::kQuartersPerStep;
}

// PATTERN QUANTIZE's first boundary of the pass that started at ps (OFF: p0 itself) that belongs to the block at p0.
// A moving block (ppf > 0, quarters per frame) owns a boundary by the engine's rule (model/MusicTime.h inBlock):
// rounded up to a frame, so one less than a frame before p0 is its frame 0, where the sequencer plays that step.
// A still transport (ppf = 0): the first boundary at or after p0.
double quantizedPpq(double p0, double ps, seq::SwitchUnit unit, int patternSteps, double ppf) noexcept
{
    const double pass = passQuarters(patternSteps);
    // The pre-roll of a pre-count start (p0 < 0 < p1): the boundary is the pass start.
    const double rel = p0 - ps < 0.0 ? 0.0 : p0 - ps;
    const auto owned = [&](double b) { return ppf <= 0.0 || (ps + b - p0) / ppf - mt::kFrameEpsilon > -1.0; };
    double b = rel;
    if (unit == seq::SwitchUnit::Pattern)
        b = (ppf > 0.0 ? owned(0.0) : rel <= kEps) ? 0.0 : pass;
    else if (unit != seq::SwitchUnit::Off)
    {
        const double u = seq::unitQuarters(unit, pass);
        b = ceilTo(ppf > 0.0 ? rel - ppf : rel, u); // from a frame back: at most one unit early
        if (! owned(b))
            b += u;
        b = b < pass ? b : pass;
    }
    return ps + b;
}
} // namespace

int boundaryFrame(const BlockContext& ctx, const BlockBuffers::Timing& timing, seq::SwitchUnit unit,
                  int patternSteps) noexcept
{
    if (! ctx.playing || timing.preCount)
        return -1;
    if (timing.boundary.has) // a queued scene / pattern switch lands in this block: its frame is the boundary
        return timing.boundary.frame;
    const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
    if (! (p1 > p0))
        return -1;
    // The frame the sequencer plays the boundary on (mt::frameOf: rounded up), so the take starts with that step.
    const int frames = ctx.frames > 0 ? ctx.frames : kBlockFrames;
    const double ppf = (p1 - p0) / static_cast<double>(frames);
    if (unit == seq::SwitchUnit::Off) // this block's first frame; in the block that ends a pre-count, PPQ 0's
        return p0 < 0.0 ? mt::frameOf(0.0, p0, ppf) : 0;
    const double at = quantizedPpq(p0, timing.patternStartPpq, unit, patternSteps, ppf);
    return mt::inBlock(at, p0, ppf, frames) ? mt::frameOf(at, p0, ppf) : -1;
}

double nextBoundaryPpq(const BlockContext& ctx, const BlockBuffers::Timing& timing, seq::SwitchUnit unit,
                       int patternSteps) noexcept
{
    if (timing.boundary.has)
        return timing.boundary.ppq;
    if (timing.preCount)
        return 0.0; // the count-in (PPQ −4 × bars … 0, not playing): playback and the pass start at PPQ 0
    const double p0 = ctx.ppqStart;
    if (! ctx.playing && p0 <= kEps)
        return p0; // stopped at the top: PLAY starts the pass there (the pass start the switcher keeps is stale)
    double ps = timing.patternStartPpq;
    if (! ctx.playing) // paused or located: the pass CONTINUE resumes in (the switcher re-anchors it only once running)
    {
        const double lenQ = passQuarters(patternSteps);
        if (p0 < ps - kEps) // located backwards: whole passes back
            ps -= ceilTo(ps - p0, lenQ);
        if (p0 >= ps + lenQ - kEps) // passes since (a locate forward): whole passes on (> 0, so the cast floors)
            ps += static_cast<double>(static_cast<std::int64_t>((p0 - ps) / lenQ + kEps)) * lenQ;
    }
    // Moving: the boundary boundaryFrame() takes in this block (it may be up to a frame before p0), else the next one.
    const double p1 = ctx.ppqEnd;
    const double ppf =
        ctx.playing && p1 > p0 ? (p1 - p0) / static_cast<double>(ctx.frames > 0 ? ctx.frames : kBlockFrames) : 0.0;
    const double at = quantizedPpq(p0, ps, unit, patternSteps, ppf);
    return timing.nextSwitchPpq < at ? timing.nextSwitchPpq : at;
}

int gridFrame(const BlockContext& ctx, const BlockBuffers::Timing& timing, double beats, int patternSteps,
              double& beatsLeft) noexcept
{
    beatsLeft = -1.0;
    if (! ctx.playing || timing.preCount)
        return -1;
    if (timing.boundary.has)
    {
        beatsLeft = 0.0;
        return timing.boundary.frame;
    }
    const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
    if (! (p1 > p0) || beats <= 0.0)
        return -1;
    const double ps = timing.patternStartPpq;
    const double pass = passQuarters(patternSteps);
    const double rel = p0 - ps < 0.0 ? 0.0 : p0 - ps; // a pre-count start's pre-roll: the pass start
    double b = ceilTo(rel, beats);
    b = b < pass ? b : pass;
    const double at = ps + b;
    beatsLeft = at - p0 > 0.0 ? at - p0 : 0.0;
    return frameIn(ctx, at);
}

std::int64_t beatsToFrames(double beats, double bpm, double sampleRate) noexcept
{
    if (bpm <= 0.0 || beats <= 0.0)
        return 0;
    return static_cast<std::int64_t>(beats * kSecondsPerMinute / bpm * sampleRate + 0.5);
}

void LiveSampler::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    maxFrames_ = static_cast<std::int64_t>(kMaxLiveSeconds * sampleRate_);
    reset();
}

void LiveSampler::reset() noexcept
{
    state_ = LiveState::Idle;
    take_ = {};
    loopFrame_ = -1;
    overdub_ = OverdubState::Idle;
    overdubAt_ = overdubStart_ = -1;
    replaceOnWrap_ = false;
    replaceAt_ = -1;
    manual_ = false;
    statusDirty_ = true;
}

void LiveSampler::setMode(bool on) noexcept
{
    mode_ = on;
    if (! on)
        setOverdub(false, scene_, take_.track);
    if (! on && state_ == LiveState::Armed)
    {
        state_ = LiveState::Idle;
        statusDirty_ = true;
    }
}

void LiveSampler::setLengthIndex(int index) noexcept
{
    lengthIndex_ = index < 0 ? 0 : (index > kLiveManual ? kLiveManual : index);
}

void LiveSampler::arm(int scene, int track, std::uint32_t id) noexcept
{
    armAck_ = id;
    statusDirty_ = true; // the echo, also for a refusal: the app stops holding the slot
    if (state_ == LiveState::Recording || capturingOverdub())
        return; // one take at a time (the running one completes first)
    setOverdub(false, scene_, take_.track);
    scene_ = scene & (kScenes - 1);
    take_.track = static_cast<std::uint8_t>(track & (kTracks - 1));
    state_ = LiveState::Armed;
    statusDirty_ = true;
}

void LiveSampler::disarm() noexcept
{
    if (state_ == LiveState::Armed)
        state_ = LiveState::Idle;
    else if (state_ == LiveState::Recording)
        take_.length = -1; // afterWrite() ends it at the current head
    statusDirty_ = true;
}

void LiveSampler::stopPlayback() noexcept
{
    setOverdub(false, scene_, take_.track);
    replaceOnWrap_ = false;
    replaceAt_ = -1;
    if (state_ == LiveState::Looping)
    {
        state_ = LiveState::LoopPending;
        statusDirty_ = true;
    }
}

void LiveSampler::setNudge(std::int32_t frames) noexcept
{
    pendingNudge_ = frames;
    const std::int32_t m = margin_;
    const std::int32_t n = frames < -m ? -m : (frames > m ? m : frames);
    if (n != take_.nudge)
    {
        setOverdub(false, scene_, take_.track);
        take_.nudge = n;
        if (state_ == LiveState::Looping)
            state_ = LiveState::LoopPending; // the loop restarts with the moved window at the next boundary
    }
    statusDirty_ = true;
}

void LiveSampler::setOverdub(bool on, int scene, int track) noexcept
{
    if (on && (! mode_ || state_ != LiveState::Looping || loopFrame_ < 0 || take_.length <= 0 ||
               scene != scene_ || track != take_.track || capturingOverdub()))
        return;
    overdub_ = on ? OverdubState::Armed : OverdubState::Idle;
    overdubAt_ = overdubStart_ = -1;
    statusDirty_ = true;
}

void LiveSampler::takeReady(int track, std::uint32_t seq, bool atLoopWrap) noexcept
{
    if ((seq & kSeqMask) != (seq_ & kSeqMask) || (track & (kTracks - 1)) != take_.track)
        return;
    if ((state_ == LiveState::Done || state_ == LiveState::Looping) && take_.loopAfterRec)
    {
        replaceOnWrap_ = atLoopWrap && state_ == LiveState::Looping && loopFrame_ >= 0 && take_.length > 0;
        replaceAt_ = -1;
        state_ = LiveState::LoopPending;
        statusDirty_ = true;
    }
}

void LiveSampler::unload(int track) noexcept
{
    if ((track & (kTracks - 1)) != take_.track)
        return;
    if (state_ == LiveState::LoopPending || state_ == LiveState::Looping)
    {
        setOverdub(false, scene_, take_.track);
        state_ = LiveState::Done;
        statusDirty_ = true;
    }
}

void LiveSampler::schedule(const BlockContext& ctx, int frame, std::int64_t head, int latency,
                           notes::NoteRouter* router, CaptureStatus* status) noexcept
{
    if (capturingOverdub() && (! ctx.playing || ctx.stoppedThisBlock))
        setOverdub(false, scene_, take_.track);
    if (overdub_ == OverdubState::Armed)
    {
        if (overdubAt_ < 0)
        {
            const auto phase = (head - loopFrame_) % take_.length;
            overdubAt_ = phase == 0 ? head : head + take_.length - phase;
        }
        if (overdubAt_ < head + kBlockFrames)
        {
            overdubStart_ = overdubAt_ + latency;
            overdubNudge_ = take_.nudge;
            ++overdubSeq_;
            overdub_ = OverdubState::Recording;
            statusDirty_ = true;
        }
    }
    if (state_ == LiveState::LoopPending && replaceOnWrap_)
    {
        if (! ctx.playing || ctx.stoppedThisBlock)
            replaceOnWrap_ = false;
        else
        {
            if (replaceAt_ < head)
            {
                const auto phase = (head - loopFrame_) % take_.length;
                replaceAt_ = phase == 0 ? head : head + take_.length - phase;
            }
            frame = replaceAt_ < head + kBlockFrames ? static_cast<int>(replaceAt_ - head) : -1;
        }
    }
    if (frame >= 0 && state_ == LiveState::Armed && mode_)
    {
        bpm_ = ctx.bpm > 0.0 ? ctx.bpm : kFallbackBpm;
        const double beats = takeBeats(bpm_);
        manual_ = beats <= 0.0;
        bars_ = manual_ ? 0.0f : static_cast<float>(beats / model::musictime::kQuartersPerBar);
        const std::int64_t at = head + frame + latency;
        take_.length = manual_ ? maxFrames_ : beatsToFrames(beats, bpm_, sampleRate_);
        take_.start = retro_ ? at - take_.length : at; // RETRO: may begin before the ring's first frame (< 0)
        take_.loopAfterRec = loopAfterRec_;
        margin_ = static_cast<std::int32_t>(kSecondsPerMinute / bpm_ * sampleRate_ + 0.5);
        const std::int32_t m = margin_;
        take_.nudge = pendingNudge_ < -m ? -m : (pendingNudge_ > m ? m : pendingNudge_);
        ++seq_;
        state_ = LiveState::Recording;
        statusDirty_ = true;
    }
    else if (frame >= 0 && state_ == LiveState::LoopPending && router != nullptr)
    {
        // The window inside the take buffer, looped (the voice's playback lock slots).
        namespace ls = voice::lockslot;
        const auto start = static_cast<float>(margin_ + take_.nudge);
        lockValues_[ls::Start] = start;
        lockValues_[ls::LoopStart] = start;
        lockValues_[ls::Length] = static_cast<float>(take_.length);
        lockValues_[ls::Pitch] = 0.0f;
        lockValues_[ls::TimeStretch] = 0.0f;
        lockValues_[ls::Loop] = 1.0f;
        lockValues_[ls::Reverse] = 0.0f;
        locks_.mask = 0;
        for (const int s : ls::kPlaybackSlots)
            locks_.mask |= std::uint64_t {1} << s;
        locks_.values = lockValues_.data();
        locks_.change = lockChange_.data(); // Revert: the values belong to the loop note only
        notes::NoteEvent e;
        e.track = take_.track;
        e.velocity = 127; // lint-ok: full MIDI velocity
        e.kind = notes::NoteKind::On;
        e.source = notes::NoteSource::Sequencer;
        e.frame = static_cast<std::uint8_t>(frame);
        e.locks = &locks_;
        if (router->push(e))
        {
            replaceOnWrap_ = false;
            loopFrame_ = head + frame;
            state_ = LiveState::Looping;
            statusDirty_ = true;
        }
    }
    if (statusDirty_)
    {
        publish(status);
        statusDirty_ = false;
    }
}

double LiveSampler::takeBeats(double bpm) const noexcept
{
    if (lengthIndex_ == kLiveManual && ! retro_)
        return 0.0;
    double beats = lengthIndex_ < kLiveManual ? kLiveBeats[static_cast<std::size_t>(lengthIndex_)] : kLiveBeats.back();
    while (maxFrames_ > 0 && beats > kLiveBeats.front() && beatsToFrames(beats, bpm, sampleRate_) > maxFrames_)
        beats *= 0.5;
    return beats;
}

void LiveSampler::publishNext(const BlockContext& ctx, double boundaryPpq, std::int64_t head, int latency,
                              CaptureStatus* status) const noexcept
{
    if (status == nullptr)
        return;
    const double bpm = ctx.bpm > 0.0 ? ctx.bpm : kFallbackBpm;
    const double beats = takeBeats(bpm);
    // The boundary's frame from this block's start, rounded as boundaryFrame() rounds it once it is in a block
    // (mt::frameOf; 0 for one up to a frame before p0). At the tempo, so it holds while the transport is still.
    const int frames = mt::frameOf(boundaryPpq, ctx.ppqStart, bpm / (kSecondsPerMinute * sampleRate_));
    constexpr auto rx = std::memory_order_relaxed;
    status->liveNextAt.store(head + frames + latency, rx);
    status->liveNextLength.store(beats > 0.0 ? beatsToFrames(beats, bpm, sampleRate_) : 0, rx);
    status->liveNextBars.store(static_cast<float>(beats / mt::kQuartersPerBar), rx);
}

void LiveSampler::afterWrite(std::int64_t head, int channels, CaptureStatus* status) noexcept
{
    if (overdub_ == OverdubState::Recording && head >= overdubStart_ + take_.length)
    {
        overdub_ = OverdubState::Done;
        if (status != nullptr)
            status->overdubChannels.store(channels, std::memory_order_relaxed);
        publish(status);
    }
    if (state_ != LiveState::Recording)
        return;
    if (take_.length < 0) // disarmed while recording: the take ends at the head (≥ 1 frame)
    {
        take_.length = head > take_.start ? head - take_.start : 1;
        if (manual_)
        {
            const double beats = static_cast<double>(take_.length) * bpm_ / (kSecondsPerMinute * sampleRate_);
            bars_ = static_cast<float>(beats / model::musictime::kQuartersPerBar);
        }
    }
    if (head >= take_.start + take_.length)
    {
        state_ = LiveState::Done;
        if (status != nullptr) // the record the services build from: the next arm leaves it
            status->writeFinished({seq_, take_.start, take_.length, margin_, take_.track, scene_, channels});
        publish(status);
    }
}

void LiveSampler::publish(CaptureStatus* s) const noexcept
{
    if (s == nullptr)
        return;
    constexpr auto rx = std::memory_order_relaxed;
    s->liveStart.store(take_.start, rx);
    s->liveLength.store(take_.length, rx);
    s->liveTrack.store(take_.track, rx);
    s->liveScene.store(scene_, rx);
    s->liveNudge.store(take_.nudge, rx);
    s->liveMargin.store(margin_, rx);
    s->liveBpm.store(static_cast<float>(bpm_), rx);
    s->liveBars.store(bars_, rx);
    s->loopStartFrame.store(loopFrame_, rx);
    s->liveSeq.store(seq_, rx);
    s->liveState.store(static_cast<std::int32_t>(state_), std::memory_order_release);
    s->overdubStart.store(overdubStart_, rx);
    s->overdubNudge.store(overdubNudge_, rx);
    s->overdubSeq.store(overdubSeq_, rx);
    s->overdubState.store(static_cast<std::int32_t>(overdub_), std::memory_order_release);
    s->liveArmAck.store(armAck_, std::memory_order_release); // last: the state above is the one this arm left
}
} // namespace engine::taps
