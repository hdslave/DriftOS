// The Ducker time knobs' step law (FX-064): the coarse step is sized by the CURRENT value, evaluated live on
// every turn — 0.5 / 1 / 10 / 50 ms by magnitude on the Ducker's 0.1 ms grid (attack 0…1000 ms, release
// 0.1…8000 ms) — instead of frozen in the column at the 30 ms attack default (10 ms a detent, a third of the
// value per click). The DELAY/TAPE ECHO siblings keep their laws; SHIFT stays one grid step (0.1 ms).
#include "fx/Knobs.h"

#include <catch_amalgamated.hpp>

using Catch::Approx;

namespace
{
float atMs(fx::Family f, float ms) // the step fraction of a free value in ms (0.1 ms per index)
{
    const fx::Grid g = fx::freeGrid(f);
    const int i = static_cast<int>(ms * 10.0f + 0.5f);
    const int step = f == fx::Family::DuckerRelease ? i + g.lo : i;
    return fx::valueOfStep(step, g);
}
int coarseMs(fx::Family f, float ms) // coarseMultiplier at ms, in grid indices (×0.1 = ms a detent)
{
    return fx::coarseMultiplier(fx::freeGrid(f), f, atMs(f, ms), false, false);
}
} // namespace

TEST_CASE("fx.ducker: the time knobs step by magnitude at the current value (FX-064)", "[fx][ducker][knobs]")
{
    // Attack and release share the law (both are 0.1 ms per index).
    for (const fx::Family f : {fx::Family::DuckerAttack, fx::Family::DuckerRelease})
    {
        INFO("family " << static_cast<int>(f));
        CHECK(coarseMs(f, 0.0f) == 5);       // 0.5 ms a detent below 10 ms
        CHECK(coarseMs(f, 5.0f) == 5);
        CHECK(coarseMs(f, 9.4f) == 5);       // (9.9 rounds to the 10 ms step on the 0.1 ms grid)
        CHECK(coarseMs(f, 10.0f) == 10);     // 1 ms a detent from 10 ms (the 30 ms attack default lives here)
        CHECK(coarseMs(f, 30.0f) == 10);
        CHECK(coarseMs(f, 99.0f) == 10);
        CHECK(coarseMs(f, 100.0f) == 100);   // 10 ms a detent from 100 ms
        CHECK(coarseMs(f, 300.0f) == 100);   // the 300 ms release default
        CHECK(coarseMs(f, 999.0f) == 100);
        CHECK(coarseMs(f, 1000.0f) == 500);  // 50 ms a detent from 1 s
        CHECK(fx::coarseMultiplier(fx::freeGrid(f), f, atMs(f, 30.0f), true, false) == 1);  // SYNC: one step
        CHECK(fx::coarseMultiplier(fx::freeGrid(f), f, atMs(f, 30.0f), false, true) == 1);  // SHIFT: fine
        CHECK(fx::coarseIsLive(f));
    }
    // The full excursion is a short, exact walk: no tier is skipped or jumped over.
    float v = 0.0f;
    for (int n = 0; n < 10000; ++n)
    {
        const float next = fx::step(v, fx::freeGrid(fx::Family::DuckerAttack), 1, coarseMs(fx::Family::DuckerAttack,
                                                                                            fx::stepIndex(v, fx::freeGrid(fx::Family::DuckerAttack)) * 0.1f));
        if (next <= v)
            break;
        v = next;
        if (fx::stepIndex(v, fx::freeGrid(fx::Family::DuckerAttack)) >= 10000)
            break;
    }
    CHECK(fx::stepIndex(v, fx::freeGrid(fx::Family::DuckerAttack)) == 10000);
    // The defaults are still 30 ms attack / 300 ms release (FX-089), now with usable detents.
    const auto* set = fx::effectParams("ducker");
    REQUIRE(set != nullptr);
    const float defA = fx::defaultFor(*fx::paramByK(*set, 0), fx::kSlotInsert);
    const float defR = fx::defaultFor(*fx::paramByK(*set, 2), fx::kSlotInsert);
    CHECK(fx::stepIndex(defA, fx::freeGrid(fx::Family::DuckerAttack)) == 300);
    CHECK(fx::stepIndex(defR, fx::freeGrid(fx::Family::DuckerRelease)) == 3000);
    CHECK(fx::coarseMultiplier(fx::freeGrid(fx::Family::DuckerAttack), fx::Family::DuckerAttack, defA, false, false) == 10);
    CHECK(fx::coarseMultiplier(fx::freeGrid(fx::Family::DuckerRelease), fx::Family::DuckerRelease, defR, false, false) == 100);
}

TEST_CASE("fx.delays: the time knobs keep the 10 / 50 / 100 ms law, now live (FX-064)", "[fx][delay][knobs]")
{
    for (const fx::Family f : {fx::Family::InsertDelay, fx::Family::SendDelay})
    {
        INFO("family " << static_cast<int>(f));
        const fx::Grid g = fx::freeGrid(f); // 1 ms per index (InsertDelay from 10 ms)
        CHECK(fx::coarseMultiplier(g, f, fx::valueOfStep(g.lo + 89, g), false, false) == 10);   // below 100 ms
        CHECK(fx::coarseMultiplier(g, f, fx::valueOfStep(g.lo + 490, g), false, false) == 50);  // the 500 ms default
        CHECK(fx::coarseMultiplier(g, f, fx::valueOfStep(g.lo + 1490, g), false, false) == 100); // above 1 s
        CHECK(fx::coarseIsLive(f));
        CHECK_FALSE(fx::coarseIsLive(fx::Family::TapeEcho));
        CHECK_FALSE(fx::coarseIsLive(fx::Family::Tremolo));
    }
}
