// The mixer's block kernels (engine/mix/StripKernels, one F32x4 source for NEON / SSE2 / scalar) against a plain
// per-frame reference written here: strip outputs and buses are bit-identical (same operations, same order, no FMA);
// meter peaks are exact, sums of squares agree to float rounding (four partial sums against a sequential sum).
#include "unit/engine/MixerTestUtil.h"

#include "base/simd/F32x4.h"
#include "base/simd/Peak.h"
#include "engine/mix/StripKernels.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <memory>

namespace k = engine::mix::kernels;
using mixertest::kN;

namespace
{
struct Buffers
{
    alignas(16) float l[kN], r[kN], mainL[kN], mainR[kN], sendL[kN], sendR[kN], gains[k::kLanes * kN], mute[kN];
};

void fill(Buffers& b, mixertest::Noise& n)
{
    for (int i = 0; i < kN; ++i)
    {
        b.l[i] = n.next(0.9f);
        b.r[i] = n.next(0.9f);
        b.mainL[i] = n.next(0.5f);
        b.mainR[i] = n.next(0.5f);
        b.sendL[i] = n.next(0.5f);
        b.sendR[i] = n.next(0.5f);
        b.mute[i] = 0.5f + 0.5f * n.next();
    }
    for (float& g : b.gains)
        g = 1.0f + n.next();
}

bool same(const float* a, const float* b, int n = kN) { return std::memcmp(a, b, sizeof(float) * static_cast<std::size_t>(n)) == 0; }

k::StereoMeter refMeter(const float* l, const float* r, int n)
{
    k::StereoMeter m;
    for (int i = 0; i < n; ++i)
    {
        m.peakL = std::max(m.peakL, std::fabs(l[i]));
        m.peakR = std::max(m.peakR, std::fabs(r[i]));
        m.sumL += l[i] * l[i];
        m.sumR += r[i] * r[i];
    }
    return m;
}

// Pan, mute, fader and optional buses. The send can tap either side of the fader.
k::StereoMeter refStrip(const k::StripArgs& a, int n)
{
    for (int i = 0; i < n; ++i)
    {
        const auto g = [&](int lane) { return a.rampGains ? a.gains[lane * n + i] : a.gains[lane]; };
        float xl = a.l[i] * g(k::PanL), xr = a.r[i] * g(k::PanR);
        if (a.mute)
        {
            xl = xl * a.mute[i];
            xr = xr * a.mute[i];
        }
        const float preL = xl, preR = xr;
        xl = xl * g(k::Fader);
        xr = xr * g(k::Fader);
        if (a.sendL)
        {
            a.sendL[i] = a.sendL[i] + (a.sendPostFader ? xl : preL) * g(k::Send);
            a.sendR[i] = a.sendR[i] + (a.sendPostFader ? xr : preR) * g(k::Send);
        }
        a.l[i] = xl;
        a.r[i] = xr;
        if (a.mainL)
        {
            a.mainL[i] = a.mainL[i] + xl;
            a.mainR[i] = a.mainR[i] + xr;
        }
    }
    return refMeter(a.l, a.r, n);
}

void refRampFill(const k::Ramp4& s, float* out, float* accOut, int n)
{
    for (int lane = 0; lane < k::kLanes; ++lane)
    {
        float acc = s.cur[lane];
        for (int i = 0; i < n; ++i)
        {
            out[lane * n + i] = i >= s.end[lane] ? s.target[lane] : acc;
            if (i >= s.start[lane] && i < s.end[lane])
                acc = acc + s.step[lane];
        }
        accOut[lane] = acc;
    }
}

void checkMeter(const k::StereoMeter& a, const k::StereoMeter& b)
{
    CHECK(a.peakL == b.peakL);
    CHECK(a.peakR == b.peakR);
    CHECK(a.sumL == Catch::Approx(b.sumL).epsilon(1e-5));
    CHECK(a.sumR == Catch::Approx(b.sumR).epsilon(1e-5));
}
} // namespace

