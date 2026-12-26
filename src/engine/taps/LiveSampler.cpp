#include "engine/taps/LiveSampler.h"

#include "engine/notes/NoteRouter.h"
#include "engine/voice/PlaybackParams.h"
#include "model/MusicTime.h"

#include <algorithm>
#include <cmath>
#include <limits>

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

// A loop of a take recorded at `takeBpm` plays with the track's TIME STRETCH in these bars (else as recorded).
bool stretches(const BlockContext& ctx, double takeBpm) noexcept
{
    return std::abs(barTempoOf(ctx) - takeBpm) >= kSameTempo;
}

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

LiveStartPoint forwardLiveStart(const BlockContext& ctx, const BlockBuffers::Timing& timing, int patternSteps,
                                LiveStart start) noexcept
{
    if (start == LiveStart::Free)
        return {0, -1.0};

    const double pass = passQuarters(patternSteps);
    const double origin = timing.preCount || (! ctx.playing && ctx.ppqStart <= kEps) ? 0.0 : timing.patternStartPpq;
    const double from = std::max(origin, timing.boundary.has ? timing.boundary.ppq : firstPlayingPpq(ctx));
    const double relative = from - origin + kEps;
    // The switcher supplies the active pass during playback. Only a block crossing its end, or a
    // stopped transport located beyond it, needs another pass calculation here.
    const double passStart = relative < pass ? origin : origin + std::floor(relative / pass) * pass;
    double at;
    if (start >= LiveStart::Bar1)
    {
        const double offset = (static_cast<int>(start) - static_cast<int>(LiveStart::Bar1)) * seq::kQuartersPerBar;
        if (offset >= pass)
            return {-1, std::numeric_limits<double>::infinity()};
        at = passStart + offset;
        if (at < from - kEps)
            at += pass;
    }
    else
    {
        const auto grid = start == LiveStart::Beat ? seq::SwitchUnit::Beat : seq::SwitchUnit::Bar;
        at = quantizedPpq(from, passStart, grid, patternSteps);
    }
    if (! ctx.playing || timing.preCount || !(ctx.ppqEnd > ctx.ppqStart))
        return {-1, at};
    // Reuse the switch event's frame when its actual boundary is the recording start.
    if (timing.boundary.has && std::abs(at - timing.boundary.ppq) <= kEps)
        return {std::max<int>(ctx.startFrame, timing.boundary.frame), at};
    return {frameIn(ctx, at), at};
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

void LiveSampler::bind(int track, std::uint32_t* seqCounter, TempoHistory* tempo) noexcept
{
    take_.track = static_cast<std::uint8_t>(track & (kTracks - 1));
    seqCounter_ = seqCounter;
    sharedTempo_ = tempo;
    statusDirty_ = true;
}

void LiveSampler::setInput(int code) noexcept { input_ = model::input::clampSamplerCode(code); }

int LiveSampler::channelsOf(int code) noexcept
{
    // RESAMPLE and a track: both sides; a mono input: its one channel.
    return code != model::input::kCodeSpecial && model::input::decode(code).mono ? 1 : 2;
}

void LiveSampler::reset() noexcept
{
    state_ = LiveState::Idle;
    ownTempo_.clear();
    const auto track = take_.track; // a lane keeps its track
    take_ = {};
    take_.track = track;
    lastRetroBeat_ = lastRetroBar_ = {};
    loopFrame_ = -1;
    overdub_ = OverdubState::Idle;
    overdubAt_ = overdubStart_ = -1;
    replaceOnWrap_ = false;
    replaceAt_ = -1;
    pausedLoop_ = remainder_ = false;
    passAt_ = -1;
    retroTake_ = stopping_ = tempoMoved_ = false;
    startPpq_ = -1.0;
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
    lengthIndex_ = std::clamp(index, 0, base::capture::kLiveTrackCycle);
}

void LiveSampler::refuseArm(std::uint32_t id) noexcept
{
    armAck_ = id;
    statusDirty_ = true; // the echo: the app stops holding the slot
}

void LiveSampler::arm(int scene, int track, std::uint32_t id, bool now, LiveStart start) noexcept
{
    armAck_ = id;
    statusDirty_ = true; // the echo, also for a refusal: the app stops holding the slot
    if (state_ == LiveState::Recording || capturingOverdub())
        return; // one take at a time on a track (the running one completes first)
    setOverdub(false, scene_, take_.track);
    scene_ = scene & (kScenes - 1);
    take_.track = static_cast<std::uint8_t>(track & (kTracks - 1));
    takeInput_ = input_;
    now_ = now;
    armedStart_ = start;
    stopping_ = false;
    state_ = LiveState::Armed;
    pausedLoop_ = false;
    statusDirty_ = true;
}

void LiveSampler::disarm() noexcept
{
    if (state_ == LiveState::Armed)
        state_ = LiveState::Idle;
    else if (state_ == LiveState::Recording && ! retroTake_)
        stopping_ = true; // schedule() ends it on the boundary
    statusDirty_ = true;
}

void LiveSampler::endOnBoundary(const BlockContext& ctx, int frame, std::int64_t head, int latency,
                                double gridPpq) noexcept
{
    if (! ctx.playing) // no bars to wait for
    {
        take_.length = -1; // afterWrite() ends it at the current head
        beats_ = 0.0f;     // off the grid: no beats in its name
        stopping_ = false;
        statusDirty_ = true;
        return;
    }
    if (frame < 0)
        return;
    std::int64_t length = head + frame + latency - take_.start;
    if (length <= 0)
        return; // the boundary it starts on
    stopping_ = false;
    statusDirty_ = true;
    if (length >= take_.length)
        return; // REC LENGTH ends there or first
    double beats = startPpq_ >= 0.0 && gridPpq > startPpq_ ? gridPpq - startPpq_ : 0.0;
    if (beats > 0.0 && ! tempoMoved_)
    {
        // At one tempo the take lasts its beats, rounded once as REC LENGTH's: a loop of it stays on the bars.
        const auto nominal = beatsToFrames(beats, bpm_, sampleRate_);
        if (std::abs(nominal - length) < margin_)
            length = std::min(nominal, take_.length);
        else
            beats = 0.0; // the song position jumped
    }
    else if (beats > 0.0) // across a tempo change: from line to line, at the tempo that makes them these beats
        bpm_ = beats * kSecondsPerMinute * sampleRate_ / static_cast<double>(length);
    take_.length = length;
    if (beats <= 0.0)
        beats = static_cast<double>(length) * bpm_ / (kSecondsPerMinute * sampleRate_);
    bars_ = static_cast<float>(beats / mt::kQuartersPerBar);
    const double whole = std::round(beats);
    beats_ = whole >= 1.0 && std::abs(beats - whole) < 1e-6 ? static_cast<float>(whole) : 0.0f;
}

void LiveSampler::stopPlayback(bool paused) noexcept
{
    pausedLoop_ = paused && (state_ == LiveState::Looping || pausedLoop_);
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
    if (on)
        overdubInput_ = input_; // the track's input now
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
        pausedLoop_ = false;
        statusDirty_ = true;
    }
}

