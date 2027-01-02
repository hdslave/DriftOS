// The streaming frame of the own time-stretch backends (an own implementation instead of a vendored library, see
// THIRD_PARTY.md). A GrainStretcher is a TimeStretcher that turns planar input into overlap-added grains:
//
//   input ──(pitch resampler, cubic Hermite, Q32.32 position, bypassed at pitch 1)──▶ core ring
//   core ring ──(analysis frame every Ha = Hs / R core frames; R = timeRatio · pitchScale)──▶ synthesise() ──▶ OLA
//   OLA (window W, synthesis hop Hs) ──▶ output FIFO ──▶ out
//
// Frames are centre-mapped: synthesis centre τ ↔ analysis centre τ / R, and the first frames start before the
// input (zeros), so an onset at input frame 0 sounds at output frame 0: latencySamples() == 0. The price is a
// look-ahead — the first process() after reset() pulls about W/2·(1 + 1/R) + search core frames and computes W/Hs
// frames (the "priming burst" the StretcherBank budgets). Frames are computed lazily, only when
// the FIFO cannot serve the request, so the cost per 64-frame block is bursty: one grain every Hs output frames.
//
// framesNeeded(out) is exact: it simulates the same Q32.32 positions process() will use, so a caller that feeds
// exactly framesNeeded(out) frames always gets `out` frames without an underrun, and Σ in / Σ out → 1 / timeRatio.
// The time ratio is clamped to [0.25, 4] and the pitch scale to [0.5, 2] (MASTER TEMPO's ±12 st, PLY-020).
//
// Quality tiers (governor): tier 0 normal, tier 1 cheaper; a tier change applies at the next
// reset() (the next note), so no grain is cut. Real-time: everything but prepare() is noexcept and allocation-free.
#pragma once

#include "base/IntMath.h"
#include "dsp/stretch/TimeStretcher.h"

#include <cstdint>
#include <vector>

namespace dsp::stretch
{
class GrainStretcher : public TimeStretcher
{
public:
    static constexpr double kMinTimeRatio = 0.25, kMaxTimeRatio = 4.0;
    static constexpr double kMinPitch = 0.5, kMaxPitch = 2.0;
    static constexpr double kMinSpread = 0.42, kMaxSpread = 2.4; // setSpread()'s: ±15 semitones
    static constexpr int kTiers = 2;

    struct Geometry
    {
        int window = 1024; // W: grain length (≤ fft)
        int hop = 256;     // Hs: synthesis hop; W % Hs == 0
        int search = 0;    // Δ: extra core frames each side the backend may read (WSOLA alignment)
        int fft = 0;       // FFT size (0 = none)
    };

    void prepare(double sampleRate, int maxBlock, int channels) override;
    void reset() noexcept override;
    void setRatios(double timeRatio, double pitchScale) noexcept override;
    int latencySamples() const noexcept override { return 0; }
    int process(const float* const* in, int inFrames, float* const* out, int outFrames) noexcept override;
    int framesNeeded(int outFrames) const noexcept override;

