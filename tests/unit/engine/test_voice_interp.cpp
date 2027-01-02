// Interpolation kernels (PLY-021): the vector Hermite against its scalar reference (bit for bit), exactness
// properties, the Interpolator contract (position returned, edges read as zero without padding — ASan would catch an
// out-of-bounds read) and the sinc16 quality mode.
#include "VoiceHarness.h"

#include "base/simd/Interpolation.h"
#include "engine/voice/InterpKernels.h"
#include "engine/voice/Interpolators.h"
#include "engine/voice/VoiceHead.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

namespace k = engine::voice::kernels;
using Catch::Matchers::WithinAbs;

namespace
{
std::vector<float> noise(int n, unsigned seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> d(-1.0f, 1.0f);
    std::vector<float> v(static_cast<std::size_t>(n));
    for (auto& x : v)
        x = d(rng);
    return v;
}
} // namespace

TEST_CASE("voice.hermite: weights sum to one and hit the taps at fraction 0 and 1", "[voice][interp]")
{
    for (float x = 0.0f; x <= 1.0f; x += 1.0f / 64.0f)
    {
        const auto w = k::hermiteWeights(x);
        CHECK_THAT(static_cast<double>(w.wm1 + w.w0 + w.w1 + w.w2), WithinAbs(1.0, 1e-6));
    }
    const auto w0 = k::hermiteWeights(0.0f);
    CHECK(w0.w0 == 1.0f);
    CHECK(w0.wm1 == 0.0f);
    CHECK(w0.w1 == 0.0f);
    CHECK(w0.w2 == 0.0f);
    const auto w1 = k::hermiteWeights(1.0f);
    CHECK_THAT(static_cast<double>(w1.w1), WithinAbs(1.0, 1e-7));
}

TEST_CASE("voice.hermite: a linear ramp is reproduced exactly at any fraction and rate", "[voice][interp]")
{
    voicetest::TestBuffer b(voicetest::ramp(400, -1.0f, 0.005f));
    const float* src[1] = {b.channel(0)};
    for (const double rate : {1.0, 1.0594630943592953, 0.5, 2.0, -1.0, -0.73})
    {
        std::vector<float> out(64);
        float* dst[1] = {out.data()};
        const double pos = rate > 0 ? 10.37 : 380.61;
        k::hermite4(src, 1, k::toFixed(pos), k::toFixed(rate), dst, 64);
        for (int i = 0; i < 64; ++i)
        {
            const double p = k::fromFixed(k::toFixed(pos) + i * k::toFixed(rate));
            CHECK_THAT(static_cast<double>(out[static_cast<std::size_t>(i)]), WithinAbs(-1.0 + 0.005 * p, 2e-6));
        }
    }
}

TEST_CASE("voice.hermite: the vector kernel matches the scalar reference bit for bit", "[voice][interp][simd]")
{
    const auto l = noise(5000, 7), r = noise(5000, 8);
    voicetest::TestBuffer b(l, r);
    const float* src[2] = {b.channel(0), b.channel(1)};
    std::mt19937 rng(42);
    std::uniform_real_distribution<double> rates(-4.0, 4.0);
    int mismatches = 0;
    for (int trial = 0; trial < 400; ++trial)
    {
        double rate = rates(rng);
        if (trial % 7 == 0)
            rate = trial % 2 ? 1.0 : -1.0; // exact steps with a fraction
        if (std::fabs(rate) < 0.01)
            rate = 0.25;
        const int frames = 1 + trial % 67;
        const double pos = rate > 0 ? 100.0 + trial * 3.137 : 4800.0 - trial * 3.137;
        for (int channels = 1; channels <= 2; ++channels)
        {
            std::vector<float> s0(80), s1(80), v0(80), v1(80);
            float* ds[2] = {s0.data(), s1.data()};
            float* dv[2] = {v0.data(), v1.data()};
            k::scalar::hermite4(src, channels, k::toFixed(pos), k::toFixed(rate), ds, frames);
            k::vector::hermite4(src, channels, k::toFixed(pos), k::toFixed(rate), dv, frames);
            for (int i = 0; i < frames; ++i)
                for (int c = 0; c < channels; ++c)
                {
                    const auto at = static_cast<std::size_t>(i);
                    if (std::bit_cast<std::uint32_t>((c ? v1 : v0)[at]) != std::bit_cast<std::uint32_t>((c ? s1 : s0)[at]))
                        ++mismatches;
                }
        }
    }
    CHECK(mismatches == 0);
}

