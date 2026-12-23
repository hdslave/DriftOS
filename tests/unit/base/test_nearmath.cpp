// base/NearMath.h: each helper against the library function it stands for, bit for bit, for halves, zeros, range
// edges, random and extreme values; and the memo against calling the function every time.
#include "base/NearMath.h"

#include <catch_amalgamated.hpp>

#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>

namespace
{
template <typename T> bool sameBits(T a, T b)
{
    if constexpr (sizeof(T) == 4)
        return std::bit_cast<std::uint32_t>(a) == std::bit_cast<std::uint32_t>(b);
    else
        return std::bit_cast<std::uint64_t>(a) == std::bit_cast<std::uint64_t>(b);
}
} // namespace

TEST_CASE("nearmath: lroundExact is std::lround for every float it is given", "[base][nearmath]")
{
    // Every knob value and every half and near-half around them.
    int checked = 0;
    for (int i = -3000; i <= 3000; ++i)
        for (const float off : {0.0f, 0.25f, 0.5f, 0.75f, -0.25f, -0.5f, -0.75f})
        {
            const float v = static_cast<float>(i) + off;
            for (const float x : {v, std::nextafter(v, 1e9f), std::nextafter(v, -1e9f)})
            {
                REQUIRE(base::lroundExact(x) == std::lround(x));
                ++checked;
            }
        }
    CHECK(checked > 100000);
    for (const float x : {0.0f, -0.0f, 0.5f, -0.5f, 0.49999997f, -0.49999997f, 1.5f, 2.5f, -1.5f, -2.5f, 8388607.5f,
                          -8388607.5f, 8388607.0f, 8388608.0f, -8388608.0f, 8388609.0f, 16777216.0f, 1.0e9f, -1.0e9f,
                          std::numeric_limits<float>::min(), std::numeric_limits<float>::denorm_min()})
        CHECK(base::lroundExact(x) == std::lround(x));
    std::mt19937 rng(5);
    for (int i = 0; i < 2000000; ++i)
    {
        // any bit pattern of a finite float that fits a long
        const auto x = std::bit_cast<float>(static_cast<std::uint32_t>(rng()));
        if (! std::isfinite(x) || std::fabs(x) > 2.0e9f)
            continue;
        REQUIRE(base::lroundExact(x) == std::lround(x));
    }
}

TEST_CASE("nearmath: lroundExact is std::lround for every double it is given", "[base][nearmath]")
{
    constexpr double most = 1e300;
    for (int i = -3000; i <= 3000; ++i)
        for (const double off : {0.0, 0.25, 0.5, 0.75, -0.25, -0.5, -0.75})
        {
            const double v = static_cast<double>(i) + off;
            for (const double x : {v, std::nextafter(v, most), std::nextafter(v, -most)})
                REQUIRE(base::lroundExact(x) == std::lround(x));
        }
    // Both sides of the range's ends, and the values std::lround gives a 32-bit long up to there.
    for (const double end : {1073741824.0, 2147483000.0, 4194303.5, 1.0, 0.5, 0.0})
        for (const double x : {end, -end, std::nextafter(end, most), std::nextafter(end, -most),
                               -std::nextafter(end, most), -std::nextafter(end, -most)})
            CHECK(base::lroundExact(x) == std::lround(x));
    std::mt19937_64 rng(7);
    std::uniform_real_distribution<double> unit(-1.0, 1.0);
    for (int i = 0; i < 1000000; ++i)
    {
        const double x = std::ldexp(unit(rng), static_cast<int>(rng() % 60) - 28);
        REQUIRE(base::lroundExact(x) == std::lround(x));
    }
}

