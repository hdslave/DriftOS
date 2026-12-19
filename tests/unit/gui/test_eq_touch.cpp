// Unit checks for touch-draggable EQ curve geometry, overlap relaxation, per-effect parameter mapping,
// adapter correctness (2 BAND EQ, PARAMETRIC EQ, CHANNEL EQ), and EqDrag session invariants.
#include "gui/screens/effects/visuals/EqTouch.h"
#include "gui/screens/effects/visuals/VisualModel.h"
#include "gui/theme/Theme.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <limits>
#include <string>

namespace fxvis = gui::screens::fxvis;

TEST_CASE("gui.eqTouch: plot coordinate round-trip across frequency and dB bounds", "[gui][eq-touch]")
{
    const float freqs[] = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f};
    const float gains[] = {-30.0f, -15.0f, 0.0f, 7.5f, 15.0f};
    auto zone = fxvis::kZone;
    zone.h = GENERATE(152.0f, 240.0f, 256.0f);
    for (const float f : freqs)
        for (const float g : gains)
        {
            float x = 0.0f, y = 0.0f, rf = 0.0f, rg = 0.0f;
            fxvis::eqPos(zone, f, g, x, y);
            fxvis::eqFromPos(zone, x, y, rf, rg);
            CHECK(rf == Catch::Approx(f).margin(1e-5f));
            CHECK(rg == Catch::Approx(g).margin(1e-4f));
        }
}

TEST_CASE("gui.eqTouch: frequency and gain parameter grids are exact bijections", "[gui][eq-touch]")
{
    SECTION("eq2 and parameq 0..1000 frequency grid")
    {
        for (const std::string_view fx : {"eq2", "parameq"})
        {
            for (int step = 0; step <= 1000; ++step)
            {
                const float v = static_cast<float>(step) / 1000.0f;
                const float norm = fxvis::eqFreqToNorm(fx, 0, v);
                const float back = fxvis::eqFreqFromNorm(fx, 0, norm, -1.0f);
                REQUIRE(static_cast<int>(std::lround(back * 1000.0f)) == step);
            }
        }
    }

    SECTION("channeleq all 5 bands 0..100 frequency grid (including LO CUT/HI CUT OFF)")
    {
        for (int b = 0; b < 5; ++b)
        {
            INFO("band " << b);
            float prev = -10.0f;
            for (int step = 0; step <= 100; ++step)
            {
                const float v = static_cast<float>(step) / 100.0f;
                const float norm = fxvis::eqFreqToNorm("channeleq", b, v);
                REQUIRE(norm > prev);
                prev = norm;
                const float back = fxvis::eqFreqFromNorm("channeleq", b, norm, -1.0f);
                REQUIRE(static_cast<int>(std::lround(back * 100.0f)) == step);
            }
        }
        // LO CUT OFF sits strictly left of 20 Hz (norm < 0), step 1 sits at 20 Hz (norm == 0).
        CHECK(fxvis::eqFreqToNorm("channeleq", 0, 0.0f) < 0.0f);
        CHECK(fxvis::eqFreqToNorm("channeleq", 0, 0.01f) == Catch::Approx(0.0f).margin(1e-5f));
        // HI CUT step 99 sits at 20 kHz (norm == 1), step 100 OFF sits strictly right of 20 kHz (norm > 1).
        CHECK(fxvis::eqFreqToNorm("channeleq", 4, 0.99f) == Catch::Approx(1.0f).margin(1e-5f));
        CHECK(fxvis::eqFreqToNorm("channeleq", 4, 1.0f) > 1.0f);
    }

    SECTION("eq2 -30..+15 dB gain grid")
    {
        for (int db = -30; db <= 15; ++db)
        {
            const float v = static_cast<float>(db + 30) / 45.0f;
            const float gotDb = fxvis::eqGainDb("eq2", 0, v);
            CHECK(gotDb == Catch::Approx(static_cast<float>(db)).margin(1e-4f));
            const float back = fxvis::eqGainFromDb("eq2", 0, gotDb, 0.0f, -1.0f);
            REQUIRE(static_cast<int>(std::lround(back * 45.0f)) - 30 == db);
        }
    }

    SECTION("parameq and channeleq -15.0..+15.0 dB gain grid with OUTPUT GAIN offset")
    {
        for (const float outDb : {-15.0f, 0.0f, 12.5f, 15.0f})
        {
            for (int tenths = -150; tenths <= 150; ++tenths)
            {
                const float v = static_cast<float>(tenths + 150) / 300.0f;
                const float bandDb = fxvis::eqGainDb("channeleq", 2, v);
                const float back = fxvis::eqGainFromDb("channeleq", 2, bandDb + outDb, outDb, -1.0f);
                REQUIRE(static_cast<int>(std::lround(back * 300.0f)) - 150 == tenths);
            }
        }
    }

    SECTION("NaN returns fallback; +/-Inf clamps to valid range")
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        CHECK(fxvis::eqFreqFromNorm("eq2", 0, nan, 0.42f) == Catch::Approx(0.42f));
        CHECK(fxvis::eqFreqFromNorm("eq2", 0, -inf, 0.42f) == 0.0f);
        CHECK(fxvis::eqFreqFromNorm("eq2", 0, inf, 0.42f) == 1.0f);
        for (int b = 0; b < 5; ++b)
        {
            CHECK(fxvis::eqFreqFromNorm("channeleq", b, nan, 0.37f) == Catch::Approx(0.37f));
            CHECK(fxvis::eqFreqFromNorm("channeleq", b, -inf, 0.37f) == 0.0f);
            CHECK(fxvis::eqFreqFromNorm("channeleq", b, inf, 0.37f) == 1.0f);
        }
        CHECK(fxvis::eqGainFromDb("eq2", 0, nan, 0.0f, 0.5f) == Catch::Approx(0.5f));
        CHECK(fxvis::eqGainFromDb("eq2", 0, -inf, 0.0f, 0.5f) == 0.0f);
        CHECK(fxvis::eqGainFromDb("eq2", 0, inf, 0.0f, 0.5f) == 1.0f);
        CHECK(fxvis::eqGainFromDb("channeleq", 1, nan, 0.0f, 0.5f) == Catch::Approx(0.5f));
        CHECK(fxvis::eqGainFromDb("channeleq", 1, 0.0f, nan, 0.5f) == Catch::Approx(0.5f));
        CHECK(fxvis::eqGainFromDb("channeleq", 1, 0.0f, inf, 0.5f) == Catch::Approx(0.5f));
        CHECK(fxvis::eqGainFromDb("channeleq", 1, -inf, 0.0f, 0.5f) == 0.0f);
        CHECK(fxvis::eqGainFromDb("channeleq", 1, inf, 0.0f, 0.5f) == 1.0f);
    }
}

