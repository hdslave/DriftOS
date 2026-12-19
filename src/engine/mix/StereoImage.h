// STEREO IMAGE (MASTER METER's second page): how the left and right of one point of the master relate, measured while
// the page is open (mix::MasterMeter feeds it the tap its SOURCE names and holds it as a member).
//
// Over a 300 ms exponential average, for the whole signal and for four bands of it:
//   correlation   Σ LR / √(Σ LL · Σ RR), +1 (mono) … 0 (unrelated) … −1 (opposite); valid above −70 dBFS RMS in both
//                 channels of that band (the whole signal: −60)
//   level         the RMS of both channels
// and for the whole signal the RMS of LEFT, RIGHT, MID = (L + R) / √2 and SIDE = (L − R) / √2, so that MID² + SIDE² =
// LEFT² + RIGHT². The bands are 24 dB / octave at their outer edges and 12 dB / octave on either side of the two
// middle ones; left and right pass the same filters, so their phases move together and the correlation is the band's
// own.
//
// Since RESET, while the program values accumulate (a second after they begin, when the average holds nothing older): the
// lowest correlation, the greatest width and the greatest loss in mono.
//
// points(): every fourth frame as a pair of 16-bit samples, for the pictures the page draws of the signal itself. The
// audio thread pushes, the message thread pops; a full queue drops.
//
// Threads: prepare() on the message thread; points().pop() there too; everything else on the audio thread.
#pragma once

#include "base/rt/SpscQueue.h"
#include "base/simd/F32x4.h"

#include <array>
#include <cstdint>

namespace engine::mix
{
// What of a signal is in its side, 0 (mono) … 100 (MID and SIDE equally strong: unrelated channels, or one alone) …
// 200 (nothing in MID).
float stereoWidth(float mid, float side) noexcept;
// What the level loses when left and right are summed to mono (dB, ≤ 0; −100 = all of it).
float monoChangeDb(float mid, float side) noexcept;

struct StereoImageFeed
{
    static constexpr int kBands = 4, kSignals = 1 + kBands; // [0] = the whole signal, then the bands from the lowest
    static constexpr float kBandEdgesHz[kBands - 1] = {150.0f, 1000.0f, 5000.0f};

    bool active = false;
    std::uint8_t tap = 0;   // MeterTap
    std::uint8_t valid = 0; // bit s: correlation[s] is shown
    float correlation[kSignals] {};
    float level[kSignals] {}; // linear RMS (1.0 = 0 dBFS)
    float left = 0.0f, right = 0.0f, mid = 0.0f, side = 0.0f;
    bool programValid = false;
    float correlationMin = 1.0f, widthMax = 0.0f, monoWorstDb = 0.0f;
};

class StereoImage
{
public:
    static constexpr double kSeconds = 0.3;
    static constexpr int kPointFrames = 4;      // one point every so many frames
    static constexpr float kPointFull = 16384.0f; // a sample at full scale (±2.0 fits)
    static constexpr double kSettleSeconds = 1.0; // accumulated in a row before a reading counts
    struct Point
    {
        std::int16_t l = 0, r = 0;
    };
    using Points = base::rt::SpscQueue<Point, 4096>; // a third of a second

    void prepare(double sampleRate) noexcept; // message thread
    void setActive(bool on) noexcept;         // a start measures from silence; the values since RESET stay
    bool active() const noexcept { return active_; }
    void setTap(int tap) noexcept; // another point of the signal: from silence, the values since RESET too
    int tap() const noexcept { return tap_; }
    void restart() noexcept; // the tap carries another signal: from silence, the values since RESET too
    // One block of the tap; `counts`: the program values accumulate.
    void process(const float* l, const float* r, int frames, bool counts, bool emitPoints = true) noexcept;
    void clearProgram() noexcept;
    void publish(StereoImageFeed& f) const noexcept;
    Points& points() noexcept { return points_; }

private:
    static constexpr int kSignals = StereoImageFeed::kSignals, kBands = StereoImageFeed::kBands;
    // Two bands' left and right in one vector, two biquads in a row (transposed direct form II).
    struct Stage
    {
        base::simd::F32x4 b0, b1, a1, a2, s1, s2; // b2 equals b0 in both Butterworth stages
    };
    struct Sums
    {
        float ll = 0.0f, rr = 0.0f, lr = 0.0f; // mean over the average's time
    };
    void start() noexcept;
    void program() noexcept; // the worst so far
    float midOf() const noexcept;
    float sideOf() const noexcept;
    float correlationOf(int s, float floor, bool& valid) const noexcept;

    float perFrame_ = 0.0f, alphaBlock_ = 0.0f;
    int settleFrames_ = 44100, settled_ = 0;
    int tap_ = 2, phase_ = 0;
    bool active_ = false;
    std::array<std::array<Stage, 2>, kBands / 2> filters_ {};
    std::array<Sums, kSignals> sums_ {};
    bool programValid_ = false;
    float correlationMin_ = 1.0f, widthMax_ = 0.0f, monoWorstDb_ = 0.0f;
    Points points_;
};
} // namespace engine::mix
