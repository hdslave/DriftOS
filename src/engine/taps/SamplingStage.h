// Sampling and live sampling in the engine block (SMP-001…010, SMP-020…027; ported from v1
// engine/sampling/SamplingStage, plan §5.1 step 13 "sampling taps, recorder ring"). One member of the engine; three
// calls per block:
//
//   input(b)        after the input drain: InputStage (soft limiter, clip, meter); BlockBuffers::inputL/R become the
//                   monitored input (the SOURCE's channels, LINE IN while it resamples) for the input monitor, the
//                   meters and the BPM detection
//   schedule(…)     before the PerfStage and the router: live sampling boundaries (start, the loop-after-rec On) and
//                   the REC QUANTIZE boundary of a waiting take
//   capture(…)      step 13: the SOURCE block — a model/InputCodes.h input (post-limiter) or RESAMPLE (the master after
//                   its fader, OutputRouter's tap) — into the capture ring; the REC THRESHOLD / LENGTH state machine;
//                   the status for the services
//
// The capture ring lives in the base::capture::CaptureHub the services install (install()). Without a hub nothing is
// captured: a REC waits in standby (the services post the hub and the REC together, so both can arrive in the same
// drain); a replaced hub cancels the running take. The ring is written every block from its installation on (live
// sampling and PRE-ROLL need the past), whatever the state.
//
// Sampling state machine (SMP-002/005):
//   rec(true)    Idle / Done → Standby (takeSeq + 1; SOURCE, THRESHOLD, LENGTH, QUANTIZE are fixed from here)
//   Standby      QUANTIZE n beats → Recording at the next multiple of n beats of the pattern pass (gridFrame, capped
//                      at the pass end), latency compensated; stopped → waits for PLAY
//                OFF   → Recording at frame 0 of this block's capture
//                dB    → Recording at the first frame whose |x| exceeds the threshold, minus PRE-ROLL
//                PLAY  → Recording at the sequencer start edge, latency compensated
//   Recording    REC LENGTH n bars (1–8): end = start + n × 4 × 60 / BPM × fs exactly (BPM at the start:
//                ctx.barTempo(), a followed clock's without its phase steer) → Done
//                REC LENGTH OFF: rec(false) ends it, at the latest kOffSeconds (32 s) after the start (A p.83)
//                any take ends at kMaxTakeSeconds (64 s)
//   rec(false)   Standby → Cancelled; Recording → Done (end = now)
//   drop(s, t)   (ours) Standby or Recording of that take → Cancelled: the take is thrown away
// Live sampling (SMP-020…027): one LiveSampler lane per track, so pads on several tracks record at the same time, each
// from its own input (setLiveInput: LINE IN L on one track, LINE IN R on another). In live mode the ring records the
// SOURCE's whole pair (LINE IN, a USB pair, or RESAMPLE's master) and a mono take reads its channel of it, so tracks
// on one pair record together; an arm from another pair while a take is armed, recording or overdubbing is refused
// (only its echo). While nothing is in flight the ring follows the SOURCE (the screen's track's input; an arm takes
// its own). The ring's pair is fixed while a take is armed, records or overdubs.
// Latency (SMP-027): an input lags the transport by the engine's input block (kBlockFrames) + the device's input
// latency (setInputLatency); synced starts (PLAY, QUANTIZE, live boundaries) add it. RESAMPLE lags only by the master
// path's own delay (setResampleLatency, every block: the MASTER FX's look-ahead, the analog filter's loop on MASTER),
// so a take synced to a bar begins with that bar's first frame as the master plays it; 0 when nothing delays it.
//
// Threads: audio thread only. No allocation, no lock, no I/O. Budget ≤ 2.5 k A9 cycles per block.
#pragma once

#include "base/rt/CaptureHub.h"
#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/taps/InputStage.h"
#include "engine/taps/LiveSampler.h"
#include "engine/taps/Threshold.h"
#include "model/InputCodes.h"

#include <array>
#include <cstdint>
#include <initializer_list>

namespace engine::seq
{
class Sequencer;
class ScenePatternSwitcher;
}

