// Live sampling while the sequencer plays (SMP-020…027; ported from v1 engine/sampling/LiveSampler). Audio thread
// only, O(1) per block, no allocation.
//
// One LiveSampler is one track's lane: its take, its LOOP AFTER REC loop and its OVERDUB. The SamplingStage keeps one
// per track (bind()), so takes on several tracks record, finish and loop at the same time, each published in its own
// CaptureStatus::lane(). A take's input (setInput(), fixed at arm()) says what of the ring it is: a stereo input both
// channels, a mono one one channel of the ring's pair (FinishedTake channels / side: LINE IN L the left, LINE IN R the
// right), so tracks with LINE IN L and LINE IN R record from one ring at the same time.
//
//   arm(scene, track)          Armed: short RETRO takes end at the latest completed bar (or beat for sub-bar takes),
//                              once that grid has captured some input. Forward takes and 8-bar RETRO use the next
//                              PATTERN QUANTIZE boundary, including a queued switch where one lands.
//                              A pad arm starts a forward take immediately while stopped and out of count-in.
//   schedule(…)                before the PerfStage and the router: Armed + a boundary → Recording with the ring window
//                              start = head + frame + latency (SMP-027: LINE IN arrives `latency` frames after the
//                              transport frame it belongs to; 0 for RESAMPLE). Quantized RETRO ends on that frame.
//                              It finds the previous grid frame in the continuous transport history. Forward takes,
//                              OFF, steered clocks and missing history use beats × 60 / barTempo × fs rounded once.
//                              A take is Done once the ring reaches its end. disarm() while a forward take records
//                              ends it as it began, on the next PATTERN QUANTIZE boundary (endOnBoundary(): OFF or a
//                              stopped transport = at once; REC LENGTH when that comes first). A window that begins
//                              before the ring's first frame (REC soon after the ring started) keeps its place:
//                              start < 0, and the services fill those frames with silence, so the take still ends on
//                              the boundary.
//                              LoopPending + a boundary → one On of the track at that frame with the locks START = LOOP
//                              START = margin + nudge, LENGTH = the take, LOOP on, PITCH 0, REVERSE off, and STRETCH
//                              off while the bars' tempo is the take's; at another tempo no STRETCH lock, so the
//                              track's TIME STRETCH plays it (the take lands with one on and its BPM in a sidecar)
//                              (the take buffer starts one beat — `margin` — before the window) → Looping.
//                              PLAY (a new run from step 1: after a STOP that cut no loops, a restart) while Looping
//                              → LoopPending: the loop starts again on the first boundary, in time with the bars. A
//                              STOP that cuts loops sends it there at once (stopPlayback). The PLAY-key pause fades
//                              the loop and leaves its position for Continue (also MIDI Continue), so the loop
//                              keeps its place in the bars (rejoin): on the start's frame the rest of its window from
//                              where its own grid (where it started plus whole loops) is, then whole from its next
//                              pass; on a pass, whole at once.
//                              Looping, the bars' tempo moved to or from the take's → the same note again at the
//                              loop's next pass in the bars (where it started plus whole loops, so its phrase stays
//                              put; not mid-loop), with or without the STRETCH lock; a stretched loop follows later
//                              changes through the track's TIME STRETCH, with no new note. It takes no OVERDUB
//                              (CaptureStatus::liveStretched), and its replacement waits for that pass.
//   afterWrite(head)           after the ring write: Recording and head ≥ end → Done (the window is complete) and
//                              its FinishedTake record in the status, from which the services build the take buffer a
//                              beat later (its trailing margin). arm() in that beat (REC again) leaves the record, so
//                              the finished take is still built.
//   takeReady(track, seq)      the take buffer of take `seq` is installed in the track's sample slot (posted before
//                              this call, FIFO order) → LoopPending when LOOP AFTER REC is on (SMP-023). A buffer that
//                              is late simply waits for the next boundary — never mid-step.
//   setNudge(frames)           SMP-024: ±1 frame … ±1 beat (clamped to the margin), moves the window only (no copy);
//                              while Looping the loop restarts with the new window at the next boundary.
//
//   publishNext(…)             every block, after schedule(): the take REC would grab, as a latency-compensated
//                              ring frame and the REC LENGTH in frames and bars.
//
// REC LENGTH (A p.14–15, v2): 1/4, 1/2, 1, 2, 4, 8, 16, 32 beats (LIVE SAMPLING's 1/4 BAR … 8 BARS), or MANUAL — the
// take runs until the boundary after disarm(), at most kMaxLiveSeconds (64 s; RETRO has no MANUAL: it takes 32 beats).
// A length that would pass kMaxLiveSeconds is halved until it fits (8 bars: 4 below 30 BPM, 2 below 15, which a
// followed MIDI clock reaches; 4 bars: 2 below 15).
#pragma once

