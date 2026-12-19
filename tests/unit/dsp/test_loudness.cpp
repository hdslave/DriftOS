// Loudness and true peak (dsp/Loudness.h) against ITU-R BS.1770-5's 48 kHz tables and the test signals of EBU Tech
// 3341 (loudness) and Tech 3342 (loudness range), with their tolerances.
#include "dsp/Loudness.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <cstdint>
#include <vector>

namespace L = dsp::loudness;

namespace
{
constexpr double kPi = 3.14159265358979323846;

// A 1 kHz sine at `dbfs` peak on both channels, as K-weighted energy over `seconds` (the first half second skipped:
// the filter's start).
double sineLufs(double fs, double dbfs, double seconds)
{
    L::KFilter left, right;
    left.setup(L::kWeighting(fs));
    right.setup(L::kWeighting(fs));
    const double amp = std::pow(10.0, dbfs / 20.0);
    const int n = static_cast<int>(seconds * fs);
    const int skip = static_cast<int>(0.5 * fs);
    std::vector<float> x(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i)
        x[static_cast<std::size_t>(i)] = static_cast<float>(amp * std::sin(2.0 * kPi * 1000.0 * i / fs));
    left.sumSquares(x.data(), skip);
    right.sumSquares(x.data(), skip);
    const double e = left.sumSquares(x.data() + skip, n - skip) + right.sumSquares(x.data() + skip, n - skip);
    return L::lufs(e / (n - skip));
}

// A program of (seconds, LUFS) segments as 100 ms steps; the 400 ms gating blocks (BS.1770: 75 % overlap) into
// `blocks` and the 3 s short-term values (every 100 ms, Tech 3342) into `shortTerm`.
using Parts = std::vector<std::pair<double, double>>;
void program(const Parts& parts, L::LoudnessHistogram& blocks,
             L::LoudnessHistogram& shortTerm)
{
    std::vector<double> steps;
    for (const auto& [seconds, level] : parts)
        for (int i = 0; i < static_cast<int>(std::lround(seconds * 10)); ++i)
            steps.push_back(L::energyOf(level));
    for (std::size_t i = 0; i < steps.size(); ++i)
    {
        const auto mean = [&](std::size_t n) {
            double e = 0;
            for (std::size_t k = i + 1 - n; k <= i; ++k)
                e += steps[k];
            return e / static_cast<double>(n);
        };
        if (i + 1 >= 4)
            blocks.add(mean(4));
        if (i + 1 >= 30)
            shortTerm.add(mean(30));
    }
}
} // namespace

TEST_CASE("loudness: K-weighting at 48 kHz is BS.1770's Tables 1 and 2", "[loudness]")
{
    const auto k = L::kWeighting(48000.0);
    CHECK(k.shelf.b0 == Catch::Approx(1.53512485958697).margin(1e-9));
    CHECK(k.shelf.b1 == Catch::Approx(-2.69169618940638).margin(1e-9));
    CHECK(k.shelf.b2 == Catch::Approx(1.19839281085285).margin(1e-9));
    CHECK(k.shelf.a1 == Catch::Approx(-1.69065929318241).margin(1e-9));
    CHECK(k.shelf.a2 == Catch::Approx(0.73248077421585).margin(1e-9));
    CHECK(k.highpass.b0 == 1.0);
    CHECK(k.highpass.b1 == -2.0);
    CHECK(k.highpass.b2 == 1.0);
    CHECK(k.highpass.a1 == Catch::Approx(-1.99004745483398).margin(1e-9));
    CHECK(k.highpass.a2 == Catch::Approx(0.99007225036621).margin(1e-9));
}

TEST_CASE("loudness: a stereo 1 kHz sine reads its level in LUFS (Tech 3341 cases 1 and 2)", "[loudness]")
{
    for (const double fs : {44100.0, 48000.0})
    {
        CHECK(sineLufs(fs, -23.0, 5.0) == Catch::Approx(-23.0).margin(0.1));
        CHECK(sineLufs(fs, -33.0, 5.0) == Catch::Approx(-33.0).margin(0.1));
    }
    CHECK(L::lufs(0.0) == static_cast<double>(L::kSilenceLufs));
    CHECK(L::lufs(L::energyOf(-18.25)) == Catch::Approx(-18.25).margin(1e-9));
}