    bool hasQualityTiers() const noexcept override { return true; }
    void setQuality(int tier) noexcept override { pendingTier_ = tier <= 0 ? 0 : 1; } // from the next reset()
    // Grain staggering (the bank sets lane · 64 frames): grains are computed `frames` output frames earlier than
    // needed (modulo the hop), so voices started in the same block do not all synthesise in the same block. The
    // output timing is unchanged; only when the work happens moves.
    void setComputeAhead(int frames) noexcept override { ahead_ = frames < 0 ? 0 : frames; }
    // For a caller who can read anywhere in its input (DECK tracks): the same work in every call, a start included. Set
    // before prepare(). The caller resamples to the pitch itself, setRatios(pitch, 1) with kMinSpread … kMaxSpread. In a
    // call it gives process() what framesNeeded() says and then feed()s framesToSpare() more until that is none, each
    // from the place where soundsIn() says it will be heard.
    //   The first hop after a reset() needs no grains: the windows of the first two sum to one, and nothing lies before
    // them that they would have to go on from. The input is played as it comes, while what is read ahead grows to a
    // grain's length. A grain is made in parts. A call has its share of what is to be read and made until the next two
    // grains are needed: it makes the parts that go into that, and reads for the rest of it, since one can stop at any
    // frame but not in the middle of a part.
    void setSpread(bool on) noexcept { spread_ = on; }
    int framesToSpare() const noexcept;
    // Before framesNeeded(): for so many output frames from here on the caller has other work, that the shares make room
    // for, and `now` more of it in this call alone (as grainWork()).
    void setAside(int frames, float now = 0.0f) noexcept
    {
        aside_ = frames;
        asideNow_ = now;
    }
    // Where the next n frames of input may be put before they are given to process() or feed(), which then has nothing to
    // copy. Null when they would not lie in one piece.
    float* inputPlace(int c, int n) noexcept;
    void feed(const float* const* in, int inFrames) noexcept;
    // Output frames from the next one that process() gives to the one that the next input frame sounds at.
    double soundsIn() const noexcept;
    bool starting() const noexcept { return runIn_ && fifoRead_ < geo_.hop; } // still in that first hop
    // The next n frames (up to half a hop) with no more input or grains: to go over from, into another ratio after a
    // reset(), which has to follow.
    void leave(float* const* out, int n) noexcept;
    int quality() const noexcept { return tier_; }
    const Geometry& geometry() const noexcept { return geo_; }
    std::uint64_t grains() const noexcept { return grains_; } // frames synthesised since prepare (bench, tests)
    // Tests: the resampler one frame at a time and (WSOLA) the search one correlation at a time, the forms the
    // grouped ones are compared with. The output is the same either way.
    void useReferencePaths(bool on) noexcept { reference_ = on; }
    // Upper bound of framesNeeded(maxBlock) for any ratios (the caller's input scratch).
    int maxInputFrames() const noexcept { return maxIn_; }

protected:
    virtual Geometry geometryFor(int tier, double sampleRate) const noexcept = 0;
    // Active right-hand padding, bounded by the geometry reserved in prepare().
    virtual int inputPadding() const noexcept { return geo_.search; }
    virtual void allocateCore(int channels) = 0; // after prepare() sized the common buffers (message thread)
    virtual void resetCore() noexcept = 0;       // geometry() is the new tier's
    // One grain: the nominal analysis start `anaStart` (core frames, may be negative), `anaHop` core frames after the
    // previous grain's nominal start (0 for the first). The backend reads core frames with readCore and adds `window`
    // windowed samples per channel into acc(c), or uses addHalfOverlap for a two-hop window.
    virtual void synthesise(std::int64_t anaStart, int anaHop) noexcept = 0;
    // The same grain in parts, 0, 1, 2 ...: how much of grainWork() is left after this one at the most, 0 when it is
    // done. The ratios may change between two of them, the input and the grains before may not. grainWork() is the next
    // grain's at the most, from nominal start `anaStart`, or that of the one `after` it; partWork() the next part's. All
    // in hundreds of an A9's instructions, as the reading is (kReadWork): what counts is how they compare.
    virtual int grainWork(std::int64_t /*anaStart*/, int /*anaHop*/, bool /*after*/) const noexcept { return 1; }
    virtual int partWork() const noexcept { return 1; }
    virtual int synthesisePart(int /*part*/, std::int64_t anaStart, int anaHop) noexcept
    {
        synthesise(anaStart, anaHop);
        return 0;
    }
    bool spreads() const noexcept { return spread_; }
    bool began() const noexcept { return part_ > 0; } // the next grain
    // The first hop in spread mode. Its output frame i is core frame i + shift; startAt() is asked for that before each
    // call's frames. The next grain is number 2 as ever, and finds the second half of number 1 in acc().
    virtual void startAt(int /*frame*/, std::int64_t /*anaStart*/) noexcept {}
    std::int64_t startShift() const noexcept { return shiftTo_; }
    bool runsIn() const noexcept { return runIn_; } // there is such a first hop, played already or not
    // From output frame `at` on, over a cross-fade of `fade` frames (0: from the very first). None is on its way.
    void setStartShift(std::int64_t shift, int at, int fade) noexcept;
    virtual std::int64_t goesOnAt() const noexcept { return 0; } // the core frame after the output made
    void startTail(int c, const float* frame, const float* window) noexcept; // acc() = the hop frame · window
    std::int64_t coreFrames() const noexcept { return coreWritten_; }
    // In spread mode: there is more input than before.
    virtual void inputCame() noexcept {}

    // A two-hop grain can finish the outgoing hop in place and save only
    // the next overlap. Use this for every channel or use acc() for all.
    void addHalfOverlap(int c, const float* frame, const float* window) noexcept;

    // Core frames [start, start + n) of channel c into dst (zeros before the first frame); start ≥ the oldest kept.
    void readCore(int c, std::int64_t start, int n, float* dst) const noexcept;
    // Borrow contiguous core samples directly. Silence padding and ring
    // boundaries still need the caller's preallocated scratch.
    const float* coreSpan(int c, std::int64_t start, int n, float* scratch) const noexcept
    {
        const auto at = start & coreMask_;
        if (! reference_ && start >= 0 && start + n <= coreWritten_ && at + n <= coreMask_ + 1)
            return core_[static_cast<std::size_t>(c)].data() + at;
        readCore(c, start, n, scratch);
        return scratch;
    }
    // Sparse probes inside the same retained, written interval as readCore().
    float coreSample(int c, std::int64_t pos) const noexcept
    {
        return core_[static_cast<std::size_t>(c)][static_cast<std::size_t>(pos & coreMask_)];
    }
    float* acc(int c) noexcept { return acc_[static_cast<std::size_t>(c)].data(); }
    int channels() const noexcept { return channels_; }
    double sampleRate() const noexcept { return sampleRate_; }
    double coreRatio() const noexcept { return ratio_; }
    double analysisFraction() const noexcept { return static_cast<std::uint32_t>(anaPos_) / 4294967296.0; }
    bool firstGrain() const noexcept { return grains_ == firstGrainIndex_; }
    bool referencePaths() const noexcept { return reference_; }
    std::uint64_t grainIndex() const noexcept { return grains_ - firstGrainIndex_; } // since reset()

private:
    using Fixed = std::int64_t; // Q32.32
    static constexpr int kFrac = 32;
    static constexpr Fixed kOne = Fixed {1} << kFrac;
    static std::int64_t floorOf(Fixed x) noexcept { return x >> kFrac; } // arithmetic shift: floor for negatives
    static Fixed toFixed(double v) noexcept { return static_cast<Fixed>(v * 4294967296.0); }