#include "base/rt/CaptureHub.h"
#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/notes/NoteEvent.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "model/Enums.h"
#include "model/InputCodes.h"

#include <array>
#include <cstdint>

namespace engine::notes
{
class NoteRouter;
}

namespace engine::taps
{
using base::capture::CaptureStatus;
using base::capture::LiveState;
using base::capture::LiveStart;

struct LiveStartPoint
{
    int frame = -1;
    double ppq = -1.0;
};
LiveStartPoint forwardLiveStart(const BlockContext& ctx, const BlockBuffers::Timing& timing, int patternSteps,
                                LiveStart start) noexcept;

// The frame (0 … kBlockFrames − 1) of the first PATTERN QUANTIZE boundary in this block, −1 when none (stopped,
// pre-count). OFF = frame 0 (now); a queued pattern switch landing in the block is the boundary. The frame is the one
// the sequencer plays the boundary on (seq::frameAt), never earlier than the transport's start edge.
int boundaryFrame(const BlockContext& ctx, const BlockBuffers::Timing& timing, seq::SwitchUnit unit,
                  int patternSteps) noexcept;
// The PPQ of the next PATTERN QUANTIZE boundary at or after this block's start: the one boundaryFrame() finds once it
// is in the block, or a queued switch's if that comes first. In the pre-count: PPQ 0, where playback starts; paused
// (or located while stopped): where it is once PLAY continues from here, in the pass the switcher then re-anchors;
// stopped at the top: the first frame of PLAY.
double nextBoundaryPpq(const BlockContext& ctx, const BlockBuffers::Timing& timing, seq::SwitchUnit unit,
                       int patternSteps) noexcept;
// REC QUANTIZE (SAMPLING/EDIT): the frame of the first multiple of `beats` quarter notes from the pass start in this
// block, capped at the pass end, −1 when none. A queued pattern switch landing here is one too. beatsLeft = quarter
// notes from this block's start to that boundary (0 … beats), −1 when stopped or in the pre-count.
int gridFrame(const BlockContext& ctx, const BlockBuffers::Timing& timing, double beats, int patternSteps,
              double& beatsLeft) noexcept;

// REC LENGTH of live sampling in beats (quarter notes); index kLiveManual = MANUAL.
inline constexpr std::array<double, 8> kLiveBeats {0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0, 32.0}; // lint-ok: beat values
inline constexpr int kLiveManual = static_cast<int>(kLiveBeats.size());
inline constexpr int kDefaultLiveLength = 4; // 4 beats = 1 bar
inline constexpr double kMaxLiveSeconds = 64.0;
// Frames of `beats` quarter notes at `bpm` (rounded to the nearest frame).
std::int64_t beatsToFrames(double beats, double bpm, double sampleRate) noexcept;

// A short RETRO window ends at a transport grid point, expressed in the ring before input latency.
struct RetroBoundary
{
    std::int64_t at = -1;
    double ppq = -1.0;
    double bpm = 0.0;
    bool completed = false;
};

// The transport's tempo history a RETRO window is measured in: one anchor per tempo change in a continuous run. No
// per-sample storage or unbounded search. The lanes of a SamplingStage share one (remembered once a block).
struct TempoHistory
{
    struct Point
    {
        double ppq = 0.0, framesPerBeat = 0.0;
        std::int64_t frame = 0;
        int first = 0;
    };
    static constexpr unsigned kPoints = 64;
    std::array<Point, kPoints> points {};
    unsigned next = 0, count = 0;
    double lastPpq = 0.0, lastBpm = 0.0;
    std::int64_t nextHead = 0;
    // Every block, before the lanes' schedule(): the block's tempo (a re-anchor at least every maxFrames).
    void remember(const BlockContext& ctx, std::int64_t head, double sampleRate, std::int64_t maxFrames) noexcept;
    void clear() noexcept { count = 0; }
    const Point& at(unsigned i) const noexcept { return points[(next + kPoints - count + i) % kPoints]; }
};

struct LiveTake
{
    std::int64_t start = -1, length = 0; // ring window [start, start + length)
    std::int32_t nudge = 0;
    bool loopAfterRec = false;
    std::uint8_t track = 0;
};

class LiveSampler
{
public:
    void prepare(double sampleRate) noexcept;
    void reset() noexcept; // Idle (a new hub); the lane keeps its track
    // A SamplingStage's lane: its track, the stage's take counter (liveSeq across the lanes) and its tempo history
    // (the stage remembers it; null = the lane's own, remembered in schedule()).
    void bind(int track, std::uint32_t* seqCounter, TempoHistory* tempo) noexcept;

