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
