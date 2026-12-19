// base/IntMath.h: each helper against the plain expression it stands for, for every input in a small range and for
// random and extreme ones (the audio path relies on them giving exactly the plain value).
#include "base/IntMath.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <random>

TEST_CASE("intmath: modNear is a % n for every a and n", "[base][intmath]")
{
    int checked = 0;
    for (int n = 1; n <= 40; ++n)
        for (int a = -3 * n - 5; a <= 5 * n + 5; ++a)
        {
            REQUIRE(base::modNear(a, n) == a % n);
            REQUIRE(base::modNear(static_cast<std::int64_t>(a), static_cast<std::int64_t>(n)) == a % n);
            ++checked;
        }
    CHECK(checked > 6000);
    std::mt19937_64 rng(1);
    for (int i = 0; i < 200000; ++i)
    {
        const auto n = static_cast<std::int64_t>(rng() >> (3 + rng() % 60)) + 1; // 2n + 1 stays in range
        const auto a = static_cast<std::int64_t>(rng() >> (rng() % 63)) * (i % 5 == 0 ? -1 : 1);
        REQUIRE(base::modNear(a, n) == a % n);
        // right at the edges of the range that takes no division
        for (const std::int64_t e : {std::int64_t {0}, n - 1, n, n + 1, 2 * n - 1, 2 * n, 2 * n + 1, std::int64_t {-1}})
            REQUIRE(base::modNear(e, n) == e % n);
    }
    constexpr int kMost = std::numeric_limits<int>::max();
    CHECK(base::modNear(kMost, kMost) == 0);
    CHECK(base::modNear(kMost, kMost - 1) == 1);
    CHECK(base::modNear(kMost, 1) == 0);
    CHECK(base::modNear(-kMost, 7) == -kMost % 7);
}

namespace
{
int plainSteps(std::int64_t d, std::int64_t boundary, std::int64_t step, int cap)
{
    if (d >= boundary)
        return 0;
    const std::int64_t q = (boundary - d + step - 1) / step;
    return q > cap ? cap : static_cast<int>(q);
}
} // namespace

TEST_CASE("intmath: stepsUntil is the capped quotient for every distance, step and cap", "[base][intmath]")
{
    // Every small case: the distance on both sides of each multiple of the step, caps below, at and above the count.
    int checked = 0;
    for (std::int64_t step = 1; step <= 9; ++step)
        for (std::int64_t distance = -3; distance <= 80; ++distance)
            for (int cap = -2; cap <= 70; ++cap)
            {
                REQUIRE(base::stepsUntil(100, 100 + distance, step, cap) == plainSteps(100, 100 + distance, step, cap));
                ++checked;
            }
    CHECK(checked > 50000);
    // Positions as the voices hold them: Q32.32 frames, steps from a fraction of a frame to many frames, a block's cap.
    std::mt19937_64 rng(2);
    constexpr std::int64_t kOne = std::int64_t {1} << 32;
    int beyond = 0, within = 0;
    for (int i = 0; i < 300000; ++i)
    {
        const auto step = static_cast<std::int64_t>(rng() % (16 * kOne)) + 1;
        const int cap = static_cast<int>(rng() % 65);
        const auto d = static_cast<std::int64_t>(rng() % (std::int64_t {1} << 50));
        // near the place where exactly cap steps reach the boundary, and anywhere
        const std::int64_t near = d + cap * step + static_cast<std::int64_t>(rng() % 7) - 3;
        const std::int64_t far = d + static_cast<std::int64_t>(rng() % (std::int64_t {1} << 46));
        const std::int64_t boundary = i % 3 == 0 ? far : near;
        REQUIRE(base::stepsUntil(d, boundary, step, cap) == plainSteps(d, boundary, step, cap));
        ++(boundary - d > cap * step ? beyond : within);
    }
    CHECK(beyond > 50000); // the boundary past the cap's reach (no division) and within it, both often
    CHECK(within > 50000);
}