    void emitGrain() noexcept;
    void emitPart() noexcept;
    bool grainReady() const noexcept { return floorOf(anaPos_) + geo_.window + inputPadding() <= coreWritten_; }
    void shiftOverlap() noexcept;
    void playStart(float* const* out, int n) noexcept;
    void readStart(int c, std::int64_t start, int n, float* dst) const noexcept;
    float workOf(bool after) const noexcept
    {
        return static_cast<float>(grainWork(floorOf(anaPos_), static_cast<int>(floorOf(anaHop_)), after));
    }
    float shareOf(int outFrames) const noexcept;
    float asideWork(int outFrames) const noexcept
    {
        return static_cast<float>(std::min(aside_, outFrames)) * kAsideWork + asideNow_;
    }
    void work() noexcept;
    void keep(const float* const* in, int inFrames) noexcept;
    void append(const float* const* in, int inFrames) noexcept;
    // Input frames that the next grain still lacks.
    int lacks() const noexcept { return static_cast<int>(floorOf(anaPos_) + geo_.window + inputPadding() - coreWritten_); }
    float readWork() const noexcept { return starting() ? kQuickReadWork : kReadWork; }
    void resample() noexcept;
    // The oldest core frame a grain may still read; the ring must not overwrite it.
    std::int64_t oldest() const noexcept;
    int fifoLevel() const noexcept { return static_cast<int>(fifoWrite_ - fifoRead_); }
    int ahead() const noexcept { return base::modNear(ahead_, geo_.hop); } // ahead_ % hop

    double sampleRate_ = 44100.0;
    int channels_ = 2, maxBlock_ = 64, maxIn_ = 0;
    int tier_ = 0, pendingTier_ = 0, ahead_ = 0;
    bool reference_ = false, wroteHop_ = false, spread_ = false;
    int part_ = 0, workLeft_ = 0; // of the next grain: the parts done, and what is left to do
    // Spread mode: the work of this call, as it should be and as it is so far; and what one frame of input takes, read by
    // the caller with sixteen taps or (at a start) with four.
    static constexpr float kReadWork = 0.53f, kQuickReadWork = 0.175f;
    static constexpr float kAsideWork = 0.55f; // an output frame's of that: the song read for a cross-fade
    int aside_ = 0;
    float asideNow_ = 0.0f;
    float share_ = 0.0f, done_ = 0.0f;
    bool last_ = false; // the next call needs the grain
    Geometry geo_ {};
    double timeRatio_ = 1.0, pitch_ = 1.0, ratio_ = 1.0;
    Fixed anaHop_ = 0, step_ = kOne; // Ha (core frames), resampler step (input frames per core frame)

    // Input staging (original frames not yet resampled): stage_[c][i] = input frame stageBase_ + i. Not in spread mode.
    std::vector<float> stage_[2];
    std::int64_t stageBase_ = 0, inWritten_ = 0;
    Fixed rpos_ = 0; // input position of the next core frame
    // Core ring (power of two).
    std::vector<float> core_[2];
    std::int64_t coreMask_ = 0, coreWritten_ = 0;
    // Grains.
    Fixed anaPos_ = 0;          // nominal analysis start of the next grain
    std::int64_t prevAna_ = 0;  // integer start of the previous grain
    int warm_ = 0;              // grains whose first hop lies before output frame 0 (discarded)
    std::vector<float> acc_[2]; // overlap-add accumulator, window frames
    std::vector<float> fifo_[2];
    std::int64_t fifoMask_ = 0, fifoRead_ = 0, fifoWrite_ = 0;
    std::uint64_t grains_ = 0, firstGrainIndex_ = 0;
    // The first hop, in spread mode.
    // The most framesNeeded() and framesToSpare() say: a hop's input at kMinSpread, if nothing was read ahead of it.
    static constexpr int kSpreadInput = 1280;
    static constexpr int kReadAhead = 128;    // … beyond the pace that it is used at
    bool runIn_ = false;
    std::int64_t shift_ = 0, shiftTo_ = 0;
    int shiftAt_ = 0, shiftFade_ = 0;
};
} // namespace dsp::stretch