TEST_CASE("mix.kernels: peak magnitudes match the float reduction for exceptional inputs", "[mixer][kernels][simd]")
{
    using base::simd::F32x4;
    // Keep the existing back-end semantics for denormals, signed zero, infinity and NaNs.
    for (auto bits : {0u, 0x80000000u, 1u, 0x807fffffu, 0x00800000u, 0xbf800000u, 0xff800000u, 0x7fc12345u})
        for (int lane = 0; lane < 4; ++lane)
        {
            CAPTURE(bits, lane);
            float x[kN] {};
            x[lane] = std::bit_cast<float>(bits);
            auto ref = F32x4::zero();
            for (int i = 0; i < kN; i += 4)
                ref = max(ref, abs(F32x4::load(x + i)));
            const auto m = k::meter(x, x, kN);
            const auto expected = std::bit_cast<std::uint32_t>(horizontalMax(ref));
            CHECK(std::bit_cast<std::uint32_t>(m.peakL) == expected);
            CHECK(std::bit_cast<std::uint32_t>(m.peakR) == expected);
        }
}

TEST_CASE("mix.kernels: stereo peaks preserve independent lane choices in both meter modes", "[mixer][kernels][simd]")
{
    using base::simd::F32x4;
    // Exercise both comparisons of each reduction with unequal channels, including a NaN in either operand.
    for (const auto bits : {0u, 0x80000000u, 1u, 0x807fffffu, 0xc0200000u, 0x7f800000u, 0xffc12345u})
        for (int lane = 0; lane < 4; ++lane)
        {
            CAPTURE(bits, lane);
            float left[] {0.25f, -0.5f, 0.75f, -1.0f};
            float right[] {-0.125f, 0.375f, -0.625f, 0.875f};
            left[lane] = right[3 - lane] = std::bit_cast<float>(bits);
            base::simd::Peak l, r;
            l.add(F32x4::load(left));
            r.add(F32x4::load(right));
            for (bool full : {false, true})
            {
                const auto m = k::meter(left, right, 4, full);
                CHECK(std::bit_cast<std::uint32_t>(m.peakL) == std::bit_cast<std::uint32_t>(l.result()));
                CHECK(std::bit_cast<std::uint32_t>(m.peakR) == std::bit_cast<std::uint32_t>(r.result()));
                if (! full)
                {
                    CHECK(std::bit_cast<std::uint32_t>(m.sumL) == 0u);
                    CHECK(std::bit_cast<std::uint32_t>(m.sumR) == 0u);
                }
            }
        }
}

TEST_CASE("mix.kernels: strip and bus variants match the per-frame reference bit for bit", "[mixer][kernels]")
{
    mixertest::Noise noise;
    const bool full = GENERATE(false, true);
    for (int variant = 0; variant < 48; ++variant)
    {
        const bool ramp = (variant & 1) != 0, mute = (variant & 2) != 0, send = (variant & 4) != 0;
        const bool post = (variant & 8) != 0, mainBus = variant < 16, tap = variant >= 32;
        CAPTURE(ramp, mute, send, post, mainBus, tap, full);
        auto a = std::make_unique<Buffers>(), b = std::make_unique<Buffers>();
        fill(*a, noise);
        *b = *a;
        auto args = [&](Buffers& x) {
            k::StripArgs s;
            s.l = x.l;
            s.r = x.r;
            s.mainL = mainBus ? x.mainL : nullptr;
            s.mainR = mainBus ? x.mainR : nullptr;
            s.sendL = send ? x.sendL : nullptr;
            s.sendR = send ? x.sendR : nullptr;
            s.sendPostFader = post;
            s.mute = mute ? x.mute : nullptr;
            s.gains = x.gains;
            s.rampGains = ramp;
            s.sumSquares = full;
            return s;
        };
        if (tap && send)
        {
            // Reference: a freshly cleared private tap. The kernel must overwrite even stale, nonzero samples.
            std::fill_n(a->sendL, kN, -0.0f);
            std::fill_n(a->sendR, kN, -0.0f);
            a->l[0] = b->l[0] = -0.0f;
            a->r[0] = b->r[0] = 0.0f;
        }
        auto ma = refStrip(args(*a), kN);
        if (! full)
            ma.sumL = ma.sumR = 0.0f;
        const auto mb = tap ? k::stripTrack(args(*b), kN) : k::strip(args(*b), kN);
        CHECK(same(a->l, b->l));
        CHECK(same(a->r, b->r));
        CHECK(same(a->mainL, b->mainL));
        CHECK(same(a->mainR, b->mainR));
        CHECK(same(a->sendL, b->sendL));
        CHECK(same(a->sendR, b->sendR));
        checkMeter(ma, mb);
    }
}