TEST_CASE("gui.eqTouch: overlap relaxation separates stacked handles deterministically at rest", "[gui][eq-touch]")
{
    fxvis::VisualModel m;
    m.bandCount = 5;
    for (int i = 0; i < 5; ++i)
    {
        m.band[static_cast<std::size_t>(i)].freqNorm = 0.0f; // all piled on the left wall
        m.band[static_cast<std::size_t>(i)].gainDb = 0.0f;
        m.band[static_cast<std::size_t>(i)].hasGain = true;
    }
    std::array<float, fxvis::VisualModel::kMaxBands> hx{}, hy{};
    fxvis::eqLayoutHandles(fxvis::kZone, m, hx, hy);
    for (int i = 0; i < 5; ++i)
    {
        CHECK(hx[static_cast<std::size_t>(i)] >= fxvis::eqPlotX0(fxvis::kZone) - 0.01f);
        CHECK(hx[static_cast<std::size_t>(i)] <= fxvis::eqPlotX1(fxvis::kZone) + 0.01f);
        if (i > 0)
            CHECK(hx[static_cast<std::size_t>(i)] - hx[static_cast<std::size_t>(i - 1)] >= fxvis::kEqMinSep - 0.25f);
    }

    // Same pileup on the right wall keeps ordered spacing inside bounds.
    for (int i = 0; i < 5; ++i)
        m.band[static_cast<std::size_t>(i)].freqNorm = 1.0f;
    fxvis::eqLayoutHandles(fxvis::kZone, m, hx, hy);
    for (int i = 0; i < 5; ++i)
    {
        CHECK(hx[static_cast<std::size_t>(i)] >= fxvis::eqPlotX0(fxvis::kZone) - 0.01f);
        CHECK(hx[static_cast<std::size_t>(i)] <= fxvis::eqPlotX1(fxvis::kZone) + 0.01f);
        if (i > 0)
            CHECK(hx[static_cast<std::size_t>(i)] - hx[static_cast<std::size_t>(i - 1)] >= fxvis::kEqMinSep - 0.25f);
    }

    // While dragging, relaxation is disabled so handles sit at true curve positions.
    m.dragBand = 0;
    fxvis::eqLayoutHandles(fxvis::kZone, m, hx, hy);
    CHECK(hx[0] == Catch::Approx(fxvis::eqPlotX1(fxvis::kZone)));
    CHECK(hx[4] == Catch::Approx(fxvis::eqPlotX1(fxvis::kZone)));
}