TEST_CASE("loudness: the gates of the integrated loudness (Tech 3341 cases 3 and 4)", "[loudness]")
{
    L::LoudnessHistogram blocks, st;
    blocks.allocate();
    st.allocate();
    program({{10, -36}, {60, -23}, {10, -36}}, blocks, st);
    CHECK(blocks.gated(L::kIntegratedGateLu) == Catch::Approx(-23.0).margin(0.1));
    // Without the relative gate the quiet parts pull it down (the check above tests the gate, not the mean).
    CHECK(blocks.gated(-200.0) < -23.5);

    blocks.clear();
    st.clear();
    program({{10, -72}, {10, -36}, {60, -23}, {10, -36}, {10, -72}}, blocks, st);
    CHECK(blocks.gated(L::kIntegratedGateLu) == Catch::Approx(-23.0).margin(0.1));
    blocks.clear();
    CHECK(blocks.count() == 0);
    CHECK(blocks.gated(L::kIntegratedGateLu) == static_cast<double>(L::kSilenceLufs));
    program({{5, -80}}, blocks, st); // below the absolute gate: nothing counts
    CHECK(blocks.count() == 0);
}

TEST_CASE("loudness: the loudness range (Tech 3342 cases 1 to 4)", "[loudness]")
{
    struct Case
    {
        Parts parts;
        double lra;
    };
    const Case cases[] = {{{{20, -20}, {20, -30}}, 10.0},
                          {{{20, -20}, {20, -15}}, 5.0},
                          {{{20, -40}, {20, -20}}, 20.0},
                          {{{20, -50}, {20, -35}, {20, -20}, {20, -35}, {20, -50}}, 15.0}};
    for (const auto& c : cases)
    {
        L::LoudnessHistogram blocks, st;
        blocks.allocate();
        st.allocate();
        program(c.parts, blocks, st);
        double low = 0, high = 0;
        REQUIRE(st.percentiles(L::kRangeGateLu, low, high));
        CHECK(high - low == Catch::Approx(c.lra).margin(1.0));
    }
    // A part 40 LU down is gated out; without the relative gate it would stretch the range (so the gate is what the
    // cases above rely on).
    L::LoudnessHistogram blocks, st;
    blocks.allocate();
    st.allocate();
    program({{20, -60}, {20, -20}}, blocks, st);
    double low = 0, high = 0;
    REQUIRE(st.percentiles(L::kRangeGateLu, low, high));
    CHECK(high - low < 3.0); // −60 is more than 20 LU below: gated out (the 3 s windows across the step remain)
    REQUIRE(st.percentiles(-200.0, low, high));
    CHECK(high - low > 30.0);
}

TEST_CASE("loudness: true peak finds the peak between the samples", "[loudness][truepeak]")
{
    // A sine at fs/4 sampled 45° off its peaks: every sample is ±0.7071 (−3.01 dBFS), the waveform reaches 1.0.
    L::TruePeak tp;
    std::vector<float> x(4096);
    for (std::size_t i = 0; i < x.size(); ++i)
        x[i] = static_cast<float>(std::sin(2.0 * kPi * static_cast<double>(i) / 4.0 + kPi / 4.0));
    tp.process(x.data(), 64); // the filter's start
    const float peak = tp.process(x.data() + 64, static_cast<int>(x.size()) - 64);
    const double db = 20.0 * std::log10(static_cast<double>(peak));
    // Tech 3341's true-peak tolerance: +0.2 / −0.4 dB.
    CHECK(db > -0.4);
    CHECK(db < 0.2);
    float samplePeak = 0;
    for (const float v : x)
        samplePeak = std::max(samplePeak, std::abs(v));
    CHECK(20.0 * std::log10(static_cast<double>(samplePeak)) == Catch::Approx(-3.01).margin(0.01));

    // The same sine through its own peaks (phase 0 of cos): the samples hold the peak, the estimate agrees.
    tp.reset();
    for (std::size_t i = 0; i < x.size(); ++i)
        x[i] = static_cast<float>(0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / 4.0));
    tp.process(x.data(), 64);
    const float halfPeak = tp.process(x.data() + 64, static_cast<int>(x.size()) - 64);
    const double half = 20.0 * std::log10(static_cast<double>(halfPeak));
    CHECK(half > -6.02 - 0.4);
    CHECK(half < -6.02 + 0.2);

    tp.reset();
    const std::vector<float> silence(256, 0.0f);
    CHECK(tp.process(silence.data(), 256) == 0.0f);
}

