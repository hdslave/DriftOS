// The wave screens' shared touch layer (gui/widgets/WaveTouch.h) and ZERO SNAP (base/ZeroCrossing.h): a tap that drifts
// on the resistive glass moves nothing, a line in hand follows without a jump, and snapping lands on crossings.
#include "base/ZeroCrossing.h"
#include "gui/widgets/WaveNav.h"
#include "gui/widgets/WaveTouch.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <vector>

using gui::WaveTouch;
using Act = gui::WaveTouch::Act;

TEST_CASE("wave touch: a tap that drifts 30 panel pixels leaves the line under it alone", "[wave-touch]")
{
    WaveTouch t;
    const std::array<WaveTouch::Line, 2> lines {{{4, 300}, {5, 320}}};
    t.down(312, 200, 1000, lines, true);
    CHECK(t.drag(330, 190, 1030).act == Act::None); // 18 lpx, then back
    CHECK(t.drag(300, 205, 1060).act == Act::None);
    const auto out = t.up(1090);
    CHECK(out.act == Act::Tap);
    CHECK(out.x == 312); // the touch point, not the last reading
    CHECK(out.line == 5); // the nearest line
}

TEST_CASE("wave touch: a rested finger takes the line where it is, a quick drag follows the finger", "[wave-touch]")
{
    WaveTouch t;
    const std::array<WaveTouch::Line, 1> line {{{2, 300}}};
    SECTION("held: the drift of the wait is not added")
    {
        t.down(310, 200, 0, line, true);
        CHECK(t.drag(318, 200, 100).act == Act::None);
        CHECK_FALSE(t.tick(150));
        CHECK(t.waiting());
        CHECK(t.tick(161)); // a frame completes the hold without another reading
        CHECK(t.held() == 2);
        CHECK(t.drag(330, 200, 200).act == Act::None); // the finger is still settling
        const auto a = t.drag(334, 200, 210);
        CHECK(a.act == Act::Move);
        CHECK(a.line == 2);
        CHECK(a.x == 304); // only what goes past the settling, so it does not jump
        CHECK(t.drag(344, 200, 220, true).x == Catch::Approx(305.25)); // SHIFT: an eighth
        CHECK(t.up(240).act == Act::Release);
        CHECK(t.idle());
    }
    SECTION("held and let go: a slow tap, the line stays")
    {
        t.down(310, 200, 0, line, true);
        CHECK(t.tick(200));
        CHECK(t.drag(300, 200, 260).act == Act::None);
        CHECK(t.drag(319, 200, 300).act == Act::None);
        const auto out = t.up(400);
        CHECK(out.act == Act::Tap);
        CHECK(out.x == 310);
    }
    SECTION("travelled: the line keeps its distance from the touch point")
    {
        t.down(310, 200, 0, line, true);
        CHECK(t.drag(345, 200, 20).act == Act::None);
        CHECK(t.drag(360, 200, 30).x == 350);
        CHECK(t.drag(400, 200, 40).x == 390);
    }
}

TEST_CASE("wave touch: a grip has its line in hand from the touch on, and a tap on it moves nothing", "[wave-touch]")
{
    WaveTouch t;
    const WaveTouch::Line line {3, 300};
    SECTION("the line comes to the finger once it has gone further than a tap drifts")
    {
        t.grip(330, 200, 0, line); // the grip is wide: the finger need not be on the line
        CHECK(t.held() == 3);
        CHECK(t.drag(370, 200, 20).act == Act::None);
        const auto a = t.drag(374, 200, 30);
        CHECK(a.act == Act::Move);
        CHECK(a.line == 3);
        CHECK(a.x == 344);
        CHECK(t.drag(390, 200, 40, true).x == 346); // SHIFT: an eighth
        CHECK(t.drag(346, 200, 50).x == 302);       // it follows back too
        CHECK(t.up(300).act == Act::Release);
    }
    SECTION("a touch that drifted 25 panel pixels is a tap, however long it lasted")
    {
        const double held = GENERATE(60.0, 190.0, 800.0);
        t.grip(330, 200, 0, line);
        CHECK(t.drag(290, 200, held / 2).act == Act::None);
        CHECK(t.drag(370, 200, held * 0.75).act == Act::None);
        CHECK(t.up(held).act == Act::Tap);
    }
}