TEST_CASE("nearmath: fmodNear is std::fmod, bit for bit", "[base][nearmath]")
{
    std::mt19937_64 rng(6);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    int near = 0, far = 0;
    for (int i = 0; i < 1500000; ++i)
    {
        const double y = i % 7 == 0 ? std::ldexp(1.0 + unit(rng), static_cast<int>(rng() % 40) - 20)
                                    : 1.0 + 4000.0 * unit(rng);
        // within the range, one range past it on either side, right at the edges, and far outside
        double x = 0.0;
        switch (i % 6)
        {
            case 0: x = y * unit(rng); break;
            case 1: x = y * (1.0 + unit(rng)); break;
            case 2: x = -y * 2.0 * unit(rng); break;
            case 3:
                x = std::nextafter(y * static_cast<double>(static_cast<int>(rng() % 5) - 2), i % 2 ? 1e300 : -1e300);
                break;
            case 4: x = y * static_cast<double>(static_cast<int>(rng() % 7) - 3); break;
            default: x = y * 1.0e6 * (unit(rng) - 0.5); break;
        }
        REQUIRE(sameBits(base::fmodNear(x, y), std::fmod(x, y)));
        const float xf = static_cast<float>(x), yf = static_cast<float>(y);
        REQUIRE(sameBits(base::fmodNear(xf, yf), std::fmod(xf, yf)));
        ++(std::fabs(x) < 2.0 * y ? near : far);
    }
    CHECK(near > 500000);
    CHECK(far > 100000);
    for (const double y : {1.0, 3.0, 128.0, 44100.0})
        for (const double x : {0.0, -0.0, y, -y, 2.0 * y, -2.0 * y, 0.5 * y, 1.5 * y, -1.5 * y})
        {
            CHECK(sameBits(base::fmodNear(x, y), std::fmod(x, y))); // the sign of a zero too
            CHECK(sameBits(base::fmodNear(static_cast<float>(x), static_cast<float>(y)),
                           std::fmod(static_cast<float>(x), static_cast<float>(y))));
        }
    // What the library refuses or passes through, the helper leaves to it.
    const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
    CHECK(std::isnan(base::fmodNear(nan, 2.0)));
    CHECK(std::isnan(base::fmodNear(1.0, nan)));
    CHECK(std::isnan(base::fmodNear(inf, 2.0)));
    CHECK(std::isnan(base::fmodNear(1.0, 0.0)));
    CHECK(sameBits(base::fmodNear(1.5, inf), std::fmod(1.5, inf)));
    CHECK(sameBits(base::fmodNear(5.0, -3.0), std::fmod(5.0, -3.0)));
}

TEST_CASE("nearmath: Memo gives the function's value for every key and calls it once per change", "[base][nearmath]")
{
    std::mt19937 rng(7);
    base::Memo<int, float> memo;
    int calls = 0, changes = 0, last = 1 << 30;
    const auto f = [&calls](int k) noexcept
    {
        ++calls;
        return std::exp2(static_cast<float>(k) / 12.0f);
    };
    for (int i = 0; i < 200000; ++i)
    {
        const int key = i % 50 < 40 ? last : static_cast<int>(rng() % 9) - 4; // mostly the same key, sometimes another
        const int use = key == 1 << 30 ? 0 : key;
        changes += use != last ? 1 : 0;
        last = use;
        REQUIRE(sameBits(memo.get(use, f), std::exp2(static_cast<float>(use) / 12.0f)));
    }
    CHECK(calls == changes); // once per change, the first key included
    CHECK(changes > 1000);
    CHECK(changes < 100000);
    // A key that is not equal to itself is computed every time and never kept.
    base::Memo<float, float> odd;
    int runs = 0;
    const auto g = [&runs](float k) noexcept
    {
        ++runs;
        return k;
    };
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(std::isnan(odd.get(nan, g)));
    CHECK(std::isnan(odd.get(nan, g)));
    CHECK(runs == 2);
    CHECK(odd.get(2.0f, g) == 2.0f);
    CHECK(odd.get(2.0f, g) == 2.0f);
    CHECK(runs == 3);
    CHECK(sameBits(odd.get(-0.0f, g), -0.0f));
    CHECK(runs == 4);
}

TEST_CASE("nearmath: floorExact is std::floor, bit for bit", "[base][nearmath]")
{
    int checked = 0;
    for (int i = -2000; i <= 2000; ++i)
        for (const float off : {0.0f, 0.25f, 0.5f, 0.75f, 0.999f})
        {
            const float v = static_cast<float>(i) + off;
            for (const float x : {v, std::nextafter(v, 1e9f), std::nextafter(v, -1e9f)})
            {
                REQUIRE(sameBits(base::floorExact(x), std::floor(x)));
                ++checked;
            }
        }
    CHECK(checked > 50000);
    for (const float x : {0.0f, -0.0f, 0.3f, -0.3f, 1.0f, -1.0f, 8388607.5f, -8388607.5f, 8388608.0f, -8388608.0f,
                          1.0e9f, -1.0e9f, 3.0e38f, std::numeric_limits<float>::denorm_min(),
                          -std::numeric_limits<float>::denorm_min(), std::numeric_limits<float>::infinity()})
        CHECK(sameBits(base::floorExact(x), std::floor(x))); // −0 stays −0; a tiny negative goes to −1
    CHECK(std::isnan(base::floorExact(std::numeric_limits<float>::quiet_NaN())));
    std::mt19937 rng(8);
    for (int i = 0; i < 2000000; ++i)
    {
        const auto x = std::bit_cast<float>(static_cast<std::uint32_t>(rng()));
        if (std::isnan(x))
            continue;
        REQUIRE(sameBits(base::floorExact(x), std::floor(x)));
    }
}

