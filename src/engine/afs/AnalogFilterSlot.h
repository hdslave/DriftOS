// The analog filter slot (AFS-001…012; ported from v1 engine/afs/AnalogFilterSlot without the digital model: the
// filter is the unit's own analog Dave Smith board, or any filter wired to an interface's send / return):
//
// One instance, a member of engine::Engine, at one point of the signal path:
//   Master       after the master (step 11: master fader, limiter, meter): MASTER → ANALOG FILTER → MAIN OUT; in 8CH,
//                where OUT 1-2 carries its assigned tracks and not the master, on OUT 1-2 (step 12, masterInsert)
//   TrackPreFx   track t: source → AFS → FX1 → FX2 → pan (INSERT ORDER PRE FX)
//   TrackPostFx  track t: source → FX1 → FX2 → AFS → pan (INSERT ORDER POST FX: the return replaces the track's path)
// Track points are reached through a wrapper around the mixer's insert hook of that track (wrapHooks): pre point → the
// FX bank's insert → post point, one virtual call per block. While ACTIVE on a track, the track renders even when its
// source is silent (keepAliveMask: the return of the loop still sounds).
//
// With ACTIVE on: drive gain 1 + 3·(i/1023)² with a 100-sample linear ramp (F107) → OVER detector (the drive output's
// peak above +5.1 dBFS, held 0.5 s) → the loop: the driven signal goes to the FilterSend output port, the slot's output
// is the return (engine inputs kInReturnL/R, one block late like every engine input). On the unit FilterSend is the
// second AK4452's send & return PCM (hw:ak4452audio,1) through the DSF board; on a computer the interface pairs
// AFS SEND / AFS RETURN. Without both ports the slot passes the driven signal through (no filter to send to; no digital model).
// ACTIVE off bypasses every stage, DRIVE included: the signal passes at unity, bit-transparent, whatever DRIVE says.
// OVER still watches the master then (its peak on the way to the DAC).
//
// A change of the point or loop ports, or ACTIVE with unknown lag, dips the signal 128 samples down and 128 up on the
// paths where the slot's sound changes (the old point if the slot sounded there, the new one if it will); the switch
// happens at the block boundary where every dipped path reached 0. A path that joins a running dip (a further change
// before the switch, or during the up ramp) ramps down from its own level, so the paths already silent wait for it (up
// to 128 samples). Paths stay in the dip until it ends: a change during the up ramp turns them all down again from
// where they are, unless nothing sounds through the slot before or after it (then it takes effect at once, as outside
// a dip). A dip comes after a track's FX, so a PRE FX point's output under a dip moves between the point's input and
// what the slot makes of it with that path's gain: the FX after the point pass through its input at the switch,
// whatever the point carries on either side (also where that is the driven signal on both: the FX then hear the
// input's level for the dip's length). A switch to the loop fades the send in over 128 samples, so its return starts
// from silence.
//
// With a configured loop lag or a successful internal-loop MEASURE, toggling ACTIVE at the same point primes the
// return for the round trip plus the 128-sample send fade, keeping the output dry. It then blends dry and wet over
// 256 samples. Bypass blends to dry first, then ramps the send down over 128 samples so even a short loop is fed
// throughout the blend. A reversal during the blend starts at the wet weight already reached. If the send has
// started fading out, engaging primes the loop again. Dry is the undriven signal at the point (ACTIVE off's output)
// and the send is the driven one, on MASTER as at a track point; the master stays at unity while a track point
// crossfades. A point or loop change into ACTIVE with the lag known dips, then primes the new point the same way, but
// with the driven signal as dry: the new point comes up at ACTIVE on's level (a PRE FX point's output from its input,
// as above) and the return takes over without a level change (a flat loop). Any change during that crossfade dips (a driven dry cannot blend down to ACTIVE off's level).
// The ramps are computed once per block in beginBlock (fixed buffers).
//
// Latency (AFS-005): ping() mutes the send to flush the loop, sends a −20 dBFS click (an
// 8-sample Hann burst) and captures 4096 frames of the return; the lag of the cross-correlation maximum (computed in
// 512-lag slices per block) is measuredLatency() in frames (the engine's 64-frame input block included; −1 = failed).
//
// Threads: prepare() on the message thread (allocates nothing); the rest on the audio thread (processAt of a track too:
// the tracks wrapHooks returns render there, Engine's setSerialTracks), except the atomics read by overLevel(),
// measuredLatency(), pingCount() and loopAvailable().
#pragma once