TEST_CASE("intmath: scaledIndex is count * index / of for every size of product", "[base][intmath]")
{
    for (std::int64_t of = 1; of <= 130; ++of)
        for (std::int64_t count : {of, of + 1, 2 * of + 3, std::int64_t {1000}, std::int64_t {70000}})
            for (std::int64_t index = 0; index <= of; ++index)
                REQUIRE(base::scaledIndex(count, index, of) == count * index / of);
    std::mt19937_64 rng(3);
    for (int i = 0; i < 300000; ++i)
    {
        const auto of = static_cast<std::int64_t>(rng() % 4096) + 1;
        const auto count = static_cast<std::int64_t>(rng() >> (20 + rng() % 40)) + of; // up to 2^44: past 32 bits too
        const auto index =
            static_cast<std::int64_t>(rng() % static_cast<std::uint64_t>(of + 1)) * (i % 11 == 0 ? -1 : 1);
        REQUIRE(base::scaledIndex(count, index, of) == count * index / of);
    }
    CHECK(base::scaledIndex(0xffffffffLL, 1, 1) == 0xffffffffLL);
    CHECK(base::scaledIndex(0x100000000LL, 1, 3) == 0x100000000LL / 3); // one past a 32-bit product
    CHECK(base::scaledIndex(128, -5, 128) == -5);
}

TEST_CASE("intmath: SteppedRemainder is frame % size through steady steps, wraps, restarts and new sizes",
          "[base][intmath]")
{
    std::mt19937_64 rng(4);
    base::SteppedRemainder place;
    std::int64_t frame = 0, size = 64 * 100, step = 64;
    int steady = 0, wraps = 0, others = 0;
    std::int64_t last = -1;
    for (int i = 0; i < 400000; ++i)
    {
        const auto roll = rng() % 1000;
        if (roll == 0)
            frame = 0; // a restart
        else if (roll == 1)
            frame = static_cast<std::int64_t>(rng() % (std::int64_t {1} << 40)); // a jump, any frame
        else if (roll == 2)
            size = 64 * (1 + static_cast<std::int64_t>(rng() % 9000)); // another ring
        else if (roll == 3)
            size = 1 + static_cast<std::int64_t>(rng() % 500); // a ring that is not whole blocks, or under a block
        else if (roll == 4)
            step = 1 + static_cast<std::int64_t>(rng() % 200);
        else if (roll == 5)
            frame = -static_cast<std::int64_t>(rng() % 5000); // before zero: the plain remainder's sign
        else if (roll == 6)
            step = 64;
        else
            frame += step;
        if (roll >= 2 && roll <= 4 && rng() % 2 == 0)
            frame += step; // another ring or step on the very call the frame moves on by one step
        const std::int64_t got = place.at(frame, size, step);
        REQUIRE(got == frame % size);
        if (roll > 6)
            ++(got < last ? wraps : steady);
        else
            ++others;
        last = got;
    }
    CHECK(steady > 300000);
    CHECK(wraps > 1000); // the ring's end, many times
    CHECK(others > 1000);
    // The ring's last block and its first, exactly.
    base::SteppedRemainder ring;
    for (std::int64_t f = 0; f < 64 * 25; f += 64)
        REQUIRE(ring.at(f, 64 * 10, 64) == f % (64 * 10));
}

TEST_CASE("intmath: stepsWithin is min(cap, 1 + a / b) for every span, step and cap", "[base][intmath]")
{
    const auto plain = [](std::int64_t a, std::int64_t b, std::int64_t cap)
    {
        const std::int64_t q = 1 + a / b;
        return q < cap ? q : cap;
    };
    int capped = 0, divided = 0;
    for (std::int64_t b = 1; b <= 40; ++b)
        for (std::int64_t cap = 1; cap <= 12; ++cap)
            for (std::int64_t a = 0; a <= 14 * b + 2; ++a) // both sides of (cap − 1)·b, and exactly on it
            {
                REQUIRE(base::stepsWithin(a, b, cap) == plain(a, b, cap));
                ++((cap - 1) * b <= a ? capped : divided);
            }
    // A voice's pass: a window's room in 32.32 frames over a rate in 32.32, at most a block's frames.
    std::mt19937_64 rng(15);
    constexpr std::int64_t kOne = std::int64_t {1} << 32;
    for (int k = 0; k < 400000; ++k)
    {
        const std::int64_t room = 1 + static_cast<std::int64_t>(rng() % 600);
        const auto rate = static_cast<std::int64_t>(rng() >> (rng() % 40 + 20)) + 1; // 2^-12 … 2^12 frames a frame
        const std::int64_t cap = 1 + static_cast<std::int64_t>(rng() % 64);
        REQUIRE(base::stepsWithin(room * kOne, rate, cap) == plain(room * kOne, rate, cap));
        ++((cap - 1) * rate <= room * kOne ? capped : divided);
    }
    // Outside the sizes the short cut takes: a negative span, a step or a cap too large for the product.
    for (const std::int64_t a : {std::int64_t {-5}, std::int64_t {0}, std::int64_t {7}, kOne * 1000})
        for (const std::int64_t b : {std::int64_t {1}, std::int64_t {3}, (std::int64_t {1} << 40), (std::int64_t {1} << 40) + 1, std::int64_t {1} << 50})
            for (const std::int64_t cap : {std::int64_t {1}, std::int64_t {2}, std::int64_t {1} << 20, (std::int64_t {1} << 20) + 1, std::int64_t {1} << 40})
                REQUIRE(base::stepsWithin(a, b, cap) == plain(a, b, cap));
    CHECK(capped > 100000);  // the cap, by the multiplication
    CHECK(divided > 100000); // the quotient
}

