#include "audio/bridge/SecondaryBridge.h"

#include "base/IntMath.h"
#include "base/os/Fpu.h"
#include "dsp/BlockOps.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace audio::bridge
{
namespace
{
constexpr double kJitterSeconds = 0.003;
// Reserve for an unseeded loop at the edge of its range. The playback converter also needs
// its own lookahead. Long capture packets need extra room as their phase walks across a period.
constexpr double kAcquireSeconds = 0.0009;
constexpr double kDeviceRangePpm = 1000.0;
constexpr double kHeadroomPpm = 200.0;
// Leave room for the phase of a single device period as it walks across a USB packet boundary.
constexpr double kPacketPhaseSeconds = 0.0014;
constexpr double kCaptureAcquireSeconds = 0.00125;
// Undelivered beyond the learned maximum (plus a master period) by this much: the device has likely stopped.
constexpr double kLateSeconds = 0.001;
constexpr std::int64_t kBurstGapNs = 1000000; // periods handled closer together than this are one burst
// The most a real device holds back beyond its period: 8 ms URBs and 2 ms of lateness. Sizes the rings, not the target.
constexpr double kUrbAndLateSeconds = 0.010;
constexpr std::uint64_t kNoBound = 0x7ff0000000000000ull; // +∞

// A long period leaves few observations per window. Its packet boundary can
// walk across the window in either direction just as it can with grouped wakes.
bool sparseWakes(const BridgeConfig& config) noexcept
{
    return config.devicePeriod >= 2.0 * kJitterSeconds * config.deviceRate;
}

void storeRatio(std::atomic<std::uint64_t>& bits, double r) noexcept
{
    bits.store(std::bit_cast<std::uint64_t>(r), std::memory_order_release);
}
double loadRatio(const std::atomic<std::uint64_t>& bits) noexcept
{
    return std::bit_cast<double>(bits.load(std::memory_order_acquire));
}
// The master reads the capture ring and writes the playback ring (fades included) in these states only.
bool masterReads(BridgeState st) noexcept
{
    return st == BridgeState::Priming || st == BridgeState::Running || st == BridgeState::Stopping;
}
// Keeps the lowest value stored since the reader last exchanged it for kNoBound (a double's bits). Released, so a
// reader that acquires it also sees the commit made before it.
void storeLowest(std::atomic<std::uint64_t>& bits, double v) noexcept
{
    std::uint64_t low = bits.load(std::memory_order_relaxed);
    while (v < std::bit_cast<double>(low) &&
           ! bits.compare_exchange_weak(low, std::bit_cast<std::uint64_t>(v), std::memory_order_release,
                                        std::memory_order_relaxed))
    {
    }
}

// ARMv7 NEON flushes subnormals even when VFP preserves them. In that mode a SIMD
// multiply by one can still change the converter output. Keep that multiply in the path.
bool canSkipUnity() noexcept
{
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    return base::os::denormalsFlushToZero();
#else
    return true;
#endif
}

// The largest m ≤ n whose conversion fits in `avail` frames.
int fitting(const dsp::Asrc& a, int n, int avail, double step) noexcept
{
    int m = static_cast<int>(static_cast<double>(avail - a.table()->lookahead()) / step);
    m = std::clamp(m, 0, n);
    while (m > 0 && a.framesNeeded(m, step) > avail)
        --m;
    while (m < n && a.framesNeeded(m + 1, step) <= avail) // the estimate ignores the phase: it can be short
        ++m;
    return m;
}

// Gains for a dry ring: 1 (the current gain) until the fade, a fade to 0 over the last ≤ fade frames of `made`, then 0.
void dryGains(Envelope& env, float* g, int made, int n, int fade) noexcept
{
    const int len = std::min(fade, made);
    env.render(g, made - len);
    env.rampTo(0.0f, len);
    env.render(g + (made - len), len);
    env.set(0.0f);
    std::fill(g + made, g + n, 0.0f);
}

// Clears n frames of `count` buffers on a return before the converter has run, unless done() was called. The
// converters store their frames (they never add to them), so a period that converts clears only what it does not
// write; clearing every buffer first cost ~600 instructions a 64-frame device period on the unit's core (4 %).
class Unconverted
{
public:
    Unconverted(float* const* buffers, int count, int n) noexcept : buffers_(buffers), count_(count), n_(n) {}
    Unconverted(float* first, std::size_t stride, int count, int n) noexcept
        : first_(first), stride_(stride), count_(count), n_(n)
    {
    }
    Unconverted(const Unconverted&) = delete;
    Unconverted& operator=(const Unconverted&) = delete;
    ~Unconverted()
    {
        if (! done_)
            for (int c = 0; c < count_; ++c)
                std::fill_n(at(c), n_, 0.0f);
    }
    void done() noexcept { done_ = true; }
    // Clears what the converter did not write: frames [made, n) of a buffer it wrote, all n of one it did not.
    void rest(int c, bool written, int made) noexcept
    {
        const int from = written ? made : 0;
        std::fill_n(at(c) + from, n_ - from, 0.0f);
    }

private:
    float* at(int c) const noexcept
    {
        return buffers_ != nullptr ? buffers_[c] : first_ + static_cast<std::size_t>(c) * stride_;
    }
    float* const* buffers_ = nullptr;
    float* first_ = nullptr;
    std::size_t stride_ = 0;
    int count_ = 0, n_ = 0;
    bool done_ = false;
};
} // namespace

SecondaryBridge::SecondaryBridge() = default;
SecondaryBridge::~SecondaryBridge() = default;

void SecondaryBridge::prepare(const BridgeConfig& config)
{
    config_ = config;
    config_.masterPeriod = std::clamp(config_.masterPeriod, 1, kMaxPeriod);
    config_.devicePeriod = std::clamp(config_.devicePeriod, 1, kMaxPeriod);
    config_.deviceInputs = std::clamp(config_.deviceInputs, 0, kMaxDeviceChannels);
    config_.deviceOutputs = std::clamp(config_.deviceOutputs, 0, kMaxDeviceChannels);
    nominal_ = config_.deviceRate / config_.masterRate;
    hasCapture_ = config_.deviceInputs > 0;
    hasPlayback_ = config_.deviceOutputs > 0;

    tableIn_.build(config_.quality, dsp::AsrcTable::cutoffFor(nominal_));
    tableOut_.build(config_.quality, dsp::AsrcTable::cutoffFor(1.0 / nominal_));
    const int scale = std::max(1, static_cast<int>(std::ceil(nominal_)));
    // Room for twice the largest target a real device needs (a master period, a device period, its URBs and lateness,
    // J): the fill stands above the target by what arrives after the reader's clock reads it, and the writer needs room
    // for its next run. 2048 frames held that up to 256-frame periods; at 512 and 512 the writer skipped (overflows).
    const double rate = config_.deviceRate;
    const double held = config_.devicePeriod + (kUrbAndLateSeconds + kJitterSeconds) * rate + MirroredRing::kHistory;
    const auto room = [](double frames) { return static_cast<int>(std::ceil(2.0 * frames)); };
    capRing_.allocate(config_.deviceInputs,
                      std::max(config_.ringFrames * scale, room(config_.masterPeriod * nominal_ + held)));
    playRing_.allocate(config_.deviceOutputs,
                       std::max(config_.ringFrames, room(config_.masterPeriod + held / nominal_)));
    capRoutes_ = std::min(kMaxDeviceChannels, 2 * std::max(1, config_.deviceInputs));
    capBuf_.assign(static_cast<std::size_t>(capRoutes_) * kMaxPeriod, 0.0f);
    gains_.assign(kMaxPeriod, 0.0f);
    routeGains_.assign(kMaxPeriod, 1.0f);
    stopGains_.assign(kMaxPeriod, 1.0f);
    devGains_.assign(kMaxPeriod, 0.0f);

    // A target P + B + J (+ the converter's history and one device period of slack) must fit the capture ring.
    stallFrames_ = config_.devicePeriod + kStallSeconds * config_.deviceRate;
    // A normal device period can be shorter than a millisecond. Only group wakes faster than half
    // a period, otherwise a steady high-rate stream can look like a single never-ending burst.
    burstGapNs_ = std::min(kBurstGapNs, static_cast<std::int64_t>(0.5e9 * config_.devicePeriod / config_.deviceRate));
    devStallFrames_ = static_cast<int>(stallFrames_);
    burstCap_ = std::max(DriftTuning {}.minBurst,
                         capRing_.capacity() - std::lround(config_.masterPeriod * nominal_) -
                             kJitterSeconds * config_.deviceRate - tableIn_.history() - config_.devicePeriod);
    relearns_ = cutRelearns_ = 0;
    stallUntilNs_ = 0;
    // A saved offset is a hint. Even an in-range clock can return at the opposite
    // edge after a rate or clock-source change. If the initial error could exceed
    // the correction range, acquire from nominal with the normal latency budget.
    config_.seeded = config_.seeded && std::fabs(config_.seedPpm) <= kHeadroomPpm;
    if (! config_.seeded)
        config_.seedPpm = 0.0;
    const double seed = config_.seedPpm;
    DriftTuning tuning;
    tuning.scaleAlpha = true; // the prefilter's time constant the same at every BUFFER SIZE (DriftController.h)
    // Bring the fill back faster on initial clock mismatch (Ki = Kp² / 4). Average out the
    // packet beat over ~0.28 s during acquisition, then ~0.93 s after 9 s or early lock.
    tuning.kpAcquire = 0.005;
    tuning.kiAcquire = 6.25e-6;
    tuning.alpha = 1.0 / 48.0;
    tuning.trackAlpha = 1.0 / 160.0;
    tuning.settleAcquire = true; // an unseeded loop tracks only once its integrator has settled (DriftController.h)
    tuning.scaleRate = true;     // the loop's time constants the same at every device rate (DriftController.h)
    // Devices run up to ±1000 ppm off; the correction may go 20 % past that. Clamped at the range's edge, a device
    // that far off left the loop no headroom: what its fill lost while the loop acquired could never come back
    // (capture drops at 96 kHz −1000 ppm), and it was reported as pinned (a fault) while in range.
    tuning.clamp = (kDeviceRangePpm + kHeadroomPpm) * 1e-6;
    // Keep that headroom for transient fill correction. Learning it as clock drift
    // can keep draining the ring long after the burst that caused the error.
    tuning.integralClamp = kDeviceRangePpm * 1e-6;
    if (hasCapture_)
        control_.reset(static_cast<int>(std::lround(config_.masterPeriod * nominal_)), config_.deviceRate,
                       config_.seeded, seed, tuning);
    else
        control_.reset(config_.masterPeriod, config_.masterRate, config_.seeded, seed, tuning);
    playStep_ = 1.0 / nominal_;
    stepFrames_ = 0;
    // Keep the actual filter reach in addition to the shortfall while an unseeded loop acquires.
    const double jitter = kJitterSeconds * config_.masterRate;
    const double period = config_.devicePeriod / nominal_;
    playReserve_ = std::min(kAcquireSeconds * config_.masterRate + tableOut_.lookahead(), jitter);
    // Very long periods can span two scheduling windows. Allow for phase and filter reach
    // independently so a late single packet cannot starve the converter.
    if (period >= 2.0 * jitter)
        playReserve_ = std::min(jitter, 0.5 * jitter + tableOut_.lookahead());
    else if (period >= jitter)
        playReserve_ = std::max(playReserve_, kPacketPhaseSeconds * config_.masterRate);
    playTarget_ = std::ceil(config_.masterPeriod + period + jitter + playReserve_);
    trim_.reset(playTarget_, config_.masterPeriod);
    capFillEst_.reset();
    playFillEst_.reset();
    playClock_.reset();
    devFrames_ = 0;
    masterClock_.reset();
    masterFrames_ = 0;
    masterWakeNs_ = 0;
    masterPeriodNs_ = static_cast<std::int64_t>(config_.masterPeriod * 1e9 / config_.masterRate);
    capCuts_ = devCuts_ = 0;
    pendingMax_ = 0.0;
    runGapMin_ = std::bit_cast<double>(kNoBound);
    runGapSum_ = 0.0;
    runGaps_ = 0;
    capAbsent_ = false;
    drift_ = seed * 1e-6;
    driftPrimed_ = false;
    ratio_ = nominal_ * (1.0 + seed * 1e-6);
    storeRatio(ratioBits_, ratio_);
    asrcIn_.prepare(tableIn_, ratio_);
    asrcOut_.prepare(tableOut_, 1.0 / ratio_);

    capBase_ = playBase_ = 0;
    playEstBits_.store(kNoFill, std::memory_order_relaxed);
    playArmed_.store(false, std::memory_order_relaxed);
    devGroupedPub_.store(false, std::memory_order_relaxed);
    measureBursts_.store(true, std::memory_order_relaxed);
    heldBoundBits_.store(kNoBound, std::memory_order_relaxed);
    runGapBits_.store(kNoBound, std::memory_order_relaxed);
    devSkipped_ = 0;
    capLastWakeNs_ = capRunNs_ = 0;
    devLastWakeNs_ = devSettleNs_ = masterSettleNs_ = 0;
    devRun_ = 0;
    devGrouped_ = false;
    playPrimed_ = false;
    playFillPub_.store(0, std::memory_order_relaxed);
    capEnv_.set(0.0f);
    playEnv_.set(0.0f);
    routeEnv_.set(1.0f);
    stopEnv_.set(1.0f);
    lost_.store(false, std::memory_order_relaxed);
    stopRequested_.store(false, std::memory_order_relaxed);
    overflowed_.store(false, std::memory_order_relaxed);
    playDrops_.store(0, std::memory_order_relaxed);
    overflows_.store(0, std::memory_order_relaxed);
    devicePeriods_.store(0, std::memory_order_relaxed);
    heardSignal_.store(false, std::memory_order_relaxed);
    drops_ = periods_ = 0;
    capFill_ = 0;
    capPrimedOnce_ = false;
    heldMask_ = 0;
    holdFrames_ = 0;
    state_.store(hasCapture_ ? BridgeState::Priming : BridgeState::Running, std::memory_order_release);
    publish();
}

void SecondaryBridge::setRoute(const BridgeRoute& route)
{
    routes_.offer(std::make_unique<BridgeRoute>(route)); // rt-ok: message thread
}

BridgeStats SecondaryBridge::stats() const noexcept
{
    BridgeStats s = stats_.load();
    s.state = state();
    s.playDrops = playDrops_.load(std::memory_order_relaxed);
    s.overflows = overflows_.load(std::memory_order_relaxed);
    s.playFill = playFillPub_.load(std::memory_order_relaxed);
    s.devicePeriods = devicePeriods_.load(std::memory_order_relaxed);
    s.heardSignal = heardSignal_.load(std::memory_order_relaxed);
    return s;
}

// ---------------------------------------------------------------------------------------------- device thread

void SecondaryBridge::process(const hal::AudioIO& io) noexcept
{
    devicePeriods_.fetch_add(1, std::memory_order_relaxed);
    // Until the first non-zero sample: a device that streams but is not ready delivers digital zeros (seen with
    // interfaces opened while they were still starting up); the device manager reopens it.
    if (! heardSignal_.load(std::memory_order_relaxed))
        for (const float* ch : io.inputs)
            if (ch != nullptr && std::any_of(ch, ch + io.frames, [](float v) { return v != 0.0f; }))
            {
                heardSignal_.store(true, std::memory_order_relaxed);
                break;
            }
    deviceCapture(io);
    devicePlayback(io);
}

void SecondaryBridge::deviceCapture(const hal::AudioIO& io) noexcept
{
    const int channels = std::min(static_cast<int>(io.inputs.size()), capRing_.channels());
    if (channels <= 0 || io.frames <= 0)
        return;
    if (capRing_.writable() < io.frames) // the master fell behind (or stopped): it re-primes
    {
        capRing_.skip(io.frames, io.wakeNs);
        devSkipped_ += static_cast<std::uint64_t>(io.frames);
        overflowed_.store(true, std::memory_order_release);
        // Counted while the master reads the ring: once it has stopped (quiet, lost, idle) the ring only fills up, one
        // "overflow" a device period until the device closes (3431 in the 10 s a simulated device ran on).
        if (masterReads(state()))
            overflows_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    // How long this commit held its frames back, for the burst the master learns (FillEstimator::heldBack): what was
    // produced before it, less its stamp in frames. Kept as the lowest since the master last took it.
    const bool learning = measureBursts_.load(std::memory_order_relaxed);
    const double bound = learning ? base::unsignedToDouble(capRing_.written() + devSkipped_) -
                                        config_.deviceRate * 1e-9 * base::toDouble(io.wakeNs)
                                  : 0.0;
    for (int c = 0; c < channels; ++c)
        capRing_.write(c, io.inputs[static_cast<std::size_t>(c)], io.frames);
    capRing_.commit(io.frames, io.wakeNs, burstGapNs_);
    if (! learning)
        return;
    storeLowest(heldBoundBits_, bound);
    // A run (periods handled less than burstGapNs_ apart) starts: what the device produced since the last one began.
    if (io.wakeNs - capLastWakeNs_ >= burstGapNs_)
    {
        if (capRunNs_ != 0)
            storeLowest(runGapBits_, config_.deviceRate * 1e-9 * base::toDouble(io.wakeNs - capRunNs_));
        capRunNs_ = io.wakeNs;
    }
    capLastWakeNs_ = io.wakeNs;
}

void SecondaryBridge::devicePlayback(const hal::AudioIO& io) noexcept
{
    const int n = std::min(io.frames, kMaxPeriod);
    const int outs = static_cast<int>(io.outputs.size());
    Unconverted silent(io.outputs.data(), outs, io.frames); // every output, on a return before the converter runs
    const int channels = std::min(outs, playRing_.channels());
    if (channels <= 0 || n <= 0)
        return;
    std::int64_t stamp = 0;
    std::uint64_t skipped = 0;
    const std::uint64_t w = playRing_.snapshot(stamp, &skipped);
    int avail = static_cast<int>(w - playBase_);
    // Only the first completed burst matters. Disregard a thread catching up after a stall.
    if (! devGrouped_)
    {
        if (devLastWakeNs_ != 0 && io.wakeNs - devLastWakeNs_ < burstGapNs_)
            devRun_ = std::min(devRun_ + n, devStallFrames_ + 1);
        else
        {
            if (devRun_ > config_.devicePeriod && devRun_ <= devStallFrames_)
            {
                devGrouped_ = true;
                devGroupedPub_.store(true, std::memory_order_relaxed);
            }
            devRun_ = n;
        }
        devLastWakeNs_ = io.wakeNs;
    }
    // The fill estimate's deviation from the raw fill depends only on where the writer is at the reader's time, not
    // on the reader's base: it runs from the first commit on, so it has settled by the time playback starts (a fresh
    // envelope jumps by up to a burst while it finds its edge).
    const double devOffset = playClock_.offsetNs();
    const std::int64_t devNow = playClock_.update(devFrames_, io.wakeNs, config_.deviceRate,
                                                 devGrouped_ || sparseWakes(config_));
    devFrames_ += static_cast<std::uint64_t>(n);
    // The clock jumped: lost time (an xrun) if it still stands that much higher once a catch-up would be over.
    if (playClock_.lostNs() > 0 && devSettleNs_ == 0)
    {
        devSettleNs_ = io.wakeNs + kSettleNs;
        devAnchorNs_ = devOffset;
    }
    bool lostTime = false;
    if (devSettleNs_ != 0 && io.wakeNs >= devSettleNs_)
    {
        lostTime = playClock_.offsetNs() - devAnchorNs_ > ReaderClock::kLostNs;
        devSettleNs_ = 0;
    }
    double estDev = 0.0;
    if (w > 0)
    {
        const double raw = avail - asrcOut_.frac();
        estDev = playFillEst_.update(raw, w, stamp, devNow, config_.masterRate, skipped) - raw;
    }
    // The master lost time: the estimate was a phantom gap high until this cut, the ring is that much below target.
    bool cut = playFillEst_.cuts() != devCuts_;
    devCuts_ = playFillEst_.cuts();
    if (! playPrimed_)
    {
        if (! playArmed_.load(std::memory_order_acquire) || devSettleNs_ != 0)
        {
            // Keep enough real history to prime even if the last commit is ahead of the reader's
            // clock. Once released, frames belong to the writer and must never be reclaimed.
            const int keep = playRing_.capacity() / 2;
            if (avail > keep)
            {
                playBase_ = w - static_cast<std::uint64_t>(keep);
                playRing_.release(playBase_ - static_cast<std::uint64_t>(asrcOut_.history()));
            }
            return;
        }
        const int start = static_cast<int>(std::lround(playTarget_ - estDev)); // the estimated fill on the target
        playStep_ = 1.0 / loadRatio(ratioBits_);
        asrcOut_.reset(playStep_);
        if (start < asrcOut_.history() || asrcOut_.framesNeeded(n, playStep_) > start)
        {
            // As on the capture side: more undelivered than the target (or so much that this period would run the
            // ring dry right after the fade-in), discard so that the master can write.
            playBase_ = w;
            playRing_.release(w - std::min<std::uint64_t>(w, static_cast<std::uint64_t>(asrcOut_.history())));
            return;
        }
        if (avail < start + asrcOut_.history())
            return;
        playBase_ = w - static_cast<std::uint64_t>(start);
        avail = start;
        trim_.reset(playTarget_, config_.masterPeriod);
        playEnv_.set(0.0f);
        playEnv_.rampTo(1.0f, kFadeIn);
        playPrimed_ = true;
        cut = false; // primed on the corrected estimate
    }
    const double trim = hasCapture_ ? trim_.update(avail - asrcOut_.frac() + estDev) : 0.0;
    if (! hasCapture_) // the master steers by the fill this device plays on (controlFromPlayback)
        playEstBits_.store(std::bit_cast<std::uint64_t>(avail - asrcOut_.frac() + estDev), std::memory_order_relaxed);
    if (n != stepFrames_)
    {
        stepFrames_ = n;
        stepAlpha_ = 1.0 - std::exp(-n / (config_.deviceRate * kStepSeconds));
    }
    playStep_ += stepAlpha_ * ((1.0 + trim) / loadRatio(ratioBits_) - playStep_);
    const double step = playStep_;
    const std::uint64_t mask = playMask_.load(std::memory_order_acquire);
    const float* in[kMaxDeviceChannels];
    float* out[kMaxDeviceChannels];
    for (int c = 0; c < channels; ++c)
    {
        const bool on = (mask >> c & 1u) != 0;
        in[c] = on ? playRing_.at(c, playBase_) : nullptr;
        out[c] = on ? io.outputs[static_cast<std::size_t>(c)] : nullptr;
    }
    // As on the capture side: dry once this period and a 64-sample fade no longer fit, so the fade is made of signal.
    const int reach = fitting(asrcOut_, n + kFadeOutDrop, avail, step);
    const bool dry = reach < n || lostTime || cut;
    const int made = dry ? std::min(n, reach) : n;
    playBase_ += static_cast<std::uint64_t>(asrcOut_.process(in, out, channels, made, step));
    playRing_.release(playBase_ - static_cast<std::uint64_t>(asrcOut_.history()));
    silent.done();
    for (int c = 0; c < outs; ++c)
        silent.rest(c, c < channels && out[c] != nullptr, made);
    playFillPub_.store(avail, std::memory_order_relaxed);
    if (! dry && ! playEnv_.ramping() && playEnv_.gain() == 1.0f && canSkipUnity())
        return;
    float* g = devGains_.data();
    if (dry)
    {
        dryGains(playEnv_, g, made, n, kFadeOutDrop);
        // A drop while the master writes; a ring that ran out after it stopped (its fade-out played) is the stop.
        if (masterReads(state()))
            playDrops_.fetch_add(1, std::memory_order_relaxed);
        // The master stalled or lost time (not this device: its lost time leaves the ring too full): prime on the
        // commits it makes from now on (FillEstimator::reseed). Not after a cut, which has just put the estimate on
        // the best of two windows' commits: reseeded, the ring primed on one commit's bound, up to a wake's lateness
        // low, and the loop drained the excess at 80–110 ppm for 10 s (a 5 ms device xrun at P 256).
        if (! lostTime && ! cut)
            playFillEst_.reseed(w + skipped);
        playPrimed_ = false;
        playEstBits_.store(kNoFill, std::memory_order_relaxed);
    }
    else
        playEnv_.render(g, n);
    for (int c = 0; c < channels; ++c)
        if (out[c] != nullptr)
            dsp::multiply(out[c], g, n);
}

// ---------------------------------------------------------------------------------------------- master thread

void SecondaryBridge::startPriming() noexcept
{
    control_.rearm();
    state_.store(BridgeState::Priming, std::memory_order_release);
}

void SecondaryBridge::beginPeriod(int frames, std::uint64_t /*periodIndex*/, std::int64_t nowNs) noexcept
{
    ++periods_;
    frames = std::clamp(frames, 0, kMaxPeriod);
    // The master's own clock (its frame count), not its wake time: a late wake would show as a jump of the
    // extrapolated fill by the lateness (2 ms = 88 frames), noise the loop would turn into ratio ripple.
    const double masterOffset = masterClock_.offsetNs();
    masterNowNs_ = masterClock_.update(masterFrames_, nowNs, config_.masterRate);
    masterWakeNs_ = nowNs;
    masterFrames_ += static_cast<std::uint64_t>(frames);
    // As on the device thread, check whether the jump remains once the clock has settled.
    // The capture ring then holds that much more than its target, which the loop would shed for up to a minute.
    if (masterClock_.lostNs() > 0 && masterSettleNs_ == 0)
    {
        masterSettleNs_ = nowNs + kSettleNs;
        masterAnchorNs_ = masterOffset;
    }
    masterLost_ = false;
    if (masterSettleNs_ != 0 && nowNs >= masterSettleNs_)
    {
        masterLost_ = masterClock_.offsetNs() - masterAnchorNs_ > ReaderClock::kLostNs;
        masterSettleNs_ = 0;
    }
    // A new routing: fade the current one out (≤ 64), then the new one in (finishRouteSwap).
    const BridgeRoute* r = routes_.update(periods_);
    if (r != active_ && r != next_)
    {
        if (active_ == nullptr)
        {
            active_ = r;
            activeMask_ = r->outputMask();
            routeEnv_.set(0.0f);
            routeEnv_.rampTo(1.0f, kFadeIn);
        }
        else
        {
            next_ = r;
            routeEnv_.rampTo(0.0f, std::min(kFadeOutDrop, frames));
        }
    }
    routeUnity_ = ! routeEnv_.ramping() && routeEnv_.gain() == 1.0f;
    if (! routeUnity_)
        routeEnv_.render(routeGains_.data(), frames);

    BridgeState st = state();
    if (lost_.load(std::memory_order_acquire) && st != BridgeState::Lost)
    {
        capEnv_.rampTo(0.0f, kFadeOutLost);
        st = BridgeState::Lost;
        state_.store(st, std::memory_order_release);
    }
    else if (stopRequested_.load(std::memory_order_acquire) &&
             (st == BridgeState::Priming || st == BridgeState::Running))
    {
        // Only pullCapture() moves the capture envelope: ramped on an output-only device, it would never end, and the
        // device would never report Quiet (the manager would keep it open in Retiring).
        if (hasCapture_)
            capEnv_.rampTo(0.0f, kFadeOutLost);
        stopEnv_.rampTo(0.0f, kFadeOutLost);
        st = BridgeState::Stopping;
        state_.store(st, std::memory_order_release);
    }
    stopUnity_ = ! stopEnv_.ramping() && stopEnv_.gain() == 1.0f;
    if (! stopUnity_)
        stopEnv_.render(stopGains_.data(), frames);
    if (hasCapture_)
        pullCapture(frames);
    else if (st == BridgeState::Running)
        controlFromPlayback();
    if (st == BridgeState::Stopping && ! capEnv_.ramping() && ! stopEnv_.ramping())
        state_.store(BridgeState::Quiet, std::memory_order_release);
}

void SecondaryBridge::trackDrift(double u) noexcept
{
    // DRIFT: the correction averaged over ~2 s. While the loop settles its integrator alone can sit tens of ppm off
    // with the proportional term carrying the rest; the average is what the clocks really differ by.
    const double a = std::min(1.0, config_.masterPeriod / (2.0 * config_.masterRate));
    drift_ = driftPrimed_ ? drift_ + a * (u - drift_) : u;
    driftPrimed_ = true;
}

void SecondaryBridge::updatePlayTarget() noexcept
{
    if (! hasPlayback_ || playArmed_.load(std::memory_order_relaxed))
        return;
    // Grouped periods still play at distinct sample times. At 44.1/48 kHz reserve for
    // the phase of the packet boundary. Higher rates need the full allowance when long
    // packets slip by a device period under load. Freeze the target before priming.
    const double jitter = kJitterSeconds * config_.masterRate;
    const double phase = config_.deviceRate > 48000.0 ? jitter : 0.5 * jitter;
    const double extra = devGroupedPub_.load(std::memory_order_relaxed) ? phase : 0.0;
    const double burst = config_.devicePeriod / nominal_ + std::max(playReserve_, extra);
    if (! hasCapture_)
        control_.observeBurst(burst);
    if (control_.learned())
    {
        playTarget_ = std::ceil(hasCapture_ ? config_.masterPeriod + burst + jitter : control_.target());
        playArmed_.store(true, std::memory_order_release);
    }
}

void SecondaryBridge::controlFromPlayback() noexcept
{
    updatePlayTarget();
    // Mirror the device's estimated fill error about the controller target. Use the same rounded
    // target as the device. Raw fills beat against the two period sizes and modulate the ratio.
    const double fill = std::bit_cast<double>(playEstBits_.load(std::memory_order_relaxed));
    if (std::isnan(fill))
        return;
    const double u = control_.update(control_.target() + playTarget_ - fill);
    ratio_ = nominal_ * (1.0 + u);
    trackDrift(u);
    storeRatio(ratioBits_, ratio_);
}

void SecondaryBridge::restartLearning() noexcept
{
    pendingMax_ = 0.0;
    runGapMin_ = std::bit_cast<double>(kNoBound);
    runGapSum_ = 0.0;
    runGaps_ = 0;
    capRing_.clearMaxCommit();
    control_.relearn();
}

void SecondaryBridge::pullCapture(int n) noexcept
{
    const int routes = active_ != nullptr ? std::min(active_->inputCount, capRoutes_) : 0;
    Unconverted silent(capBuf_.data(), kMaxPeriod, routes, n); // the engine reads every route's buffer
    // We fell behind (the device skipped periods for want of room). What the ring holds is intact (the writer skips,
    // it never overwrites): this period still plays from it and fades out, then the ring re-primes to target.
    const bool overflowed = overflowed_.exchange(false, std::memory_order_acq_rel);
    // Stop exchanging the two burst measurements after the last window that could restart learning.
    // Take them before the snapshot so it covers every commit they describe.
    double heldBound = std::bit_cast<double>(kNoBound), runGap = heldBound;
    const bool measuring = measureBursts_.load(std::memory_order_relaxed);
    if (measuring)
    {
        heldBound = std::bit_cast<double>(heldBoundBits_.exchange(kNoBound, std::memory_order_acquire));
        runGap = std::bit_cast<double>(runGapBits_.exchange(kNoBound, std::memory_order_relaxed));
    }
    std::int64_t stamp = 0;
    std::uint64_t skipped = 0;
    const std::uint64_t w = capRing_.snapshot(stamp, &skipped);
    int avail = static_cast<int>(w - capBase_);
    capFill_ = avail;
    // As on the playback side: the estimator runs from the first commit on, through priming. estDev = the frames the
    // device has produced but not yet delivered; held = the most it held back just before a commit since the last
    // period (every commit, not only where this period's boundary fell).
    const int largest = capRing_.maxCommit();
    double estDev = 0.0, held = 0.0;
    if (w > 0)
    {
        const double raw = avail - asrcIn_.frac();
        estDev = capFillEst_.update(raw, w, stamp, masterNowNs_, config_.deviceRate, skipped,
                                    largest > config_.devicePeriod || sparseWakes(config_)) - raw;
        if (heldBound != std::bit_cast<double>(kNoBound))
            held = capFillEst_.heldBack(heldBound);
    }
    // The device lost time: the estimate was a phantom gap high until this cut, the ring is that much below target.
    bool cut = capFillEst_.cuts() != capCuts_;
    capCuts_ = capFillEst_.cuts();
    // The loop holds the extrapolated fill on target, so the raw fill dips below it by what is still undelivered: a
    // URB, plus the part of a device period the previous URB left over, plus the device thread's lateness. The burst
    // B of the target is the largest of that and of the largest delivery seen during the learning window.
    // Lost time while the burst was learned (the estimate cuts its envelope one to three windows later, so up to
    // that long after the window ended): it counted as undelivered, in the learned burst and as stalls. Learn again,
    // with the stall budget back (a device that keeps losing time learns its worst after a few, as one that stalls).
    const bool canRelearn = measuring &&
                            (! control_.learned() || masterNowNs_ - learnedNs_ < 3 * FillEstimator::kWindowNs);
    if (cut && canRelearn && cutRelearns_ < kMaxRelearns)
    {
        ++cutRelearns_;
        relearns_ = 0;
        stallUntilNs_ = 0;
        restartLearning();
    }
    else if (! control_.learned())
    {
        // A stall while learning (the device delivered nothing for longer than any burst, or caught up in one run):
        // learn again from here, as a reopened device would. After a few, the stalls count, capped below.
        const double pending = std::max(estDev, held) + tableIn_.lookahead();
        const bool stalled = pending > stallFrames_ || largest > stallFrames_;
        if (stalled && relearns_ < kMaxRelearns)
        {
            // Count at most half a second of consecutive resets as one stall. A continuous
            // run of short wakes cannot hold the learning window open indefinitely.
            if (masterNowNs_ >= stallUntilNs_)
            {
                ++relearns_;
                stallUntilNs_ = masterNowNs_ + 500'000'000;
            }
            restartLearning();
        }
        else
        {
            pendingMax_ = std::max(pendingMax_, pending);
            if (runGap < stallFrames_)
            {
                runGapMin_ = std::min(runGapMin_, runGap);
                runGapSum_ += runGap;
                ++runGaps_;
            }
        }
        if (! stalled)
            stallUntilNs_ = 0;
    }
    const bool wasLearned = control_.learned();
    if (! wasLearned)
        control_.observeBurst(std::min(std::max(static_cast<double>(capRing_.maxCommit()), pendingMax_), burstCap_));
    else if (measuring && ! canRelearn)
        measureBursts_.store(false, std::memory_order_relaxed);
    if (! wasLearned && control_.learned())
    {
        learnedNs_ = masterNowNs_;
        // If every run of the window brought a period or more, what a commit holds back is
        // that URB plus the part of a period the last one left over, up to a period less a frame. Where the leftover
        // sits walks with the clocks' offset, slowly when the URB is close to whole periods: a 96 kHz device 1000 ppm
        // slow, 767-frame URBs and 256-frame periods, took 2 s to walk it across, so the window saw 768 frames held
        // back and 1022 came later, 10 drops a minute.
        if (runGapMin_ >= config_.devicePeriod && runGapMin_ < stallFrames_)
            pendingMax_ = std::max(pendingMax_, runGapMin_ + config_.devicePeriod - 1 + tableIn_.lookahead());
        // With long grouped deliveries a single unusually close wake can put the minimum below a
        // period. Bound the leftover from the mean interval too. When wake variation consumes
        // more than half the jitter margin, allow for acquisition during that slow phase walk.
        const double meanGap = runGapSum_ / std::max(1, runGaps_);
        if (largest > config_.devicePeriod && meanGap >= config_.devicePeriod &&
            meanGap > 2.0 * kJitterSeconds * config_.deviceRate)
        {
            const double excess = meanGap - runGapMin_ - 0.5 * kJitterSeconds * config_.deviceRate;
            const double reserve = std::clamp(excess, 0.0, kCaptureAcquireSeconds * config_.deviceRate);
            pendingMax_ = std::max(pendingMax_, meanGap + config_.devicePeriod - 1 + tableIn_.lookahead() + reserve);
        }
        // A quiet learning window can hide the entire wake jitter until after priming.
        // Leave room for acquisition while the loop catches a slow device. Credit any
        // headroom already measured above a regular delivery and its leftover frames.
        // Sub-millisecond periods have less than a millisecond of slack in one callback.
        const double gap = runGaps_ > 0 ? runGapMin_ : 0.0;
        const double regular = std::max(gap, static_cast<double>(config_.devicePeriod)) +
                               config_.devicePeriod - 1 + tableIn_.lookahead();
        const bool shortPeriod = config_.devicePeriod < 0.001 * config_.deviceRate;
        // A fast seed on a slow device increases the initial shortfall by up to 20 %.
        const double mismatch = 1.0 + std::max(0.0, config_.seedPpm) / kDeviceRangePpm;
        const double margin = (shortPeriod ? kCaptureAcquireSeconds : kAcquireSeconds * mismatch) * config_.deviceRate;
        const double burst = std::min(std::max(control_.burst(), pendingMax_), burstCap_);
        const double extra = std::round(std::clamp(regular + margin - burst, 0.0, margin));
        const double reserve = std::min(extra, burstCap_ - burst);
        control_.raiseBurst(burst, reserve);
        pendingMax_ += reserve;
    }
    updatePlayTarget();
    BridgeState st = state();
    if (st == BridgeState::Priming)
    {
        // The ring's fill is a sawtooth of the device's bursts: prime so that its estimated mean (not the fill of this
        // moment, anywhere on the tooth) sits on the target, or the loop starts a part of a burst off.
        const int target = static_cast<int>(std::lround(control_.target() - estDev));
        asrcIn_.reset(ratio_);
        if (target < asrcIn_.history() || asrcIn_.framesNeeded(n, ratio_) > target)
        {
            // More undelivered than the whole target (the device has not committed for long, e.g. after it found
            // the ring full), or so much that this period would run the ring dry right after the fade-in: discard the
            // ring so that it can deliver again; the estimate is sane after that.
            capBase_ = w;
            capRing_.release(w - std::min<std::uint64_t>(w, static_cast<std::uint64_t>(asrcIn_.history())));
            return;
        }
        if (avail < target + asrcIn_.history())
            return; // silence until the ring holds its target
        capBase_ = w - static_cast<std::uint64_t>(target);
        if (! control_.learned() || masterSettleNs_ != 0)
        {
            // The first attach waits out the burst learning window, dropping what the device delivers meanwhile; so
            // does a re-prime while the master's clock settles after a jump.
            capRing_.release(capBase_ - static_cast<std::uint64_t>(asrcIn_.history()));
            return;
        }
        avail = target;
        capEnv_.set(0.0f);
        capEnv_.rampTo(1.0f, kFadeIn);
        capPrimedOnce_ = true;
        cut = false; // primed on the corrected estimate
        st = BridgeState::Running;
        state_.store(st, std::memory_order_release);
    }
    // Absent from the first period after the fade-out has ended (the fade's last period still carries signal).
    capAbsent_ = st == BridgeState::Lost && ! capEnv_.ramping() && capEnv_.gain() == 0.0f;
    if (st == BridgeState::Quiet || st == BridgeState::Idle ||
        ((st == BridgeState::Lost || st == BridgeState::Stopping) && ! capEnv_.ramping() && capEnv_.gain() == 0.0f))
        return;
    if (st == BridgeState::Running)
    {
        const double u = control_.update(avail - asrcIn_.frac() + estDev);
        ratio_ = nominal_ * (1.0 + u);
        trackDrift(u);
        storeRatio(ratioBits_, ratio_);
    }
    const float* in[kMaxDeviceChannels];
    float* out[kMaxDeviceChannels];
    for (int k = 0; k < routes; ++k)
    {
        const auto& route = active_->inputs[static_cast<std::size_t>(k)];
        const bool ok = route.deviceChannel < capRing_.channels();
        in[k] = ok ? capRing_.at(route.deviceChannel, capBase_) : nullptr;
        out[k] = ok ? capBuf_.data() + static_cast<std::size_t>(k) * kMaxPeriod : nullptr;
    }
    // What the ring can still give (output frames): a fade must end where the signal ends, never cut it. Running and
    // with the device clearly later than it ever was while the burst was learned (it has likely stopped), the ring counts as
    // dry once this period and a 64-sample fade after it no longer fit, so the fade-out is still made of signal;
    // otherwise only when this period does not fit (more is on its way). Fading out (lost, stopping), the fade is
    // shortened to what is left.
    const int reach = fitting(asrcIn_, n + kFadeOutLost, avail, ratio_);
    bool dry = false;
    if (st == BridgeState::Running)
    {
        // The learned maximum holds every commit's held-back frames; a master period more stays as margin (estDev is
        // read at the period's boundary, and only a device clearly later than ever is late).
        const bool late = control_.learned() &&
                          estDev > pendingMax_ + config_.masterPeriod * nominal_ + kLateSeconds * config_.deviceRate;
        dry = reach < n + (late ? kFadeOutDrop : 0) || overflowed || masterLost_ || cut;
    }
    else
    {
        if (capEnv_.ramping() && capEnv_.left() > reach)
            capEnv_.rampTo(0.0f, reach);
        dry = reach < n;
    }
    const int made = dry ? std::min(n, reach) : n;
    capBase_ += static_cast<std::uint64_t>(asrcIn_.process(in, out, routes, made, ratio_));
    capRing_.release(capBase_ - static_cast<std::uint64_t>(asrcIn_.history()));
    silent.done();
    for (int k = 0; k < routes; ++k)
        silent.rest(k, out[k] != nullptr, made);
    if (! dry && routeUnity_ && ! capEnv_.ramping() && capEnv_.gain() == 1.0f && canSkipUnity())
        return;
    float* g = gains_.data();
    if (dry)
    {
        if (st == BridgeState::Running)
        {
            dryGains(capEnv_, g, made, n, kFadeOutDrop);
            ++drops_;
            // As on the device thread: the device stalled or lost time (not the master: an overflow or its lost time
            // leaves the ring too full), prime on its commits from now on; not after a cut.
            if (! overflowed && ! masterLost_ && ! cut)
                capFillEst_.reseed(w + skipped);
            startPriming(); // the integrator is kept
        }
        else
        {
            capEnv_.render(g, made); // reaches 0 at `made` (shortened above)
            capEnv_.set(0.0f);
            std::fill(g + made, g + n, 0.0f);
        }
    }
    else
        capEnv_.render(g, n);
    if (! routeUnity_)
        dsp::multiply(g, routeGains_.data(), n);
    for (int k = 0; k < routes; ++k)
        if (out[k] != nullptr)
            dsp::multiply(out[k], g, n);
}

void SecondaryBridge::collectInputs(const float** engineIn, int numIn) const noexcept
{
    if (active_ == nullptr)
        return;
    const BridgeState st = state();
    const bool absent = st == BridgeState::Lost && capAbsent_;
    const int routes = std::min(active_->inputCount, capRoutes_);
    for (int k = 0; k < routes; ++k)
    {
        const int e = active_->inputs[static_cast<std::size_t>(k)].engineInput;
        if (e >= 0 && e < numIn)
            engineIn[e] = absent ? nullptr : capBuf_.data() + static_cast<std::size_t>(k) * kMaxPeriod;
    }
}

std::uint32_t SecondaryBridge::routedOutputs(int first, int count) const noexcept
{
    if (active_ == nullptr || lost() || stopRequested_.load(std::memory_order_acquire) ||
        ! playArmed_.load(std::memory_order_acquire))
        return 0;
    std::uint32_t mask = 0;
    for (int c = 0; c < config_.deviceOutputs; ++c)
    {
        const int index = active_->outputs[static_cast<std::size_t>(c)].engineOutput - first;
        if (index >= 0 && index < count)
            mask |= 1u << index;
    }
    return mask;
}

void SecondaryBridge::endPeriod(const float* const* engineOut, int numOut, int frames) noexcept
{
    frames = std::clamp(frames, 0, kMaxPeriod);
    // Timestamp the period at its fixed render deadline. A new high-water mark in DSP load must
    // never move the clock origin or look like an xrun. A late wake still moves the stamp, and
    // the reader only sees the frames once they have actually been committed.
    const std::int64_t stampNs = masterWakeNs_ + masterPeriodNs_;
    const BridgeState st = state();
    if (hasPlayback_ && st != BridgeState::Lost && st != BridgeState::Quiet)
    {
        if (playRing_.writable() < frames) // the device thread stalled: it re-primes when it comes back
        {
            playRing_.skip(frames, stampNs);
            overflows_.fetch_add(1, std::memory_order_relaxed);
        }
        else
        {
            float* g = gains_.data();
            const float* env = nullptr;
            if (routeUnity_)
                env = stopUnity_ ? nullptr : stopGains_.data();
            else if (stopUnity_)
                env = routeGains_.data();
            else
            {
                dsp::copyGain(g, routeGains_.data(), stopGains_.data(), frames);
                env = g;
            }
            for (int c = 0; c < playRing_.channels(); ++c)
            {
                const BridgeRoute::Output o =
                    active_ != nullptr ? active_->outputs[static_cast<std::size_t>(c)] : BridgeRoute::Output {};
                const float* src = o.engineOutput >= 0 && o.engineOutput < numOut ? engineOut[o.engineOutput] : nullptr;
                if (src != nullptr)
                    playRing_.writeScaled(c, src, env, o.gain, frames);
                else
                    playRing_.writeRamp(c, nullptr, frames, 0.0f, 0.0f);
            }
            playRing_.commit(frames, stampNs);
        }
    }
    finishRouteSwap(frames);
    publish();
}

void SecondaryBridge::finishRouteSwap(int frames) noexcept
{
    if (next_ != nullptr && ! routeEnv_.ramping() && routeEnv_.gain() == 0.0f)
    {
        // The old route's last (faded) frames are still in the play ring: keep its channels converted until played.
        heldMask_ |= activeMask_;
        holdFrames_ = 2 * playRing_.capacity();
        active_ = next_;
        activeMask_ = active_->outputMask();
        next_ = nullptr;
        routeEnv_.rampTo(1.0f, kFadeIn);
    }
    if (holdFrames_ > 0 && (holdFrames_ -= frames) <= 0)
        heldMask_ = 0;
    playMask_.store(activeMask_ | heldMask_, std::memory_order_release);
}

void SecondaryBridge::publish() noexcept
{
    BridgeStats s;
    s.state = state();
    s.locked = control_.locked();
    s.pinned = control_.pinned();
    s.ppm = drift_ * 1e6;
    s.correctionPpm = (ratio_ / nominal_ - 1.0) * 1e6;
    s.drops = drops_;
    s.captureFill = capFill_;
    s.captureTarget = hasCapture_ ? static_cast<int>(std::lround(control_.target())) : 0;
    s.burst = static_cast<int>(std::lround(control_.burst()));
    s.playTarget = static_cast<int>(std::lround(playTarget_));
    const double fir = 0.5 * tableIn_.taps();
    if (hasCapture_)
        s.inputLatencyMs = (control_.burst() + control_.target() - config_.masterPeriod * nominal_ + fir) /
                           config_.deviceRate * 1000.0;
    if (hasPlayback_)
        s.outputLatencyMs = (config_.masterPeriod + playTarget_ + 0.5 * tableOut_.taps()) / config_.masterRate * 1000.0;
    s.deviceRate = config_.deviceRate;
    s.masterPeriods = periods_;
    s.faded = s.state == BridgeState::Quiet ||
              (s.state == BridgeState::Lost && (! hasCapture_ || (! capEnv_.ramping() && capEnv_.gain() == 0.0f)));
    stats_.store(s);
}
} // namespace audio::bridge
