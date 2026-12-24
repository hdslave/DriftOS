// Scenes, patterns and queued switching on the audio thread (ported from v1 engine/scene; SCN-001…027, plan §5.1
// step 5).
//
// Resident scenes (SCN-001/002/010): every engine stage keeps per-scene parameter blocks and every scene's samples are
// resident, so a switch is an index change — nothing is copied. Step 5 of the block (after the transport, before the
// sequencer) runs process():
//
//   request(s, p) / cancel()   ← the domain's queue message (applyQueue: value = s × kPatterns + p; see kQueue*)
//   process(ctx, timing, …)    → BlockBuffers::timing {scene, pattern, patternStartPpq, boundary, sceneChanged}
//                              → Mixer::setScene / setPatternMuteSolo at the boundary frame (SCN-012)
//                              → Transport SetTempo with the new scene's BPM (SCN-004, policy APPLY)
//                              → EngineEvent SwitchDone (value = s × kPatterns + p) for the message thread
//   state() / stepAt()         → the playhead feed {scene, pattern, step, pendingScene, pendingPattern} (SCN-022)
//
// Boundary contract (read by the sequencer for its split):
//   - A pattern "pass" is [patternStartPpq, patternStartPpq + length × 0.25). timing.patternStartPpq is the start of the
//     pass that contains the block start p0 (wraps without a switch are not boundaries: step s of the pass sits at
//     patternStartPpq + s × 0.25, the sequencer wraps at `length`).
//   - Next boundary B ≥ p0 (all relative to the current pass, never absolute PPQ), by PATTERN QUANTIZE
//     (model::QuantizeUnit): OFF = p0 (the next block start), STEP = next multiple of 0.25, BEAT = of 1.0, BAR = of
//     4.0, each at most the pass end, PATTERN = the pass end (= patternStartPpq when p0 is exactly the start of a
//     pass). A queued switch lands in this block when p0 ≤ B < p1 (half-open, like the
//     sequencer's events); timing.boundary = {true, frameAt(B), B}.
//   - With a boundary, timing.scene / pattern / patternStartPpq already describe the NEW pattern (valid from
//     boundary.frame on); frames [0, boundary.frame) keep the previous block's values (the sequencer's own memory, or
//     previous()). RESTART (default, SCN-025): the new pass starts at B (its step 1 on boundary.frame). CONTINUE: the
//     step position is kept modulo the new length (patternStartPpq = B − (position mod new length)).
//   - Frame of a PPQ t in the block: frameAt(t, p0, ppqPerFrame) = ⌊(t − p0) / ppqPerFrame + 1e-6⌋ (the epsilon only
//     absorbs double rounding of an exact frame; the sequencer should use the same helper).
//   - Stopped or in the pre-count (nothing plays a pattern): a switch is immediate (SCN-024), at the next block start,
//     with boundary.has = false. Play from the top (start edge with p0 ≤ 0, incl. the pre-count's negative PPQ)
//     anchors the pass at PPQ 0; Continue keeps the pass phase; a locate backwards steps back whole passes.
//
// Mute latch (freesp16): the UI arms per-track mutes / unmutes (setMuteArm, bridge::MuteArmMsg); they land at the end of
// the playing pass, whatever the pattern length (4–128 steps), or at an earlier queued switch (PATTERN QUANTIZE STEP /
// BEAT / BAR, a chain step), in the scene that plays from that frame. SwitchResult::latched carries them (the engine
// sets the mixer strips' mute at r.frame, the 128-sample mute ramp starts there) and process() pushes EngineEvent
// MuteLatch (kLatchLanded) so the message thread writes the same mutes into the model. Arming while
// stopped is the UI's business (it mutes at once); a stop with tracks armed cancels them (kLatchCanceled; the
// pre-count keeps them: the pass starts after it). Re-arming a track replaces its action.
//
// Our assumptions: the scene BPM is sent as SetTempo when the switch happens, so it governs from
// the next block start (≤ 64 frames, 1.45 ms after the boundary); a scene without a BPM keeps the running tempo; with
// setSwitchable(false) new requests are ignored and a queued switch waits until switching is allowed again.
//
// Real-time: everything here is noexcept, allocation-free, O(1) per block (a few compares and one boundary
// computation).
#pragma once