    // ---- audio thread (the bridge's typed setters) ----
    void setMode(bool on) noexcept; // SMP-020; off disarms an armed track (a running take completes)
    bool mode() const noexcept { return mode_; }
    void setLengthIndex(int index) noexcept; // fixed lengths, MANUAL, TRACK CYCLE
    int lengthIndex() const noexcept { return lengthIndex_; }
    bool trackCycleMode() const noexcept { return lengthIndex_ == base::capture::kLiveTrackCycle; }
    bool needsTrackCycleBoundary() const noexcept
    {
        return state_ == LiveState::LoopPending || state_ == LiveState::Looping ? cycleTake_ : trackCycleMode();
    }
    void setLoopAfterRec(bool on) noexcept { loopAfterRec_ = on; }
    void setRetro(bool on) noexcept { retro_ = on; }
    bool retro() const noexcept { return retro_; }
    // The track's SOURCE for its next take (model/InputCodes.h; RESAMPLE = kCodeSpecial, a track): fixed at arm().
    void setInput(int code) noexcept;
    int input() const noexcept { return input_; }
    int takeInput() const noexcept { return takeInput_; } // the take's (armed, recording or last)
    // id: the app's number for this REC, echoed in CaptureStatus liveArmAck whether the arm is taken or refused.
    // now: start at once while the transport is stopped (a pad, see the header).
    void arm(int scene, int track, std::uint32_t id = 0, bool now = false,
             LiveStart start = LiveStart::Follow) noexcept;
    LiveStart armedStart() const noexcept { return retro_ ? LiveStart::Follow : armedStart_; }
    // An arm the SamplingStage refuses (another track records from another input pair): only the echo.
    void refuseArm(std::uint32_t id) noexcept;
    // Armed by a pad: a stopped transport starts the take in this block.
    bool startsNow() const noexcept { return state_ == LiveState::Armed && now_; }
    // Armed, recording or capturing an OVERDUB: the ring's input pair is this lane's (SamplingStage).
    bool inFlight() const noexcept
    {
        return state_ == LiveState::Armed || state_ == LiveState::Recording || capturingOverdub();
    }
    // Armed → Idle; Recording → the take ends on the next PATTERN QUANTIZE boundary (a shorter take; MANUAL's end).
    void disarm() noexcept;
    // Fade a looping take into LoopPending. A PLAY-key pause keeps the phrase position for Continue.
    // A STOP restarts at the first boundary. An unfinished overdub is canceled.
    void stopPlayback(bool paused = false) noexcept;
    void setNudge(std::int32_t frames) noexcept;
    void setOverdub(bool on, int scene, int track) noexcept;
    bool capturingOverdub() const noexcept
    {
        return overdub_ == base::capture::OverdubState::Armed || overdub_ == base::capture::OverdubState::Recording;
    }
    // A replacement buffer restarts a running loop on the next boundary.
    void takeReady(int track, std::uint32_t seq, bool atLoopWrap = false) noexcept;
    void unload(int track) noexcept; // the take's track was unloaded / replaced: no more loop triggers