RetroBoundary LiveSampler::rollingRetro(const BlockContext& ctx, std::int64_t head, std::int64_t validFrom) noexcept
{
    const double requested = kLiveBeats[static_cast<std::size_t>(std::min(lengthIndex_, kLiveManual - 1))];
    const bool rolling = retro_ && ! trackCycleMode() && requested < kLiveBeats.back();
    const double bar = mt::kQuartersPerBar;
    const double grid = requested < bar ? 1.0 : bar;
    // The previous edge has passed in transport time, even if a compensated input still has to reach it.
    RetroBoundary result;
    if (rolling)
    {
        const auto& last = grid < bar ? lastRetroBeat_ : lastRetroBar_;
        if (last.at > validFrom)
            result = last;
    }
    if (! ctx.playing || ! (ctx.ppqEnd > ctx.ppqStart))
        return result;

    const double from = firstPlayingPpq(ctx);
    const double bpm = barTempoOf(ctx);
    const auto beat = static_cast<std::int64_t>(std::floor(ctx.ppqEnd - kEps));
    if (beat > 0 && static_cast<double>(beat) >= from - kEps)
    {
        if (const int edge = frameIn(ctx, static_cast<double>(beat)); edge >= 0)
        {
            lastRetroBeat_ = {head + edge, static_cast<double>(beat), bpm, true};
            const bool isBar = beat % static_cast<int>(mt::kQuartersPerBar) == 0;
            if (isBar)
                lastRetroBar_ = lastRetroBeat_;
            if (rolling && edge == 0 && head > validFrom && (isBar || grid < bar))
                result = lastRetroBeat_; // the section is already complete on the first frame of this block
        }
    }
    if (! rolling || result.completed)
        return result;
    // After a fresh input or project, arm for the first grid point that has some history. The grid belongs to the song.
    double at = std::max(grid, ceilTo(from, grid));
    const int edge = frameIn(ctx, at);
    if (edge >= 0 && head + edge > validFrom)
        return {head + edge, at, bpm, false};
    if (edge >= 0)
        at += grid;
    const int frames = ctx.frames > 0 ? ctx.frames : kBlockFrames;
    const double ppf = (ctx.ppqEnd - ctx.ppqStart) / static_cast<double>(frames);
    return {head + std::max(frames, seq::framesUntil(at, ctx.ppqStart, ppf)), at, bpm, false};
}