TEST_CASE("wave touch: sideways pans, two taps are a double tap", "[wave-touch]")
{
    WaveTouch t;
    t.down(600, 200, 0, {}, true);
    CHECK(t.drag(620, 210, 10).act == Act::None);
    const auto pan = t.drag(650, 210, 20);
    CHECK(pan.act == Act::Pan);
    CHECK(pan.dx == 30);
    CHECK(t.up(30).act == Act::None);

    t.down(600, 200, 0, {}, false); // not here
    CHECK(t.drag(700, 300, 10).act == Act::None);
    t.cancel();
    t.down(600, 200, 1000, {}, true);
    CHECK(t.up(1050).act == Act::Tap);
    t.down(610, 200, 1200, {}, true);
    CHECK(t.up(1250).act == Act::DoubleTap);
    t.down(610, 200, 1400, {}, true);
    CHECK(t.up(1450).act == Act::Tap); // a third one starts again
}

TEST_CASE("wave touch: the overview moves the view by its window and zooms by its ends", "[wave-touch]")
{
    constexpr gui::RectF strip {0, 0, 1048, 40}; // its plot: x 24 … 1024
    constexpr std::int64_t frames = 100000;
    gui::OverviewTouch o;
    gui::WaveView v;
    CHECK_FALSE(o.down(strip, 100, 60, v));
    REQUIRE(o.down(strip, 1030, 20, v)); // the right end, with the whole sample shown
    o.drag(530, v, frames, 1000);
    CHECK(v.zoomX == Catch::Approx(2.0).margin(0.03));
    CHECK(v.centre == Catch::Approx(0.25).margin(0.01));
    o.up();
    CHECK_FALSE(o.held());
    REQUIRE(o.down(strip, 274, 20, v)); // the middle of the window
    o.drag(474, v, frames, 1000);
    CHECK(v.centre == Catch::Approx(0.45).margin(0.01));
    o.drag(5000, v, frames, 1000);
    CHECK(v.centre == Catch::Approx(1.0 - 0.5 / v.zoomX));
    o.up();
    REQUIRE(o.down(strip, 100, 20, v)); // off the window: it comes to the finger
    CHECK(v.centre == Catch::Approx(0.5 / v.zoomX));
}

TEST_CASE("wave touch: zooming about a frame keeps it where it is on the screen", "[wave-touch]")
{
    constexpr std::int64_t frames = 1000000;
    gui::WaveView v {4, 1, 0.5};
    gui::WaveformModel m;
    m.frames = frames;
    constexpr gui::RectF plot {0, 0, 1000, 100};
    v.apply(m);
    const float before = gui::WaveformEditor::xOf(m, plot, 420000);
    v.zoomAbout(2, 420000, frames, 1000);
    v.apply(m);
    CHECK(v.zoomX == 8);
    CHECK(gui::WaveformEditor::xOf(m, plot, 420000) == Catch::Approx(before).margin(0.5));
    v.zoomAbout(1e9, 420000, frames, 1000);
    CHECK(v.zoomX == 1000); // one frame a lpx at most
    v.show(200000, 300000, frames, 1000);
    v.apply(m);
    CHECK(gui::WaveformEditor::xOf(m, plot, 200000) >= 0);
    CHECK(gui::WaveformEditor::xOf(m, plot, 300000) <= 1000);
}

TEST_CASE("ZERO SNAP: the nearest crossing for a touch, the next one for a turn", "[wave-touch][zero]")
{
    // 100 Hz at 44.1 kHz: a crossing every 220.5 frames, so frame 0, 221, 441, 662 …
    std::vector<float> l(4410), r(4410);
    for (std::size_t i = 0; i < l.size(); ++i)
    {
        l[i] = std::sin(static_cast<float>(i) * 6.28318531f * 100.0f / 44100.0f);
        r[i] = l[i] * 0.5f;
    }
    const void* data[] = {l.data(), r.data()};
    const gui::WaveOverview o {.levels = {}, .frames = 4410, .data = data, .channels = 2};
    const auto near = gui::zeroNear(&o, 44100, 500);
    CHECK(std::abs(near - 441) <= 1);
    CHECK(gui::onZero(&o, near));
    CHECK(std::abs(gui::zeroNear(&o, 44100, 600) - 662) <= 1);
    CHECK(gui::zeroNear(&o, 44100, near) == near);
    CHECK(std::abs(gui::zeroNext(&o, 44100, 450, true) - 662) <= 1); // up: never back to 441
    CHECK(std::abs(gui::zeroNext(&o, 44100, 650, false) - 441) <= 1);
    CHECK(gui::zeroNear(&o, 44100, 0) == 0); // the sample's own ends stay
    CHECK(gui::zeroNear(&o, 44100, 4410) == 4410);

    const gui::WaveOverview levelsOnly {.levels = {}, .frames = 4410};
    CHECK(gui::zeroNear(&levelsOnly, 44100, 500) == 500);
    CHECK(gui::zeroNear(nullptr, 44100, 500) == 500);
    CHECK_FALSE(gui::onZero(&levelsOnly, 441));
}