TEST_CASE("mix.kernels: unity sum, ramp fill (both paths) and meters match the reference", "[mixer][kernels]")
{
    mixertest::Noise noise;
    auto a = std::make_unique<Buffers>(), b = std::make_unique<Buffers>();
    fill(*a, noise);
    *b = *a;
    for (int i = 0; i < kN; ++i)
    {
        a->mainL[i] += a->l[i];
        a->mainR[i] += a->r[i];
    }
    checkMeter(refMeter(a->l, a->r, kN), k::unity(b->l, b->r, b->mainL, b->mainR, kN));
    CHECK(same(a->mainL, b->mainL));
    CHECK(same(a->mainR, b->mainR));
    checkMeter(refMeter(a->l, a->r, kN), k::meter(a->l, a->r, kN));

    // Ramp lanes: idle, ramping through the block, starting mid-block, ending mid-block (the general path).
    k::Ramp4 s {};
    const std::array<std::array<int, 2>, 4> spans {{{0, 0}, {0, 65}, {20, 65}, {5, 37}}};
    for (int lane = 0; lane < k::kLanes; ++lane)
    {
        s.cur[lane] = 1.0f - 0.1f * static_cast<float>(lane);
        s.target[lane] = 0.3f;
        s.step[lane] = (s.target[lane] - s.cur[lane]) * engine::mix::GainRamp::kInv;
        s.start[lane] = spans[static_cast<std::size_t>(lane)][0];
        s.end[lane] = spans[static_cast<std::size_t>(lane)][1];
    }
    s.step[0] = 0.0f;
    s.target[0] = s.cur[0];
    alignas(16) float outA[k::kLanes * kN], outB[k::kLanes * kN], accA[4], accB[4];
    refRampFill(s, outA, accA, kN);
    k::rampFill(s, outB, accB, kN);
    CHECK(same(outA, outB, k::kLanes * kN));
    CHECK(same(accA, accB, 4));
    // the fast path (every lane idle or ramping through the whole block) gives the reference's values
    k::Ramp4 w = s;
    w.start[1] = w.start[2] = w.start[3] = 0;
    w.end[1] = w.end[2] = w.end[3] = kN + 1;
    refRampFill(w, outA, accA, kN);
    k::rampFill(w, outB, accB, kN);
    CHECK(same(outA, outB, k::kLanes * kN));
    CHECK(same(accA, accB, 4));
    alignas(16) float silent[k::kLanes];
    k::rampAdvance(w, silent, kN);
    CHECK(same(accB, silent, k::kLanes));
    // lane 3 ends at frame 37: from there it is exactly the target; lane 2 holds until frame 20, then steps
    refRampFill(s, outA, accA, kN);
    CHECK(outA[3 * kN + 36] != 0.3f);
    CHECK(outA[3 * kN + 37] == 0.3f);
    CHECK(outA[2 * kN + 20] == s.cur[2]);
    CHECK(outA[2 * kN + 21] == s.cur[2] + s.step[2]);
}