namespace
{
// Annex 2 as it is written: a phase's twelve taps over the last twelve samples.
struct PlainTruePeak
{
    std::array<float, 12> last {}; // the newest first
    float process(const float* x, int n)
    {
        float peak = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            std::rotate(last.rbegin(), last.rbegin() + 1, last.rend());
            last[0] = x[i];
            for (const auto& phase : L::kTruePeakFir)
            {
                float y = last[0] * phase[0];
                for (std::size_t k = 1; k < phase.size(); ++k)
                    y += last[k] * phase[k];
                peak = std::max(peak, std::abs(y));
            }
        }
        return peak;
    }
};
} // namespace

TEST_CASE("loudness: the true-peak filter gives the plain one's bits, whatever the block", "[loudness][truepeak]")
{
    L::TruePeak tp;
    PlainTruePeak plain;
    std::uint32_t seed = 7u;
    for (int n = 0; n < 3000; ++n)
    {
        std::array<float, 200> x {};
        for (auto& v : x)
        {
            seed = seed * 1664525u + 1013904223u;
            v = static_cast<float>(seed >> 8) / 8388608.0f - 1.0f;
        }
        constexpr int sizes[] = {64, 64, 1, 3, 4, 5, 11, 12, 63, 65, 67, 128, 200};
        const int frames = sizes[static_cast<std::size_t>(n) % std::size(sizes)];
        CAPTURE(n, frames);
        REQUIRE(tp.process(x.data(), frames) == plain.process(x.data(), frames));
    }
}

TEST_CASE("loudness: the bound that skips the filter holds for the signal that rings it most", "[loudness][truepeak]")
{
    // Full-scale samples with the signs of a phase's own taps give the filter's largest value. A block is never
    // skipped whose true peak passes the floor, even where half of the pattern lies in the block before.
    for (std::size_t phase = 0; phase < L::kTruePeakFir.size(); ++phase)
        for (int end = 0; end < 64; ++end) // where the pattern ends in the second block
            for (const float before : {1.0f, 0.4f})
            {
                std::array<float, 128> x {};
                for (std::size_t k = 0; k < 12; ++k)
                {
                    const int at = 64 + end - static_cast<int>(k);
                    x[static_cast<std::size_t>(at)] =
                        (L::kTruePeakFir[phase][k] < 0.0f ? -1.0f : 1.0f) * (at < 64 ? before : 1.0f);
                }
                const auto peakOf = [&x](int from)
                {
                    float p = 0.0f;
                    for (int i = from; i < from + 64; ++i)
                        p = std::max(p, std::abs(x[static_cast<std::size_t>(i)]));
                    return p;
                };
                PlainTruePeak plain;
                plain.process(x.data(), 64);
                const float is = plain.process(x.data() + 64, 64);
                L::TruePeak tp;
                tp.processAbove(x.data(), 64, peakOf(0), 10.0f); // skipped
                CAPTURE(phase, end, before);
                REQUIRE(tp.processAbove(x.data() + 64, 64, peakOf(64), 0.999f * is) == is);
            }
}

TEST_CASE("loudness: after a short call the bound still holds what the filter remembers", "[loudness][truepeak]")
{
    // A loud block, a short quiet one (the loud samples are still in the filter), then a quiet one.
    std::array<float, 64> loud {}, quiet {};
    for (std::size_t i = 0; i < loud.size(); ++i)
        loud[i] = i % 2 == 0 ? 0.9f : -0.9f;
    for (std::size_t i = 0; i < quiet.size(); ++i)
        quiet[i] = 0.01f;
    L::TruePeak always, spare;
    always.process(loud.data(), 64);
    spare.processAbove(loud.data(), 64, 0.9f, 0.0f);
    always.process(quiet.data(), 4);
    spare.processAbove(quiet.data(), 4, 0.01f, 0.5f);
    const float is = always.process(quiet.data(), 64);
    REQUIRE(is > 0.5f); // the loud samples ring on into this block
    CHECK(spare.processAbove(quiet.data(), 64, 0.01f, 0.5f) == is);
}