TEST_CASE("intmath: stepsUntil finds a range's end inside a block by halving, the same quotient", "[base][intmath]")
{
    const auto plain = [](std::int64_t d, std::int64_t boundary, std::int64_t step, int cap)
    {
        if (d >= boundary)
            return 0;
        const std::int64_t q = (boundary - d + step - 1) / step;
        return q > cap ? cap : static_cast<int>(q);
    };
    // A voice's block: 32.32 steps at any rate, the range's end anywhere from this frame to past the block, the
    // exact multiples of the step and their neighbours included; caps to both sides of the halving's limit.
    constexpr std::int64_t kOne = std::int64_t {1} << 32;
    std::mt19937_64 rng(16);
    int inside = 0, atCap = 0, exact = 0;
    for (int k = 0; k < 600000; ++k)
    {
        const auto step = static_cast<std::int64_t>(rng() >> (rng() % 36 + 22)) + 1; // 2^-26 … 2^10 frames a frame
        const int cap = k % 97 == 0 ? 4096 + static_cast<int>(rng() % 3) - 1 : 1 + static_cast<int>(rng() % 64);
        const auto frames = static_cast<std::int64_t>(rng() % static_cast<std::uint64_t>(cap + 3));
        std::int64_t left = frames * step + (k % 3 == 0 ? 0 : static_cast<std::int64_t>(rng() % static_cast<std::uint64_t>(step)));
        if (k % 11 == 0)
            left += k % 22 == 0 ? 1 : -1; // one side of a multiple of the step
        const std::int64_t d = static_cast<std::int64_t>(rng() % (1000 * kOne)), boundary = d + left;
        const int got = base::stepsUntil(d, boundary, step, cap);
        REQUIRE(got == plain(d, boundary, step, cap));
        ++(got == cap ? atCap : inside);
        exact += left > 0 && left % step == 0 ? 1 : 0;
    }
    CHECK(inside > 300000); // the range ends inside the block: the halving
    CHECK(atCap > 10000);
    CHECK(exact > 50000); // on a whole number of steps
    for (int cap = 0; cap <= 70; ++cap) // every small case
        for (std::int64_t step = 1; step <= 9; ++step)
            for (std::int64_t left = -3; left <= 80 * step; ++left)
                REQUIRE(base::stepsUntil(100, 100 + left, step, cap) == plain(100, 100 + left, step, cap));
}