#include "engine/Block.h"
#include "engine/BlockBuffers.h"
#include "engine/mix/Mixer.h"

#include <array>
#include <atomic>
#include <cstdint>

namespace engine::afs
{
enum class Route : std::uint8_t { Master, TrackPreFx, TrackPostFx };

// The slot's settings of a scene (the model's AfsSettings, resolved: scene/SceneImage.cpp afsImageOf).
struct AfsConfig
{
    bool active = false;
    std::int8_t track = -1; // −1 = MASTER, else the 0-based track
    bool postFx = false;    // INSERT ORDER POST FX (tracks only)
    friend bool operator== (const AfsConfig&, const AfsConfig&) = default;
};

// The drive law (F107): 1 + 3·(i/1023)².
inline float driveGain(int index1023) noexcept
{
    const float x = static_cast<float>(index1023 < 0 ? 0 : (index1023 > 1023 ? 1023 : index1023)) / 1023.0f;
    return 1.0f + 3.0f * (x * x);
}
constexpr float kOverThreshold = 1.7988709f; // +5.1 dBFS at OVER's meter, the drive output (AFS-011 [OBS])
constexpr int kDipSamples = 128;             // AFS-006
constexpr int kCrossfadeSamples = 256;       // the primed ACTIVE crossfade (analog loop with a known lag)

// The send / return loop and its latency measurement.
class ExternalLoop
{
public:
    static constexpr int kPingFrames = 4096;
    static constexpr int kFlushFrames = kPingFrames + 2 * kBlockFrames; // empty the full range we can measure
    static constexpr int kSendFade = 128;
    static constexpr int kClickLength = 8;
    static constexpr int kLagsPerBlock = 512;

    void prepare() noexcept;       // settled: no fade-in
    void reset(bool fadeSend) noexcept; // clear send and abort a running measurement
    void forgetLatency() noexcept; // the ports disconnected or the device was prepared again
    void setInvertReturn(bool invert) noexcept { invertReturn_ = invert; }
    // l / r: the driven signal in, the return out (silence when there is no return this block).
    void process(float* l, float* r) noexcept;
    void setReturn(const float* l, const float* r) noexcept // this block's return (null = none); re-arms the tick
    {
        retL_ = l;
        retR_ = r;
        ticked_ = false;
    }
    const float* sendL() const noexcept { return send_.l; }
    const float* sendR() const noexcept { return send_.r; }
    void scaleSend(const float* gain) noexcept; // this block's send *= gain[i] (the slot's crossfade send ramp)
    void transportHealth(bool healthy, int loopDelayFrames) noexcept;
    // `quiet`: the slot's own calibration (AnalogFilterSlot::calibrate): its result is only the lag the slot primes
    // and leads by (lastGoodLatency); it leaves MEASURE's readout and count alone, and a failure is not reported.
    void startPing(bool quiet = false) noexcept;
    void failPing() noexcept;
    bool pinging() const noexcept { return ping_ != Ping::Idle; }
    bool quietPinging() const noexcept { return quiet_ && pinging(); }
    void advance() noexcept; // once per block (process() calls it): the measurement keeps time / captures / analyses
    int measuredLatency() const noexcept { return latency_.load(std::memory_order_acquire); } // −1 failed, 0 none
    std::uint32_t pingCount() const noexcept { return pings_.load(std::memory_order_acquire); }
    int lastGoodLatency() const noexcept { return lastGoodLatency_; } // audio thread; includes the input block