    // ---- before the PerfStage and the router ----
    // A bound lane shares the stage's tempo history. Only takes, loops and status changes need a visit.
    bool needsSchedule() const noexcept
    {
        return (state_ != LiveState::Idle && state_ != LiveState::Done) || capturingOverdub() || statusDirty_;
    }
    // The latest completed beat/bar, or the next one if current input history has none.
    RetroBoundary rollingRetro(const BlockContext& ctx, std::int64_t head, std::int64_t validFrom) noexcept;
    // frame = boundaryFrame() of this block (−1 none); head = ring head at the block start; latency = frames the source
    // lags the transport (SMP-027). router null = no loop trigger (tests).
    // forwardBpm: the bars' tempo a forward take starting in this block lasts at (> 0 when a switch here sets one:
    // BlockBuffers::Timing::Boundary::barBpm); 0 = ctx.barTempo(). RETRO's window is history: ctx's.
    void schedule(const BlockContext& ctx, int frame, std::int64_t head, int latency, notes::NoteRouter* router,
                  CaptureStatus* status, double gridPpq = -1.0, double forwardBpm = 0.0,
                  const RetroBoundary& rolling = {}, double cycleBeats = 0.0) noexcept;
    // Every block, after schedule(): the next take's window for the view (CaptureStatus liveNextAt / liveNextLength /
    // liveNextBars). frame = scheduled frame this block, or -1 to predict from boundaryPpq.
    // nextBpm: the bars' tempo from that boundary on (> 0 when a switch there sets one); 0 = ctx.barTempo().
    void publishNext(const BlockContext& ctx, double boundaryPpq, std::int64_t head, int latency, CaptureStatus* status,
                     int frame = -1, double nextBpm = 0.0, const RetroBoundary& rolling = {},
                     double cycleBeats = 0.0, bool perLane = false) const noexcept;
    // ---- after the ring write ----
    void afterWrite(std::int64_t head, CaptureStatus* status) noexcept
    {
        if (overdub_ == base::capture::OverdubState::Recording && head >= overdubStart_ + take_.length)
            finishOverdub(status);
        if (state_ == LiveState::Recording && (take_.length < 0 || head >= take_.start + take_.length))
            finishRecording(head, status);
    }

    LiveState state() const noexcept { return state_; }
    const LiveTake& take() const noexcept { return take_; }
    std::uint32_t seq() const noexcept { return seq_; }
    std::int32_t margin() const noexcept { return margin_; }
    std::int64_t lastLoopFrame() const noexcept { return loopFrame_; }
    int scene() const noexcept { return scene_; }
    int track() const noexcept { return take_.track; }

private:
    void finishOverdub(CaptureStatus* status) noexcept;
    void finishRecording(std::int64_t head, CaptureStatus* status) noexcept;
    void publish(CaptureStatus* s) const noexcept;
    // disarm()'s end of the recording take: on `frame`, this block's boundary (-1: none yet), at PPQ gridPpq (< 0:
    // none known); at once with the transport stopped.
    void endOnBoundary(const BlockContext& ctx, int frame, std::int64_t head, int latency, double gridPpq) noexcept;
    // The REC LENGTH in beats at `bpm`, halved while it would pass kMaxLiveSeconds; 0 = MANUAL (not RETRO).
    double takeBeats(double bpm, double cycleBeats) const noexcept;
    double requestedBeats(double cycleBeats) const noexcept;
    bool startLoop(const BlockContext& ctx, int frame, std::int64_t head, notes::NoteRouter* router) noexcept;
    void rejoin(const BlockContext& ctx, std::int64_t head, notes::NoteRouter* router) noexcept;
    bool pushLoop(int frame, std::int64_t skip, bool stretch, notes::NoteRouter* router) noexcept;
    double nextPassPpq(double from) const noexcept;
    int nextPassFrame(const BlockContext& ctx) const noexcept;
    const TempoHistory& tempo() const noexcept { return sharedTempo_ != nullptr ? *sharedTempo_ : ownTempo_; }
    std::int64_t windowFrames(double& beats, double bpm, double gridPpq, std::int64_t end,
                              double cycleBeats) const noexcept;
    // A mono take input's channels / side as the FinishedTake and the OVERDUB record them.
    static int channelsOf(int code) noexcept;

