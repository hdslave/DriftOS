// One secondary audio device bridged into the master clock domain (plan §8.2–§8.5).
//
//   device thread (T_usb: the secondary's own period thread, role UsbAudio) — the bridge is its hal::AudioCallback:
//     capture   every input channel of the period → capRing (device frames, cheap copies; only the master converts,
//               and only the routed channels)
//     playback  playRing (master frames) → ASRC_out at 1 / ratio · (1 + trim) → the routed output channels; the
//               rest silent. Dry ring: fade out 64, re-prime, fade in 256.
//   master thread (the engine's audio thread), once per master period around the engine:
//     beginPeriod()     drift controller on the capture fill (the playback fill for an output-only device) →
//                       ratio; ASRC_in pulls one period of every routed input; fades
//     collectInputs()   engine input pointers of the routed inputs
//     endPeriod()       the routed engine outputs (× gain) → playRing; every other device channel gets silence
//
// Fades (plan §8.5): attach and re-prime fade in over 256 samples; a dry capture ring fades out over ≤ 64 samples of
// what is still in it and re-primes to target (the integrator is kept); unplug (the device thread's stopped()) fades
// the inputs out over ≤ 256 samples (5.8 ms) from the ring, then they are absent; a routing change fades out 64 and in
// 256; requestStop() fades out 256 and reports Quiet. A fade always ends where the signal ends: the ring counts as
// dry while 64 samples are still left in it, and a lost/stop fade is shortened to what the ring holds. A full ring
// (the master stalled) makes the device skip its periods (counted, MirroredRing::skip); the master plays out and fades
// what the ring holds, then re-primes. The master never waits on the device thread.
//
// Clocks: the loops see fills extrapolated on the reader's own clock (ReaderClock of its frame count) from a model of
// the writer's position (FillEstimator), so neither USB bursts nor wake-up jitter on either side reach the ratio.
// The first attach waits out the 1 s burst-learning window in silence before it fades in. A stall is not a burst: a
// delivery gap or run longer than 20 ms (USB bursts are 1–8 ms) seen while learning starts the window again (the
// device thread often stalls just after the device starts, at boot above all), and a run that long never raises the
// playback target. The learned burst is capped so that the target always fits the capture ring, else the bridge
// would never prime (silent both ways until reopened).
//
// Lost time (an xrun: ALSA restarts the device after a gap, and the gap's frames are never produced or played) is
// not a stall: nothing catches up, the writer's position stays behind by the gap and the reader's clock ahead of its
// frame count. The writer's lost time leaves its ring that much short: the reader runs dry once, reseeds its
// FillEstimator from the commits after the drop and primes at the target on where the writer now is, after a silence
// about as long as the gap. Lost time too small to dry the ring is cut from the estimate within one to three 100 ms
// windows (FillEstimator::cuts), and the ring re-primes then. The reader's own lost time (its ReaderClock jumped and
// still stands > the loss threshold kSettleNs later) leaves its ring that much too full: it re-primes once. The master's
// playback commits use the wake plus a fixed period. Late wakes remain visible without coupling the rate
// estimate to render time. The playback budget includes this period and a bounded allowance for grouped wakes.
// Before, one 15 ms master xrun cost an output-only device three drops and 0.5 s of silence, and a 5 ms device xrun
// the engine's inputs 0.3 s. Lost time while the burst was learned (or up to three windows after) starts learning
// again: it had counted as undelivered, and as learned burst latency for the whole session.
//
// prepare() allocates (message thread, neither thread running). Everything else is real-time safe.
#pragma once

#include "audio/bridge/BridgeTypes.h"
#include "audio/bridge/DriftController.h"
#include "audio/bridge/MirroredRing.h"
#include "base/rt/ObjectSwap.h"
#include "base/rt/SeqLock.h"
#include "dsp/Asrc.h"
#include "hal/Audio.h"

#include <atomic>
#include <memory>
#include <vector>

