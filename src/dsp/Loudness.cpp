#include "dsp/Loudness.h"

#include "base/simd/F32x4.h"
#include "base/simd/MultiplyLane.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace dsp::loudness
{
double lufs(double energy) noexcept
{
    return energy > 0.0 ? kOffsetLu + 10.0 * std::log10(energy) : static_cast<double>(kSilenceLufs);
}

double energyOf(double l) noexcept
{
    return std::pow(10.0, (l - kOffsetLu) / 10.0);
}

KWeighting kWeighting(double sampleRate) noexcept
{
    // The analogue prototype of BS.1770's two stages (the values reproduce Annex 1's 48 kHz tables; the same
    // formulas give the response at other rates).
    constexpr double kPi = 3.14159265358979323846;
    const double fs = sampleRate > 0.0 ? sampleRate : 48000.0; // lint-ok: a fallback rate, not a count
    KWeighting k;
    {
        constexpr double f0 = 1681.974450955533, gainDb = 3.999843853973347, q = 0.7071752369554196;
        const double kk = std::tan(kPi * f0 / fs);
        const double vh = std::pow(10.0, gainDb / 20.0);
        const double vb = std::pow(vh, 0.4996667741545416);
        const double a0 = 1.0 + kk / q + kk * kk;
        k.shelf.b0 = (vh + vb * kk / q + kk * kk) / a0;
        k.shelf.b1 = 2.0 * (kk * kk - vh) / a0;
        k.shelf.b2 = (vh - vb * kk / q + kk * kk) / a0;
        k.shelf.a1 = 2.0 * (kk * kk - 1.0) / a0;
        k.shelf.a2 = (1.0 - kk / q + kk * kk) / a0;
    }
    {
        constexpr double f0 = 38.13547087602444, q = 0.5003270373238773;
        const double kk = std::tan(kPi * f0 / fs);
        const double a0 = 1.0 + kk / q + kk * kk;
        k.highpass.b0 = 1.0;
        k.highpass.b1 = -2.0;
        k.highpass.b2 = 1.0;
        k.highpass.a1 = 2.0 * (kk * kk - 1.0) / a0;
        k.highpass.a2 = (1.0 - kk / q + kk * kk) / a0;
    }
    return k;
}

double KFilter::sumSquares(const float* x, int n) noexcept
{
    // Skip only settled digital silence. Even a very quiet filter tail contributes to the open step.
    if (n > 0 && x[0] == 0.0f && s1_ == 0.0 && s2_ == 0.0 && h1_ == 0.0 && h2_ == 0.0 &&
        std::all_of(x, x + n, [](float sample) { return sample == 0.0f; }))
        return 0.0;
    const auto& a = k_.shelf;
    const auto& b = k_.highpass;
    double s1 = s1_, s2 = s2_, h1 = h1_, h2 = h2_, sum = 0.0;
    // The standard high-pass has unit outer coefficients at every rate. Keep the general case for custom setups.
    const auto process = [&](bool unit) {
        for (int i = 0; i < n; ++i)
        {
            const auto in = static_cast<double>(x[i]);
            const double y1 = a.b0 * in + s1;
            s1 = a.b1 * in - a.a1 * y1 + s2;
            s2 = a.b2 * in - a.a2 * y1;
            const double y2 = (unit ? y1 : b.b0 * y1) + h1;
            h1 = b.b1 * y1 - b.a1 * y2 + h2;
            h2 = (unit ? y1 : b.b2 * y1) - b.a2 * y2;
            sum += y2 * y2;
        }
    };
    if (b.b0 == 1.0 && b.b2 == 1.0)
        process(true);
    else
        process(false);
    // A long silence decays the state towards denormals: below −400 dB it is silence.
    constexpr double kTiny = 1e-20;
    const auto flush = [](double& v) noexcept {
        if (v < kTiny && v > -kTiny)
            v = 0.0;
    };
    flush(s1);
    flush(s2);
    flush(h1);
    flush(h2);
    s1_ = s1;
    s2_ = s2;
    h1_ = h1;
    h2_ = h2;
    return sum;
}

// ITU-R BS.1770-5 Annex 2, the coefficient table ("order 48, 4-phase, FIR interpolating"), by phase.
constexpr std::array<std::array<float, 12>, 4> kTruePeakFir = {{
    {0.0017089843750f, 0.0109863281250f, -0.0196533203125f, 0.0332031250000f, -0.0594482421875f, 0.1373291015625f,
     0.9721679687500f, -0.1022949218750f, 0.0476074218750f, -0.0266113281250f, 0.0148925781250f, -0.0083007812500f},
    {-0.0291748046875f, 0.0292968750000f, -0.0517578125000f, 0.0891113281250f, -0.1665039062500f, 0.4650878906250f,
     0.7797851562500f, -0.2003173828125f, 0.1015625000000f, -0.0582275390625f, 0.0330810546875f, -0.0189208984375f},
    {-0.0189208984375f, 0.0330810546875f, -0.0582275390625f, 0.1015625000000f, -0.2003173828125f, 0.7797851562500f,
     0.4650878906250f, -0.1665039062500f, 0.0891113281250f, -0.0517578125000f, 0.0292968750000f, -0.0291748046875f},
    {-0.0083007812500f, 0.0148925781250f, -0.0266113281250f, 0.0476074218750f, -0.1022949218750f, 0.9721679687500f,
     0.1373291015625f, -0.0594482421875f, 0.0332031250000f, -0.0196533203125f, 0.0109863281250f, 0.0017089843750f},
}};

float TruePeak::process(const float* x, int n) noexcept
{
    using base::simd::F32x4;
    constexpr int kChunk = 64, kPast = kTaps - 1; // the engine's block
    std::array<float, kPast + kChunk> w;          // the last 11 inputs and this chunk's
    auto peak = F32x4::zero();
    // One vector holds all four phases of a tap. Read the twelve samples in three groups of four,
    // newest first. Each lane adds in the original tap order, even at the end of a short block.
    static_assert(kTaps % 4 == 0);
    static constexpr auto coefficients = [] {
        std::array<std::array<float, kPhases>, kTaps> c {};
        for (std::size_t k = 0; k < kTaps; ++k)
            for (std::size_t p = 0; p < kPhases; ++p)
                c[k][p] = kTruePeakFir[p][k];
        return c;
    }();
    for (int at = 0; at < n; at += kChunk)
    {
        const int m = std::min(n - at, kChunk);
        std::copy_n(past_.data(), kPast, w.data());
        std::copy_n(x + at, m, w.data() + kPast);
        std::copy_n(w.data() + m, kPast, past_.data());
        const float* now = w.data() + kPast;
        for (int i = 0; i < m; ++i)
        {
            const float* s = now + i;
            auto y = F32x4::zero();
            for (int k = 0; k < kTaps; k += 4)
            {
                const auto v = F32x4::load(s - k - 3);
                const auto* taps = coefficients.data() + k;
                const auto first = multiplyLane<3>(F32x4::load(taps[0].data()), v);
                y = k == 0 ? first : y + first;
                y = y + multiplyLane<2>(F32x4::load(taps[1].data()), v);
                y = y + multiplyLane<1>(F32x4::load(taps[2].data()), v);
                y = y + multiplyLane<0>(F32x4::load(taps[3].data()), v);
            }
            peak = max(peak, abs(y));
        }
    }
    return horizontalMax(peak);
}

float TruePeak::processAbove(const float* x, int n, float samplePeak, float floor) noexcept
{
    const float most = kMostGain * std::max(samplePeak, before_);
    before_ = n >= kTaps - 1 ? samplePeak : std::max(before_, samplePeak); // a short call: the ones before are still held
    if (most > floor || n < kTaps)
        return process(x, n);
    std::copy_n(x + n - past_.size(), past_.size(), past_.data());
    return 0.0f;
}

void LoudnessHistogram::allocate() // rt-ok: message thread (prepare)
{
    counts_.assign(kBins, 0u);  // rt-ok: message thread
    energy_.assign(kBins, 0.0); // rt-ok: message thread
    clear();
}

void LoudnessHistogram::clear() noexcept
{
    occupied_.fill(0);
    first_ = kBins;
    end_ = 0;
    energySum_ = 0.0;
    count_ = 0;
}

int LoudnessHistogram::binOf(double l) const noexcept
{
    const double b = std::floor((l - kLowLufs) / kStepLu);
    return b < 0.0 ? 0 : (b >= kBins ? kBins - 1 : static_cast<int>(b));
}

void LoudnessHistogram::add(double energy) noexcept
{
    const double l = lufs(energy);
    if (counts_.empty() || ! (l > kAbsoluteGateLufs))
        return;
    const int bin = binOf(l);
    const auto b = static_cast<std::size_t>(bin);
    auto& bits = occupied_[b / kGroup];
    const auto bit = 1u << (b % kGroup);
    if ((bits & bit) == 0)
    {
        bits |= bit;
        first_ = std::min(first_, bin);
        end_ = std::max(end_, bin + 1);
        counts_[b] = 0;
        energy_[b] = 0.0;
    }
    ++counts_[b];
    energy_[b] += energy;
    energySum_ += energy;
    ++count_;
}

int LoudnessHistogram::gateBin(double relativeLu, double& gate) const noexcept
{
    if (count_ == 0)
        return -1;
    gate = lufs(energySum_ / static_cast<double>(count_)) + relativeLu;
    if (gate < kLowLufs)
        return first_;
    int b = binOf(gate);
    // The gate's own bin: its blocks lie within 0.01 LU of the gate; take them by their mean loudness.
    const auto at = static_cast<std::size_t>(b);
    if ((occupied_[at / kGroup] & (1u << (at % kGroup))) && counts_[at] != 0 &&
        ! (lufs(energy_[at] / counts_[at]) > gate))
        ++b;
    return b < end_ ? std::max(b, first_) : -1;
}

// Keep the original order of additions, including when a program fills many bins.
template <class Visitor>
void LoudnessHistogram::visit(int first, Visitor visitBin) const noexcept
{
    auto mask = ~0u << (first % kGroup);
    for (int group = first / kGroup; group * kGroup < end_; ++group)
    {
        auto bits = occupied_[static_cast<std::size_t>(group)] & mask;
        while (bits != 0)
        {
            const auto b = static_cast<std::size_t>(group * kGroup + std::countr_zero(bits));
            if (! visitBin(b))
                return;
            bits &= bits - 1;
        }
        mask = ~0u;
    }
}

double LoudnessHistogram::gated(double relativeLu) const noexcept
{
    double gate = 0.0;
    const int first = gateBin(relativeLu, gate);
    if (first < 0)
        return static_cast<double>(kSilenceLufs);
    double e = 0.0;
    std::uint64_t n = 0;
    visit(first, [&](std::size_t at) {
        e += energy_[at];
        n += counts_[at];
        return true;
    });
    return n != 0 ? lufs(e / static_cast<double>(n)) : static_cast<double>(kSilenceLufs);
}

bool LoudnessHistogram::percentiles(double relativeLu, double& low, double& high) const noexcept
{
    double gate = 0.0;
    const int first = gateBin(relativeLu, gate);
    if (first < 0)
        return false;
    std::uint64_t n = 0;
    visit(first, [&](std::size_t at) {
        n += counts_[at];
        return true;
    });
    if (n == 0)
        return false;
    // Ranks in the sorted values (0-based, rounded), as the reference implementation of Tech 3342 picks them.
    const auto lowRank = static_cast<std::uint64_t>(static_cast<double>(n - 1) * 0.10 + 0.5);
    const auto highRank = static_cast<std::uint64_t>(static_cast<double>(n - 1) * 0.95 + 0.5);
    std::uint64_t seen = 0;
    bool haveLow = false;
    visit(first, [&](std::size_t b) {
        seen += counts_[b];
        const double centre = kLowLufs + (static_cast<double>(b) + 0.5) * kStepLu;
        if (! haveLow && seen > lowRank)
        {
            low = centre;
            haveLow = true;
        }
        if (seen > highRank)
        {
            high = centre;
            return false;
        }
        return true;
    });
    return seen > highRank;
}
} // namespace dsp::loudness
