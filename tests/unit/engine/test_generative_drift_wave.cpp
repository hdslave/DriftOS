// GENERATE DRIFT follows the woggle's voltage (driftWave) and CLOCK FREE runs the woggle at FREE RATE: the wave moves
// between clock edges, SMOOTH sets how fast it settles, DRIFT alone sets how far it times the steps, and FREE RATE's
// period follows its rate in Hz at the tempo.
#include "SeqRig.h"

#include "engine/seq/Generative.h"
#include "model/Generative.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <set>

using namespace seqtest;
using engine::seq::GenClock;
using engine::seq::GenSpec;

namespace
{
GenSpec wave(int rate, int smooth, int disturb = 0)
{
    GenSpec g;
    g.enabled = true;
    g.hits = 4;
    g.length = 16;
    g.rate = static_cast<std::uint8_t>(rate);
    g.smooth = static_cast<std::uint8_t>(smooth);
    g.disturb = static_cast<std::uint8_t>(disturb);
    g.seed = 3;
    g.drift = 100;
    return g;
}

GenSpec freeAt(int freeRate, double bpm)
{
    auto g = wave(3, 35, 30);
    g.clock = static_cast<std::uint8_t>(model::GenClockMode::Free);
    g.freeRate = static_cast<std::uint8_t>(freeRate);
    g.freeSteps = engine::seq::freePeriod(freeRate, bpm);
    return g;
}

int driftOf(const GenSpec& g, long long step)
{
    return engine::seq::driftAt(g, GenClock {step * GenClock::kTicks}, 0, 0);
}
} // namespace

TEST_CASE("GENERATE DRIFT's woggle keeps moving between clock edges, in range and without jumps",
          "[seq][generative][drift][wave]")
{
    // RATE 1 BAR at the default SMOOTH and DISTURB: a new sample each bar, and the timing changes on every step of it.
    const auto g = wave(3, 35, 30);
    int movingBars = 0;
    for (long long bar = 0; bar < 64; ++bar)
    {
        std::set<int> values;
        for (int s = 0; s < 16; ++s)
            values.insert(driftOf(g, bar * 16 + s));
        movingBars += values.size() >= 8 ? 1 : 0;
    }
    CHECK(movingBars >= 58);

    // Read every 1/24 step: never past full scale, and no jump between neighbours (a voltage, not a staircase).
    int worst = 0;
    int prev = engine::seq::driftWave(g, 0.0, 0, 0);
    for (int tick = 1; tick < 64 * 16 * 24; ++tick)
    {
        const int v = engine::seq::driftWave(g, tick / 24.0, 0, 0);
        REQUIRE(std::abs(v) <= 1000);
        worst = std::max(worst, std::abs(v - prev));
        prev = v;
    }
    CHECK(worst <= 60);
}

TEST_CASE("GENERATE DRIFT's woggle: SMOOTH 0 lands on the stepped sample, SMOOTH 100 never settles",
          "[seq][generative][drift][wave]")
{
    int settled = 0, wandering = 0;
    for (long long bar = 0; bar < 64; ++bar)
    {
        const double mid = static_cast<double>(bar) * 16 + 8;
        const auto still = wave(3, 0);
        const int target = engine::seq::woggleAt(still, 16, bar * 16, 0, 0).stepped;
        settled += std::abs(engine::seq::driftWave(still, mid, 0, 0) - target) <= 2 ? 1 : 0;
        const auto slow = wave(3, 100);
        wandering += std::abs(engine::seq::driftWave(slow, mid, 0, 0) - target) > 50 ? 1 : 0;
    }
    CHECK(settled == 64);
    CHECK(wandering >= 48);
}

TEST_CASE("GENERATE DRIFT alone sets how far the woggle times the steps", "[seq][generative][drift][wave]")
{
    for (long long step = 0; step < 256; ++step)
    {
        auto g = wave(2, 50, 20);
        const int full = driftOf(g, step);
        const int voltage = engine::seq::driftWave(g, static_cast<double>(step), 0, 0);
        CHECK(std::abs(full - voltage * engine::seq::kGenDriftReach / 1000) <= 1);
        g.drift = 50;
        CHECK(std::abs(driftOf(g, step) - full / 2) <= 1);
        g.drift = 100;
        // WOGGLE's depth, INPUT, its patch and BURST don't change DRIFT
        g.woggle = 80;
        g.input = 1;
        g.burst = 70;
        g.dest = engine::seq::kGenToHits | engine::seq::kGenToRotate | engine::seq::kGenToSlide;
        g.slide = 1;
        CHECK(driftOf(g, step) == full);
        g.drift = 0;
        CHECK(driftOf(g, step) == 0);
    }
}