TEST_CASE("nearmath: floorExact and ceilExact are std::floor and std::ceil for doubles, bit for bit", "[base][nearmath]")
{
    const auto same = [](double v)
    {
        volatile double opaque = v; // read at run time: the library's functions, not folded constants
        const double x = opaque;
        return std::bit_cast<std::uint64_t>(base::floorExact(x)) == std::bit_cast<std::uint64_t>(std::floor(x)) &&
               std::bit_cast<std::uint64_t>(base::ceilExact(x)) == std::bit_cast<std::uint64_t>(std::ceil(x));
    };
    constexpr double kWord = 2147483648.0, kInf = std::numeric_limits<double>::infinity();
    // Zeros of both signs, both sides of zero and of every whole number nearby, the 32-bit edges, values with no
    // fraction left, the infinities and a NaN.
    for (const double v : {0.0, -0.0, 0.25, -0.25, 0.5, -0.5, 0.999999, -0.999999, 1.0, -1.0, 1.5, -1.5, 2.0, -2.0,
                           5e-324, -5e-324, 1e-300, -1e-300, kWord - 1.0, kWord - 0.5, kWord, kWord + 0.5,
                           -kWord + 0.5, -kWord, -kWord - 0.5, 4503599627370496.5, -4503599627370495.5, 1e300, -1e300,
                           kInf, -kInf, std::numeric_limits<double>::quiet_NaN()})
        CHECK(same(v));
    for (int whole = -70; whole <= 70; ++whole)
        for (const double part : {0.0, 1e-12, 0.3, 0.5, 0.7, 1.0 - 1e-12})
        {
            REQUIRE(same(whole + part));
            REQUIRE(same(whole - part));
        }
    std::mt19937_64 rng(18);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    long narrow = 0, wide = 0, minusZeros = 0;
    for (int i = 0; i < 2000000; ++i)
    {
        double v = std::ldexp(1.0 + unit(rng), static_cast<int>(rng() % 60) - 20); // 2^−20 … 2^40
        if (i % 6 == 0)
            v = std::floor(v) + (i % 12 == 0 ? 0.0 : 0.5);
        if (i % 2 == 1)
            v = -v;
        REQUIRE(same(v));
        ++(std::fabs(v) < kWord ? narrow : wide);
        minusZeros += v > -1.0 && v < 0.0 ? 1 : 0; // ceil gives −0 here
    }
    CHECK(narrow > 1000000);
    CHECK(wide > 100000);
    CHECK(minusZeros > 100000);
}

TEST_CASE("nearmath: floorToInt64 is the 64-bit cast of std::floor for every size of position", "[base][nearmath]")
{
    const auto same = [](double v)
    {
        volatile double opaque = v; // read at run time: the library's floor and the target's conversion
        const double x = opaque;
        return base::floorToInt64(x) == static_cast<std::int64_t>(std::floor(x));
    };
    constexpr double kHalf = 2147483648.0, kWord = 4294967296.0, kMost = 4611686018427387904.0; // 2^31, 2^32, 2^62
    for (const double v : {0.0, -0.0, 0.25, -0.25, 0.5, -0.5, 1.0, -1.0, 1.5, -1.5, 63.999, -63.999,
                           kHalf - 1.0, kHalf - 0.5, kHalf, kHalf + 0.5, -kHalf + 0.5, -kHalf, -kHalf - 0.5,
                           kWord - 0.5, kWord, kWord + 0.5, -kWord + 0.5, -kWord, -kWord - 0.5,
                           4503599627370495.5, -4503599627370495.5, 9007199254740992.0, -9007199254740992.0,
                           kMost - 1024.0, kMost, kMost + 2048.0, -kMost + 1024.0, -kMost, -kMost - 2048.0,
                           9223372036854774784.0, -9223372036854775808.0})
        CHECK(same(v));
    // Whole multiples of 2^32 and just beside them, both signs: where the two halves meet.
    for (const double k : {1.0, 2.0, 3.0, 1000.0, 65535.0, 1048576.0, 1073741823.0})
        for (const double off : {0.0, 0.25, 0.5, 0.75, 1.0, 1.75, 2147483647.5, 2147483648.0, 4294967295.0, 4294967295.5})
            for (const double sign : {1.0, -1.0})
            {
                REQUIRE(same(sign * (k * kWord + off)));
                REQUIRE(same(sign * (k * kWord - off)));
            }
    std::mt19937_64 rng(14);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    long narrow = 0, wide = 0, beyond = 0, wholes = 0;
    for (int i = 0; i < 3000000; ++i)
    {
        const int e = static_cast<int>(rng() % 70) - 6; // 2^−6 … 2^63
        double v = std::ldexp(1.0 + unit(rng), e);
        if (e >= 63)
            v = std::ldexp(1.0 + unit(rng), 62); // stay inside 64 bits
        if (i % 7 == 0)
            v = std::floor(v) + (i % 14 == 0 ? 0.0 : 0.5); // whole values and halves
        if (i % 2 == 1)
            v = -v;
        REQUIRE(same(v));
        const double size = std::fabs(v);
        ++(size < kHalf ? narrow : (size < kMost ? wide : beyond));
        wholes += v == std::floor(v) ? 1 : 0;
    }
    CHECK(narrow > 1000000);
    CHECK(wide > 1000000);
    CHECK(beyond > 10000);
    CHECK(wholes > 300000);
}

