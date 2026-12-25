// ScopePace: every picture of OSCILLOSCOPE gets the samples of one refresh, however they come.
#include "gui/screens/mixer/ScopePace.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>

using gui::screens::ScopePace;

namespace
{
// An audio device that hands its samples over in periods, and a display.
struct Rig
{
    double rate = 44100.0, refreshMs = 1000.0 / 60.0;
    int period = 64;
    ScopePace pace;
    std::uint64_t total = 0, end = 0, first = 0;
    double now = 0.0;

    // The samples of a picture `ms` after the last one.
    int picture(double ms, bool held = false, bool anew = false)
    {
        now += ms;
        const auto periods = static_cast<std::uint64_t>(now * 0.001 * rate / period);
        total = periods * static_cast<std::uint64_t>(period);
        const auto last = end;
        end = pace.step(first, total, rate, now, held, anew);
        REQUIRE(end <= total);
        REQUIRE(end >= last); // none twice
        return static_cast<int>(end - last);
    }
    double behindMs() const { return now - 1000.0 * static_cast<double>(end) / rate; }
    void settle(int pictures = 300)
    {
        for (int i = 0; i < pictures; ++i)
            picture(refreshMs);
    }
};
} // namespace

TEST_CASE("ScopePace: every picture gets the samples of one refresh", "[gui][scope]")
{
    for (const double rate : {44100.0, 48000.0})
        for (const double hz : {59.5, 60.0, 120.0})
            for (const int period : {64, 128, 512, 1024})
            {
                CAPTURE(rate, hz, period);
                Rig rig;
                rig.rate = rate;
                rig.refreshMs = 1000.0 / hz;
                rig.period = period;
                std::mt19937 random {5};
                std::uniform_real_distribution<double> unit {-0.02, 0.02};
                rig.picture(rig.refreshMs, false, true);
                rig.settle(900);
                double early = 0.0, behind = 0.0;
                int least = 1 << 30, most = 0;
                for (int i = 0; i < 600; ++i)
                {
                    const double next = rig.refreshMs * unit(random); // each a little early or late, for itself
                    const int n = rig.picture(rig.refreshMs + next - early);
                    early = next;
                    least = std::min(least, n);
                    most = std::max(most, n);
                    behind = std::max(behind, rig.behindMs());
                    CHECK(rig.pace.seconds() == Catch::Approx(rig.refreshMs * 0.001).epsilon(0.01));
                }
                const double each = rate / hz;
                CHECK(least > each * 0.95);
                CHECK(most < each * 1.03);
                // No further behind than the last period can be, and the one being filled.
                CHECK(behind < 2000.0 * period / rate + 1.5);
            }
}

TEST_CASE("ScopePace: after a late picture the next ones are whole again and nothing is left out", "[gui][scope]")
{
    Rig rig;
    rig.picture(rig.refreshMs, false, true);
    rig.settle();
    // Late by half a refresh: still one, and so is the early one after it.
    CHECK(std::abs(rig.picture(1.5 * rig.refreshMs) - 735) <= 2);
    CHECK(std::abs(rig.picture(0.5 * rig.refreshMs) - 735) <= 2);
    // A refresh went by without one: the samples of two, over the time of two.
    CHECK(std::abs(rig.picture(2.0 * rig.refreshMs) - 1470) <= 2);
    CHECK(rig.pace.seconds() == Catch::Approx(2.0 / 60.0).epsilon(0.01));
    CHECK(std::abs(rig.picture(rig.refreshMs) - 735) <= 2);
    CHECK(rig.behindMs() < 5.0);
    // Late by more than a refresh: the samples of both, and a picture that follows before the next one shows the same.
    CHECK(std::abs(rig.picture(2.2 * rig.refreshMs) - 1470) <= 2);
    CHECK(rig.picture(0.4 * rig.refreshMs) == 0);
    CHECK(rig.pace.seconds() == 0.0f);
    CHECK(rig.pace.refresh() == Catch::Approx(1.0 / 60.0).epsilon(0.01));
    CHECK(std::abs(rig.picture(0.4 * rig.refreshMs) - 735) <= 2);
    for (int i = 0; i < 20; ++i)
        CHECK(std::abs(rig.picture(rig.refreshMs) - 735) <= 2);
    CHECK(rig.behindMs() < 5.0);
    // Pictures at half the rate, as a browser asks for them, each a little early or late for itself: it keeps up.
    std::mt19937 random {5};
    std::uniform_real_distribution<double> unit {-0.12, 0.12};
    double early = 0.0, behind = 0.0;
    for (int i = 0; i < 400; ++i)
    {
        const double next = rig.refreshMs * unit(random);
        rig.picture(2.0 * rig.refreshMs + next - early);
        early = next;
        behind = std::max(behind, rig.behindMs());
    }
    CHECK(behind < 1.5 * rig.refreshMs);
}