    // The cross-correlation lag of `click` in `captured` over [fromLag, toLag) into bestValue / bestLag.
    static void correlate(const float* captured, int n, const float* click, int clickLen, int fromLag, int toLag,
                          float& bestValue, int& bestLag) noexcept;
    static const float* click() noexcept;

private:
    enum class Ping : std::uint8_t { Idle, Flush, Capture, Analyse };
    void finishAnalysis() noexcept;
    StereoBlock send_ {};
    const float* retL_ = nullptr;
    const float* retR_ = nullptr;
    Ping ping_ = Ping::Idle;
    int flushed_ = 0, captured_ = 0, nextLag_ = 0, bestLag_ = -1, sendRamp_ = 0;
    // Only transport faults engage dry fallback. The driven dry signal has unity round-trip gain.
    static constexpr int kHealthFade = 128;
    int healthMix_ = kHealthFade, badBlocks_ = 0, goodFrames_ = 0;
    bool healthy_ = true;
    float best_ = 0.0f;
    int lastGoodLatency_ = 0;
    bool clickSent_ = false, ticked_ = false, invertReturn_ = false, quiet_ = false;
    alignas(16) float capture_[kPingFrames] {};
    std::atomic<int> latency_ {0};
    std::atomic<std::uint32_t> pings_ {0};
};

class AnalogFilterSlot
{
public:
    AnalogFilterSlot() noexcept;

    // ---- message thread ----
    void prepare(double sampleRate) noexcept; // the configuration settles at once, the drive at its target
    void setInvertReturn(bool invert) noexcept { loop_.setInvertReturn(invert); }
    // A configured device lag excludes the one-block engine input latency. The fixed internal loop can also use MEASURE.
    void setLoopLatencyFrames(int frames, bool useMeasuredLatency) noexcept;
    // Lock-free reads (any thread).
    float overLevel() const noexcept { return overLevel_.load(std::memory_order_relaxed); } // OVER's held peak
    bool over() const noexcept { return overLevel() >= kOverThreshold; }                      // the OVER lamp
    int measuredLatency() const noexcept { return loop_.measuredLatency(); }
    std::uint32_t pingCount() const noexcept { return loop_.pingCount(); }
    bool loopAvailable() const noexcept { return loopSeen_.load(std::memory_order_relaxed); } // send + return present

    // ---- audio thread ----
    void setConfig(const AfsConfig& c) noexcept; // the current scene's settings (with the AFS-006 dip on a change)
    void setDrive(int index1023) noexcept;       // the DRIVE pot (F107 ramp)
    void setFxControls(int drive, int active) noexcept; // −1 restores the panel drive and scene ACTIVE
    void ping() noexcept;                        // measure the loop's latency now (fails when the loop does not run)
    // Track exchange (Engine::exchangeTracks, current scene): an INSERT TRACK of a or b, and a dip on it, is the other
    // lane's now. The scene's new image names the moved track, so setConfig finds nothing to change (no dip).
    void exchangeTracks(int a, int b) noexcept;

    // Block, in this order: beginBlock before the tracks (the ports of this block: the FilterSend output present, the
    // return inputs or null); keepAliveMask and wrapHooks after FxSlotBank::fillHooks; processMaster after step 11;
    // routeOutputs after the output stage wrote the ports; endBlock last.
    void beginBlock(bool sendPort, const float* returnL, const float* returnR, bool transportHealthy = true) noexcept;
    std::uint32_t keepAliveMask() const noexcept;
    std::uint32_t wrapHooks(mix::Hooks& h, mix::Mixer& mixer) noexcept; // tracks using the shared analog filter this block
    void processAt(Route, int track, float* l, float* r, const float* masterPeaks = nullptr) noexcept;
    // Only supply peaks measured on this exact block before the analog insert. OUT 1-2 has its own signal.
    void processMaster(BlockBuffers& b, const float* masterPeaks = nullptr) noexcept
    {
        processAt(Route::Master, -1, b.master.l, b.master.r, masterPeaks);
    }
    // The MASTER point as an insert, for OUT 1-2 in 8CH (OutputRouter::process main12): the same processAt, once a block
    // in place of processMaster.
    mix::BusInsert* masterInsert() noexcept { return &masterHook_; }
    // How late the master leaves the MASTER point: the loop's round trip while the master is its return (ACTIVE on
    // MASTER, the loop running, no crossfade), when the lag is known (configured, or MEASURE on the internal loop;
    // the engine's input block included); 0 otherwise, also with the lag unknown. Audio thread (SamplingStage's
    // RESAMPLE latency).
    int masterLatencyFrames() const noexcept
    {
        return cur_.route == Route::Master && looping() && xf_ == Xfade::None ? primeLatencyFrames() : 0;
    }
    // The same of track `track` (0-based) while the filter is on it (SamplingStage's track SOURCE).
    int trackLatencyFrames(int track) const noexcept
    {
        return cur_.route != Route::Master && cur_.track == track && looping() && xf_ == Xfade::None
                   ? primeLatencyFrames() : 0;
    }
    void routeOutputs(BlockBuffers& b) const noexcept; // the FilterSend port while the loop runs
    // Whether the loop carries, or is about to carry, anything: sound, a switch under way or a measurement.
    bool loopInUse() const noexcept;
    void endBlock() noexcept;