#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/EngineEvent.h"
#include "model/Enums.h"
#include "model/MusicTime.h"

#include <array>
#include <cstdint>

namespace engine::seq
{
using SwitchUnit = model::QuantizeUnit; // PATTERN QUANTIZE (project.patternQuantize), default Pattern (SCN-020)
struct SwitchState { std::uint8_t scene, pattern; std::int8_t pendingScene, pendingPattern; double patternStartPpq; };

constexpr int kPatterns = base::kPatterns, kMaxSteps = base::kStepsPerPattern;
constexpr int kDefaultLength = 16; // lint-ok: the model's default pattern length (model::Pattern::length)
constexpr double kQuartersPerStep = model::musictime::kQuartersPerStep; // 4/4 only (SEQ-002)
constexpr double kQuartersPerBeat = 1.0, kQuartersPerBar = model::musictime::kQuartersPerBar;

// Queue values (applyQueue). A request s × kPatterns + p may add kQueueApplyBpm: "apply the new scene's BPM at this
// switch" whatever the policy (the ASK popup answered yes, SCN-005).
constexpr int kQueueCancel = -1, kQueueBlock = -2, kQueueUnblock = -3, kQueueApplyBpm = 256;
static_assert(kScenes * kPatterns <= kQueueApplyBpm);

// Mute latch actions for armMute(): what the track does at the end of the playing pass; kMuteArmCancelAll
// (any track) disarms every track without an event.
constexpr int kMuteArmNone = 0, kMuteArmMute = 1, kMuteArmUnmute = 2, kMuteArmCancelAll = -1;

// The grid of a PATTERN QUANTIZE unit in quarters (`lenQ` = the pass length). OFF switches at the next block start; its
// grid here is a step (the pass-start tolerance of the boundary arithmetic only). The record grids finer than a step
// are PAD QUANTIZE's: engine/bridge/ParamApply.cpp clamps PATTERN QUANTIZE to its first five values (one of them in a
// damaged file switches as PATTERN); the cases here only keep the switch complete.
constexpr double unitQuarters(SwitchUnit u, double lenQ) noexcept
{
    switch (u)
    {
        case SwitchUnit::Off:
        case SwitchUnit::Step:
        case SwitchUnit::ThirtySecond:
        case SwitchUnit::SixteenthTriplet:
        case SwitchUnit::EighthTriplet:
        case SwitchUnit::Eighth: return kQuartersPerStep;
        case SwitchUnit::Beat: return kQuartersPerBeat;
        case SwitchUnit::Bar: return kQuartersPerBar;
        case SwitchUnit::Pattern: break;
    }
    return lenQ;
}

// The sequencer's rounding, also used to predict a boundary beyond this block.
constexpr int framesUntil(double t, double p0, double ppqPerFrame) noexcept
{
    if (! (ppqPerFrame > 0.0))
        return 0;
    const double f = (t - p0) / ppqPerFrame + 1e-6;
    constexpr int limit = 1 << 30;
    return ! (f > 0.0) ? 0 : (f >= limit ? limit : static_cast<int>(f));
}

// Frame of PPQ `t` inside a block that starts at `p0`, clamped to the block.
constexpr int frameAt(double t, double p0, double ppqPerFrame) noexcept
{
    const int i = framesUntil(t, p0, ppqPerFrame);
    return i > kBlockFrames - 1 ? kBlockFrames - 1 : i;
}

// What one block's process() changed (for the side effects and for tests).
struct SwitchResult
{
    bool switched = false;      // a switch happened this block (at `frame`)
    bool sceneChanged = false;  // … and it changed the scene
    bool masksChanged = false;  // the pattern mute/solo masks to send to the mixer (at `frame`)
    int frame = 0;
    float tempo = 0.0f;         // > 0: SetTempo to send (scene BPM, SCN-004)
    bool latched = false;       // mute latch: the armed mutes land this block (at `frame`, in the current scene)
    bool latchCanceled = false; // the transport stopped with tracks armed: they were dropped
    std::uint16_t latchedMute = 0, latchedUnmute = 0; // the tracks the latch mutes / unmutes
    bool latchToPattern = false; // MUTE / SOLO MEMORY = PATTERN: into the playing pattern's mutes, else the tracks'
};

class ScenePatternSwitcher
{
public:
    ScenePatternSwitcher() noexcept { reset(); }
    void reset() noexcept; // scene 1 pattern 1, nothing pending, defaults (kDefaultLength, no masks, PATTERN, RESTART,
                           // APPLY)