TEST_CASE("ZERO SNAP: silence counts as zero and a constant level has no crossing", "[zero]")
{
    const auto silence = [](std::int64_t) { return 0.0f; };
    const auto level = [](std::int64_t) { return 0.3f; };
    const auto step = [](std::int64_t i) { return i < 50 ? 0.3f : -0.3f; };
    CHECK(base::zero::nearest(100, 40, 20, silence) == 40);
    CHECK(base::zero::nearest(100, 40, 200, level) == 40);
    CHECK(base::zero::nearest(100, 40, 10, step) == 50);
    CHECK(base::zero::nearest(100, 40, 9, step) == 40);
    CHECK(base::zero::next(100, 40, true, 200, step) == 50);
    CHECK(base::zero::next(100, 40, false, 200, step) == 0); // none before the sample's start: there
    CHECK(base::zero::next(100, 60, true, 200, step) == 100); // … or its end
    CHECK(base::zero::next(100, 60, true, 10, step) == 60);
    CHECK(base::zero::nearest(100, 400, 5, level) == 99);
    CHECK(base::zero::nearest(0, 40, 5, level) == 40);
}

TEST_CASE("wave view: the rotary and the zoom keys go to the chosen frame, or keep the middle", "[wave-touch]")
{
    gui::WaveView v;
    v.zoomOn(4, 1000, 48000, 1000); // near the start: the window stops at it
    CHECK(v.zoomX == 4);
    CHECK(v.centre == Catch::Approx(0.125));
    v.zoomOn(0.5, 30000, 48000, 1000);
    CHECK(v.zoomX == 2);
    CHECK(v.centre == Catch::Approx(30000.0 / 48000.0));
    v.zoomOn(2, -1, 48000, 1000);
    CHECK(v.centre == Catch::Approx(30000.0 / 48000.0));
    v.zoomOn(1e9, -1, 48000, 1000);
    CHECK(v.zoomX == 48); // a frame a lpx
    v.zoomOn(1e-9, -1, 48000, 1000);
    CHECK(v.zoomX == 1);
    CHECK(v.centre == 0.5);
}

TEST_CASE("wave nav: a zoom key repeats while held, UNDO acts once, each key is finger sized", "[wave-touch]")
{
    using Key = gui::WaveNav::Key;
    for (const bool undo : {true, false})
    {
        gui::WaveNav nav {{328, 480, 936, 60}, undo};
        CHECK(nav.overview().x == 328);
        CHECK(nav.key(undo ? Key::Undo : Key::ZoomIn).right() == Catch::Approx(1264));
        for (int k = 1; k <= (undo ? 3 : 2); ++k)
        {
            const auto r = nav.key(static_cast<Key>(k));
            CHECK(r.w >= 72); // 45 panel pixels
            CHECK(nav.down(r.x + 1, r.y + 1, 0) == static_cast<Key>(k));
            nav.up();
        }
        CHECK(nav.down(400, 500, 0) == Key::None);
    }
    gui::WaveNav nav {{328, 480, 936, 60}};
    const auto in = nav.key(Key::ZoomIn), undo = nav.key(Key::Undo);
    CHECK(nav.down(in.x + 5, in.y + 5, 1000) == Key::ZoomIn);
    CHECK(nav.held());
    CHECK(nav.tick(1399) == Key::None);
    CHECK(nav.tick(1400) == Key::ZoomIn);
    CHECK(nav.tick(1401) == Key::None);
    CHECK(nav.tick(1560) == Key::ZoomIn);
    nav.up();
    CHECK(nav.tick(9000) == Key::None);
    CHECK(nav.down(undo.x + 5, undo.y + 5, 10000) == Key::Undo);
    CHECK_FALSE(nav.held());
    CHECK(nav.tick(20000) == Key::None);
}

TEST_CASE("wave keys: a row's keys fill it, groups stand further apart", "[wave-touch]")
{
    const gui::RectF row {16, 476, 1248, 72};
    const std::uint32_t groups = 1u << 3 | 1u << 5 | 1u << 7;
    for (int i = 1; i < 9; ++i)
        CHECK(gui::waveKeyCell(row, i, 9, groups).x - gui::waveKeyCell(row, i - 1, 9, groups).right() ==
              Catch::Approx((groups >> i & 1u) != 0 ? 20.0f : 8.0f).margin(0.01));
    CHECK(gui::waveKeyCell(row, 0, 9, groups).x == row.x);
    CHECK(gui::waveKeyCell(row, 8, 9, groups).right() == Catch::Approx(row.right()));
    CHECK(gui::waveKeyCell(row, 0, 9, groups).w > 120);
}