void LiveSampler::schedule(const BlockContext& ctx, int frame, std::int64_t head, int latency,
                           notes::NoteRouter* router, CaptureStatus* status, double gridPpq, double forwardBpm,
                           RetroBoundary rolling, double cycleBeats) noexcept
{
    if (sharedTempo_ == nullptr)
        ownTempo_.remember(ctx, head, sampleRate_, maxFrames_);
    // Nothing to do on a track with no take in flight, no loop and nothing new to publish (most lanes, most blocks).
    if ((state_ == LiveState::Idle || state_ == LiveState::Done) && ! capturingOverdub() && ! statusDirty_)
        return;
    if (! ctx.playing && ctx.locatedThisBlock && ctx.ppqStart == 0.0)
        pausedLoop_ = false; // a STOP returned the song to its beginning
    // A start while Looping (a loop that played on through a STOP that cut no loops, a pause, a restart: Stop then
    // Start in one block). PLAY's new run from step 1 ends the loop's place in the bars: it starts again on the first
    // boundary (a STOP that cuts loops sent it to wait already). A Continue keeps the song position: the loop rejoins
    // its own place in the bars at once (rejoin(), once the scene is known to be the loop's).
    const bool resume = ctx.continuedThisBlock && (state_ == LiveState::Looping || pausedLoop_) && loopBeats_ > 0.0 &&
                        router != nullptr;
    if (ctx.startedThisBlock && ! resume && (state_ == LiveState::Looping || pausedLoop_))
        stopPlayback();
    if (capturingOverdub() &&
        (! ctx.playing || ctx.stoppedThisBlock || (resume && overdub_ == OverdubState::Recording)))
        setOverdub(false, scene_, take_.track);
    // The router already points at the new scene before this block's events are queued.
    if (router != nullptr && router->scene() != scene_ &&
        (state_ == LiveState::Looping || state_ == LiveState::LoopPending))
        unload(take_.track);
    if (resume && (state_ == LiveState::Looping || pausedLoop_))
    {
        pausedLoop_ = false;
        overdubAt_ = -1;
        rejoin(ctx, head, router);
        if (stretched_ && capturingOverdub())
            setOverdub(false, scene_, take_.track);
    }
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
    if (state_ == LiveState::Recording)
    {
        if (! ctx.playing || ctx.startedThisBlock || ctx.locatedThisBlock)
            startPpq_ = -1.0;
        tempoMoved_ = tempoMoved_ || stretches(ctx, bpm_);
        if (stopping_)
            endOnBoundary(ctx, frame, head, latency, gridPpq);
    }
    const auto captureAt = rolling.at >= 0 ? rolling.at : frame >= 0 ? head + frame : -1;
    if (captureAt >= 0 && captureAt < head + kBlockFrames && state_ == LiveState::Armed && mode_)
    {
        // A followed clock's without its steer; a forward take from a switch that sets a tempo, that one.
        bpm_ = rolling.at >= 0 ? rolling.bpm : ! retro_ && forwardBpm > 0.0 ? forwardBpm : barTempoOf(ctx);
        cycleTake_ = trackCycleMode();
        double beats = takeBeats(bpm_, cycleBeats);
        const bool manual = beats <= 0.0;
        retroTake_ = retro_;
        startPpq_ = retro_ ? -1.0 : gridPpq;
        tempoMoved_ = stopping_ = false;
        const std::int64_t at = captureAt + latency;
        const double endPpq = rolling.at >= 0 ? rolling.ppq : gridPpq;
        take_.length = manual ? maxFrames_ : windowFrames(beats, bpm_, endPpq, captureAt, cycleBeats);
        bars_ = static_cast<float>(beats / model::musictime::kQuartersPerBar);
        beats_ = manual ? 0.0f : static_cast<float>(beats);
        take_.start = retro_ ? at - take_.length : at; // RETRO: may begin before the ring's first frame (< 0)
        take_.loopAfterRec = loopAfterRec_;
        margin_ = static_cast<std::int32_t>(kSecondsPerMinute / bpm_ * sampleRate_ + 0.5);
        const std::int32_t m = margin_;
        take_.nudge = pendingNudge_ < -m ? -m : (pendingNudge_ > m ? m : pendingNudge_);
        seq_ = seqCounter_ != nullptr ? ++*seqCounter_ : seq_ + 1;
        if (status != nullptr)
            status->lastLiveSeq.store(seq_, std::memory_order_relaxed);
        state_ = LiveState::Recording;
        statusDirty_ = true;
    }
    else if (frame >= 0 && state_ == LiveState::LoopPending && router != nullptr && ! resume)
        startLoop(ctx, frame, head, router);
    // The loop starts again whole at its next pass in the bars (where it started plus whole loops, so its phrase stays
    // where it was) when the bars' tempo moved to or from the take's: plain at the take's tempo, else with the track's
    // TIME STRETCH, which follows any later change itself. Not followed mid-loop: until then it plays on as it is. An
    // OVERDUB it was capturing was timed to the loop it ends. After a rejoin's remainder too, which ends there: a
    // plain one on its own frames (as a plain loop wraps, also while stopped), a stretched one in the bars while they
    // move. Not in the rejoin's own block: one loop note a block (the locks are the sampler's).
    if (! resume && state_ == LiveState::Looping && router != nullptr)
    {
        const bool retempo = ctx.playing && stretches(ctx, bpm_) != stretched_;
        int at = -1;
        if (retempo || (remainder_ && stretched_ && ctx.playing))
            at = nextPassFrame(ctx);
        else if (remainder_ && passAt_ < head + kBlockFrames)
            at = passAt_ > head ? static_cast<int>(passAt_ - head) : 0;
        if (at >= 0)
        {
            if (retempo && capturingOverdub())
                setOverdub(false, scene_, take_.track);
            const bool fromRemainder = remainder_;
            if (startLoop(ctx, at, head, router) && fromRemainder)
                loopPpq_ = passPpq_; // its own grid, also when the bars stand still
        }
    }
    if (statusDirty_)
    {
        publish(status);
        statusDirty_ = false;
    }
}