TEST_CASE("mix.kernels: every ramp boundary preserves the output and next accumulator", "[mixer][kernels]")
{
    for (int n : {1, 3, 4, 16, 37, kN})
        for (int start = 0; start <= n; ++start)
            for (int end = start; end <= n + 1; ++end)
            {
                CAPTURE(n, start, end);
                const k::Ramp4 s {{0.73f, 0.5f, 0.0f, 1.0f},
                                  {-0.006f, 0.003f, 0.0f, -0.007f},
                                  {0.13f, 0.8f, 0.0f, 0.3f},
                                  {start, 0, 0, n},
                                  {end, n + 1, 0, n + 1}};
                alignas(16) float ref[k::kLanes * kN] {}, out[k::kLanes * kN] {};
                alignas(16) float refAcc[k::kLanes], acc[k::kLanes];
                refRampFill(s, ref, refAcc, n);
                k::rampFill(s, out, acc, n);
                REQUIRE(same(ref, out, k::kLanes * kN));
                REQUIRE(same(refAcc, acc, k::kLanes));
                alignas(16) float silent[k::kLanes];
                k::rampAdvance(s, silent, n);
                REQUIRE(same(acc, silent, k::kLanes));
            }
}

TEST_CASE("sample guard preserves finite bit patterns and clears either sign of infinity and NaN in every lane", "[mixer]")
{
    const std::uint32_t finite[] = {0, 0x80000000u, 1, 0x807fffffu, 0x7f7fffffu, 0xff7fffffu};
    const std::uint32_t invalid[] = {0x7f800000u, 0xff800000u, 0x7f800001u, 0xffc00001u};
    std::array<float, kN> left, right;
    for (std::size_t i = 0; i < left.size(); ++i)
    {
        left[i] = std::bit_cast<float>(finite[i % std::size(finite)]);
        right[i] = std::bit_cast<float>(finite[(i + 1) % std::size(finite)]);
    }
    const auto cleanL = left, cleanR = right;
    CHECK(k::clearNonFinite(left.data(), right.data()) == 0);
    for (std::size_t i = 0; i < left.size(); ++i)
    {
        left[i] = std::bit_cast<float>(invalid[i % std::size(invalid)]);
        right[left.size() - 1 - i] = std::bit_cast<float>(invalid[(i + 1) % std::size(invalid)]);
        REQUIRE(k::clearNonFinite(left.data(), right.data()) == 2);
        REQUIRE(std::bit_cast<std::uint32_t>(left[i]) == 0u);
        REQUIRE(std::bit_cast<std::uint32_t>(right[left.size() - 1 - i]) == 0u);
        left[i] = cleanL[i];
        right[left.size() - 1 - i] = cleanR[left.size() - 1 - i];
        REQUIRE(same(left.data(), cleanL.data()));
        REQUIRE(same(right.data(), cleanR.data()));
    }
}

TEST_CASE("sample guard reports the repaired peaks and clears the previous meter", "[mixer][kernels]")
{
    std::array<float, kN> left {}, right {};
    left[0] = -0.75f;
    right[kN - 1] = 0.25f;
    k::StereoMeter peaks {1.0f, 1.0f, 1.0f, 1.0f};
    for (unsigned invalid : {0u, 2u})
    {
        if (invalid != 0)
        {
            left[kN - 1] = std::bit_cast<float>(0xff800000u);
            right[0] = std::bit_cast<float>(0x7fc00001u);
            peaks = {};
        }
        CHECK(k::clearNonFinite(left.data(), right.data(), &peaks) == invalid);
        CHECK(peaks.peakL == 0.75f);
        CHECK(peaks.peakR == 0.25f);
        CHECK(peaks.sumL == 0.0f);
        CHECK(peaks.sumR == 0.0f);
        CHECK(left[kN - 1] == 0.0f);
        CHECK(right[0] == 0.0f);
    }
}