namespace engine::taps
{
using base::capture::CaptureHub;
using base::capture::RecState;

// SOURCE: a model/InputCodes.h code; kCodeSpecial = RESAMPLE, from kCodeTrackFirst one track after its fader.
using Source = std::uint8_t;
inline constexpr Source kSourceLineIn = model::input::kCodeLine;
inline constexpr Source kSourceResample = model::input::kCodeSpecial;
constexpr bool isResample(Source s) noexcept { return s == kSourceResample; }
constexpr bool isInternal(Source s) noexcept { return model::input::internalSource(s); } // RESAMPLE or a track
constexpr bool isMonoSource(Source s) noexcept { return ! isResample(s) && model::input::decode(s).mono; }
// REC QUANTIZE: the wait of each index in beats (quarter notes); 0 = OFF.
inline constexpr std::array<int, 6> kQuantizeBeats {0, 1, 2, 4, 8, 16}; // lint-ok: beat values
inline constexpr int kMaxRecBars = 8;          // REC LENGTH 1–8 bars (A p.83)
inline constexpr double kOffSeconds = 32.0;    // REC LENGTH OFF
inline constexpr double kMaxTakeSeconds = 64.0;
inline constexpr int kMaxPreRollMs = 100;
inline constexpr int kMaxInputLatency = 8192;

class SamplingStage
{
public:
    void prepare(double sampleRate) noexcept;

    // ---- audio thread: settings (the bridge's typed setters) ----
    void setSource(int code) noexcept;   // held while a take records (SMP-001): taken once it ends
    void setThreshold(int index) noexcept { threshold_ = clampi(index, kThresholdOff, kThresholdPlay); }
    void setLengthBars(int bars) noexcept { lengthBars_ = clampi(bars, 0, kMaxRecBars); }
    void setPreRollMs(int ms) noexcept { preRollMs_ = clampi(ms, 0, kMaxPreRollMs); }
    void setQuantize(int index) noexcept { quantize_ = clampi(index, 0, static_cast<int>(kQuantizeBeats.size()) - 1); }
    void setInputLatency(int frames) noexcept { inputLatency_ = clampi(frames, 0, kMaxInputLatency); }
    void setResampleLatency(int frames) noexcept { resampleLatency_ = clampi(frames, 0, kMaxInputLatency); } // block start
    // Block start: how late a track SOURCE leaves its strip (its insert FX's look-ahead, the analog filter on it).
    // delayOf(track) is asked only for the tracks this block's ring can hear: the one it holds and the one last sent.
    template <class DelayOf> void updateTrackLatency(DelayOf&& delayOf) noexcept
    {
        for (const Source s : {ringSource_, sentSource_})
            if (const int t = model::input::trackOf(s); t >= 0)
                trackLatency_[static_cast<std::size_t>(t)] = clampi(delayOf(t), 0, kMaxInputLatency);
    }
    void setScreenOpen(bool open) noexcept { screenOpen_ = open; } // SMP-008 (the MIDI stage reads it)
    void setLimiter(bool on) noexcept { input_.setLimiter(on); }
    void rec(bool on, int scene, int track) noexcept;
    void overdub(bool on, int scene, int track) noexcept;
    // Live sampling, every lane: LIVE SAMPLING open (off disarms armed tracks), REC LENGTH, LOOP AFTER REC, RETRO.
    void setLiveMode(bool on) noexcept;
    void setLiveLength(int index) noexcept;
    void setLiveStart(int index) noexcept;
    void setLiveLoopAfterRec(bool on) noexcept;
    void setLiveRetro(bool on) noexcept;
    // One track's: its SOURCE (model/InputCodes.h; RESAMPLE = kCodeSpecial, a track) for its next take; an arm (refused,
    // with its echo, when another track's take is in flight on another pair); a disarm (all: every track); NUDGE.
    void setLiveInput(int track, int code) noexcept;
    void liveArm(int scene, int track, std::uint32_t id, bool now) noexcept;
    void liveDisarm(int track, bool all) noexcept;
    void liveNudge(int track, std::int32_t frames) noexcept;
    void stopLivePlayback(bool paused = false) noexcept; // every lane's (LiveSampler::stopPlayback)
    // The track's take loops in scene `scene` (LOOP AFTER REC): its voice is kept when its buffer is replaced.
    bool liveLooping(int scene, int track) const noexcept;
    void drop(int scene, int track) noexcept;
    // The hub the services installed (null = none); a new hub resets the state machines. Block start.
    void install(CaptureHub* hub) noexcept;
    void newProject() noexcept;

    // ---- audio thread: per block ----
    void input(BlockBuffers& b) noexcept;
    void schedule(const BlockContext& ctx, const BlockBuffers::Timing& timing, const seq::ScenePatternSwitcher& switcher,
                  notes::NoteRouter* router, const seq::Sequencer* sequencer = nullptr) noexcept;
    // startFrame = the transport's start-edge frame (PLAY threshold); tapL/R = the resample tap (null = silent);
    // tracks: bit t = b.track[t] holds this block's output of track t + 1 (Mixer::stripOutputMask).
    void capture(const BlockContext& ctx, const BlockBuffers& b, const float* tapL, const float* tapR,
                 int startFrame, std::uint16_t tracks = 0) noexcept;