    TempoHistory ownTempo_ {};
    TempoHistory* sharedTempo_ = nullptr; // bind(): the stage's
    std::uint32_t* seqCounter_ = nullptr; // bind(): the stage's take counter (null: seq_ + 1)

    double sampleRate_ = 44100.0;
    bool mode_ = false, loopAfterRec_ = false, retro_ = false;
    int lengthIndex_ = kDefaultLiveLength;
    bool cycleTake_ = false;
    LiveState state_ = LiveState::Idle;
    LiveTake take_ {};
    RetroBoundary lastRetroBeat_{}, lastRetroBar_{};
    int scene_ = 0;
    std::int32_t margin_ = 0;       // one beat at the take's tempo
    std::int32_t pendingNudge_ = 0; // the last setNudge (applies to the next or running take)
    double bpm_ = 120.0;            // the take's tempo: ctx.barTempo() at its start
    bool stretched_ = false;        // the loop started at another tempo than the take's: the track's TIME STRETCH
    double loopPpq_ = 0.0;          // the song position the loop started at
    double loopBeats_ = 0.0;        // the loop's length in the bars (the take's beats)
    bool pausedLoop_ = false;       // a PLAY-key pause faded the loop but kept its position for Continue
    bool remainder_ = false;        // Looping on a rejoin's remainder: whole again at its next pass (rejoin())
    double passPpq_ = 0.0;          // that pass in the bars
    std::int64_t passAt_ = -1;      // its ring frame: exact when plain; at the Continue's tempo when stretched
    float bars_ = 1.0f;
    float beats_ = 0.0f;            // the beats the take runs for (REC LENGTH, a stop on the grid); 0 = off the grid
    bool stopping_ = false;         // disarm() while recording: the take ends on the next boundary
    double startPpq_ = -1.0;        // the boundary the forward take began on; -1 = none, or the run it belongs to ended
    bool tempoMoved_ = false;       // the bars' tempo left the take's while it recorded
    LiveStart armedStart_ = LiveStart::Follow;
    bool now_ = false;              // armed by a pad (startsNow)
    int input_ = 0;                 // setInput(): the track's input for its next take
    int takeInput_ = 0;             // the take's input (arm)
    int overdubInput_ = 0;          // the OVERDUB's input (setOverdub)
    std::uint32_t seq_ = 0;
    std::uint32_t armAck_ = 0; // the last arm()'s id
    std::int64_t loopFrame_ = -1;
    std::int64_t maxFrames_ = 0;
    base::capture::OverdubState overdub_ = base::capture::OverdubState::Idle;
    std::int64_t overdubAt_ = -1, overdubStart_ = -1;
    bool replaceOnWrap_ = false;
    std::int64_t replaceAt_ = -1;
    std::uint32_t overdubSeq_ = 0;
    std::int32_t overdubNudge_ = 0;
    bool retroTake_ = false;
    bool statusDirty_ = true;
    // The loop note's locks (valid while the router uses them: this block).
    notes::LockSet locks_ {};
    std::array<float, model::kLockSlotCount> lockValues_ {};
    std::array<std::uint8_t, model::kLockSlotCount> lockChange_ {};
};
} // namespace engine::taps
