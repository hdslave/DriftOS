#include "platform/imx6/io/LoopRest.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

using platform::imx6::io::LoopRest;
using Step = LoopRest::Step;

namespace
{
// A stream position on each side of the loop, moved the way CodecGroup moves them.
struct Loop
{
    explicit Loop(int ring) { rest.reset(ring); }

    // One period: RETURN is read before the engine runs, SEND written after it.
    Step period(bool used, bool zeros = true, bool healthy = true)
    {
        ++clock;
        if (! rest.resting())
            ++read;
        const auto step = rest.next(! used && zeros, healthy);
        if (step == Step::Rest)
            return step;
        if (step == Step::Leave)
        {
            written += rest.missedWrites();
            read += rest.missedReads();
        }
        ++written;
        zeroRun = zeros ? zeroRun + 1 : 0;
        return step;
    }

    LoopRest rest;
    int clock = 0, written = 0, read = 0, zeroRun = 0;
};
} // namespace

TEST_CASE("imx6 filter loop: rests only once the whole SEND ring is silent", "[platform_imx6]")
{
    for (const int ring : {2, 4, 8})
    {
        Loop loop(ring);
        for (int i = 0; i < 20; ++i)
            REQUIRE(loop.period(true, false) == Step::Serve);
        while (loop.period(false) == Step::Serve)
            REQUIRE(loop.zeroRun <= ring);
        CHECK(loop.rest.resting());
        CHECK(loop.zeroRun == ring + 1);
        CHECK(loop.period(false) == Step::Rest);
    }
}

TEST_CASE("imx6 filter loop: use, sound left in the send or a fault keeps it served", "[platform_imx6]")
{
    Loop loop(4);
    for (int i = 0; i < 100; ++i)
    {
        REQUIRE(loop.period(true) == Step::Serve);
        REQUIRE(loop.period(false, false) == Step::Serve);
        REQUIRE(loop.period(false, true, false) == Step::Serve);
        for (int quiet = 0; quiet < 4; ++quiet)
            REQUIRE(loop.period(false) == Step::Serve);
    }
}

TEST_CASE("imx6 filter loop: both streams come back at the period they would have reached", "[platform_imx6]")
{
    Loop loop(4);
    for (const int rested : {0, 1, 2, 63, 1000})
    {
        while (loop.period(false) != Step::Enter)
        {
        }
        for (int i = 0; i < rested; ++i)
            REQUIRE(loop.period(false) == Step::Rest);
        REQUIRE(loop.period(true) == Step::Leave);
        CHECK(loop.written == loop.clock);
        CHECK(loop.read == loop.clock);
        REQUIRE(loop.period(true) == Step::Serve);
        CHECK(loop.written == loop.clock);
        CHECK(loop.read == loop.clock);
    }
}

TEST_CASE("imx6 filter loop: a long rest is broken up and a reset ends one", "[platform_imx6]")
{
    Loop loop(2);
    int longest = 0, run = 0, leaves = 0;
    for (int i = 0; i < 3 * LoopRest::kLongest; ++i)
    {
        const auto step = loop.period(false);
        run = step == Step::Rest ? run + 1 : 0;
        longest = std::max(longest, run);
        leaves += step == Step::Leave;
        if (step != Step::Rest && ! loop.rest.resting())
            REQUIRE(loop.written == loop.clock);
    }
    CHECK(longest < LoopRest::kLongest);
    CHECK(leaves == 2);
    while (loop.period(false) != Step::Rest)
    {
    }
    loop.rest.reset(2);
    CHECK_FALSE(loop.rest.resting());
    CHECK(loop.rest.next(true, true) == Step::Serve);
}
