// base::rt::TimingHistogram (the audio thread's own timings): its microseconds and bins are the plain divisions' for
// every time, short or long, though it takes them without a 64-bit division where the time fits 32 bits.
#include "base/rt/TimingHistogram.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <limits>
#include <random>

using base::rt::TimingHistogram;

TEST_CASE("timing histogram: microseconds is ns / 1000, zero for a time that is not positive", "[base][timing]")
{
    const auto plain = [](std::int64_t ns) { return ns <= 0 ? std::uint64_t {0} : static_cast<std::uint64_t>(ns) / 1000u; };
    constexpr std::int64_t kWord = std::int64_t {1} << 32;
    for (const std::int64_t ns : {std::int64_t {-5}, std::int64_t {0}, std::int64_t {1}, std::int64_t {999}, std::int64_t {1000},
                                  std::int64_t {1001}, kWord - 1001, kWord - 1000, kWord - 1, kWord, kWord + 1, kWord + 999,
                                  kWord + 1000, 5 * kWord + 123456, std::numeric_limits<std::int64_t>::max(),
                                  std::numeric_limits<std::int64_t>::min()})
        CHECK(TimingHistogram::microseconds(ns) == plain(ns));
    std::mt19937_64 rng(21);
    int shortTimes = 0, longTimes = 0;
    for (int i = 0; i < 400000; ++i)
    {
        const auto ns = static_cast<std::int64_t>(rng() >> (rng() % 60)) * (i % 9 == 0 ? -1 : 1);
        REQUIRE(TimingHistogram::microseconds(ns) == plain(ns));
        ++((ns > 0 && ns < kWord) ? shortTimes : longTimes);
    }
    CHECK(shortTimes > 100000); // the 32-bit division
    CHECK(longTimes > 100000);  // the plain one (and the times that are not positive)
}

TEST_CASE("timing histogram: a time lands in bin us / 25, the last bin from 12.775 ms on", "[base][timing]")
{
    // A second, far larger sample makes the smaller one's bin readable: the median is then the upper edge of the bin
    // the smaller one is in (its last microsecond), or the larger sample itself when both share the last bin.
    constexpr std::uint64_t kBinUs = 25, kLast = 511, kFar = 3'600'000'000ull; // an hour, in microseconds
    const auto median = [&](std::uint64_t us)
    {
        return us / kBinUs < kLast ? (us / kBinUs + 1) * kBinUs - 1 : std::max(us, kFar); // the last bin answers the largest
    };
    std::mt19937_64 rng(22);
    for (int i = 0; i < 20000; ++i)
    {
        std::uint64_t us = i < 13100 ? static_cast<std::uint64_t>(i) : rng() % 60'000'000u; // every bin's edges, then long times
        if (i % 5000 == 4999)
            us = 5'000'000'000ull + rng() % 1000u; // past 32 bits of nanoseconds and of microseconds
        TimingHistogram h;
        h.add(static_cast<std::int64_t>(kFar * 1000u));
        h.add(static_cast<std::int64_t>(us * 1000u + rng() % 1000u));
        REQUIRE(h.count() == 2);
        REQUIRE(h.maxUs() == std::max(us, kFar));
        REQUIRE(h.percentileUs(500) == median(us));
    }
}