TEST_CASE("voice.hermite: reusing a tempo ratio never rounds a position to the cycle", "[voice][interp][simd]")
{
    // Hold a ratio long enough for the rounded Q32 increment to drift, then
    // change direction, source, starting fraction and rate without clearing scratch.
    const auto l = noise(512, 333), r = noise(512, 334);
    const float* src[2] = {l.data(), r.data()};
    k::HermiteCycle cycle;
    constexpr int frames = engine::kBlockFrames;
    float a[2][frames], b[2][frames];
    float* expected[2] = {a[0], a[1]};
    float* actual[2] = {b[0], b[1]};
    for (const double rate : {25.0 / 29, 0.5, 25.0 / 32, 1.25, 25.0 / 39, -25.0 / 27, 1.0, 0.653789, 63.0 / 64})
    {
        const auto step = k::toFixed(rate);
        std::uint32_t phase = 0;
        for (int block = 0; block < 160; ++block)
        {
            if (block == 75)
                std::swap(src[0], src[1]);
            if (block == 92)
                phase = 1;
            if (block == 103)
                phase = 0xffffffffu;
            const auto pos = 160 * k::kOne + phase;
            k::scalar::hermite4(src, 2, pos, step, expected, frames);
            k::vector::hermiteBlock(src, pos, step, actual, frames, &cycle);
            CAPTURE(rate, block);
            REQUIRE(std::memcmp(a, b, sizeof a) == 0);
            phase += frames * static_cast<std::uint32_t>(step);
        }
    }
}

TEST_CASE("voice.hermite: the tap product rounds before cancellation", "[voice][interp][simd]")
{
    // At half phase the first weights are -1/16 and 9/16. Rounding the second
    // product to float cancels the first exactly. A fused add leaves 2^-31.
    const float left[] {0x1.200002p-1f, 0x1.000002p-4f, 0.0f, 0.0f};
    const float right[] {-left[0], -left[1], 0.0f, 0.0f};
    const float* src[] {left, right};
    float l[4], r[4];
    float* dst[] {l, r};
    k::vector::hermite4(src, 2, k::kOne + k::kOne / 2, 0, dst, 4);
    for (const auto* channel : dst)
        for (int frame = 0; frame < 4; ++frame)
            CHECK(std::bit_cast<std::uint32_t>(channel[frame]) == 0u);
}

TEST_CASE("voice.hermite: tap transpose preserves frame order and all sample bits", "[voice][interp][simd]")
{
    using base::simd::F32x4;
    constexpr std::uint32_t bits[4][4] {{0u, 0x80000000u, 1u, 0x80000001u},
                                        {0x3f800000u, 0xbf800000u, 0x7f800000u, 0xff800000u},
                                        {0x7fc12345u, 0xffc12345u, 0x007fffffu, 0x807fffffu},
                                        {0x12345678u, 0xabcdef01u, 0x7f7fffffu, 0xff7fffffu}};
    F32x4 rows[4];
    for (int frame = 0; frame < 4; ++frame)
    {
        float taps[4];
        std::memcpy(taps, bits[frame], sizeof taps);
        rows[frame] = F32x4::load(taps);
    }
    base::simd::transposeFrames(rows[0], rows[1], rows[2], rows[3]);
    for (int tap = 0; tap < 4; ++tap)
    {
        float frames[4];
        rows[tap].store(frames);
        for (int frame = 0; frame < 4; ++frame)
            CHECK(std::bit_cast<std::uint32_t>(frames[frame]) == bits[frame][tap]);
    }
}

TEST_CASE("voice: Q32 ramps preserve rounding at each exponent and across zero", "[voice][interp][simd]")
{
    using base::simd::F32x4;
    for (unsigned bit = 0; bit < 32; ++bit)
        for (std::uint32_t step : {1u, 0xffffffffu, 0x7fffff81u, 0x55555555u})
        {
            std::uint32_t phase = (1u << bit) - 2u * step;
            base::simd::FractionRamp ramp(phase, step);
            for (int group = 0; group < 16; ++group)
            {
                float expected[4], actual[4], halves[4];
                for (float& x : expected)
                {
                    x = k::fractionOf(phase);
                    phase += step;
                }
                const auto x = ramp.next([&] { return F32x4::load(expected); });
                x.store(actual);
                base::simd::halfFraction(x).store(halves);
                CAPTURE(bit, step, group);
                REQUIRE(std::memcmp(actual, expected, sizeof actual) == 0);
                for (float& value : expected)
                    value *= 0.5f;
                REQUIRE(std::memcmp(halves, expected, sizeof halves) == 0);
            }
        }
}