namespace audio::bridge
{
struct BridgeConfig
{
    double masterRate = 44100.0;
    int masterPeriod = 256;    // frames per master period (the controller's sampling rate)
    double deviceRate = 44100.0;
    int devicePeriod = 128;    // frames per device period
    int deviceInputs = 0, deviceOutputs = 0;
    dsp::AsrcQuality quality = dsp::AsrcQuality::Standard;
    bool seeded = false;       // seedPpm is a previous offset, subject to the acquisition headroom check
    double seedPpm = 0.0;
    int ringFrames = MirroredRing::kDefaultFrames;
};

// A gain ramp: linear from the current gain to a target over n samples.
class Envelope
{
public:
    void set(float g) noexcept
    {
        gain_ = target_ = g;
        left_ = 0;
    }
    void rampTo(float target, int samples) noexcept
    {
        target_ = target;
        left_ = samples > 0 ? samples : 0;
        step_ = left_ > 0 ? (target - gain_) / static_cast<float>(left_) : 0.0f;
        if (left_ == 0)
            gain_ = target;
    }
    float gain() const noexcept { return gain_; }
    float target() const noexcept { return target_; }
    bool ramping() const noexcept { return left_ > 0; }
    int left() const noexcept { return left_; }
    // The next n gains into g[0 … n).
    void render(float* g, int n) noexcept
    {
        for (int i = 0; i < n; ++i)
        {
            if (left_ > 0)
            {
                gain_ = --left_ == 0 ? target_ : gain_ + step_;
            }
            g[i] = gain_;
        }
    }

private:
    float gain_ = 0.0f, target_ = 0.0f, step_ = 0.0f;
    int left_ = 0;
};

class SecondaryBridge final : public hal::AudioCallback
{
public:
    static constexpr int kFadeIn = 256, kFadeOutDrop = 64, kFadeOutLost = 256;
    static constexpr int kMaxPeriod = 4096;
    static constexpr double kStallSeconds = 0.02; // beyond a device period: longer than any USB burst
    static constexpr int kMaxRelearns = 4;        // then a stalling device learns its (capped) worst
    static constexpr std::int64_t kSettleNs = FillEstimator::kSettleNs; // allow a late reader to catch up
    // The playback step's low-pass. The device thread runs its periods in bursts (a USB URB of up to 8 ms) and reads
    // the master's ratio once per burst: sampled that way, the ratio's period-to-period wobble folds down into the
    // audio band: −98 to −100 dB THD+N at 10 kHz with 8 ms bursts and 2 ms of jitter in the model of
    // tests/unit/audio/test_bridge_sim.cpp, against the converter's −106.5. 50 ms is far faster than the drift loop
    // (τ ≈ 2.3 s) and the trim (τ ≈ 7 s at P 64), so neither sees it; a step across the whole ±1000 ppm range costs
    // about 4 frames of fill.
    static constexpr double kStepSeconds = 0.05;
    static constexpr std::uint64_t kNoFill = 0x7ff8000000000000ull; // a quiet NaN's bits: no estimate published

    SecondaryBridge();
    ~SecondaryBridge() override;

    // ---- message thread ----
    void prepare(const BridgeConfig& config);
    const BridgeConfig& config() const noexcept { return config_; }
    // Publishes a new routing (taken by the master at its next period, with a 64/256 fade).
    void setRoute(const BridgeRoute& route);
    // Frees the routings the master has let go of (call it regularly: it holds 64, and a new routing waits for room).
    void collectRetired() { routes_.collect(stats_.load().masterPeriods); }
    void requestStop() noexcept { stopRequested_.store(true, std::memory_order_release); }
    // Marks the device lost (the device manager saw hal::AudioDevice::lost()); the master fades out.
    void markLost() noexcept { lost_.store(true, std::memory_order_release); }
    BridgeStats stats() const noexcept;

    // ---- any thread ----
    BridgeState state() const noexcept { return state_.load(std::memory_order_acquire); }
    bool lost() const noexcept { return lost_.load(std::memory_order_acquire); }

    // ---- device thread (hal::AudioCallback of the secondary) ----
    void prepare(const hal::AudioFormat&) override {}
    void process(const hal::AudioIO& io) noexcept override;
    void stopped() noexcept override { markLost(); }