    // ---- inspection (tests, diagnostics) ----
    RecState state() const noexcept { return state_; }
    std::int64_t takeStart() const noexcept { return start_; }
    std::int64_t takeEnd() const noexcept { return end_; }
    std::uint32_t takeSeq() const noexcept { return seq_; }
    Source source() const noexcept { return source_; }
    int latency() const noexcept { return latencyFor(source_); }
    bool screenOpen() const noexcept { return screenOpen_; }
    const InputStage& inputStage() const noexcept { return input_; }
    LiveSampler& lane(int track) noexcept { return lanes_[static_cast<std::size_t>(track & (base::kTracks - 1))]; }
    const LiveSampler& lane(int track) const noexcept
    {
        return lanes_[static_cast<std::size_t>(track & (base::kTracks - 1))];
    }
    Source ringSource() const noexcept { return ringSource_; }
    CaptureHub* hub() const noexcept { return hub_; }

private:
    static constexpr int clampi(int v, int lo, int hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }
    int latencyFor(Source s) const noexcept
    {
        if (const int t = model::input::trackOf(s); t >= 0)
            return trackLatency_[static_cast<std::size_t>(t)];
        return isResample(s) ? resampleLatency_ : kBlockFrames + inputLatency_;
    }
    bool busy() const noexcept { return state_ == RecState::Standby || state_ == RecState::Recording; }
    void publishTake() noexcept;
    void takeSentSource() noexcept;
    void selectRingSource() noexcept;
    // The ring's source is fixed: a SAMPLING take waits or records, or a live take is armed, records or overdubs.
    bool ringLocked() const noexcept;
    // A lane other than `except` has a take in flight on a pair other than `code`'s.
    bool otherPairInFlight(int code, int except) const noexcept;
    // The ring's source for SOURCE `s`: in live mode its whole pair (model::input::pairOf), else itself.
    Source ringFor(Source s) const noexcept;
    void switchRing(Source want) noexcept;            // the ring's source (a SOURCE change from the next frame on)
    void takeInputOf(const LiveSampler& l) noexcept; // the first take in flight: SOURCE and the ring take its input

    InputStage input_;
    std::array<LiveSampler, base::kTracks> lanes_ {};
    TempoHistory tempo_ {};       // the lanes' (remembered once a block in schedule())
    std::uint32_t liveSeq_ = 0;   // the lanes' take counter
    LiveStart liveStart_ = LiveStart::Follow;
    bool liveMode_ = false;
    CaptureHub* hub_ = nullptr; // the swapped object the audio thread writes into (ring + status), by design
    double sampleRate_ = base::kEngineRate;

    Source source_ = kSourceLineIn;
    Source sentSource_ = kSourceLineIn; // the last SOURCE sent; source_ takes it once no take holds SOURCE
    bool sourceTaken_ = false;          // source_ moved since the ring last followed it (a REC may lock it after)
    int threshold_ = kThresholdOff;
    int lengthBars_ = 0; // 0 OFF
    int preRollMs_ = 0;
    int quantize_ = 0;
    int inputLatency_ = 0;
    int resampleLatency_ = 0; // the master path's delay (setResampleLatency)
    std::array<int, base::kTracks> trackLatency_ {}; // each track's (updateTrackLatency)
    std::int64_t inputValidFrom_ = 0; // old project input can still be in the device pipeline
    int monitorL_ = model::input::kInLineL, monitorR_ = model::input::kInLineR;
    bool screenOpen_ = false;
    Source ringSource_ = kSourceLineIn; // fixed while a take (sampling or live) records

    // The take (fixed at REC).
    RecState state_ = RecState::Idle;
    Source takeSource_ = kSourceLineIn;
    int takeThreshold_ = 0, takeBars_ = 0, takeScene_ = 0, takeTrack_ = 0;
    int takeBeats_ = 0;  // REC QUANTIZE in beats (0 = OFF)
    int gridFrame_ = -1; // schedule(): this block's REC QUANTIZE boundary frame (−1 = none)
    std::int64_t start_ = -1, end_ = -1, cap_ = -1; // cap_: the OFF / maximum end
    std::uint32_t seq_ = 0;
    bool stopRequested_ = false;
    bool statusDirty_ = false;

    alignas(16) std::array<float, kBlockFrames> zeros_ {};
};
} // namespace engine::taps