TEST_CASE("voice.hermite: Q32 fractions round and wrap identically in both directions", "[voice][interp][simd]")
{
    const auto l = noise(512, 19), r = noise(512, 29);
    const float* src[] {l.data() + 256, r.data() + 256};
    float reference[2][67] {}, result[2][67] {};
    float* ds[] {reference[0], reference[1]};
    float* dv[] {result[0], result[1]};
    for (auto low : {0u, 1u, 0x7fffffbfu, 0x7fffffc0u, 0x80000081u, 0xffffff7fu, 0xffffff80u, 0xffffffffu})
        for (auto step : {k::kOne + 1, -k::kOne - 1, k::kOne / 3, -k::kOne / 3})
            for (int frames : {3, 4, 5, 8, 15, 64, 67})
            {
                CAPTURE(low, step, frames);
                const k::Fixed start = -k::kOne + low;
                k::scalar::hermite4(src, 2, start, step, ds, frames);
                k::vector::hermite4(src, 2, start, step, dv, frames);
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < frames; ++i)
                        CHECK(std::bit_cast<std::uint32_t>(dv[c][i]) == std::bit_cast<std::uint32_t>(ds[c][i]));
            }
}

TEST_CASE("voice.hermite: the first tap crosses zero in forward and reverse playback", "[voice][interp][simd]")
{
    // Seven output frames span exactly ten input samples, including the two outer taps.
    const auto l = noise(10, 73), r = noise(10, 79);
    const float* src[] {l.data() + 4, r.data() + 4};
    for (int channels : {1, 2})
        for (auto step : {k::kOne, -k::kOne})
            for (auto low : {0u, 1u, 0x80000000u, 0xffffffffu})
                for (int frames : {4, 5, 6, 7})
                {
                    CAPTURE(channels, step, low, frames);
                    const k::Fixed start = -3 * step + low;
                    float reference[2][8] {}, result[2][8] {};
                    float* ds[] {reference[0], reference[1]};
                    float* dv[] {result[0], result[1]};
                    k::scalar::hermite4(src, channels, start, step, ds, frames);
                    k::vector::hermite4(src, channels, start, step, dv, frames);
                    CHECK(std::memcmp(reference, result, sizeof result) == 0);
                }
}

TEST_CASE("voice.hermite: the copy fast path equals the interpolated path at rate ±1", "[voice][interp]")
{
    const auto l = noise(300, 3);
    voicetest::TestBuffer b(l);
    const float* src[1] = {b.channel(0)};
    std::vector<float> a(64), c(64);
    float* da[1] = {a.data()};
    float* dc[1] = {c.data()};
    k::copy(src, 1, 20, 1, dc, 64);
    k::hermite4(src, 1, k::toFixed(20.0), k::kOne, da, 64);
    for (int i = 0; i < 64; ++i)
        CHECK(a[static_cast<std::size_t>(i)] == c[static_cast<std::size_t>(i)]);
    k::copy(src, 1, 250, -1, dc, 61);
    k::hermite4(src, 1, k::toFixed(250.0), -k::kOne, da, 61);
    for (int i = 0; i < 61; ++i)
        CHECK(a[static_cast<std::size_t>(i)] == c[static_cast<std::size_t>(i)]);
}

TEST_CASE("voice.linear: exact two-tap reads across phase wraps and scalar tails", "[voice][interp][mode2000][simd]")
{
    // No extra pad after the final tap. Reversing crosses zero in the middle of a group.
    const auto l = noise(68, 103), r = noise(68, 104);
    const float* src[] = {l.data() + 33, r.data() + 33};
    for (int channels : {1, 2})
        for (auto step : {k::kOne, -k::kOne, k::kOne / 3, -k::kOne / 3, k::kOne - 1, -k::kOne + 1})
            for (auto low : {0u, 1u, 0x7fffffbfu, 0x80000081u, 0xffffff80u, 0xffffffffu})
                for (int frames : {1, 3, 4, 5, 6, 7, 64, 67})
                {
                    CAPTURE(channels, step, low, frames);
                    const k::Fixed start = -33 * step + low;
                    float reference[2][68] {}, result[2][68] {};
                    float* ds[] = {reference[0], reference[1]};
                    float* dv[] = {result[0], result[1]};
                    k::scalar::linear(src, channels, start, step, ds, frames);
                    k::vector::linear(src, channels, start, step, dv, frames);
                    CHECK(std::memcmp(reference, result, sizeof result) == 0);
                }
}