TEST_CASE("nearmath: fmaxExact and fminExact are std::fmax and std::fmin", "[base][nearmath]")
{
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    // A NaN gives way to a number, either way round.
    CHECK(base::fmaxExact(nan, 2.0f) == 2.0f);
    CHECK(base::fmaxExact(2.0f, nan) == 2.0f);
    CHECK(base::fminExact(nan, 2.0f) == 2.0f);
    CHECK(base::fminExact(2.0f, nan) == 2.0f);
    CHECK(std::isnan(base::fmaxExact(nan, nan)));
    CHECK(std::isnan(base::fminExact(nan, nan)));
    const float values[] = {0.0f, -0.0f, 1.0f, -1.0f, 0.5f, -0.5f, 32767.0f, -32768.0f, 1.0e-30f, -1.0e-30f, inf, -inf,
                            std::numeric_limits<float>::denorm_min(), 3.0e38f, -3.0e38f, nan};
    std::mt19937 rng(9);
    int checked = 0;
    const auto check = [&](float a, float b)
    {
        // Two zeros of opposite sign: the standard leaves the result open, hosts differ, and a compiler may swap the
        // library call's arguments (GCC does on the unit's ABI), so there is nothing fixed to compare with.
        if (a == 0.0f && b == 0.0f && std::signbit(a) != std::signbit(b))
            return;
        const float mx = std::fmax(a, b), mn = std::fmin(a, b);
        if (std::isnan(mx)) // both NaN
        {
            REQUIRE(std::isnan(base::fmaxExact(a, b)));
            REQUIRE(std::isnan(base::fminExact(a, b)));
            return;
        }
        REQUIRE(sameBits(base::fmaxExact(a, b), mx));
        REQUIRE(sameBits(base::fminExact(a, b), mn));
        ++checked;
    };
    for (const float a : values)
        for (const float b : values)
            check(a, b);
    // Any bit patterns; a NaN among them as the quiet NaN arithmetic gives (a signalling one, which no computation
    // here produces, is answered differently by different hosts' std::fmax).
    const auto any = [&]()
    {
        const auto x = std::bit_cast<float>(static_cast<std::uint32_t>(rng()));
        return std::isnan(x) ? nan : x;
    };
    for (int i = 0; i < 2000000; ++i)
        check(any(), any());
    CHECK(checked > 1900000);
    // The open pair gives the first argument (what the header says of it).
    CHECK(sameBits(base::fmaxExact(-0.0f, 0.0f), -0.0f));
    CHECK(sameBits(base::fmaxExact(0.0f, -0.0f), 0.0f));
    CHECK(sameBits(base::fminExact(-0.0f, 0.0f), -0.0f));
    CHECK(sameBits(base::fminExact(0.0f, -0.0f), 0.0f));
    // What the call sites pass: two magnitudes, and a value against a bound that is not zero or against +0 when the
    // value is never −0. Either order of the library's arguments gives the same bits there.
    for (int i = 0; i < 500000; ++i)
    {
        const float x = any(), y = any();
        if (std::isnan(x) || std::isnan(y))
            continue;
        const float ax = std::fabs(x), ay = std::fabs(y);
        REQUIRE(sameBits(base::fmaxExact(ax, ay), std::fmax(ax, ay)));
        REQUIRE(sameBits(base::fmaxExact(ax, ay), std::fmax(ay, ax)));
        REQUIRE(sameBits(base::fmaxExact(x, -32768.0f), std::fmax(-32768.0f, x)));
        REQUIRE(sameBits(base::fminExact(x, 32767.0f), std::fmin(32767.0f, x)));
        if (! (x == 0.0f && std::signbit(x)))
            REQUIRE(sameBits(base::fmaxExact(x, 0.0f), std::fmax(0.0f, x)));
    }
}
