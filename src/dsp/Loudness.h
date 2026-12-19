// Loudness and true-peak measurement (MASTER METER): ITU-R BS.1770-5 Annex 1 (the K-weighting and the gated loudness)
// and Annex 2 (the true-peak estimate), EBU Tech 3342 (the loudness range).
//
//   kWeighting(fs)        the two K-weighting stages at any rate, from the analogue prototype (the shelf at
//                         1681.97 Hz, +4.0 dB; the RLB high-pass at 38.14 Hz). At 48 kHz they are Annex 1's Tables 1
//                         and 2 to 1e-9 (tests/unit/dsp/test_loudness.cpp).
//   KFilter               one channel of it; sumSquares() returns Σ y² of a block (double state, no denormals)
//   TruePeak              one channel's 4× oversampling estimate: Annex 2's 48-tap, 4-phase interpolator (no 12.04 dB
//                         attenuation in floating point). The filter is defined for 48 kHz; the engine runs at
//                         44.1 kHz, where 4× still gives 176.4 kHz (Annex 2 asks for at least 4× at 48 kHz).
//   LoudnessHistogram     the gated distribution of block loudness values on 0.01 LU bins (−70 … +10 LUFS): BS.1770's
//                         integrated loudness (relative gate −10 LU) and Tech 3342's loudness range (relative gate
//                         −20 LU, 10th to 95th percentile). The relative gate comes from the exact running energy; only
//                         the blocks inside the gate's own 0.01 LU bin are taken together (by the bin's mean).
//
// Channel weights are 1 (left and right; BS.1770 Table 3), so a stereo block's energy is z_L + z_R.
// Real-time safe except LoudnessHistogram::allocate (message thread).
#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace dsp::loudness
{
inline constexpr double kOffsetLu = -0.691;      // BS.1770 Annex 1, eq. (2)
inline constexpr double kAbsoluteGateLufs = -70.0;
inline constexpr double kIntegratedGateLu = -10.0; // BS.1770 relative gate
inline constexpr double kRangeGateLu = -20.0;      // EBU Tech 3342 relative gate
inline constexpr float kSilenceLufs = -200.0f;     // "no value" (nothing measured, or digital silence)

// Mean square (the sum of the channels' mean squares) → LUFS; kSilenceLufs for ≤ 0.
double lufs(double energy) noexcept;
// LUFS → mean square (the inverse of lufs()).
double energyOf(double lufs) noexcept;

struct Biquad
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0; // a0 = 1
};
struct KWeighting
{
    Biquad shelf, highpass;
};
KWeighting kWeighting(double sampleRate) noexcept;

class KFilter
{
public:
    void setup(const KWeighting& k) noexcept
    {
        k_ = k;
        reset();
    }
    void reset() noexcept { s1_ = s2_ = h1_ = h2_ = 0.0; }
    // K-weights x[0, n) (x itself is unchanged) and returns Σ y².
    double sumSquares(const float* x, int n) noexcept;
    // For channels set up with the same weighting, check that no different tail survives.
    bool sameHistory(const KFilter& other) const noexcept
    {
        return s1_ == other.s1_ && s2_ == other.s2_ && h1_ == other.h1_ && h2_ == other.h2_;
    }

private:
    KWeighting k_ {};
    double s1_ = 0.0, s2_ = 0.0, h1_ = 0.0, h2_ = 0.0; // transposed direct form II state of the two stages
};

// BS.1770-5 Annex 2: the 4-phase, 12-taps-per-phase interpolation filter, [phase][tap] (tap k multiplies x[n − k]).
extern const std::array<std::array<float, 12>, 4> kTruePeakFir;

class TruePeak
{
public:
    static constexpr int kTaps = 12, kPhases = 4;
    void reset() noexcept
    {
        past_ = {};
        before_ = 0.0f;
    }
    // max |y| over the 4n oversampled values of x[0, n) (linear, 1.0 = 0 dBTP).
    float process(const float* x, int n) noexcept;
    // The same where it exceeds `floor`, and 0 where it cannot: `samplePeak` = max |x[0, n)| and that of the samples
    // before it the filter still holds bound what the filter can give, so a quiet block costs a copy. n ≥ kTaps, or it
    // always filters.
    float processAbove(const float* x, int n, float samplePeak, float floor) noexcept;
    bool sameHistory(const TruePeak& other) const noexcept
    {
        return before_ == other.before_ && past_ == other.past_;
    }

private:
    // No phase's coefficients add up to more than this (the largest sum is 2.0229).
    static constexpr float kMostGain = 2.03f;
    float before_ = 2.0f; // the highest |x| of the last kTaps − 1 samples before this call (at least)
    std::array<float, kTaps - 1> past_ {}; // the last 11 inputs, the newest last
};

class LoudnessHistogram
{
public:
    static constexpr double kLowLufs = kAbsoluteGateLufs, kHighLufs = 10.0, kStepLu = 0.01;
    static constexpr int kBins = 8000; // (kHighLufs − kLowLufs) / kStepLu

    void allocate(); // message thread (the bins: 96 KB)
    bool allocated() const noexcept { return ! counts_.empty(); }
    void clear() noexcept;
    // One block's energy (mean square). At or below the absolute gate (−70 LUFS) it is left out, as BS.1770 says.
    void add(double energy) noexcept;
    std::uint64_t count() const noexcept { return count_; } // blocks above the absolute gate
    // The loudness of the blocks above the relative gate (`relativeLu` below the loudness of every block above the
    // absolute gate): BS.1770's integrated loudness with kIntegratedGateLu. kSilenceLufs when there are none.
    double gated(double relativeLu) const noexcept;
    // EBU Tech 3342: the 10th and 95th percentiles of the values above the relative gate (kRangeGateLu); false when
    // there are none. The range is high − low.
    bool percentiles(double relativeLu, double& low, double& high) const noexcept;

private:
    template <class Visitor>
    void visit(int first, Visitor visitBin) const noexcept;
    int binOf(double lufs) const noexcept;
    int gateBin(double relativeLu, double& gate) const noexcept; // first bin above the gate (−1 = none)
    // One bit per occupied bin. Clearing just the bits retires a program without wiping 96 KB on the audio thread.
    static constexpr int kGroup = 32;
    static_assert(kBins % kGroup == 0);
    std::array<std::uint32_t, kBins / kGroup> occupied_ {};
    int first_ = kBins, end_ = 0;
    std::vector<std::uint32_t> counts_;
    std::vector<double> energy_;
    double energySum_ = 0.0; // Σ energy of the blocks above the absolute gate
    std::uint64_t count_ = 0;
};
} // namespace dsp::loudness