TEST_CASE("voice.linear: the copy fast path equals the interpolated path at rate ±1", "[voice][interp][mode2000]")
{
    // 2000 MODE plays unpitched notes through the copy path (VoiceHead): it must be what linear reads there.
    const auto l = noise(300, 5);
    voicetest::TestBuffer b(l);
    const float* src[1] = {b.channel(0)};
    std::vector<float> a(64), c(64);
    float* da[1] = {a.data()};
    float* dc[1] = {c.data()};
    k::copy(src, 1, 20, 1, dc, 64);
    k::scalar::linear(src, 1, k::toFixed(20.0), k::kOne, da, 64);
    for (int i = 0; i < 64; ++i)
        CHECK(a[static_cast<std::size_t>(i)] == c[static_cast<std::size_t>(i)]);
    k::copy(src, 1, 250, -1, dc, 61);
    k::scalar::linear(src, 1, k::toFixed(250.0), -k::kOne, da, 61);
    for (int i = 0; i < 61; ++i)
        CHECK(a[static_cast<std::size_t>(i)] == c[static_cast<std::size_t>(i)]);
}

TEST_CASE("voice.interp: Interpolator::render returns the new position and reads zero outside the buffer",
          "[voice][interp]")
{
    engine::voice::Hermite4 h;
    engine::voice::Sinc16 s;
    engine::voice::Linear lin;
    CHECK(h.taps() == 4);
    CHECK(s.taps() == 16);
    CHECK(lin.taps() == 2);
    // An unpadded heap buffer: any read outside [0, 32) is an ASan error.
    std::vector<float> data(32, 1.0f);
    const float* src[1] = {data.data()};
    std::vector<float> out(100);
    float* dst[1] = {out.data()};
    for (engine::voice::Interpolator* ip : {static_cast<engine::voice::Interpolator*>(&h),
                                             static_cast<engine::voice::Interpolator*>(&s),
                                             static_cast<engine::voice::Interpolator*>(&lin)})
    {
        const double end = ip->render(src, 1, 32, -10.25, 0.5, dst, 100);
        CHECK_THAT(static_cast<double>(end), WithinAbs(-10.25 + 50.0, 1e-9));
        CHECK(out[0] == 0.0f);                                      // far before the start: silence
        CHECK_THAT(static_cast<double>(out[50]), WithinAbs(1.0, 0.02));                  // inside (position 14.75): the DC value
        const double back = ip->render(src, 1, 32, 40.0, -1.5, dst, 40);
        CHECK_THAT(static_cast<double>(back), WithinAbs(-20.0, 1e-9));
        CHECK(out[0] == 0.0f);
    }
}

TEST_CASE("voice.sinc16: transposition up keeps aliasing far below hermite4", "[voice][interp][sinc]")
{
    // An 18 kHz tone played a fifth up (rate 1.5): the result at 27 kHz folds back to 17.1 kHz. A band-limited
    // interpolator removes it; Hermite leaves a large alias.
    const int n = 8192;
    voicetest::TestBuffer b(voicetest::sine(n, 18000.0));
    const float* src[1] = {b.channel(0)};
    auto energy = [&](engine::voice::Interpolator& ip) {
        std::vector<float> out(2048);
        float* dst[1] = {out.data()};
        ip.render(src, 1, n, 1000.0, 1.5, dst, 2048);
        double e = 0;
        for (float x : out)
            e += static_cast<double>(x) * static_cast<double>(x);
        return e / 2048.0;
    };
    engine::voice::Hermite4 h;
    engine::voice::Sinc16 s;
    const double eh = energy(h), es = energy(s);
    INFO("alias energy hermite4 " << 10 * std::log10(eh) << " dB, sinc16 " << 10 * std::log10(es) << " dB");
    CHECK(es < eh * 0.01); // ≥ 20 dB less
    CHECK(10 * std::log10(es) < -30.0);
}

TEST_CASE("voice.sinc16: every weight is the windowed sinc's", "[voice][interp][sinc]")
{
    // The tables are built in fewer steps than this. One frame of sound under each tap in turn reads its weight.
    constexpr int taps = 16, phases = 256, before = taps / 2 - 1;
    const auto besselI0 = [](double x) {
        double sum = 1.0, term = 1.0;
        for (int i = 1; i < 40; ++i)
        {
            term *= (x / (2.0 * i)) * (x / (2.0 * i));
            sum += term;
        }
        return sum;
    };
    std::vector<float> frames(64, 0.0f);
    const float* src[1] = {frames.data()};
    constexpr int middle = 32;
    int wrong = 0;
    for (const double rate : {1.0, 1.4142135623730951, 2.0, 2.8284271247461903, 4.0}) // the bands' highest
        for (int phase = 0; phase < phases; ++phase)
        {
            double weight[taps], sum = 0.0;
            for (int tap = 0; tap < taps; ++tap)
            {
                const double t = tap - before - static_cast<double>(phase) / phases;
                const double u = 0.92 / rate * t, r = t / (taps / 2);
                const double sinc = t == 0.0 ? 1.0 : std::sin(M_PI * u) / (M_PI * u);
                weight[tap] = r * r < 1.0 ? sinc * besselI0(7.0 * std::sqrt(1.0 - r * r)) : 0.0;
                sum += weight[tap];
            }
            for (int tap = 0; tap < taps; ++tap)
            {
                float got = -1.0f;
                float* dst[1] = {&got};
                const auto at = static_cast<std::size_t>(middle - before + tap);
                frames[at] = 1.0f;
                k::sinc16Checked(src, 1, 64, 0, k::toFixed(middle + static_cast<double>(phase) / phases),
                                 k::toFixed(rate), dst, 1);
                frames[at] = 0.0f;
                wrong += std::fabs(static_cast<double>(got) - weight[tap] / sum) > 6.0e-8; // a float's last bit
            }
        }
    CHECK(wrong == 0);
}