TEST_CASE("gui.eqTouch: eq2 adapter maps UI option order (4 - o) and 45*v - 30 dB gain law", "[gui][eq-touch]")
{
    const auto adapter = fxvis::visualAdapter("eqCurve", "eq2");
    REQUIRE(adapter != nullptr);
    fxvis::VisualInputs in;
    in.knob01[1] = 0.566f;
    in.knob01[2] = 2.0f / 3.0f; // 0 dB
    in.knob01[4] = 0.566f;
    in.knob01[5] = 0.0f; // -30 dB
    // UI option order: 0 HPF, 1 LPF, 2 PEAK, 3 HI-SHELF, 4 LO-SHELF.
    in.options = {0, 4, -1, -1};
    fxvis::VisualModel m;
    adapter(in, m);
    CHECK(m.bandCount == 2);
    CHECK(m.band[0].type == 4); // HighPass
    CHECK_FALSE(m.band[0].hasGain);
    CHECK(m.band[0].gainDb == 0.0f);
    CHECK(m.band[1].type == 0); // LowShelf
    CHECK(m.band[1].hasGain);
    CHECK(m.band[1].gainDb == Catch::Approx(-30.0f).margin(1e-3f));

    in.options = {1, 3, -1, -1}; // LPF, HI-SHELF
    in.knob01[5] = 1.0f;         // +15 dB
    adapter(in, m);
    CHECK(m.band[0].type == 3); // LowPass
    CHECK_FALSE(m.band[0].hasGain);
    CHECK(m.band[1].type == 1); // HighShelf
    CHECK(m.band[1].gainDb == Catch::Approx(15.0f).margin(1e-3f));
}

