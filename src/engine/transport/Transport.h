// The transport clock (ported from v1 engine/transport; spec SYN-001/002/005,
// SEQ-003/006/044, plan §5.2 step 3). Audio thread only; no allocation, no locks.
//
// Drift-free, sample-accurate PPQ (SEQ-003): the position is anchor + framesSinceAnchor × ppqPerFrame, where the
// anchor is re-based only when the rate changes — tempo, nudge — or the position jumps. A re-base keeps the anchor as
// hi + lo: hi = the PPQ the last block reported as its end, lo = the rounding remainder (two-sum), so consecutive
// blocks satisfy p0' = p1 exactly and no error accumulates over hours, even with a tempo change every block. Doubles
// are used per block, never per sample.
//
// Commands (engine::TransportCmd; applied by the bridge drain, i.e. at the next block start):
//   Play(bars)  Stopped/Paused → from PPQ 0; bars 1–2 (clamped) first run a pre-count from −4·bars to 0 (PreCount:
//               ctx.playing false, BlockBuffers::timing.preCount true, the metronome clicks); playing / pre-count:
//               no-op
//   Continue    Stopped/Paused → Playing from the current position (a pause or a Locate); otherwise no-op. Its start
//               edge is ctx.continuedThisBlock: the song position goes on, not Play's new run from step 1
//   Stop(0)     pause: Playing → Paused, the position is kept; PreCount → Stopped at 0; otherwise no-op
//   Pause(v)    Stop(0); v ≥ 0.5 (the PLAY key's pause) from Playing also fades the looping voices, as on the stock
//               unit (StopAction::PauseLoops, whatever FIRST PRESS CUTS LOOPS says; REPEAT is left alone): they stay
//               silent after Continue until a new hit. v 0 (an offline render's end) leaves them playing
//   Stop(1)     Playing/Paused/PreCount → Stopped, back to step 1, looping voices fade (StopAction::Loops; the engine
//               skips the fade while FIRST PRESS CUTS LOOPS is off); when already Stopped it is the spec's second STOP
//               and acts as Stop(2) (SYN-001; the FX-036 rule)
//   Stop(2)     hard stop: Stopped at 0 and hardStop for one block (voices fade, FX tails are cut) (= HardStop(0))
//   HardStop(1) GATE PLAY's release: the hard stop, and cueStopThisBlock() tells the engine to leave a held XY effect
//               on (XyFx::held); a second STOP in the same drain, before or after it, wins
//   SetTempo    40.0–300.0 BPM on the 0.1 grid (project.tempo); takes effect at the block start, the position is kept
//   Locate(ppq) jumps to ppq ≥ 0 in any state but PreCount (ignored there)
//   startAt     (not a command: the MIDI stage under external sync, plan §9.3) Playing from `ppq` on frame `frame` of
//               the next block at the followed tempo — a MIDI Start (0) / Continue (the master's position) on the
//               frame of the clock tick that follows it. Started while playing it is a restart: the block is a start
//               edge (ctx.startedThisBlock) and restartedThisBlock() (MIDI clock out sends Stop, then Start). `resume`
//               marks a MIDI Continue: its start edge is ctx.continuedThisBlock, as Continue's
//
// Per block (advance): ctx.ppqStart/ppqEnd = [p0, p1) of this block (equal while stopped or paused), ctx.bpm = the
// effective tempo (nudge applied), ctx.barBpm = barBpm(), ctx.playing, ctx.startedThisBlock / stoppedThisBlock
// (Playing entered / left), ctx.continuedThisBlock (that start is a Continue's), ctx.hardStopThisBlock
// (= hardStopThisBlock()).
// The block in which a pre-count reaches 0 is a Playing block with ppqStart < 0 < ppqEnd: playback starts on frame
// startFrame() = frameOf(0, p0, ppqPerFrame) (176,400 frames after a 2-bar pre-count at 120 BPM, 44.1 kHz).
#pragma once

#include "engine/BlockContext.h"

#include <cstdint>

namespace engine::transport
{
enum class StopAction : std::uint8_t
{
    None,
    Loops,      // Stop(1) that left it stopped: the first STOP
    All,        // the hard stop
    PauseLoops  // Pause(1): the PLAY key's pause
};

enum class State : std::uint8_t
{
    Stopped,
    Playing,
    Paused,
    PreCount
};

// External tempo/phase correction (SYN-012): called once per block before the position advances; it may change
// the effective BPM (`bpm`, in and out), request a phase jump in quarters (`phase`, 0 = none) and name the followed
// tempo the effective BPM steers around to hold the phase (`tempo`, 0 = the last one stays). Null = internal clock.
using CorrectionFn = void (*)(void* user, double ppq, double& bpm, double& phase, double& tempo) noexcept;

class Transport
{
public:
    static constexpr int kMaxPreCountBars = 2;