TEST_CASE("loudness: a true peak that cannot count is not filtered, and nothing else changes", "[loudness][truepeak]")
{
    L::TruePeak always, spare;
    std::uint32_t seed = 99u;
    float shownA = 0.0f, shownB = 0.0f, maxA = 0.0f, maxB = 0.0f;
    int skipped = 0;
    for (int n = 0; n < 4000; ++n)
    {
        std::array<float, 64> x {};
        const float level = n % 50 < 3 ? 0.9f : 0.15f + 0.25f * static_cast<float>(n % 7) / 7.0f;
        float peak = 0.0f;
        for (auto& v : x)
        {
            seed = seed * 1664525u + 1013904223u;
            v = level * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f);
            peak = std::max(peak, std::abs(v));
        }
        shownA *= 0.997f;
        shownB *= 0.997f;
        const float a = std::max(always.process(x.data(), 64), peak);
        const float b = spare.processAbove(x.data(), 64, peak, std::min(shownB, maxB));
        skipped += b == 0.0f ? 1 : 0;
        shownA = std::max(shownA, a);
        shownB = std::max({shownB, b, peak});
        maxA = std::max(maxA, a);
        maxB = std::max({maxB, b, peak});
        REQUIRE(shownA == shownB);
        REQUIRE(maxA == maxB);
    }
    CHECK(skipped > 400);
    CHECK(skipped < 3900);
}

TEST_CASE("loudness: the K-filter state does not decay into denormals", "[loudness]")
{
    L::KFilter f;
    f.setup(L::kWeighting(44100.0));
    std::vector<float> x(64, 0.0f);
    x[0] = 1.0f;
    f.sumSquares(x.data(), 64);
    x[0] = 0.0f;
    double last = 1.0;
    for (int i = 0; i < 100000; ++i)
        last = f.sumSquares(x.data(), 64);
    CHECK(last == 0.0);
}

TEST_CASE("loudness: sparse and dense bins keep the exact gate, ranks and reset", "[loudness]")
{
    L::LoudnessHistogram h;
    h.allocate();
    const auto energy = [](int bin) { return L::energyOf(-70.0 + (bin + 0.5) * 0.01); };
    const auto check = [&](int stride) {
        h.clear();
        double lo = 0.0, hi = 0.0;
        REQUIRE_FALSE(h.percentiles(-200.0, lo, hi));
        double sum = 0.0;
        std::vector<int> bins;
        for (int i = 0; i < L::LoudnessHistogram::kBins; i += stride)
            bins.push_back(i);
        for (auto it = bins.rbegin(); it != bins.rend(); ++it)
            h.add(energy(*it));
        for (int bin : bins)
            sum += energy(bin);
        REQUIRE(h.count() == bins.size());
        CHECK(h.gated(-200.0) == L::lufs(sum / static_cast<double>(bins.size())));
        REQUIRE(h.percentiles(-200.0, lo, hi));
        const auto rank = [&](double fraction) {
            const auto i = static_cast<std::size_t>(static_cast<double>(bins.size() - 1) * fraction + 0.5);
            return -70.0 + (bins[i] + 0.5) * 0.01;
        };
        CHECK(lo == rank(0.10));
        CHECK(hi == rank(0.95));
    };
    for (int stride : {1, 32, 31, 127, 7999})
        check(stride);
    h.clear();
    h.add(energy(32));
    h.add(energy(32));
    h.add(energy(31));
    CHECK(h.gated(-200.0) == L::lufs((energy(31) + 2.0 * energy(32)) / 3.0));
    CHECK(h.gated(1.0) == static_cast<double>(L::kSilenceLufs));
}

TEST_CASE("loudness: non-unit high-pass coefficients and a tail into silence", "[loudness]")
{
    L::KWeighting k;
    k.highpass.b0 = 0.25;
    k.highpass.b2 = 0.125;
    L::KFilter filter;
    filter.setup(k);
    constexpr float input[] {1.0f, 2.0f, 4.0f};
    constexpr float silence[] {0.0f, 0.0f, 0.0f};
    CHECK(filter.sumSquares(input, 3) == 0.25 * 0.25 + 0.5 * 0.5 + 1.125 * 1.125);
    CHECK(filter.sumSquares(silence, 3) == 0.25 * 0.25 + 0.5 * 0.5);
    CHECK(filter.sumSquares(silence, 3) == 0.0);
}