TEST_CASE("intmath: floorDivNear is the floor of a / b, a pass either side and beyond", "[base][intmath]")
{
    const auto plain = [](std::int64_t a, std::int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
    int near = 0, far = 0;
    for (std::int64_t b = 1; b <= 70; ++b)
        for (std::int64_t a = -5 * b - 2; a <= 5 * b + 2; ++a)
        {
            REQUIRE(base::floorDivNear(a, b) == plain(a, b));
            ++((a >= -b && a < 2 * b) ? near : far);
        }
    std::mt19937_64 rng(17);
    for (int k = 0; k < 200000; ++k)
    {
        const auto b = 1 + static_cast<std::int64_t>(rng() >> (30 + rng() % 33));
        const auto a = static_cast<std::int64_t>(rng() >> (rng() % 40 + 1)) * (k % 2 == 0 ? 1 : -1);
        REQUIRE(base::floorDivNear(a, b) == plain(a, b));
    }
    CHECK(near > 5000);
    CHECK(far > 5000);
}

TEST_CASE("intmath: wrapNear is the index wrapped into the ring, near it and far from it", "[base][intmath]")
{
    const auto plain = [](std::int64_t i, std::int64_t n) { return ((i % n) + n) % n; };
    int near = 0, far = 0;
    for (std::int64_t n = 1; n <= 60; ++n)
        for (std::int64_t i = -5 * n - 3; i <= 5 * n + 3; ++i) // every index around the ring, both edges of each case
        {
            REQUIRE(base::wrapNear(i, n) == plain(i, n));
            ++((i >= -n && i < 2 * n) ? near : far);
        }
    std::mt19937_64 rng(12);
    for (int k = 0; k < 400000; ++k)
    {
        const auto n = 1 + static_cast<std::int64_t>(rng() >> (24 + rng() % 39));
        const auto spread = static_cast<std::int64_t>(rng() % 7) - 3; // −3 … 3 rings away
        const auto i = spread * n + static_cast<std::int64_t>(rng() % 5) - 2 + (k % 3 == 0 ? static_cast<std::int64_t>(rng() % static_cast<std::uint64_t>(n)) : 0);
        REQUIRE(base::wrapNear(i, n) == plain(i, n));
        ++((i >= -n && i < 2 * n) ? near : far);
    }
    CHECK(near > 100000); // without a division
    CHECK(far > 100000);  // the plain expression
}

TEST_CASE("intmath: SteppedRemainder::wrap is the index wrapped into the ring, whatever the walk before it",
          "[base][intmath]")
{
    const auto plain = [](std::int64_t i, std::int64_t n) { return ((i % n) + n) % n; };
    base::SteppedRemainder place;
    for (const std::int64_t i : {std::int64_t {-70}, std::int64_t {0}, std::int64_t {5}, std::int64_t {6400}})
        REQUIRE(place.wrap(i, 640) == plain(i, 640)); // before any frame was placed
    std::mt19937_64 rng(13);
    std::int64_t frame = 0, size = 64 * 100, step = 64;
    int near = 0, far = 0, otherSize = 0, pastEnd = 0;
    for (int k = 0; k < 150000; ++k)
    {
        const auto roll = rng() % 400;
        if (roll == 0)
            frame = 0;
        else if (roll == 1)
            frame = static_cast<std::int64_t>(rng() % (std::int64_t {1} << 40)); // any frame, far past 2^31
        else if (roll == 2)
            size = 64 * (1 + static_cast<std::int64_t>(rng() % 9000));
        else if (roll == 3)
            size = 1 + static_cast<std::int64_t>(rng() % 500);
        else if (roll == 4)
            frame = -static_cast<std::int64_t>(rng() % 5000);
        else
            frame += step;
        const std::int64_t at = place.at(frame, size, step);
        // Reads out of the ring's last pass (a looper's), at its edges, just outside it, and far away.
        const std::int64_t reads[] = {frame,
                                      frame + step - 1,
                                      frame + step,
                                      frame - size,
                                      frame - size - 1,
                                      frame - size + 1,
                                      frame - static_cast<std::int64_t>(rng() % static_cast<std::uint64_t>(size)),
                                      frame - at,           // the ring's first place
                                      frame - at - 1,       // its last, a pass back
                                      frame - at + size - 1, // its last, ahead
                                      frame - 3 * size - 7,
                                      frame + 2 * size + 9,
                                      static_cast<std::int64_t>(rng() % (std::int64_t {1} << 41)) - (std::int64_t {1} << 40)};
        for (const std::int64_t i : reads)
        {
            REQUIRE(place.wrap(i, size) == plain(i, size));
            const bool inReach = frame >= 0 && i >= -size && i - (frame - at) >= -size && i - (frame - at) < 2 * size;
            ++(inReach ? near : far);
            pastEnd += inReach && i - (frame - at) >= size ? 1 : 0;
        }
        if (k % 50 == 0) // another ring than the one the frames were placed in
        {
            const std::int64_t other = size + 64;
            for (const std::int64_t i : {frame, frame - 100, frame - other, std::int64_t {-3}})
                REQUIRE(place.wrap(i, other) == plain(i, other));
            ++otherSize;
        }
    }
    CHECK(near > 1000000);
    CHECK(far > 300000);
    CHECK(pastEnd > 1000); // a read past the ring's end from the place counted
    CHECK(otherSize == 3000);
}

TEST_CASE("intmath: toDouble is static_cast<double> for every 64-bit value", "[base][intmath]")
{
    const auto same = [](std::int64_t v)
    {
        // read at run time: the plain cast must be the conversion the target performs, not a folded constant
        volatile std::int64_t opaque = v;
        const std::int64_t x = opaque;
        const double a = base::toDouble(x), b = static_cast<double>(x);
        std::uint64_t ua, ub;
        std::memcpy(&ua, &a, sizeof ua);
        std::memcpy(&ub, &b, sizeof ub);
        return ua == ub;
    };
    constexpr std::int64_t kMost = std::numeric_limits<std::int64_t>::max();
    constexpr std::int64_t kLeast = std::numeric_limits<std::int64_t>::min(), kWord = std::int64_t {1} << 32;
    for (const std::int64_t v : {std::int64_t {0}, std::int64_t {1}, std::int64_t {-1}, kMost, kLeast, kMost - 1,
                                 kLeast + 1, kWord - 1, kWord, -kWord, kWord / 2 - 1, -kWord / 2})
        CHECK(same(v));
    // Around 2^53 and above, where a double no longer holds every integer: the halfway cases of the rounding too.
    for (int shift = 50; shift <= 62; ++shift)
        for (std::int64_t off = -70; off <= 70; ++off)
        {
            const std::int64_t unit = std::int64_t {1} << (shift > 55 ? shift - 55 : 0);
            const std::int64_t v = (std::int64_t {1} << shift) + off * unit;
            // Half a step of the doubles there (none up to 2^53, where every integer has its double).
            const std::int64_t tie = shift > 53 ? (std::int64_t {1} << (shift - 53)) / 2 : 0;
            REQUIRE(same(v));
            REQUIRE(same(-v));
            REQUIRE(same(v + tie));
            REQUIRE(same(-v - tie));
        }
    std::mt19937_64 rng(10);
    for (int i = 0; i < 3000000; ++i)
    {
        const auto v = static_cast<std::int64_t>(rng() >> (rng() % 64)) * (i % 2 == 0 ? 1 : -1);
        REQUIRE(same(v));
        REQUIRE(same(static_cast<std::int64_t>(rng()))); // every bit set at random: the largest magnitudes
    }
}

TEST_CASE("intmath: unsignedToDouble is static_cast<double> for every unsigned 64-bit value", "[base][intmath]")
{
    const auto same = [](std::uint64_t v)
    {
        volatile std::uint64_t opaque = v; // read at run time, as above
        const std::uint64_t x = opaque;
        const double a = base::unsignedToDouble(x), b = static_cast<double>(x);
        std::uint64_t ua, ub;
        std::memcpy(&ua, &a, sizeof ua);
        std::memcpy(&ub, &b, sizeof ub);
        return ua == ub;
    };
    constexpr std::uint64_t kMost = std::numeric_limits<std::uint64_t>::max(), kWord = std::uint64_t {1} << 32;
    for (const std::uint64_t v : {std::uint64_t {0}, std::uint64_t {1}, kMost, kMost - 1, kWord - 1, kWord, kWord + 1,
                                  kMost / 2, kMost / 2 + 1, kWord / 2 - 1, kWord / 2})
        CHECK(same(v));
    // Around 2^53 and above, to the top bit, with the halfway cases of the rounding.
    for (int shift = 50; shift <= 63; ++shift)
        for (std::int64_t off = -70; off <= 70; ++off)
        {
            const std::uint64_t unit = std::uint64_t {1} << (shift > 55 ? shift - 55 : 0);
            const std::uint64_t v = (std::uint64_t {1} << shift) + static_cast<std::uint64_t>(off) * unit;
            const std::uint64_t tie = shift > 53 ? (std::uint64_t {1} << (shift - 53)) / 2 : 0;
            REQUIRE(same(v));
            REQUIRE(same(v + tie));
            REQUIRE(same(v - tie));
        }
    std::mt19937_64 rng(12);
    for (int i = 0; i < 3000000; ++i)
    {
        REQUIRE(same(rng() >> (rng() % 64)));
        REQUIRE(same(rng())); // every bit at random, the top one half the time
    }
}

TEST_CASE("intmath: truncToUnsigned and truncToSigned are the casts from double", "[base][intmath]")
{
    const auto sameU = [](double d)
    {
        volatile double opaque = d; // read at run time, as above
        const double x = opaque;
        return base::truncToUnsigned(x) == static_cast<std::uint64_t>(x);
    };
    const auto sameS = [](double d)
    {
        volatile double opaque = d;
        const double x = opaque;
        return base::truncToSigned(x) == static_cast<std::int64_t>(x);
    };
    for (const double d : {0.0, -0.0, 0.25, 0.5, 0.999999, 1.0, 1.5, 4294967295.0, 4294967295.75, 4294967296.0,
                           4294967296.5, 4294967297.0, 9007199254740991.0, 9007199254740992.0, 9007199254740994.0,
                           9223372036854775808.0, 18446744073709549568.0, 1e-300, 5e-324})
        CHECK(sameU(d));
    for (const double d : {0.0, -0.0, 0.5, -0.5, -1.0, -1.5, -4294967296.5, -9007199254740993.0, 9223372036854774784.0,
                           -9223372036854774784.0, -9223372036854775808.0 + 1024.0, -1e-300})
        CHECK(sameS(d));
    // Each side of every power of two, and of the integers beside it: the truncation and the high word's edge.
    for (int e = 0; e < 64; ++e)
    {
        const double p = std::ldexp(1.0, e);
        for (const double d : {p, std::nextafter(p, 0.0), std::nextafter(p, 1e300), p + 0.5, p - 0.5, p + 1.0, p - 1.0})
        {
            if (d < 18446744073709551616.0)
                REQUIRE(sameU(d));
            if (d < 9223372036854775808.0)
            {
                REQUIRE(sameS(d));
                REQUIRE(sameS(-d));
            }
        }
    }
    std::mt19937_64 rng(13);
    std::uniform_real_distribution<double> frac(0.0, 1.0);
    for (int i = 0; i < 2000000; ++i)
    {
        // Any magnitude below 2^64: a random integer scaled down by a random power, plus a random fraction.
        const double d = std::ldexp(static_cast<double>(rng() >> 11), static_cast<int>(rng() % 64) - 53) + frac(rng);
        if (d < 18446744073709551616.0)
            REQUIRE(sameU(d));
        if (d < 9223372036854775808.0)
        {
            REQUIRE(sameS(d));
            REQUIRE(sameS(-d));
        }
    }
}

TEST_CASE("intmath: lowWordToDouble is static_cast<double> of the low 32 bits", "[base][intmath]")
{
    const auto same = [](std::int64_t v)
    {
        volatile std::int64_t opaque = v; // read at run time, as above
        const std::int64_t x = opaque;
        const double a = base::lowWordToDouble(x), b = static_cast<double>(x & 0xffffffffLL);
        std::uint64_t ua, ub;
        std::memcpy(&ua, &a, sizeof ua);
        std::memcpy(&ub, &b, sizeof ub);
        return ua == ub;
    };
    constexpr std::int64_t kWord = std::int64_t {1} << 32, kMost = std::numeric_limits<std::int64_t>::max();
    for (const std::int64_t v : {std::int64_t {0}, std::int64_t {1}, std::int64_t {-1}, kWord - 1, kWord, kWord + 1,
                                 kWord / 2 - 1, kWord / 2, kWord / 2 + 1, -kWord, -kWord / 2, 3 * kWord + kWord / 2,
                                 kMost, std::numeric_limits<std::int64_t>::min()})
        CHECK(same(v));
    std::mt19937_64 rng(11);
    int upperHalf = 0; // low words with their top bit set: a signed 32-bit conversion gets these wrong
    for (int i = 0; i < 1000000; ++i)
    {
        const auto v = static_cast<std::int64_t>(rng());
        upperHalf += (v & (kWord / 2)) != 0 ? 1 : 0;
        REQUIRE(same(v));
    }
    CHECK(upperHalf > 400000);
}