void TempoHistory::remember(const BlockContext& ctx, std::int64_t head, double sampleRate,
                            std::int64_t maxFrames) noexcept
{
    // The follower's block-by-block phase corrections must not change the nominal loop duration.
    if (! ctx.playing)
        return; // a completed RETRO edge can still use the last run's tempo history while paused
    if (! (ctx.bpm > 0.0) || ctx.bpm != ctx.barTempo())
    {
        count = 0;
        return;
    }
    if (ctx.startedThisBlock || head != nextHead || ctx.ppqStart < lastPpq - kEps || ctx.ppqStart > lastPpq + kEps)
        count = 0;
    // Re-anchor even a constant tempo occasionally so converting a position never spans a long run.
    if (count == 0 || ctx.bpm != lastBpm || head - points[(next - 1) % kPoints].frame >= maxFrames)
    {
        points[next] = {ctx.ppqStart, kSecondsPerMinute * sampleRate / ctx.bpm, head,
                        ctx.startedThisBlock ? ctx.startFrame : 0};
        next = (next + 1) % kPoints;
        if (count < kPoints)
            ++count;
        lastBpm = ctx.bpm;
    }
    lastPpq = ctx.ppqEnd;
    nextHead = head + kBlockFrames;
}

std::int64_t LiveSampler::windowFrames(double& beats, double bpm, double gridPpq, std::int64_t end,
                                       double cycleBeats) const noexcept
{
    // Use both grid edges. Subtracting a rounded duration loses the first sample on some fractional
    // beats and loses part of the phrase after a tempo increase. Latency shifts both ends equally.
    const auto& history = tempo();
    if (! retro_ || gridPpq < 0.0 || history.count == 0)
        return beatsToFrames(beats, bpm, sampleRate_);
    // An edit to a slower tempo just before REC can make a nominal window exceed the cap
    // even though all requested beats fit. Only halve the measured span when it is too long.
    double requested = requestedBeats(cycleBeats);
    for (;;)
    {
        const double wanted = gridPpq - requested;
        const auto point = [&](unsigned i) -> const TempoHistory::Point& { return history.at(i); };
        unsigned lo = 0, hi = history.count;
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

double LiveSampler::requestedBeats(double cycleBeats) const noexcept
{
    if (trackCycleMode())
        return cycleBeats > 0.0 ? cycleBeats : kLiveBeats[kDefaultLiveLength];
    return lengthIndex_ < kLiveManual ? kLiveBeats[static_cast<std::size_t>(lengthIndex_)] : kLiveBeats.back();
}

double LiveSampler::takeBeats(double bpm, double cycleBeats) const noexcept
{
    if (lengthIndex_ == kLiveManual && ! retro_)
        return 0.0;
    double beats = requestedBeats(cycleBeats);
    while (maxFrames_ > 0 && beats > kLiveBeats.front() && beatsToFrames(beats, bpm, sampleRate_) > maxFrames_)
        beats *= 0.5;
    return beats;
}

void LiveSampler::publishNext(const BlockContext& ctx, double boundaryPpq, std::int64_t head, int latency,
                              CaptureStatus* status, int frame, double nextBpm, RetroBoundary rolling,
                              double cycleBeats, bool perLane) const noexcept
{
    if (status == nullptr)
        return;
    std::int64_t atInRing = base::capture::LiveWindow::kMissingBar;
    std::int64_t length = 0;
    float bars = 0.0f;
    if (std::isfinite(boundaryPpq))
    {
        const double barBpm = rolling.at >= 0 ? rolling.bpm : ! retro_ && nextBpm > 0.0 ? nextBpm : barTempoOf(ctx);
        double beats = takeBeats(barBpm, cycleBeats);
        // Use the exact scheduled frame when known. Only a future boundary needs a conversion.
        auto at = rolling.at;
        if (at < 0)
        {
            int frames = frame;
            if (frames < 0)
            {
                const double bpm = ctx.bpm > 0.0 ? ctx.bpm : kFallbackBpm;
                const double ppf = bpm / (kSecondsPerMinute * sampleRate_);
                frames = ctx.ppqStart < 0.0 && boundaryPpq == 0.0 ? mt::frameOf(0.0, ctx.ppqStart, ppf)
                                                               : seq::framesUntil(boundaryPpq, ctx.ppqStart, ppf);
            }
            at = head + frames;
        }
        const double ppq = rolling.at >= 0 ? rolling.ppq : boundaryPpq;
        length = beats > 0.0 ? windowFrames(beats, barBpm, ppq, at, cycleBeats) : 0;
        bars = static_cast<float>(beats / mt::kQuartersPerBar);
        atInRing = at + latency;
    }
    constexpr auto rx = std::memory_order_relaxed;
    if (perLane || trackCycleMode())
    {
        auto& next = status->lane(take_.track).next;
        next.at.store(atInRing, rx);
        next.length.store(length, rx);
        next.completed.store(rolling.completed, rx);
        next.bars.store(bars, rx);
    }
    else
    {
        status->liveNextAt.store(atInRing, rx);
        status->liveNextLength.store(length, rx);
        status->liveNextCompleted.store(rolling.completed, rx);
        status->liveNextBars.store(bars, rx);
    }
}

double LiveSampler::nextPassPpq(double from) const noexcept
{
    return loopPpq_ + std::ceil((from - loopPpq_) / loopBeats_ - kEps) * loopBeats_;
}

// The frame of the loop's next pass in the bars in this block (where it started plus whole loops), −1 when none.
int LiveSampler::nextPassFrame(const BlockContext& ctx) const noexcept
{
    if (! (loopBeats_ > 0.0))
        return -1;
    return frameIn(ctx, nextPassPpq(firstPlayingPpq(ctx)));
}

// The loop's note at `frame`: the window inside the take buffer from `skip` frames in, looped (the voice's playback
// lock slots). Whole (skip 0) its loop is the window. A rejoin's remainder is cut at the loop's next pass, so it runs
// on into the buffer's trailing beat (what followed the take, the way its loop runs into its leading one): a restart a
// few frames late finds no gap. LOOP on either way: a STOP that cuts loops cuts it.
bool LiveSampler::pushLoop(int frame, std::int64_t skip, bool stretch, notes::NoteRouter* router) noexcept
{
    namespace ls = voice::lockslot;
    const auto start = static_cast<float>(margin_ + take_.nudge + skip);
    lockValues_[ls::Start] = start;
    lockValues_[ls::LoopStart] = start;
    lockValues_[ls::Length] = static_cast<float>(skip > 0 ? take_.length - skip + margin_ : take_.length);
    lockValues_[ls::Pitch] = 0.0f;
    lockValues_[ls::TimeStretch] = 0.0f;
    lockValues_[ls::Loop] = 1.0f;
    lockValues_[ls::Reverse] = 0.0f;
    // At the take's tempo the loop plays as recorded (STRETCH off: no stretcher); at another the track's TIME
    // STRETCH plays it (the take lands with one on, the sidecar giving the take's BPM).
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
    return router->push(e);
}

// The whole loop's note at `frame` (LoopPending at a boundary, or Looping at its next pass for another tempo or after a
// rejoin's remainder) → Looping from there.
bool LiveSampler::startLoop(const BlockContext& ctx, int frame, std::int64_t head, notes::NoteRouter* router) noexcept
{
    const bool stretch = stretches(ctx, bpm_);
    if (! pushLoop(frame, 0, stretch, router))
        return false;
    replaceOnWrap_ = false;
    remainder_ = false;
    loopFrame_ = head + frame;
    const int frames = ctx.frames > 0 ? ctx.frames : kBlockFrames;
    loopPpq_ = ctx.ppqStart + static_cast<double>(frame) * (ctx.ppqEnd - ctx.ppqStart) / static_cast<double>(frames);
    loopBeats_ = static_cast<double>(bars_) * model::musictime::kQuartersPerBar;
    stretched_ = stretch;
    state_ = LiveState::Looping;
    statusDirty_ = true;
    return true;
}

// Resume at the loop's phase in the bars. The next complete pass plays from the original loop grid.
void LiveSampler::rejoin(const BlockContext& ctx, std::int64_t head, notes::NoteRouter* router) noexcept
{
    const double from = firstPlayingPpq(ctx);
    const double pass = nextPassPpq(from);
    if (const int at = frameIn(ctx, pass); at >= 0) // the pass is in this block
    {
        if (startLoop(ctx, at, head, router))
            loopPpq_ = pass;
        else
            stopPlayback();
        return;
    }
    const double left = pass - from;
    const auto length = static_cast<double>(take_.length);
    const auto offset = static_cast<std::int64_t>((1.0 - left / loopBeats_) * length + 0.5);
    const auto skip = std::min(take_.length - 1, offset);
    const int frame = ctx.startFrame;
    const bool stretch = stretches(ctx, bpm_);
    if (skip <= 0) // the Continue is within a sample of the previous pass
    {
        if (startLoop(ctx, frame, head, router))
            loopPpq_ = pass - loopBeats_;
        else
            stopPlayback();
        return;
    }
    if (! pushLoop(frame, skip, stretch, router))
    {
        stopPlayback(); // a full router: retry at the next boundary
        return;
    }
    loopFrame_ = head + frame - skip; // where it started, as a plain loop counts (its overdub and replacement wrap)
    passPpq_ = pass;
    const double bpm = ctx.bpm > 0.0 ? ctx.bpm : kFallbackBpm;
    passAt_ = stretch ? head + frame + static_cast<std::int64_t>(left * kSecondsPerMinute / bpm * sampleRate_ + 0.5)
                      : loopFrame_ + take_.length;
    remainder_ = true;
    stretched_ = stretch;
    state_ = LiveState::Looping;
    statusDirty_ = true;
}

void LiveSampler::afterWrite(std::int64_t head, CaptureStatus* status) noexcept
{
    if (overdub_ == OverdubState::Recording && head >= overdubStart_ + take_.length)
    {
        overdub_ = OverdubState::Done;
        if (status != nullptr)
        {
            auto& lane = status->lane(take_.track);
            lane.overdubChannels.store(channelsOf(overdubInput_), std::memory_order_relaxed);
            lane.overdubSide.store(model::input::sideOf(overdubInput_), std::memory_order_relaxed);
        }
        publish(status);
    }
    if (state_ != LiveState::Recording)
        return;
    if (take_.length < 0) // disarmed with the transport stopped: the take ends at the head (≥ 1 frame)
    {
        take_.length = head > take_.start ? head - take_.start : 1;
        const double beats = static_cast<double>(take_.length) * bpm_ / (kSecondsPerMinute * sampleRate_);
        bars_ = static_cast<float>(beats / model::musictime::kQuartersPerBar);
    }
    if (head >= take_.start + take_.length)
    {
        state_ = LiveState::Done;
        stopping_ = false;
        if (status != nullptr) // the record the services build from: the next arm leaves it
            status->writeFinished({seq_, take_.start, take_.length, margin_, take_.track, scene_,
                                   channelsOf(takeInput_), status->sourceStart.load(std::memory_order_relaxed),
                                   take_.nudge, static_cast<float>(bpm_), beats_, model::input::sideOf(takeInput_)});
        publish(status);
    }
}

void LiveSampler::publish(CaptureStatus* status) const noexcept
{
    if (status == nullptr)
        return;
    constexpr auto rx = std::memory_order_relaxed;
    auto* s = &status->lane(take_.track);
    s->liveInput.store(takeInput_, rx);
    s->liveStopping.store(stopping_ ? 1 : 0, rx);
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