TEST_CASE("ScopePace: a display of another rate is measured, and late pictures do not change it", "[gui][scope]")
{
    for (const double hz : {50.0, 59.5, 75.0, 90.0, 120.0, 144.0})
    {
        CAPTURE(hz);
        Rig rig;
        rig.picture(rig.refreshMs, false, true);
        rig.settle();
        rig.refreshMs = 1000.0 / hz;
        rig.settle(static_cast<int>(3 * hz)); // three seconds
        CHECK(rig.pace.seconds() == Catch::Approx(1.0 / hz).epsilon(0.01));
        CHECK(std::abs(rig.picture(rig.refreshMs) - rig.rate / hz) <= 4);
        // One in twenty late by up to a refresh and a fifth.
        std::mt19937 random {9};
        std::uniform_real_distribution<double> unit {0.0, 1.0};
        double late = 0.0, behind = 0.0; // late: the last picture, in refreshes
        for (int i = 0; i < 2000; ++i)
        {
            const double next = std::max(unit(random) < 0.05 ? 1.2 * unit(random) : 0.0, late - 0.7);
            rig.picture(rig.refreshMs * (1.0 + next - late));
            late = next;
            behind += rig.behindMs() / 2000;
        }
        CHECK(rig.pace.refresh() == Catch::Approx(rig.refreshMs * 0.001).epsilon(0.003));
        CHECK(behind < 2.5 + 0.2 * rig.refreshMs);
    }
}

TEST_CASE("ScopePace: a picture no later than the last one shows the same", "[gui][scope]")
{
    Rig rig;
    rig.picture(rig.refreshMs, false, true);
    rig.settle();
    for (const double back : {0.0, 0.3, 9.0})
    {
        CAPTURE(back);
        const auto end = rig.end;
        CHECK(rig.pace.step(rig.first, rig.total + 700, rig.rate, rig.now - back, false, false) == end);
        CHECK(rig.pace.seconds() == 0.0f);
        CHECK(std::abs(rig.picture(rig.refreshMs) - rig.rate / 60.0) < 40.0); // and the next one goes on from it
        rig.settle(20);
    }
}

TEST_CASE("ScopePace: a new take starts at its newest, a held one stands, and it comes to the end of what there is",
          "[gui][scope]")
{
    Rig rig;
    rig.picture(rig.refreshMs, false, true);
    CHECK(rig.end == rig.total);
    rig.settle();
    CHECK(rig.picture(rig.refreshMs, true) == 0);
    CHECK(rig.picture(rig.refreshMs, true) == 0);
    CHECK(rig.pace.behind(rig.total));
    rig.first = rig.total;
    rig.picture(rig.refreshMs, false, true);
    CHECK(rig.end == rig.total);
    rig.settle();
    // The signal stops: two pictures later all of it has been shown.
    const auto stopped = rig.total;
    for (int i = 0; i < 2; ++i)
        rig.end = rig.pace.step(rig.first, stopped, rig.rate, rig.now += rig.refreshMs, false, false);
    CHECK(rig.end == stopped);
    CHECK_FALSE(rig.pace.behind(stopped));
}