TEST_CASE("GENERATE CLOCK FREE: the woggle's period follows FREE RATE in Hz at the tempo", "[seq][generative][wave]")
{
    using engine::seq::freePeriod;
    CHECK(model::kGenFreeHz[static_cast<std::size_t>(model::kGenFreeRateDefault)] == 1.0f);
    CHECK(freePeriod(model::kGenFreeRateDefault, 120.0) == Catch::Approx(8.0)); // 1 Hz: 8 sixteenths at 120 BPM
    CHECK(freePeriod(model::kGenFreeRateDefault, 60.0) == Catch::Approx(4.0));
    CHECK(freePeriod(0, 120.0) == Catch::Approx(160.0)); // 0.05 Hz
    CHECK(freePeriod(23, 120.0) == Catch::Approx(0.4));  // 20 Hz: faster than the steps
    for (std::size_t i = 1; i < model::kGenFreeHz.size(); ++i)
        CHECK(model::kGenFreeHz[i] > model::kGenFreeHz[i - 1]);

    // 1.5 Hz: a clock edge every 5 1/3 sixteenths at 120 BPM (12 in 64 steps), twice as often at 60 BPM
    const auto edges = [](const GenSpec& g) {
        int n = 0;
        for (long long s = 0; s < 64; ++s)
            n += engine::seq::woggleAt(g, 16, s, 0, 0).clockEdge ? 1 : 0;
        return n;
    };
    CHECK(edges(freeAt(12, 120.0)) == 12);
    CHECK(edges(freeAt(12, 60.0)) == 24);
    CHECK(engine::seq::wogglePeriod(freeAt(12, 120.0)) == Catch::Approx(16.0 / 3.0));

    // The woggled trace glides across a FREE period as across a SYNC one, and DRIFT's wave reads the same period.
    const auto g = freeAt(10, 120.0);
    std::set<int> values;
    for (long long s = 0; s < 8; ++s)
        values.insert(engine::seq::woggleAt(g, 16, s, 0, 0).woggled);
    CHECK(values.size() >= 4);
}

TEST_CASE("GENERATE CLOCK SYNC ignores FREE RATE and the tempo", "[seq][generative][wave]")
{
    for (const int rate : {0, 3, 5})
        for (long long clock = -8; clock < 200; ++clock)
        {
            auto a = wave(rate, 35, 30);
            a.woggle = 70;
            a.burst = 40;
            auto b = a;
            b.freeRate = 2;
            b.freeSteps = 123.0f;
            const auto ca = engine::seq::woggleAt(a, 16, clock, 5, 1), cb = engine::seq::woggleAt(b, 16, clock, 5, 1);
            CHECK(ca.woggled == cb.woggled);
            CHECK(ca.hitDelta == cb.hitDelta);
            CHECK(ca.clockEdge == cb.clockEdge);
            const auto da = engine::seq::decide(a, true, static_cast<int>(clock & 15), 16, clock, 5, 1);
            const auto db = engine::seq::decide(b, true, static_cast<int>(clock & 15), 16, clock, 5, 1);
            CHECK(da.play == db.play);
            CHECK(da.drift == db.drift);
        }
}

TEST_CASE("GENERATE CLOCK FREE follows the transport's tempo, a SYNC track keeps its decisions",
          "[seq][generative][wave]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {}));
    r.seq.setGenerative(0, 0, freeAt(10, 120.0));
    r.seq.setGenerative(0, 1, wave(3, 35, 30));
    const float sync = r.seq.generative(0, 1).freeSteps;
    r.clock.play();
    for (int i = 0; i < 8; ++i)
        r.step();
    CHECK(r.seq.generative(0, 0).freeSteps == Catch::Approx(8.0));
    r.clock.setTempo(60.0);
    r.step();
    CHECK(r.seq.generative(0, 0).freeSteps == Catch::Approx(4.0));
    CHECK(r.seq.generative(0, 1).freeSteps == sync);
    // A clock that wanders by less than 0.2 % leaves the period alone, so a followed tempo doesn't re-decide each block
    r.clock.setTempo(60.06);
    r.step();
    CHECK(r.seq.generative(0, 0).freeSteps == Catch::Approx(4.0));
    // A track switched to FREE takes the tempo it is playing at
    auto g = r.seq.generative(0, 1);
    g.clock = static_cast<std::uint8_t>(model::GenClockMode::Free);
    r.seq.setGenerative(0, 1, g);
    CHECK(r.seq.generative(0, 1).freeSteps == Catch::Approx(4.0));
}