TEST_CASE("voice.sinc16: a low tone is reproduced accurately at fractional positions", "[voice][interp][sinc]")
{
    const int n = 4096;
    voicetest::TestBuffer b(voicetest::sine(n, 1000.0));
    const float* src[1] = {b.channel(0)};
    engine::voice::Sinc16 s;
    std::vector<float> out(1000);
    float* dst[1] = {out.data()};
    s.render(src, 1, n, 500.3, 0.77, dst, 1000);
    double worst = 0;
    for (int i = 0; i < 1000; ++i)
    {
        const double p = 500.3 + 0.77 * i;
        worst = std::max(worst, std::fabs(static_cast<double>(out[static_cast<std::size_t>(i)]) - std::sin(2 * M_PI * 1000.0 * p / 44100.0)));
    }
    INFO("worst error " << 20 * std::log10(worst) << " dBFS");
    CHECK(worst < 1e-3); // < −60 dBFS
}

TEST_CASE("voice.sinc16: stereo matches independent mono bit for bit and agrees across padded and unpadded buffers",
          "[voice][interp][sinc][simd]")
{
    const int n = 1024;
    const auto l = noise(n, 11), r = noise(n, 12);
    voicetest::TestBuffer padded(l, r);
    const float* srcPadded[2] = {padded.channel(0), padded.channel(1)};
    const float* srcRaw[2] = {l.data(), r.data()};
    for (const double rate : {0.5, 0.77, 1.0, 1.37, 2.25, -0.83, -1.0, -1.6})
    {
        const double pos = rate > 0 ? 64.31 : 950.73;
        const int frames = 97;
        std::vector<float> stL(static_cast<std::size_t>(frames)), stR(static_cast<std::size_t>(frames));
        std::vector<float> monoL(static_cast<std::size_t>(frames)), monoR(static_cast<std::size_t>(frames));
        std::vector<float> rawL(static_cast<std::size_t>(frames)), rawR(static_cast<std::size_t>(frames));
        float* dstSt[2] = {stL.data(), stR.data()};
        float* dstML[1] = {monoL.data()};
        float* dstMR[1] = {monoR.data()};
        float* dstRaw[2] = {rawL.data(), rawR.data()};
        const float* srcML[1] = {padded.channel(0)};
        const float* srcMR[1] = {padded.channel(1)};
        const k::Fixed fpos = k::toFixed(pos), fstep = k::toFixed(rate);
        k::sinc16Checked(srcPadded, 2, n, voicetest::kPad, fpos, fstep, dstSt, frames);
        k::sinc16Checked(srcML, 1, n, voicetest::kPad, fpos, fstep, dstML, frames);
        k::sinc16Checked(srcMR, 1, n, voicetest::kPad, fpos, fstep, dstMR, frames);
        k::sinc16Checked(srcRaw, 2, n, 0, fpos, fstep, dstRaw, frames);
        int diffMono = 0, diffRaw = 0;
        for (int i = 0; i < frames; ++i)
        {
            const auto at = static_cast<std::size_t>(i);
            if (std::bit_cast<std::uint32_t>(stL[at]) != std::bit_cast<std::uint32_t>(monoL[at]) ||
                std::bit_cast<std::uint32_t>(stR[at]) != std::bit_cast<std::uint32_t>(monoR[at]))
                ++diffMono;
            if (std::bit_cast<std::uint32_t>(stL[at]) != std::bit_cast<std::uint32_t>(rawL[at]) ||
                std::bit_cast<std::uint32_t>(stR[at]) != std::bit_cast<std::uint32_t>(rawR[at]))
                ++diffRaw;
        }
        INFO("rate " << rate);
        CHECK(diffMono == 0);
        CHECK(diffRaw == 0);
    }
    // Edge crossing with stereo unpadded buffer (ASan catches any OOB read and exercises the shared-weight edge path).
    std::vector<float> edgeL(80), edgeR(80), edgeMonoL(80), edgeMonoR(80);
    float* dstEdge[2] = {edgeL.data(), edgeR.data()};
    float* dstEML[1] = {edgeMonoL.data()};
    float* dstEMR[1] = {edgeMonoR.data()};
    const float* srcRawL[1] = {l.data()};
    const float* srcRawR[1] = {r.data()};
    const k::Fixed epos = k::toFixed(-3.4), estep = k::toFixed(0.65);
    k::sinc16Checked(srcRaw, 2, n, 0, epos, estep, dstEdge, 80);
    k::sinc16Checked(srcRawL, 1, n, 0, epos, estep, dstEML, 80);
    k::sinc16Checked(srcRawR, 1, n, 0, epos, estep, dstEMR, 80);
    for (int i = 0; i < 80; ++i)
    {
        const auto at = static_cast<std::size_t>(i);
        CHECK(std::bit_cast<std::uint32_t>(edgeL[at]) == std::bit_cast<std::uint32_t>(edgeMonoL[at]));
        CHECK(std::bit_cast<std::uint32_t>(edgeR[at]) == std::bit_cast<std::uint32_t>(edgeMonoR[at]));
    }
}