    void prepare(double sampleRate) noexcept;              // Stopped at 0; tempo, nudge and the hook are kept
    void command(const TransportCmd&) noexcept;            // from the bridge drain
    void setTempo(double bpm) noexcept;                    // = SetTempo (ParamChange transport.tempo)
    void setArrangementTempo(double bpm) noexcept;
    void setNudge(int direction, float amount) noexcept;   // SYN-005: tempo × (1 + direction · amount) while ≠ 0
    void setCorrection(CorrectionFn fn, void* user) noexcept
    {
        correction_ = fn;
        correctionUser_ = user;
        rebase();
        syncBpm_ = 0.0;
        syncTempo_ = 0.0;
        updateRate();
    }
    void startAt(double ppq, double frame, double bpm, bool resume = false) noexcept; // above; bpm ≤ 0 keeps the rate
    void advance(BlockContext&) noexcept;                  // fills ctx (ppqStart, ppqEnd, bpm, playing, edges)

    State state() const noexcept { return state_; }
    double ppq() const noexcept { return position(0); }     // the next block's p0
    double bpm() const noexcept { return bpm_; }            // the stored tempo (the display)
    double effectiveBpm() const noexcept
    {
        return (syncBpm_ > 0.0 ? syncBpm_ : bpm_) * (1.0 + nudgeDir_ * static_cast<double>(nudgeAmount_));
    }
    // The tempo a bar lasts at: while a clock is followed, its tempo (the hook's or startAt's) without the steer
    // that holds its phase (the steered one until it names one); else the stored tempo. No nudge (it moves the
    // phase). What a take of bars is sized at.
    double barBpm() const noexcept { return syncBpm_ > 0.0 ? (syncTempo_ > 0.0 ? syncTempo_ : syncBpm_) : bpm_; }
    double barBpmAt(double bpm) const noexcept; // barBpm() once SetTempo(bpm) is in (a followed clock's wins)
    double ppqPerFrame() const noexcept { return ppf_; }    // effective, quarters per frame
    double sampleRate() const noexcept { return sampleRate_; }
    int nudge() const noexcept { return nudgeDir_; }
    float nudgeAmount() const noexcept { return nudgeAmount_; }

    // Edges of the last advance() (one block each).
    StopAction stopAction() const noexcept { return stopEdge_; }
    bool hardStopThisBlock() const noexcept { return stopEdge_ == StopAction::All; }
    // The hard stop is only GATE PLAY's release (HardStop(1)): the engine leaves a held XY effect on.
    bool cueStopThisBlock() const noexcept { return cueStopEdge_ && stopEdge_ == StopAction::All; }
    bool locatedThisBlock() const noexcept { return locatedEdge_; } // the position jumped (Locate, Stop to 0, Play)
    bool preCountThisBlock() const noexcept { return preCountBlock_; } // the block was (entirely) pre-count
    int startFrame() const noexcept { return startFrame_; }          // frame of the start edge (pre-count or startAt)
    double startPpq() const noexcept { return startPpq_; }           // the position on startFrame() (0, or startAt's)
    bool restartedThisBlock() const noexcept { return restartedEdge_; } // started again while it was playing

private:
    void applyTempo(double bpm) noexcept;
    double position(std::int64_t extraFrames) const noexcept; // anchor + frames · ppqPerFrame (Transport.cpp)
    void rebase() noexcept;                   // fold the frames into the anchor (before a rate change)
    void locate(double ppq) noexcept;         // anchor = ppq exactly
    void updateRate() noexcept;               // ppf_ from bpm_, nudge, sample rate (after rebase)
    void stopAtZero() noexcept;

    double sampleRate_ = base::kEngineRate;
    double bpm_ = 120.0;
    double syncBpm_ = 0.0; // the correction hook's tempo, 0 = the stored tempo
    double syncTempo_ = 0.0; // the followed tempo without the steer (the hook's `tempo`, startAt's), 0 = none yet
    int nudgeDir_ = 0;
    float nudgeAmount_ = 0.03f;
    double ppf_ = 120.0 / (60.0 * base::kEngineRate);
    double anchorHi_ = 0.0, anchorLo_ = 0.0;   // anchor PPQ as an unevaluated sum hi + lo
    std::int64_t frames_ = 0;                  // frames advanced since the anchor
    State state_ = State::Stopped;
    bool wasPlaying_ = false;                  // state_ was Playing at the end of the previous block
    StopAction stopPending_ = StopAction::None, stopEdge_ = StopAction::None;
    bool cueStopPending_ = false, cueStopEdge_ = false; // the pending hard stop is only HardStop(1)s
    bool locatedPending_ = false, locatedEdge_ = false, preCountBlock_ = false;
    int startFrame_ = 0;
    double startTarget_ = 0.0, startPpq_ = 0.0; // where a PreCount / startAt begins playing; the last start's position
    bool restartPending_ = false, restartedEdge_ = false, armed_ = false;
    bool continuePending_ = false; // a Continue (or startAt's resume) since the last advance: its start edge resumes
    CorrectionFn correction_ = nullptr;
    void* correctionUser_ = nullptr;
};
} // namespace engine::transport
