#include "engine/taps/LiveSampler.h"

#include "engine/notes/NoteRouter.h"
#include "engine/voice/PlaybackParams.h"
#include "model/MusicTime.h"

#include <algorithm>
#include <cmath>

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
constexpr double kSameTempo = 1e-6; // BPM: the stored tempo the take started at (a followed clock's estimate moves)

double ceilTo(double x, double unit) noexcept // smallest multiple of unit ≥ x (x ≥ −unit)
{
    const double q = x / unit;
    auto i = static_cast<std::int64_t>(q);
    if (static_cast<double>(i) < q - kEps)
        ++i;
    return static_cast<double>(i) * unit;
}

int frameIn(const BlockContext& ctx, double at) noexcept
{
    // Same half-open PPQ interval as Sequencer::collect. A start edge can be inside the block.
    if (at >= ctx.ppqEnd - kEps)
        return -1;
    const int frames = ctx.frames > 0 ? ctx.frames : kBlockFrames;
    const double ppf = (ctx.ppqEnd - ctx.ppqStart) / static_cast<double>(frames);
    const int frame = seq::frameAt(at, ctx.ppqStart, ppf);
    return ctx.startedThisBlock && frame < ctx.startFrame ? ctx.startFrame : frame;
}

double barTempoOf(const BlockContext& ctx) noexcept { return ctx.barTempo() > 0.0 ? ctx.barTempo() : kFallbackBpm; }

double firstPlayingPpq(const BlockContext& ctx) noexcept
{
    return ctx.startedThisBlock ? ctx.startPpq : ctx.ppqStart;
}

double passQuarters(int patternSteps) noexcept
{
    return static_cast<double>(patternSteps > 0 ? patternSteps : seq::kDefaultLength) * seq::kQuartersPerStep;
}

// First grid point at or after p0, capped at the end of a partial beat or bar.
double quantizedPpq(double p0, double ps, seq::SwitchUnit unit, int patternSteps) noexcept
{
    if (unit == seq::SwitchUnit::Off)
        return p0 > ps ? p0 : ps;
    const double pass = passQuarters(patternSteps);
    const double rel = p0 > ps ? p0 - ps : 0.0;
    const double u = seq::unitQuarters(unit, pass);
    // The sequencer's tolerance is in quarters, independent of grid size.
    const auto n = static_cast<std::int64_t>(rel / u);
    double b = static_cast<double>(n) * u;
    if (b < rel - kEps)
        b += u;
    return ps + (b < pass ? b : pass);
}
} // namespace

int boundaryFrame(const BlockContext& ctx, const BlockBuffers::Timing& timing, seq::SwitchUnit unit,
                  int patternSteps) noexcept
{
    if (! ctx.playing || timing.preCount || ! (ctx.ppqEnd > ctx.ppqStart))
        return -1;
    if (timing.boundary.has)
        return timing.boundary.frame < ctx.startFrame ? ctx.startFrame : timing.boundary.frame;
    if (unit == seq::SwitchUnit::Off)
        return ctx.ppqStart < 0.0 && ! ctx.startedThisBlock ? frameIn(ctx, 0.0) : ctx.startFrame;
    const double at = quantizedPpq(firstPlayingPpq(ctx), timing.patternStartPpq, unit, patternSteps);
    return frameIn(ctx, at);
}