TEST_CASE("voice.sinc16: a complete deck window matches the checked reader in either direction", "[voice][interp][sinc][deck]")
{
    constexpr int after = k::kSincTaps / 2, before = after - 1;
    for (const double rate : {0.5, 1.0, 1.04, 48000.0 / 44100, 1.5, 192000.0 / 44100 * 1.5})
        for (int direction : {-1, 1})
            for (int frames : {1, 2, 3, 4, 5, 63, 64, 65, 127, 128})
                for (const double phase : {0.0, 0.731})
                {
                    const auto step = direction * k::toFixed(rate), delta = step * (frames - 1);
                    const auto start = before * k::kOne + k::toFixed(phase) - std::min<k::Fixed>(delta, 0);
                    const int n = static_cast<int>(k::indexOf(std::max(start, start + delta))) + after + 1;
                    const auto left = noise(n, 19), right = noise(n, 57);
                    const float* src[] = {left.data(), right.data()};
                    const auto size = static_cast<std::size_t>(frames + 2);
                    std::vector<float> l(size, -2.0f), r(size, -2.0f), ref(size, -2.0f);
                    float* mono[] = {ref.data() + 1};
                    k::sinc16Stereo(src[0], src[1], start, step, l.data() + 1, r.data() + 1, frames);
                    for (int c = 0; c < 2; ++c)
                    {
                        k::sinc16Checked(src + c, 1, n, 0, start, step, mono, frames);
                        const auto& output = c == 0 ? l : r;
                        CAPTURE(rate, direction, frames, phase, c);
                        CHECK(std::memcmp(output.data(), ref.data(), size * sizeof(float)) == 0);
                    }
                }
}


TEST_CASE("voice.sinc16: stereo preserves every table phase and its nearest fractional neighbours",
          "[voice][interp][sinc]")
{
    constexpr int n = 1024, frames = 64;
    constexpr auto phase = k::kOne / 256;
    const auto l = noise(n, 73), r = noise(n, 91);
    const float* src[] = {l.data(), r.data()};
    float left[frames], right[frames], mono[frames];
    float* stereo[] = {left, right};
    float* reference[] = {mono};

    // Visit each row in all five cutoff bands. A single low bit in either the starting
    // position or the increment requires interpolation, even when the first frame lands on a row.
    for (int stride : {240, 264, 384, 576, 768})
        for (int direction : {-1, 1})
            for (int adjacent : {0, -1, 1})
                for (int offset = 0; offset < 256; ++offset)
                {
                    const auto start = 512 * k::kOne + offset * phase + (offset % 2 ? adjacent : 0);
                    const auto step = direction * stride * phase + (offset % 2 ? 0 : adjacent);
                    k::sinc16Checked(src, 2, n, 0, start, step, stereo, frames);
                    for (int c = 0; c < 2; ++c)
                    {
                        k::sinc16Checked(src + c, 1, n, 0, start, step, reference, frames);
                        if (std::memcmp(stereo[c], mono, sizeof mono) != 0)
                        {
                            CAPTURE(stride, direction, adjacent, offset, c);
                            FAIL("stereo and mono sinc samples differ");
                        }
                    }
                }
    SUCCEED();
}