    // ---- inspection (tests) ----
    Route route() const noexcept { return cur_.route; }
    int track() const noexcept { return cur_.track; } // −1 on Master
    bool active() const noexcept { return cur_.active; }
    bool looping() const noexcept { return cur_.active && cur_.loop; } // the loop is in use (else the signal passes)
    bool dipping() const noexcept { return phase_ != Dip::None; }
    bool crossfading() const noexcept { return xf_ != Xfade::None; } // a primed ACTIVE crossfade is under way
    bool priming() const noexcept { return xf_ == Xfade::Prime; }
    float wetGain() const noexcept { return static_cast<float>(mix_) * (1.0f / kCrossfadeSamples); }
    int loopLatencyFrames() const noexcept { return loopLatencyFrames_; }
    ExternalLoop& loop() noexcept { return loop_; }

private:
    struct Point
    {
        Route route = Route::Master;
        std::int8_t track = -1;
        bool active = false;
        bool loop = false; // the loop in use (both ports present), else pass-through
        bool samePoint(const Point& o) const noexcept { return route == o.route && track == o.track; }
        friend bool operator== (const Point&, const Point&) = default;
    };
    enum class Dip : std::uint8_t { None, Down, Up };
    // The primed ACTIVE crossfade: Prime (wet weight → 0, send → 1, the loop fills), In (wet → 1, send → 1), Out (wet →
    // 0, send → 0). It ends at the block boundary after its ramps reached their ends: then cur_ = target_.
    enum class Xfade : std::uint8_t { None, Prime, In, Out };
    // Dip path bits: 0…15 tracks (dipped after their inserts; the gain also weights a PRE FX point's blend), 16 the
    // master.
    static constexpr int kMasterPath = 16;
    static constexpr int kPaths = kMasterPath + 1;

    class TrackHook final : public mix::BusInsert
    {
    public:
        void process(float* l, float* r) noexcept override;
        AnalogFilterSlot* slot = nullptr;
        mix::BusInsert* inner = nullptr;
        mix::Mixer* mixer = nullptr;
        int track = 0;
    };