double nextBoundaryPpq(const BlockContext& ctx, const BlockBuffers::Timing& timing, seq::SwitchUnit unit,
                       int patternSteps) noexcept
{
    if (timing.boundary.has)
        return timing.boundary.ppq;
    if (timing.preCount)
        return 0.0; // the count-in (PPQ −4 × bars … 0, not playing): playback and the pass start at PPQ 0
    const double p0 = firstPlayingPpq(ctx);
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
    const double at = quantizedPpq(p0, ps, unit, patternSteps);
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
        return timing.boundary.frame < ctx.startFrame ? ctx.startFrame : timing.boundary.frame;
    }
    const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
    if (! (p1 > p0) || beats <= 0.0)
        return -1;
    const double ps = timing.patternStartPpq;
    const double pass = passQuarters(patternSteps);
    const double rel = firstPlayingPpq(ctx) > ps ? firstPlayingPpq(ctx) - ps : 0.0;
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
    tempoCount_ = 0;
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
    if (capturingOverdub()) // a finished one is still built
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
    if (on && (! mode_ || state_ != LiveState::Looping || loopFrame_ < 0 || take_.length <= 0 || stretched_ ||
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
                           notes::NoteRouter* router, CaptureStatus* status, double gridPpq, double forwardBpm) noexcept
{
    rememberTempo(ctx, head);
    // PLAY ends the place in the bars of a loop that played on (a STOP that cut no loops, a MIDI Stop's pause, a
    // restart: Stop then Start in one block): it starts again on the first boundary. A STOP that cuts loops and the
    // PLAY key's pause sent it to wait already.
    if (ctx.startedThisBlock && state_ == LiveState::Looping)
        stopPlayback();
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
    // The router already points at the new scene before this block's events are queued. A loop belongs to
    // its original slot, including replacements, delayed takeReady and restarts after STOP.
    if (router != nullptr && router->scene() != scene_ &&
        (state_ == LiveState::Looping || state_ == LiveState::LoopPending))
        unload(take_.track);
    if (state_ == LiveState::LoopPending && replaceOnWrap_)
    {
        if (! ctx.playing || ctx.stoppedThisBlock)
            replaceOnWrap_ = false;
        else if (stretched_) // its wrap is in the bars, not take_.length frames on
            frame = nextPassFrame(ctx);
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
        // A followed clock's without its steer; a forward take from a switch that sets a tempo, that one.
        const double bars = ! retro_ && forwardBpm > 0.0 ? forwardBpm : ctx.barTempo();
        bpm_ = bars > 0.0 ? bars : kFallbackBpm;
        double beats = takeBeats(bpm_);
        manual_ = beats <= 0.0;
        const std::int64_t at = head + frame + latency;
        take_.length = manual_ ? maxFrames_ : windowFrames(beats, bpm_, gridPpq, head + frame);
        bars_ = static_cast<float>(beats / model::musictime::kQuartersPerBar);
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
        startLoop(ctx, frame, head, router);
    // The bars' tempo moved to or from the take's: the loop starts again at its next pass in the bars (where it started
    // plus whole loops, so its phrase stays where it was), plain at the take's tempo and else with the track's TIME
    // STRETCH, which follows any later change itself. Not followed mid-loop: until then it plays on as it is. An
    // OVERDUB it was capturing was timed to the loop it ends.
    if (state_ == LiveState::Looping && ctx.playing && router != nullptr &&
        (std::abs(barTempoOf(ctx) - bpm_) >= kSameTempo) != stretched_)
        if (const int at = nextPassFrame(ctx); at >= 0)
        {
            if (capturingOverdub())
                setOverdub(false, scene_, take_.track);
            startLoop(ctx, at, head, router);
        }
    if (statusDirty_)
    {
        publish(status);
        statusDirty_ = false;
    }
}

void LiveSampler::rememberTempo(const BlockContext& ctx, std::int64_t head) noexcept
{
    // The follower's block-by-block phase corrections must not change the nominal loop duration.
    if (! ctx.playing || ! (ctx.bpm > 0.0) || ctx.bpm != ctx.barTempo())
    {
        tempoCount_ = 0;
        return;
    }
    if (ctx.startedThisBlock || head != nextHead_ || ctx.ppqStart < lastPpq_ - kEps || ctx.ppqStart > lastPpq_ + kEps)
        tempoCount_ = 0;
    // Re-anchor even a constant tempo occasionally so converting a position never spans a long run.
    if (tempoCount_ == 0 || ctx.bpm != lastBpm_ || head - tempo_[(tempoNext_ - 1) % kTempoPoints].frame >= maxFrames_)
    {
        tempo_[tempoNext_] = {ctx.ppqStart, kSecondsPerMinute * sampleRate_ / ctx.bpm, head,
                              ctx.startedThisBlock ? ctx.startFrame : 0};
        tempoNext_ = (tempoNext_ + 1) % kTempoPoints;
        if (tempoCount_ < kTempoPoints)
            ++tempoCount_;
        lastBpm_ = ctx.bpm;
    }
    lastPpq_ = ctx.ppqEnd;
    nextHead_ = head + kBlockFrames;
}

std::int64_t LiveSampler::windowFrames(double& beats, double bpm, double gridPpq, std::int64_t end) const noexcept
{
    // Use both grid edges. Subtracting a rounded duration loses the first sample on some fractional
    // beats and loses part of the phrase after a tempo increase. Latency shifts both ends equally.
    if (! retro_ || gridPpq < 0.0 || tempoCount_ == 0)
        return beatsToFrames(beats, bpm, sampleRate_);
    // An edit to a slower tempo just before REC can make a nominal window exceed the cap
    // even though all requested beats fit. Only halve the measured span when it is too long.
    double requested = lengthIndex_ < kLiveManual ? kLiveBeats[static_cast<std::size_t>(lengthIndex_)] : kLiveBeats.back();
    for (;;)
    {
        const double wanted = gridPpq - requested;
        const auto point = [&](unsigned i) -> const TempoPoint& {
            return tempo_[(tempoNext_ + kTempoPoints - tempoCount_ + i) % kTempoPoints];
        };
        unsigned lo = 0, hi = tempoCount_;
        while (lo + 1 < hi)
        {
            const unsigned mid = (lo + hi) / 2;
            if (point(mid).ppq <= wanted + kEps)
                lo = mid;
            else
                hi = mid;
        }
        const auto& p = point(lo);
        const double offset = (wanted - p.ppq) * p.framesPerBeat;
        // A count-in can end just before this block. Playback begins at its frame zero.
        if (! (offset > -1.0 && offset < static_cast<double>(1 << 30)))
            return beatsToFrames(beats, bpm, sampleRate_);
        const auto start = p.frame + std::max(p.first, static_cast<int>(offset + 1e-6));
        if (end <= start)
            return beatsToFrames(beats, bpm, sampleRate_);
        if (end - start <= maxFrames_ || requested <= kLiveBeats.front())
        {
            beats = requested;
            return std::min(maxFrames_, end - start);
        }
        requested *= 0.5;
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
                              CaptureStatus* status, int frame, double nextBpm) const noexcept
{
    if (status == nullptr)
        return;
    const double bpm = ctx.bpm > 0.0 ? ctx.bpm : kFallbackBpm;                    // this block's rate
    const double bars = ! retro_ && nextBpm > 0.0 ? nextBpm : ctx.barTempo(); // the take's (schedule())
    const double barBpm = bars > 0.0 ? bars : kFallbackBpm;
    double beats = takeBeats(barBpm);
    // Use the scheduled frame verbatim (including a queued switch). Ahead of playback the transport rounds
    // the start up. During playback the preview predicts the sequencer's containing frame instead.
    const double ppf = bpm / (kSecondsPerMinute * sampleRate_);
    const int frames = frame >= 0 ? frame
                       : ctx.ppqStart < 0.0 && boundaryPpq == 0.0 ? mt::frameOf(0.0, ctx.ppqStart, ppf)
                                                                  : seq::framesUntil(boundaryPpq, ctx.ppqStart, ppf);
    constexpr auto rx = std::memory_order_relaxed;
    status->liveNextAt.store(head + frames + latency, rx);
    status->liveNextLength.store(beats > 0.0 ? windowFrames(beats, barBpm, boundaryPpq, head + frames) : 0, rx);
    status->liveNextBars.store(static_cast<float>(beats / mt::kQuartersPerBar), rx);
}

// The frame of the loop's next pass in the bars in this block (where it started plus whole loops), −1 when none.
int LiveSampler::nextPassFrame(const BlockContext& ctx) const noexcept
{
    if (! (loopBeats_ > 0.0))
        return -1;
    return frameIn(ctx, loopPpq_ + std::ceil((ctx.ppqStart - loopPpq_) / loopBeats_ - kEps) * loopBeats_);
}

// The loop's note at `frame` (LoopPending at a boundary, or Looping at its next pass for another tempo): the window
// inside the take buffer, looped (the voice's playback lock slots).
void LiveSampler::startLoop(const BlockContext& ctx, int frame, std::int64_t head, notes::NoteRouter* router) noexcept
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
    // At the take's tempo the loop plays as recorded (STRETCH off: no stretcher); at another the track's TIME
    // STRETCH plays it (the take lands with one on, the sidecar giving the take's BPM).
    const double now = barTempoOf(ctx);
    const bool stretch = std::abs(now - bpm_) >= kSameTempo;
    locks_.mask = 0;
    for (const int s : ls::kPlaybackSlots)
        if (! stretch || s != ls::TimeStretch)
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
    e.loopRestart = true; // the same take goes on: a 2000 envelope continues from its level, as DriftOS's does
    if (! router->push(e))
        return;
    replaceOnWrap_ = false;
    loopFrame_ = head + frame;
    const int frames = ctx.frames > 0 ? ctx.frames : kBlockFrames;
    loopPpq_ = ctx.ppqStart + static_cast<double>(frame) * (ctx.ppqEnd - ctx.ppqStart) / static_cast<double>(frames);
    loopBeats_ = static_cast<double>(bars_) * model::musictime::kQuartersPerBar;
    stretched_ = stretch;
    state_ = LiveState::Looping;
    statusDirty_ = true;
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
            status->writeFinished({seq_, take_.start, take_.length, margin_, take_.track, scene_, channels,
                                   status->sourceStart.load(std::memory_order_relaxed), take_.nudge,
                                   static_cast<float>(bpm_)});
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
    s->liveStretched.store(state_ == LiveState::Looping && stretched_ ? 1 : 0, rx);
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