TEST_CASE("voice.sinc16: a deck window sounds identical to two checked channels at independent tempos",
          "[voice][interp][sinc]")
{
    // Give each run exactly its first and last taps. Include odd lengths from short
    // reads, the 64-frame mixer block and the longer input runs for key shifting.
    constexpr int guard = 1;
    constexpr int after = k::kSincTaps / 2, before = after - 1;
    for (double bpm : {117.0, 122.0, 125.5, 129.0, 128.0, 120.0})
        for (double rate : {44100.0, 48000.0})
            for (int direction : {-1, 1})
                for (int frames : {1, 2, 3, 4, 5, 63, 64, 65, 127, 128})
                {
                    const auto step = direction * k::toFixed((rate / 44100.0) * (120.0 / bpm));
                    const auto offset = frames % 2 == 0 ? k::Fixed {0} : k::toFixed(0.731);
                    const auto delta = step * (frames - 1);
                    const auto start = before * k::kOne + offset - std::min<k::Fixed>(delta, 0);
                    const int n = static_cast<int>(k::indexOf(std::max(start, start + delta))) + after + 1;
                    const auto left = noise(n, 19), right = noise(n, 57);
                    const float* src[] = {left.data(), right.data()};
                    const auto size = static_cast<std::size_t>(frames + 2 * guard);
                    std::vector<float> l(size, -2.0f), r(size, -2.0f), ref(size, -2.0f);
                    float* mono[] = {ref.data() + guard};
                    k::sinc16Stereo(src[0], src[1], start, step, l.data() + guard, r.data() + guard, frames);
                    for (int c = 0; c < 2; ++c)
                    {
                        k::sinc16Checked(src + c, 1, n, 0, start, step, mono, frames);
                        const auto& output = c == 0 ? l : r;
                        CAPTURE(bpm, rate, direction, frames, c);
                        CHECK(std::memcmp(output.data(), ref.data(), size * sizeof(float)) == 0);
                    }
                }
}

TEST_CASE("voice.sinc16: a step that glides, without a bend the same as ever", "[voice][interp][sinc]")
{
    const int n = 4096, frames = 64;
    const auto l = noise(n, 21), r = noise(n, 22);
    const float* noisy[2] = {l.data(), r.data()};
    std::vector<float> a(frames), b(frames), c(frames), d(frames);
    float *glided[2] = {a.data(), b.data()}, *steady[2] = {c.data(), d.data()};
    for (const double rate : {0.31, 1.0, 1.37, 1.99, -0.83, -1.6})
    {
        CAPTURE(rate);
        const auto pos = k::toFixed(2000.43), step = k::toFixed(rate);
        k::sinc16Glide(noisy, std::fabs(rate), pos, step, 0, glided, frames);
        k::sinc16Checked(noisy, 2, n, 0, pos, step, steady, frames);
        CHECK(a == c);
        CHECK(b == d);
    }
    // From half its speed to one and a half, and through a turn.
    std::vector<float> sine(n), cosine(n);
    for (int i = 0; i < n; ++i)
    {
        sine[static_cast<std::size_t>(i)] = static_cast<float>(std::sin(2 * M_PI * 1000.0 * i / 44100.0));
        cosine[static_cast<std::size_t>(i)] = static_cast<float>(std::cos(2 * M_PI * 1000.0 * i / 44100.0));
    }
    const float* tones[2] = {sine.data(), cosine.data()};
    for (const double from : {0.5, -0.5})
    {
        const double bend = 1.0 / frames;
        k::sinc16Glide(tones, 1.5, k::toFixed(1000.3), k::toFixed(from), k::toFixed(bend), glided, frames);
        double p = 1000.3, worst = 0;
        for (int i = 0; i < frames; ++i, p += from + bend * (i - 1))
        {
            const auto at = static_cast<std::size_t>(i);
            const double phase = 2 * M_PI * 1000.0 * p / 44100.0;
            worst = std::max({worst, std::fabs(static_cast<double>(a[at]) - std::sin(phase)),
                              std::fabs(static_cast<double>(b[at]) - std::cos(phase))});
        }
        CHECK(worst < 1e-3);
    }
}