    Point wanted() const noexcept; // the point the settings and the ports ask for
    void request() noexcept;       // compare wanted() with the target; start or extend the dip
    void switchPoint() noexcept;
    int primeLatencyFrames() const noexcept; // including the engine's input block, 0 if unknown
    bool crossfades(const Point& w) const noexcept; // a same-point ACTIVE toggle with a live loop and a known lag
    void steer(bool on) noexcept;                   // start or reverse the primed crossfade toward ACTIVE `on`
    void cancelCrossfade() noexcept;
    void crossfadeCurves() noexcept;
    void calibrate() noexcept;                      // beginBlock: the quiet calibration of the internal loop's lag                // beginBlock: this block's send and wet ramps
    void crossfade(float* l, float* r) noexcept;    // at the point while xfBlock_
    bool sounds() const noexcept { return cur_.active || xf_ != Xfade::None; } // the slot changes the current point
    static int pathIndex(const Point& p) noexcept
    {
        return p.route == Route::Master ? kMasterPath : p.track & (kTracks - 1);
    }
    static std::uint32_t pathBit(const Point& p) noexcept { return 1u << pathIndex(p); }
    bool dipSilent() const noexcept; // every dipped path has reached 0: the switch
    void run(float* l, float* r) noexcept;   // drive → OVER → loop, at the current point
    void rampDriveTo(int index1023) noexcept;
    void fillDriveGain() noexcept; // advance the ramp once, filling this block's gain curve
    void drive(float* l, float* r) noexcept; // the drive gain and its ramp
    void meterOver(const float* l, const float* r) noexcept;
    void holdOver(float peak) noexcept;
    void applyDip(int path, float* l, float* r) const noexcept;

    ExternalLoop loop_;
    std::array<TrackHook, kTracks> hooks_ {};
    class MasterHook final : public mix::BusInsert
    {
    public:
        explicit MasterHook(AnalogFilterSlot& s) noexcept : slot(s) {}
        void process(float* l, float* r) noexcept override { slot.processAt(Route::Master, -1, l, r); }
        AnalogFilterSlot& slot;
    } masterHook_ {*this};
    AfsConfig config_ {};
    bool sendPort_ = false, returnPort_ = false;
    std::atomic<bool> loopSeen_ {false};

    Point cur_ {}, target_ {};
    Dip phase_ = Dip::None;
    std::uint32_t dipPaths_ = 0; // the paths the running dip applies to
    std::array<int, kPaths> dipCount_ {}; // each path's gain = count / 128 (all 128 outside a dip)
    alignas(16) float dipGain_[kPaths][kBlockFrames] {}; // this block's gain curve of each path in dipPaths_
    bool dipBlock_ = false; // this block's dip gain is not all 1

    int loopLatencyFrames_ = 0; // configured device lag
    bool useMeasuredLatency_ = false;
    Xfade xf_ = Xfade::None;
    int primeLeft_ = 0;       // Prime blocks still to run
    int mix_ = 0;             // wet weight = mix / 256
    int sendLevel_ = 0;       // send gain = level / 128
    bool xfBlock_ = false;    // this block runs the crossfade (its curves are valid)
    bool sendFull_ = true;    // this block's send gain is all 1
    bool wetZero_ = true;     // this block's wet weight is all 0
    bool wetFull_ = false;    // this block's wet weight is all 1
    bool xfDrivenDry_ = false; // the crossfade primes a point after a dip: its dry is the driven signal
    alignas(16) float sendGain_[kBlockFrames] {};
    alignas(16) float mixGain_[kBlockFrames] {};
    StereoBlock dry_ {};     // the dry signal of the crossfade at the point
    StereoBlock pointIn_ {}; // a PRE FX point's input under a dip, blended with its output (processAt)
    bool calibrationDue() const noexcept;
    // The quiet calibration (calibrate): blocks until the next try, tries left on this connection, its silent input.
    static constexpr int kCalibrateDelayBlocks = 690;   // ≈ 1 s with the loop's ports there before the first try
    static constexpr int kCalibrateRetryBlocks = 3445;  // ≈ 5 s between tries
    static constexpr int kCalibrateTries = 5;
    int calibrateWait_ = kCalibrateDelayBlocks, calibrateTries_ = 0;
    StereoBlock calibrateIn_ {};

    float driveCur_ = 1.0f, driveStep_ = 0.0f, driveTarget_ = 1.0f;
    int drive_ = 0, driveLeft_ = 0;
    int fxDrive_ = -1, fxActive_ = -1;
    alignas(16) float driveGain_[kBlockFrames] {};
    float overPeak_ = 0.0f;
    int overHold_ = 0, overHoldSamples_ = 22050;
    std::atomic<float> overLevel_ {0.0f};
    bool sent_ = false, visited_ = false, driveRan_ = false, overRan_ = false;
};
} // namespace engine::afs