TEST_CASE("gui.eqTouch: EqDrag locks session identity, copies keys safely, guards NaN/degenerate rects",
          "[gui][eq-touch]")
{
    fxvis::EqDrag drag;
    CHECK_FALSE(drag.active());

    // Grab a spread handle shifted +20 lpx from its true position using temporary strings (no dangling views).
    float tx = 0.0f, ty = 0.0f;
    fxvis::eqPos(fxvis::kZone, fxvis::eqFreqToNorm("channeleq", 2, 0.5f),
                 fxvis::eqGainDb("channeleq", 2, 0.5f) + 12.0f, tx, ty);
    {
        std::string ef = "channeleq";
        std::string fk = "fx1.channeleq.midfreq";
        std::string gk = "fx1.channeleq.mid";
        std::string ok = "fx1.channeleq.output";
        drag.start(fxvis::kZone, 2, base::FxSlot::Fx1, 1, 1, 1, ef, 0, 0, true, fk, gk, ok, 0.5f, 0.5f, 12.0f,
                   tx + 20.0f, ty - 10.0f);
    }
    REQUIRE(drag.active());
    const auto g1 = drag.gesture;
    CHECK(g1 != 0);
    CHECK(drag.matches(base::FxSlot::Fx1, 1, 1, 1, "channeleq", 0, 0));
    CHECK_FALSE(drag.matches(base::FxSlot::Fx2, 1, 1, 1, "channeleq", 0, 0));
    CHECK_FALSE(drag.matches(base::FxSlot::Fx1, 2, 1, 1, "channeleq", 0, 0));
    CHECK_FALSE(drag.matches(base::FxSlot::Fx1, 1, 2, 1, "channeleq", 0, 0)); // pattern change cancels drag
    CHECK_FALSE(drag.matches(base::FxSlot::Fx1, 1, 1, 2, "channeleq", 0, 0));
    CHECK_FALSE(drag.matches(base::FxSlot::Fx1, 1, 1, 1, "parameq", 0, 0));
    CHECK_FALSE(drag.matches(base::FxSlot::Fx1, 1, 1, 1, "channeleq", 1ULL, 0));
    CHECK_FALSE(drag.matches(base::FxSlot::Fx1, 1, 1, 1, "channeleq", 0, 1)); // modal popup cancels drag

    CHECK(drag.conflictsWithKey("fx1.channeleq.midfreq"));
    CHECK(drag.conflictsWithKey("fx1.channeleq.mid"));
    CHECK(drag.conflictsWithKey("fx1.channeleq.output"));
    CHECK_FALSE(drag.conflictsWithKey("fx1.channeleq.midq"));
    CHECK_FALSE(drag.conflictsWithKey("fx1.channeleq.low"));

    float nf = 0.0f, ng = 0.0f;
    drag.valuesAt(fxvis::kZone, tx + 20.0f, ty - 10.0f, 12.0f, 0.5f, 0.5f, nf, ng);
    CHECK(nf == Catch::Approx(0.5f).margin(1e-4f));
    CHECK(ng == Catch::Approx(0.5f).margin(1e-4f));

    // Move upward by 3 * kEqDbScale (+3.0 dB): gain moves from 0.5 (0 dB) to 0.6 (+3.0 dB).
    drag.valuesAt(fxvis::kZone, tx + 20.0f, ty - 10.0f - 3.0f * fxvis::kEqDbScale, 12.0f, 0.5f, 0.5f, nf, ng);
    CHECK(nf == Catch::Approx(0.5f).margin(1e-4f));
    CHECK(ng == Catch::Approx(0.6f).margin(0.005f));

    drag.end();
    CHECK_FALSE(drag.active());

    // Non-finite inputs must refuse activation and miss hit-testing cleanly.
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    drag.start(fxvis::kZone, 0, base::FxSlot::Fx1, 1, 1, 1, "eq2", 0, 0, true, "fx1.eq2.b1freq", "fx1.eq2.b1gain", {},
               nan, 0.5f, 0.0f, tx, ty);
    CHECK_FALSE(drag.active());
    drag.start(fxvis::kZone, 0, base::FxSlot::Fx1, 1, 1, 1, "eq2", 0, 0, true, "fx1.eq2.b1freq", "fx1.eq2.b1gain", {},
               0.5f, 0.5f, 0.0f, inf, ty);
    CHECK_FALSE(drag.active());

    fxvis::VisualModel m;
    m.bandCount = 1;
    m.band[0].freqNorm = 0.5f;
    m.band[0].gainDb = 0.0f;
    CHECK(fxvis::eqHitHandle(fxvis::kZone, m, nan, 400.0f) == -1);
    CHECK(fxvis::eqHitHandle(fxvis::kZone, m, 640.0f, inf) == -1);
    float hx0 = 0.0f, hy0 = 0.0f;
    fxvis::eqPos(fxvis::kZone, 0.5f, 0.0f, hx0, hy0);
    CHECK(fxvis::eqHitHandle(fxvis::kZone, m, hx0 + fxvis::kEqHitRadius, hy0) == 0);
    CHECK(fxvis::eqHitHandle(fxvis::kZone, m, hx0 + fxvis::kEqHitRadius + 0.25f, hy0) == -1);

    // Degenerate tiny zone and NaN model fields must not trigger clamp UB.
    m.band[0].freqNorm = nan;
    m.band[0].gainDb = inf;
    m.outputGainDb = nan;
    std::array<float, fxvis::VisualModel::kMaxBands> hx{}, hy{};
    fxvis::eqLayoutHandles({10.0f, 10.0f, 8.0f, 8.0f}, m, hx, hy);
    CHECK(std::isfinite(hx[0]));
    CHECK(std::isfinite(hy[0]));
}