TEST_CASE("voice.halve: half the frames, and nothing folds down into them", "[voice][interp][simd]")
{
    // Against the filter written out, for any number of frames; nothing beyond kHalveSpare is touched.
    constexpr float kPairs[4] = {0.309312382f, -0.079788483f, 0.027225448f, -0.006749347f};
    for (const int frames : {15, 16, 17, 31, 32, 40, 41, 64, 233, 1100})
    {
        CAPTURE(frames);
        const auto size = static_cast<std::size_t>(frames);
        const auto in = noise(frames, 5);
        auto x = in;
        x.resize(size + k::kHalveSpare, 0.0f);
        x.push_back(7.0f);
        const int count = k::halve(x.data(), frames);
        REQUIRE(count == (frames - 13) / 2);
        double worst = 0;
        for (int i = 0; i < count; ++i)
        {
            const auto at = [&](int j) { return static_cast<double>(in[static_cast<std::size_t>(2 * i + 7 + j)]); };
            double y = 0.5 * at(0);
            for (int j = 0; j < 4; ++j)
                y += static_cast<double>(kPairs[j]) * (at(2 * j + 1) + at(-2 * j - 1));
            worst = std::max(worst, std::fabs(y - static_cast<double>(x[static_cast<std::size_t>(i)])));
        }
        CHECK(worst < 1e-6);
        CHECK(x.back() == 7.0f);
    }
    for (const auto& [hz, low, high] : {std::tuple {200.0, 0.999, 1.001}, {5000.0, 0.99, 1.01}, {7000.0, 0.95, 1.01},
                                        {15500.0, 0.0, 0.005}, {18000.0, 0.0, 0.003}, {21000.0, 0.0, 0.003}})
    {
        CAPTURE(hz);
        std::vector<float> x(2000 + k::kHalveSpare);
        for (std::size_t i = 0; i < 2000; ++i)
            x[i] = static_cast<float>(std::sin(2 * M_PI * hz * static_cast<double>(i) / 44100.0));
        const int count = k::halve(x.data(), 2000);
        double sum = 0;
        for (int i = 0; i < count; ++i)
            sum += 2.0 * static_cast<double>(x[static_cast<std::size_t>(i)]) * static_cast<double>(x[static_cast<std::size_t>(i)]);
        const double level = std::sqrt(sum / count);
        CHECK(level > low);
        CHECK(level < high);
    }
}

TEST_CASE("voice.layers: a shared sample and phase still need the right interpolator", "[voice][interp]")
{
    using namespace engine::voice;
    const voicetest::TestBuffer sample(noise(512, 13), noise(512, 17));
    LayerRead layer;
    const StockPlayback carried {};
    for (const bool stock : {false, true})
        for (const auto kind : {InterpolatorKind::Linear, InterpolatorKind::Hermite4, InterpolatorKind::Sinc16,
                                InterpolatorKind::Linear})
        {
            CAPTURE(kind, stock);
            const auto render = [&](LayerRead* cached) {
                Head head;
                beginHead(head, sample.get(), Region {32, 32, 400}, k::toFixed(0.691), kind, stock ? &carried : nullptr);
                engine::StereoBlock out, scratch;
                float* channels[] = {out.l, out.r};
                float* temp[] = {scratch.l, scratch.r};
                renderHead(head, channels, engine::kBlockFrames, temp, cached);
                endHead(head);
                return out;
            };
            const auto expected = render(nullptr);
            for (int repeat = 0; repeat < 2; ++repeat)
            {
                const auto actual = render(&layer);
                CHECK(std::memcmp(&expected, &actual, sizeof(expected)) == 0);
            }
        }
}

TEST_CASE("voice.hermite: exact pitch blocks and their Q32 fallbacks keep the original tap origin",
          "[voice][interp][simd]")
{
    const auto l = noise(512, 312), r = noise(512, 913);
    const float* src[] {l.data() + 8, r.data() + 8};
    constexpr int frames = engine::kBlockFrames;
    float a[2][frames], b[2][frames];
    float* expected[] {a[0], a[1]};
    float* actual[] {b[0], b[1]};
    const auto check = [&](k::Fixed pos, k::Fixed step) {
        CAPTURE(pos, step);
        k::scalar::hermite4(src, 2, pos, step, expected, frames);
        k::vector::hermiteBlock(src, pos, step, actual, frames, nullptr);
        REQUIRE(std::memcmp(a, b, sizeof a) == 0);
    };
    // Exercise the 24-bit grid, both directions of tie-breaking in 1 - x/2,
    // and positions one tick away. A nonzero source offset exposes a double rebase.
    const k::Fixed steps[] {256, k::kOne / 2 + 256, k::kOne - 256, k::kOne, 2 * k::kOne,
                            k::kOne / 2 + 128, k::kOne + 1, 2 * k::kOne + 256, -k::kOne};
    for (const auto step : steps)
        for (const auto low : {0u, 1u, 256u, 512u, 768u, 0x7fffff00u, 0x80000100u, 0xffffff00u, 0xffffffffu})
            check(181 * k::kOne + low, step);

    // Cover every rounding residue in every lane, across the two changes
    // in exponent and a phase wrap.
    constexpr auto third = k::kOne / 3 / 4096 * 4096;
    for (int start = 0; start < 16; ++start)
        for (int stride = 0; stride < 16; ++stride)
            check(181 * k::kOne + start * 256, third + stride * 256);

    std::mt19937 random(9841);
    for (int n = 0; n < 1024; ++n)
    {
        const k::Fixed pos = (n % 256) * k::kOne + (random() & 0xffffff00u);
        const k::Fixed step = static_cast<k::Fixed>((random() & 0xffffff00u) + 256ll);
        check(pos, step);
    }
}