    // ---- from the FIFO drain (audio thread, step 1) ----
    void request(int scene, int pattern) noexcept { request(scene, pattern, false); }
    void request(int scene, int pattern, bool applyBpm) noexcept; // the current pattern again = cancel (SCN-021)
    // The chain's / the arranger's request: it lands on the current pass end whatever PATTERN QUANTIZE is (OFF would
    // land on the next block start, before the pass end the requester found in this block).
    void requestAtPassEnd(int scene, int pattern) noexcept;
    // An opened project's selection: its saved tempo stays, not the scene's own.
    void restore(int scene, int pattern) noexcept;
    void cancel() noexcept;                                       // SCN-021
    void applyQueue(float value) noexcept;                        // a scene.queue value (kQueue*)
    void setSwitchable(bool) noexcept;                            // SCN-023: false while SAMPLING/EDIT is open
    void setUnit(SwitchUnit) noexcept;
    void setContinue(bool) noexcept;                              // SCN-025: false = RESTART (default)
    void setSceneBpm(int scene, float bpmOrZero) noexcept;        // SCN-004: 0 = the scene has no BPM
    void setFollowSceneBpm(bool) noexcept;                        // policy APPLY (ASK / IGNORE: false)
    void setPatternLength(int scene, int pattern, int steps) noexcept; // 1–128 (the UI enforces 4–128)
    void setPatternMuteSolo(int scene, int pattern, std::uint16_t mute, std::uint16_t solo) noexcept; // SCN-011/012
    void armMute(int track, int action) noexcept; // mute latch: a kMuteArm* action for track 0–15
    void setMuteArm(std::uint16_t changed, std::uint16_t mute, std::uint16_t unmute, bool toPattern = false) noexcept;
    void cancelMuteArm() noexcept;                // disarm every track (no event)

    // ---- step 5 ----
    // Advances the switch state over the block [ctx.ppqStart, ctx.ppqEnd) and fills `timing` (scene, pattern,
    // patternStartPpq, boundary, sceneChanged; preCount is read — the transport fills it in step 3).
    SwitchResult advance(const BlockContext& ctx, BlockBuffers::Timing& timing) noexcept;

    // advance() plus its side effects: the mixer's scene and pattern masks at the switch frame, SetTempo, SwitchDone.
    // Transport: command(const TransportCmd&); Mixer: setScene(int, int), setPatternMuteSolo(u16, u16, int);
    // Events: pushEvent(const EngineEvent&) (an EventSink). Templates so tests can pass fakes.
    template <class Transport, class Mixer, class Events>
    SwitchResult process(const BlockContext& ctx, BlockBuffers::Timing& timing, Transport& transport,
                         Mixer& mixer, Events& events) noexcept
    {
        const SwitchResult r = advance(ctx, timing);
        if (r.sceneChanged)
            mixer.setScene(state_.scene, r.frame);
        if (r.masksChanged)
            mixer.setPatternMuteSolo(mute_[state_.scene][state_.pattern], solo_[state_.scene][state_.pattern], r.frame);
        if (r.tempo > 0.0f)
            transport.command(TransportCmd {TransportCmd::SetTempo, static_cast<double>(r.tempo)});
        if (r.switched)
        {
            EngineEvent e {};
            e.kind = EngineEvent::Kind::SwitchDone;
            e.step = static_cast<std::uint8_t>(r.frame);
            e.value = static_cast<std::int16_t>(state_.scene * kPatterns + state_.pattern);
            events.pushEvent(e);
        }
        if (r.latched || r.latchCanceled) // after SwitchDone: the message thread's current pattern is the new one
        {
            EngineEvent e {};
            e.kind = EngineEvent::Kind::MuteLatch;
            e.scene = static_cast<std::int8_t>(state_.scene);
            e.pattern = static_cast<std::int8_t>(state_.pattern);
            e.step = static_cast<std::uint8_t>(r.frame);
            e.origin = r.latchCanceled ? EngineEvent::kLatchCanceled : EngineEvent::kLatchLanded;
            e.value = static_cast<std::int16_t>(r.latchedMute);
            e.unmuted = r.latchedUnmute;
            events.pushEvent(e);
        }
        return r;
    }