    // ---- master thread ----
    // `nowNs`: the master's monotonic wake time (hal::AudioIO::wakeNs). `periodIndex` is not used: routings retire
    // by the bridge's own period count, which collectRetired() reads back (the master's restarts with the master).
    void beginPeriod(int frames, std::uint64_t periodIndex, std::int64_t nowNs) noexcept;
    // Sets engineIn[e] for every routed engine input e < numIn: the converted period, or null while the device is
    // lost (absent). Other entries are left alone.
    void collectInputs(const float** engineIn, int numIn) const noexcept;
    // Publishes the rendered period at its nominal deadline, using the wake passed to beginPeriod.
    void endPeriod(const float* const* engineOut, int numOut, int frames) noexcept;
    std::uint32_t routedOutputs(int first, int count) const noexcept;
    double ratio() const noexcept { return ratio_; }

private:
    void startPriming() noexcept;
    void controlFromPlayback() noexcept;
    void finishRouteSwap(int frames) noexcept;
    void restartLearning() noexcept;
    void pullCapture(int frames) noexcept;
    void deviceCapture(const hal::AudioIO& io) noexcept;
    void devicePlayback(const hal::AudioIO& io) noexcept;
    void publish() noexcept;
    void updatePlayTarget() noexcept;
    void trackDrift(double u) noexcept;

    BridgeConfig config_ {};
    double nominal_ = 1.0;
    bool hasCapture_ = false, hasPlayback_ = false;
    int capRoutes_ = 0;      // capture routes the buffers hold
    dsp::AsrcTable tableIn_, tableOut_;

    // capture: device thread writes, master reads
    MirroredRing capRing_;
    dsp::Asrc asrcIn_;
    DriftController control_;
    FillEstimator capFillEst_;
    std::int64_t masterNowNs_ = 0;   // the master's clock at this period (ReaderClock of its frame count)
    std::int64_t masterWakeNs_ = 0;  // the master's wake at this period
    std::int64_t masterPeriodNs_ = 0;
    ReaderClock masterClock_;
    std::uint64_t masterFrames_ = 0;
    std::int64_t masterSettleNs_ = 0; // ≠ 0: the master's clock jumped; judged at this time (lost time or a stall)
    double masterAnchorNs_ = 0.0;     // the master's clock offset before the jump
    bool masterLost_ = false;         // this period: the master lost time (the capture ring re-primes)
    std::uint32_t capCuts_ = 0;       // capFillEst_.cuts() at the last period
    std::int64_t learnedNs_ = 0;      // when the burst was learned (master clock)
    double pendingMax_ = 0.0;        // the most the device had produced but not delivered (device frames)
    double runGapSum_ = 0.0;
    int runGaps_ = 0;
    double runGapMin_ = 0.0;         // the least the device produced between two of its runs, while learning (frames)
    double stallFrames_ = 0.0;       // a delivery gap or run longer than a device period + kStallSeconds (frames)
    double burstCap_ = 0.0;          // the largest burst whose target fits the capture ring (device frames)
    int relearns_ = 0;               // learning windows restarted after a stall
    int cutRelearns_ = 0;            // … after lost time
    std::int64_t stallUntilNs_ = 0;  // a continuing stall counts again after this time
    double drift_ = 0.0;             // master: the correction averaged over ~2 s (DRIFT)
    bool driftPrimed_ = false;
    std::uint64_t capBase_ = 0;
    std::vector<float> capBuf_; // one master period per route input
    std::vector<float> gains_, routeGains_, stopGains_; // per-sample gains (master)
    Envelope capEnv_, routeEnv_, stopEnv_;
    bool routeUnity_ = false, stopUnity_ = false;
    bool capPrimedOnce_ = false;
    bool capAbsent_ = false;         // the inputs are absent this period (lost, faded out)
    int capFill_ = 0;

