#include "base/os/Fpu.h"
#include "base/simd/F32x2.h"
#include "base/simd/F32x4.h"
#include "base/simd/StereoPair.h"
#include "base/simd/Stream.h"
#include "base/simd/U16x4.h"
#include "base/simd/U16x8.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <random>

using namespace base::simd;

namespace
{
// The scalar reference, computed one rounded operation at a time.
float refMulAdd(float a, float b, float c)
{
    volatile float p = a * b;
    return p + c;
}
} // namespace

TEST_CASE("F32x4: matches the scalar reference bit for bit (no fused multiply-add)")
{
    INFO("backend " << backendName());
    std::mt19937 rng(42);
    std::uniform_real_distribution<float> d(-4.0f, 4.0f);
    for (int round = 0; round < 10'000; ++round)
    {
        float a[4], b[4], c[4], out[4];
        for (int i = 0; i < 4; ++i)
        {
            a[i] = d(rng);
            b[i] = d(rng);
            c[i] = d(rng);
        }
        mulAdd(F32x4::load(a), F32x4::load(b), F32x4::load(c)).store(out);
        for (int i = 0; i < 4; ++i)
            REQUIRE(std::bit_cast<std::uint32_t>(out[i]) == std::bit_cast<std::uint32_t>(refMulAdd(a[i], b[i], c[i])));
        (F32x4::load(a) - F32x4::load(b)).store(out);
        for (int i = 0; i < 4; ++i)
            REQUIRE(out[i] == a[i] - b[i]);
        min(F32x4::load(a), F32x4::load(b)).store(out);
        for (int i = 0; i < 4; ++i)
            REQUIRE(out[i] == (a[i] < b[i] ? a[i] : b[i]));
    }
}

TEST_CASE("F32x4: horizontal sum has a fixed order")
{
    const float v[4] = {1e8f, 1.0f, -1e8f, 1.0f};
    REQUIRE(horizontalSum(F32x4::load(v)) == (1e8f + 1.0f) + (-1e8f + 1.0f));
}

TEST_CASE("F32x4: storeSum stores horizontalSum's bits")
{
    // Lanes whose sum depends on the order, signed zeros (+0 + −0 = +0, −0 + −0 = −0) and random magnitudes.
    const float cases[][4] = {{1e8f, 1.0f, -1e8f, 1.0f}, {1.0f, 1e8f, 1.0f, -1e8f}, {-0.0f, -0.0f, -0.0f, -0.0f},
                              {-0.0f, 0.0f, -0.0f, -0.0f}, {0.1f, 0.2f, 0.3f, -0.6f}};
    int bad = 0;
    const auto check = [&bad](const float* v) {
        float got = 1.0f;
        storeSum(&got, F32x4::load(v));
        bad += std::bit_cast<std::uint32_t>(got) != std::bit_cast<std::uint32_t>(horizontalSum(F32x4::load(v)));
    };
    for (const auto& c : cases)
        check(c);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (int i = 0; i < 10000; ++i)
    {
        float v[4];
        for (float& x : v)
            x = std::ldexp(u(rng), static_cast<int>(rng() % 41) - 20);
        check(v);
    }
    CHECK(bad == 0);
}

TEST_CASE("F32x4: with flush-to-zero set, storeSum stores horizontalSum's bits for denormals and writes one float")
{
    // ARMv7 NEON (storeSum) always flushes denormals; VFP (horizontalSum's scalar adds) only with FPSCR.FZ set, as on
    // every DSP thread. Denormal lanes, and normal lanes whose sum is denormal; the float after dst stays untouched.
    const base::os::ScopedDenormalsOff ftz;
    const float tiny = std::ldexp(1.0f, -140), small = std::ldexp(1.0f, -125);
    const float cases[][4] = {{tiny, tiny, tiny, tiny},         {-tiny, 0.0f, tiny, 1.0f},
                              {small, -0.75f * small, 0.0f, 0.0f}, {1e-38f, -0.99e-38f, 0.0f, 0.0f},
                              {-tiny, -tiny, -0.0f, -0.0f},     {small, small * 0.5f, -small, tiny}};
    int bad = 0;
    for (const auto& c : cases)
    {
        // Read at run time: the compiler would fold constant lanes in the default mode, without flushing.
        float v[4];
        const volatile float* cv = c;
        for (int i = 0; i < 4; ++i)
            v[i] = cv[i];
        float dst[2] = {1.0f, 7.0f};
        storeSum(dst, F32x4::load(v));
        bad += std::bit_cast<std::uint32_t>(dst[0]) != std::bit_cast<std::uint32_t>(horizontalSum(F32x4::load(v)));
        bad += std::bit_cast<std::uint32_t>(dst[1]) != std::bit_cast<std::uint32_t>(7.0f);
    }
    CHECK(bad == 0);
}

TEST_CASE("F32x4: clamp and splat")
{
    const float v[4] = {-2.0f, -0.5f, 0.5f, 2.0f};
    const auto r = clamp(F32x4::load(v), F32x4::splat(-1.0f), F32x4::splat(1.0f));
    REQUIRE(r.lane(0) == -1.0f);
    REQUIRE(r.lane(1) == -0.5f);
    REQUIRE(r.lane(3) == 1.0f);
}

TEST_CASE("F32x4: abs, horizontal max and the 4x4 transpose")
{
    const float v[4] = {-2.0f, 0.5f, -0.0f, 3.0f};
    const auto a = abs(F32x4::load(v));
    REQUIRE(a.lane(0) == 2.0f);
    REQUIRE(a.lane(2) == 0.0f);
    REQUIRE(std::signbit(a.lane(2)) == false);
    REQUIRE(horizontalMax(F32x4::load(v)) == 3.0f);
    float m[16];
    for (int i = 0; i < 16; ++i)
        m[i] = static_cast<float>(i);
    auto r0 = F32x4::load(m), r1 = F32x4::load(m + 4), r2 = F32x4::load(m + 8), r3 = F32x4::load(m + 12);
    transpose4(r0, r1, r2, r3);
    const F32x4 rows[4] = {r0, r1, r2, r3};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            REQUIRE(rows[i].lane(j) == m[4 * j + i]);
}

TEST_CASE("F32x4: a product added in two roundings, the size of a difference, and four vectors' lane sums")
{
    std::mt19937 rng(71);
    std::uniform_real_distribution<float> d(-3.0f, 3.0f);
    for (int k = 0; k < 2000; ++k)
    {
        float v[4][4];
        for (auto& row : v)
            for (float& x : row)
                x = d(rng);
        const auto a = F32x4::load(v[0]), b = F32x4::load(v[1]), c = F32x4::load(v[2]), e = F32x4::load(v[3]);
        const auto product = addProduct(a, b, c), apart = absDiff(a, b), sums = laneSums(a, b, c, e);
        for (int i = 0; i < 4; ++i)
        {
            const volatile float rounded = v[1][i] * v[2][i]; // on its own first
            REQUIRE(product.lane(i) == v[0][i] + rounded);
            REQUIRE(apart.lane(i) == std::fabs(v[0][i] - v[1][i]));
            const volatile float low = v[i][0] + v[i][1], high = v[i][2] + v[i][3];
            REQUIRE(sums.lane(i) == low + high);
        }
    }
    REQUIRE_FALSE(std::signbit(absDiff(F32x4::splat(1.5f), F32x4::splat(1.5f)).lane(0)));
}

TEST_CASE("F32x4: four stereo frames use successive coefficients in time order")
{
    float l[] = {1, 2, 3, 4}, r[] = {4, 3, 2, 1};
    const auto weights = F32x4::set(1, 2, 3, 4);
    auto sum = F32x2::set(0, 0);
    processStereoFour(l, r, [&]<int J>(F32x2 in) noexcept {
        sum = plusLane<J>(sum, in, weights);
        return sum;
    });
    const float left[] = {1, 5, 14, 30}, right[] = {4, 10, 16, 20};
    for (int i = 0; i < 4; ++i)
    {
        CHECK(l[i] == left[i]);
        CHECK(r[i] == right[i]);
    }
}

TEST_CASE("F32x4: pairs in and out of memory; F32x2: a product with one lane")
{
    const float p[10] = {1.0f, -2.0f, 3.5f, -0.0f, 5.0f, 6.0f, -7.25f, 8.0f, 99.0f, 98.0f};
    F32x4 even, odd;
    loadPairs(p, even, odd);
    float q[10] {};
    q[8] = 42.0f;
    storePairs(q, even, odd);
    for (int i = 0; i < 4; ++i)
    {
        CHECK(even.lane(i) == p[2 * i]);
        CHECK(odd.lane(i) == p[2 * i + 1]);
    }
    CHECK(std::equal(p, p + 8, q));
    CHECK(q[8] == 42.0f);
    CHECK(q[9] == 0.0f);

    const auto a = F32x2::set(1.1f, -2.3f);
    const auto b = F32x4::set(0.7f, 1.9f, -3.3f, 0.01f);
    const F32x2 products[4] = {mulLane<0>(a, b), mulLane<1>(a, b), mulLane<2>(a, b), mulLane<3>(a, b)};
    const auto sum = F32x2::set(-0.77f, 4.37f);
    const F32x2 added[4] = {plusLane<0>(sum, a, b), plusLane<1>(sum, a, b),
                            plusLane<2>(sum, a, b), plusLane<3>(sum, a, b)};
    for (int i = 0; i < 4; ++i)
    {
        CHECK(products[i].lo() == 1.1f * b.lane(i));
        CHECK(products[i].hi() == -2.3f * b.lane(i));
        CHECK(added[i].lo() == refMulAdd(a.lo(), b.lane(i), sum.lo()));
        CHECK(added[i].hi() == refMulAdd(a.hi(), b.lane(i), sum.hi()));
    }
}

TEST_CASE("F32x4: comparisons, select, integer lanes, truncation and gather match scalar code")
{
    INFO("backend " << backendName());
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> d(-300.0f, 300.0f);
    float table[600];
    for (int i = 0; i < 600; ++i)
        table[i] = static_cast<float>(i) * 0.5f - 7.0f;
    for (int round = 0; round < 10'000; ++round)
    {
        float a[4], b[4], out[4];
        for (int i = 0; i < 4; ++i)
        {
            a[i] = d(rng);
            b[i] = round % 7 == 0 ? a[i] : d(rng); // equal lanes too
        }
        const auto va = F32x4::load(a), vb = F32x4::load(b);
        select(lessThan(va, vb), va, vb).store(out);
        for (int i = 0; i < 4; ++i)
            REQUIRE(out[i] == (a[i] < b[i] ? a[i] : b[i]));
        select(lessEqual(va, vb), va, vb).store(out);
        for (int i = 0; i < 4; ++i)
            REQUIRE(out[i] == (a[i] <= b[i] ? a[i] : b[i]));
        select(greaterThan(va, vb), va, vb).store(out);
        for (int i = 0; i < 4; ++i)
            REQUIRE(out[i] == (a[i] > b[i] ? a[i] : b[i]));
        select(greaterEqual(va, vb) | lessThan(va, F32x4::zero()), va, vb).store(out);
        for (int i = 0; i < 4; ++i)
            REQUIRE(out[i] == (a[i] >= b[i] || a[i] < 0.0f ? a[i] : b[i]));
        REQUIRE(any(lessThan(va, vb)) == (a[0] < b[0] || a[1] < b[1] || a[2] < b[2] || a[3] < b[3]));
        (va * 0.37f).store(out);
        for (int i = 0; i < 4; ++i)
            REQUIRE(std::bit_cast<std::uint32_t>(out[i]) == std::bit_cast<std::uint32_t>(a[i] * 0.37f));
        int ti[4];
        const auto t = truncToInt(va);
        t.store(ti);
        for (int i = 0; i < 4; ++i)
            REQUIRE(ti[i] == static_cast<int>(a[i]));
        toFloat(t).store(out);
        for (int i = 0; i < 4; ++i)
            REQUIRE(out[i] == static_cast<float>(ti[i]));
        const auto lim = I32x4::splat(100);
        int si[4];
        select(greaterEqual(t, lim), I32x4::splat(0), t + I32x4::splat(1)).store(si);
        for (int i = 0; i < 4; ++i)
            REQUIRE(si[i] == (ti[i] >= 100 ? 0 : ti[i] + 1));
        (t - lim).store(si);
        for (int i = 0; i < 4; ++i)
            REQUIRE(si[i] == ti[i] - 100);
        select(equal(t, t) & lessThan(t, lim), I32x4::splat(-1), t).store(si);
        for (int i = 0; i < 4; ++i)
            REQUIRE(si[i] == (ti[i] < 100 ? -1 : ti[i]));
        const auto idx = truncToInt(abs(va));
        gather(table, idx).store(out);
        for (int i = 0; i < 4; ++i)
            REQUIRE(out[i] == table[static_cast<int>(std::fabs(a[i]))]);
    }
    const auto s = F32x4::set(1.0f, 2.0f, 3.0f, 4.0f);
    REQUIRE((s.lane(0) == 1.0f && s.lane(1) == 2.0f && s.lane(2) == 3.0f && s.lane(3) == 4.0f));
    const auto si = I32x4::set(5, 6, 7, 8);
    REQUIRE((si.lane(0) == 5 && si.lane(3) == 8));
}

TEST_CASE("U16x4, I16x4: the greater of each two over all 16 bits, sums, and none for what is below zero")
{
    INFO("backend " << backendName());
    std::mt19937 rng(11);
    std::uniform_int_distribution<int> light(0, 65535), part(-16000, 16000), scale(-16000, 16000), sign(-1, 1);
    for (int round = 0; round < 10'000; ++round)
    {
        std::uint16_t a[5], b[5], out[6] = {7, 7, 7, 7, 7, 7};
        std::int16_t base[4], more[4];
        for (int i = 0; i < 5; ++i)
        {
            a[i] = static_cast<std::uint16_t>(light(rng));
            b[i] = static_cast<std::uint16_t>(light(rng));
        }
        for (int i = 0; i < 4; ++i)
        {
            base[i] = static_cast<std::int16_t>(part(rng));
            more[i] = static_cast<std::int16_t>(sign(rng));
        }
        max(U16x4::load(a + 1), U16x4::load(b)).store(out + 1); // from any place, and no more than four
        for (int i = 0; i < 4; ++i)
            REQUIRE(out[i + 1] == std::max(a[i + 1], b[i]));
        REQUIRE((out[0] == 7 && out[5] == 7));
        const int x = scale(rng);
        const auto sum = I16x4::load(base) + scaled(I16x4::load(more), x), less = I16x4::load(base) - I16x4::splat(x);
        floored(sum).store(out);
        for (int i = 0; i < 4; ++i)
            REQUIRE(static_cast<int>(out[i]) == std::max(base[i] + more[i] * x, 0));
        floored(min(sum, less)).store(out);
        for (int i = 0; i < 4; ++i)
            REQUIRE(static_cast<int>(out[i]) == std::max(std::min(base[i] + more[i] * x, base[i] - x), 0));
        fourTimesFloored(I16x4::load(base)).store(out);
        for (int i = 0; i < 4; ++i)
            REQUIRE(static_cast<int>(out[i]) == 4 * std::max<int>(base[i], 0));
    }
}

TEST_CASE("I32x4: a difference over all 32 bits goes on from the other end")
{
    std::mt19937 rng(12);
    for (int round = 0; round < 1000; ++round)
    {
        int a[4], b[4], out[4];
        for (int i = 0; i < 4; ++i)
        {
            a[i] = std::bit_cast<int>(static_cast<std::uint32_t>(rng()));
            b[i] = std::bit_cast<int>(static_cast<std::uint32_t>(rng()));
        }
        minusWrapped(I32x4::load(a), I32x4::load(b)).store(out);
        for (int i = 0; i < 4; ++i)
            REQUIRE(std::bit_cast<std::uint32_t>(out[i]) ==
                    std::bit_cast<std::uint32_t>(a[i]) - std::bit_cast<std::uint32_t>(b[i]));
    }
}

TEST_CASE("I16x8, U16x8: sums and products go on from the other end, parts are to the nearest")
{
    INFO("backend " << backendName());
    std::mt19937 rng(13);
    std::uniform_int_distribution<int> any16(-32768, 32767), small(-8191, 8191);
    const auto wrapped = [](int x) { return static_cast<std::int16_t>(static_cast<std::uint16_t>(x)); };
    for (int round = 0; round < 10'000; ++round)
    {
        std::int16_t a[8], b[8], c[8];
        std::uint16_t ua[8], ub[8], out[10];
        for (int i = 0; i < 8; ++i)
        {
            a[i] = static_cast<std::int16_t>(round == 0 ? -32768 : any16(rng));
            b[i] = static_cast<std::int16_t>(round == 0 ? 32767 : any16(rng));
            c[i] = static_cast<std::int16_t>(small(rng));
            ua[i] = static_cast<std::uint16_t>(a[i]);
            ub[i] = static_cast<std::uint16_t>(b[i]);
        }
        const auto va = I16x8::load(a), vb = I16x8::load(b);
        const auto ga = U16x8::load(ua), gb = U16x8::load(ub);
        const auto is = [&](U16x8 found, auto wanted) {
            std::fill_n(out, 10, std::uint16_t {7});
            found.store(out + 1);
            REQUIRE((out[0] == 7 && out[9] == 7));
            for (int i = 0; i < 8; ++i)
                REQUIRE(int {out[i + 1]} == (int {wanted(i)} & 0xFFFF));
        };
        is(unsignedOf(va + vb), [&](int i) { return wrapped(a[i] + b[i]); });
        is(unsignedOf(va - vb), [&](int i) { return wrapped(a[i] - b[i]); });
        is(unsignedOf(va * vb), [&](int i) { return wrapped(a[i] * b[i]); });
        is(unsignedOf(partOf(va, vb)), [&](int i) { return (a[i] * b[i] + 0x4000) >> 15; });
        is(unsignedOf(min(va, vb)), [&](int i) { return std::min(a[i], b[i]); });
        is(sizeOf(va), [&](int i) { return std::abs(int {a[i]}); });
        is(floored(va), [&](int i) { return std::max(int {a[i]}, 0); });
        is(eightTimesFloored(I16x8::load(c)), [&](int i) { return 8 * std::max(int {c[i]}, 0); });
        is(unsignedOf(splatLane<3>(I16x4::load(a)) + I16x8::splat(b[2])), [&](int) { return wrapped(a[3] + b[2]); });
        is(unsignedOf(plusLane<1>(va, vb, I16x4::load(c))), [&](int i) { return wrapped(a[i] + b[i] * c[1]); });
        is(ga + U16x8::splat(ub[5]), [&](int i) { return (ua[i] + ub[5]) & 0xFFFF; });
        is(max(ga, gb), [&](int i) { return std::max(ua[i], ub[i]); });
        is(lessOf(ga, gb), [&](int i) { return std::max(ua[i] - ub[i], 0); });
        is(highOf(ga, gb), [&](int i) { return static_cast<int>(unsigned {ua[i]} * ub[i] >> 16); });
        is(ga & gb, [&](int i) { return ua[i] & ub[i]; });
        is(shiftedUp<4>(ga), [&](int i) { return ua[i] << 4 & 0xFFFF; });
        is(shiftedDown<1>(ga), [&](int i) { return ua[i] >> 1; });
        is(unsignedOf(signedOf(ga)), [&](int i) { return ua[i]; });
        std::uint16_t two[12];
        std::fill_n(two, 12, std::uint16_t {9});
        U16x8::load(ua + 1, ub + 4).store(two + 7, two + 1);
        for (int i = 0; i < 4; ++i)
            REQUIRE((two[7 + i] == ua[1 + i] && two[1 + i] == ub[4 + i]));
        REQUIRE((two[0] == 9 && two[5] == 9 && two[6] == 9 && two[11] == 9));
    }
}

TEST_CASE("F32x4, I32x4: what a curve's points are worked out with")
{
    INFO("backend " << backendName());
    std::mt19937 rng(14);
    std::uniform_real_distribution<float> place(-500.0f, 500.0f), size(0.001f, 60.0f);
    std::uniform_int_distribution<int> whole(-32768, 32767), bits(-2147483647, 2147483647);
    for (int round = 0; round < 10'000; ++round)
    {
        float a[4], b[4], c[4], d[4], big[4], out[16];
        int m[4], n[4], w[4], whats[4];
        for (int i = 0; i < 4; ++i)
        {
            a[i] = place(rng);
            b[i] = place(rng);
            c[i] = place(rng);
            d[i] = place(rng);
            big[i] = std::exp2(size(rng) - 30.0f);
            m[i] = whole(rng);
            n[i] = whole(rng);
            w[i] = bits(rng);
        }
        const auto va = F32x4::load(a), vb = F32x4::load(b), vc = F32x4::load(c), vd = F32x4::load(d);
        inverse(F32x4::load(big)).store(out);
        oneOverRoot(F32x4::load(big)).store(out + 4);
        for (int i = 0; i < 4; ++i)
        {
            REQUIRE(std::abs(out[i] * big[i] - 1.0f) < 5e-5f);
            REQUIRE(std::abs(out[4 + i] * std::sqrt(big[i]) - 1.0f) < 5e-5f);
        }
        const auto lane = [&]<int N>(std::integral_constant<int, N>) {
            splatLane<N>(va).store(out);
            plusLane<N>(va, vb, vc).store(out + 4);
            for (int i = 0; i < 4; ++i)
                REQUIRE((out[i] == a[N] && out[4 + i] == a[i] + b[i] * c[N]));
        };
        lane(std::integral_constant<int, 0> {});
        lane(std::integral_constant<int, 1> {});
        lane(std::integral_constant<int, 2> {});
        lane(std::integral_constant<int, 3> {});
        storeInTurn(out, va, vb, vc, vd);
        for (int i = 0; i < 4; ++i)
            REQUIRE((out[4 * i] == a[i] && out[4 * i + 1] == b[i] && out[4 * i + 2] == c[i] && out[4 * i + 3] == d[i]));
        storeInTurn(out, vd, vc);
        for (int i = 0; i < 4; ++i)
            REQUIRE((out[2 * i] == d[i] && out[2 * i + 1] == c[i]));
        REQUIRE((out[8] == a[2] && out[15] == d[3])); // eight floats and no more
        withSign(va, vb).store(out);
        withSign(lessThan(va, vc), vb).store(whats);
        for (int i = 0; i < 4; ++i)
        {
            REQUIRE(out[i] == std::copysign(a[i], b[i]));
            REQUIRE(static_cast<std::uint32_t>(whats[i]) ==
                    ((a[i] < c[i] ? 0x7FFFFFFFu : 0u) | (b[i] < 0.0f ? 0x80000000u : 0u)));
        }
        const auto vm = I32x4::load(m), vn = I32x4::load(n), vw = I32x4::load(w);
        const auto is = [&](I32x4 found, auto wanted) {
            found.store(whats);
            for (int i = 0; i < 4; ++i)
                REQUIRE(whats[i] == wanted(i));
        };
        is(vw ^ vm, [&](int i) { return w[i] ^ m[i]; });
        is(before(vm, vn), [&](int i) { return i == 0 ? m[3] : n[i - 1]; });
        is(max(vm, vn), [&](int i) { return std::max(m[i], n[i]); });
        is(min(vm, vn), [&](int i) { return std::min(m[i], n[i]); });
        is(timesSmall(vm, vn), [&](int i) { return m[i] * n[i]; });
        is(shiftedDown<3>(vm), [&](int i) { return m[i] >> 3; });
        is(shiftedUp<1>(vw), [&](int i) { return std::bit_cast<int>(std::bit_cast<std::uint32_t>(w[i]) << 1); });
        is(truncToFixed<11>(va), [&](int i) { return static_cast<int>(a[i] * 2048.0f); });
        int turns[16];
        std::int16_t low[18];
        std::fill_n(low, 18, std::int16_t {3});
        storeInTurn(turns, vm, vn, vw, vw ^ vm);
        storeLowInTurn(low + 1, vw, vm, vw ^ vn, vn);
        for (int i = 0; i < 4; ++i)
        {
            const auto k = static_cast<std::size_t>(4 * i);
            REQUIRE((turns[k] == m[i] && turns[k + 1] == n[i] && turns[k + 2] == w[i] && turns[k + 3] == (w[i] ^ m[i])));
            REQUIRE((low[k + 1] == static_cast<std::int16_t>(w[i]) && low[k + 2] == m[i]));
            REQUIRE((low[k + 3] == static_cast<std::int16_t>(w[i] ^ n[i]) && low[k + 4] == n[i]));
        }
        REQUIRE((low[0] == 3 && low[17] == 3));
        for (int i = 0; i < 4; ++i)
        {
            int one[4] = {0, 0, 0, 0};
            REQUIRE_FALSE(anyBits(I32x4::load(one)));
            one[i] = round % 2 == 0 ? 1 << round % 31 : -2147483647 - 1;
            REQUIRE(anyBits(I32x4::load(one)));
        }
    }
}

TEST_CASE("Stream: eight floats in and out leave each pointer behind them and touch nothing else")
{
    float from[32], to[32];
    for (int i = 0; i < 32; ++i)
        from[i] = static_cast<float>(i + 1);
    for (int at = 0; at < 8; ++at) // whatever the alignment
        for (int out = 0; out < 8; ++out)
        {
            std::fill(std::begin(to), std::end(to), -1.0f);
            const float* p = from + at;
            float* q = to + out;
            for (int k = 0; k < 2; ++k)
            {
                const auto x = loadNext(p);
                REQUIRE(p == from + at + 8 * (k + 1));
                if (k == 0)
                    storeNext(q, x);
                else
                {
                    storeNext(q, x.lo());
                    REQUIRE(q == to + out + 12);
                    storeNext(q, x.hi() + F32x4::splat(100.0f));
                }
                REQUIRE(q == to + out + 8 * (k + 1));
            }
            for (int i = 0; i < 32; ++i)
            {
                const int j = i - out;
                const bool written = j >= 0 && j < 16;
                REQUIRE(to[i] == (written ? from[at + j] + (j >= 12 ? 100.0f : 0.0f) : -1.0f));
            }
        }
}