    // ---- reads (audio thread; the playhead feed is published by step 14) ----
    const SwitchState& state() const noexcept { return state_; }
    const SwitchState& previous() const noexcept { return previous_; } // before this block's switch (the split)
    int patternLength(int scene, int pattern) const noexcept { return length_[scene & kSceneMask][pattern & kPatternMask]; }
    int currentLength() const noexcept { return length_[state_.scene][state_.pattern]; }
    std::uint16_t patternMute(int scene, int pattern) const noexcept { return mute_[scene & kSceneMask][pattern & kPatternMask]; }
    std::uint16_t patternSolo(int scene, int pattern) const noexcept { return solo_[scene & kSceneMask][pattern & kPatternMask]; }
    float sceneBpm(int scene) const noexcept { return sceneBpm_[static_cast<std::size_t>(scene & kSceneMask)]; }
    // The SCENE BPM the queued switch sends as SetTempo when it lands (0 = none, or no switch queued).
    float queuedSceneBpm() const noexcept
    {
        if (state_.pendingScene < 0)
            return 0.0f;
        const float bpm = sceneBpm(state_.pendingScene);
        return bpm > 0.0f && takesSceneBpm() ? bpm : 0.0f;
    }
    bool continues() const noexcept { return continue_; }
    bool followsSceneBpm() const noexcept { return followBpm_; }
    SwitchUnit unit() const noexcept { return unit_; }
    std::uint16_t armedMute() const noexcept { return armMute_; }     // mute latch: tracks armed to mute
    std::uint16_t armedUnmute() const noexcept { return armUnmute_; } // … and to unmute
    bool switchable() const noexcept { return switchable_; }
    // The step (0-based, within the current pattern) at transport position `ppq`; 0 before the pass starts.
    int stepAt(double ppq) const noexcept;
private:
    static constexpr int kSceneMask = kScenes - 1, kPatternMask = kPatterns - 1;
    static_assert((kScenes & kSceneMask) == 0 && (kPatterns & kPatternMask) == 0);
    double nextBoundary(double p0) const noexcept;
    bool takesSceneBpm() const noexcept { return ! keepBpm_ && (followBpm_ || applyBpm_); }
    void switchTo(double at, int frame, SwitchResult& r) noexcept;
    void latchMutes(int frame, SwitchResult& r) noexcept; // the armed mutes into the result at `frame`
    double lengthQuarters(int scene, int pattern) const noexcept
    {
        return static_cast<double>(length_[scene][pattern]) * kQuartersPerStep;
    }

    SwitchState state_ {}, previous_ {};
    bool applyBpm_ = false;          // the pending request carries kQueueApplyBpm
    bool keepBpm_ = false;           // the pending request restores an opened project's selection (restore)
    bool atPassEnd_ = false;         // the pending request lands on the pass end (requestAtPassEnd)
    bool switchable_ = true, continue_ = false, followBpm_ = true;
    bool masksDirty_ = true;         // the current pattern's masks changed (or never sent): send at the next block
    SwitchUnit unit_ = SwitchUnit::Pattern;
    std::array<float, kScenes> sceneBpm_ {};
    std::uint8_t length_[kScenes][kPatterns] {};
    std::uint16_t mute_[kScenes][kPatterns] {}, solo_[kScenes][kPatterns] {};
    std::uint16_t armMute_ = 0, armUnmute_ = 0; // mute latch: the armed tracks (disjoint)
    bool latchToPattern_ = false;               // … and where they land (MUTE / SOLO MEMORY)
};
} // namespace engine::seq