    // playback: master writes, device thread reads
    MirroredRing playRing_;
    dsp::Asrc asrcOut_;
    PlaybackTrim trim_;
    FillEstimator playFillEst_;      // device thread
    ReaderClock playClock_;          // device thread
    std::uint64_t devFrames_ = 0;    // device thread: frames of every period since prepare (its clock)
    double playReserve_ = 0.0; // acquisition and converter look-ahead, in master frames
    double playTarget_ = 0.0; // immutable once published to the device by playArmed_
    double playStep_ = 1.0;          // device thread: the playback step, low-passed over kStepSeconds of device time
    double stepAlpha_ = 0.0;         // device thread: the low-pass coefficient for stepFrames_ frames
    int stepFrames_ = 0;
    std::uint64_t playBase_ = 0;     // device thread
    bool playPrimed_ = false;        // device thread
    Envelope playEnv_;               // device thread
    std::vector<float> devGains_;    // device thread
    // device thread → master, an output-only device: the fill the device plays on at its last period (the ring's fill
    // plus what its FillEstimator takes as produced, not yet delivered: master frames, a double's bits; NaN unprimed).
    std::atomic<std::uint64_t> playEstBits_ {kNoFill};
    std::atomic<std::uint64_t> playMask_ {0};
    std::uint64_t heldMask_ = 0;     // master: channels of the previous route, kept until the ring has played them
    std::int64_t holdFrames_ = 0;

    // routing (master)
    base::rt::ObjectSwap<BridgeRoute> routes_;
    const BridgeRoute* active_ = nullptr;
    std::uint64_t activeMask_ = 0; // active_->outputMask(), kept with active_ (the scan reads all 64 outputs)
    const BridgeRoute* next_ = nullptr;

    // shared state
    std::atomic<std::uint64_t> ratioBits_ {0};
    std::atomic<bool> lost_ {false}, stopRequested_ {false}, overflowed_ {false};
    std::atomic<BridgeState> state_ {BridgeState::Idle};
    std::atomic<std::uint64_t> playDrops_ {0}, overflows_ {0};
    std::atomic<std::uint64_t> devicePeriods_ {0}; // device thread → any: process() calls
    std::atomic<bool> heardSignal_ {false};        // device thread → any: a non-zero capture sample came in
    std::atomic<int> playFillPub_ {0};
    std::atomic<bool> playArmed_ {false}; // master → device thread: the burst is learned, playback may prime
    std::atomic<bool> devGroupedPub_ {false}; // device thread → master: a wake delivered multiple periods
    // device thread → master: the lowest FillEstimator::heldBack bound of the commits since the master last took it
    // (a double's bits; +∞ = none). Released after the commit, so the master's snapshot taken after it includes it.
    std::atomic<bool> measureBursts_ {true}; // master stops the device measurements after learning
    std::atomic<std::uint64_t> heldBoundBits_ {0};
    std::uint64_t devSkipped_ = 0;       // device thread: capture frames skipped (as the ring counts them)
    // device thread → master: the least a device produced between the starts of two runs of commits since the master
    // last took it (frames at the nominal rate; a double's bits, +∞ = none).
    std::atomic<std::uint64_t> runGapBits_ {0};
    std::int64_t capLastWakeNs_ = 0;     // device thread: the last capture commit's wake …
    std::int64_t capRunNs_ = 0;          // … and the first of its run
    std::int64_t devLastWakeNs_ = 0;     // device thread
    std::int64_t devSettleNs_ = 0;       // device thread: as masterSettleNs_, for its own clock
    double devAnchorNs_ = 0.0;           // device thread
    std::uint32_t devCuts_ = 0;          // device thread: playFillEst_.cuts() at the last period
    int devRun_ = 0;                     // device thread
    bool devGrouped_ = false;            // device thread
    std::int64_t burstGapNs_ = 0;
    int devStallFrames_ = 0;             // device thread: a run longer than this is a stall (copy of stallFrames_)
    double ratio_ = 1.0;
    std::uint64_t drops_ = 0, periods_ = 0;
    base::rt::SeqLock<BridgeStats> stats_;
};
} // namespace audio::bridge
