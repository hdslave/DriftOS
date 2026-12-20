// PLAYBACK's GRID SNAP (PLY-004): with it on, every way of moving START / LOOP START / END lands on the drawn slice
// grid — a drag to the nearest grid point, a knob turn (coarse, SHIFT fine, a fast turn, zoomed or not) to the next
// grid point that way, END up to the sample end. With it off a knob turn keeps the catalogue's step.
#include "snapshot/Fixture.h"

#include "gui/core/Touch.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/widgets/WaveNav.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace
{
using enum hal::Control;
using enum hal::ControlEvent::Kind;

constexpr std::int64_t kFrames = 48000; // the default grid of 16: a point every 3000 frames
constexpr std::int64_t kGrid = kFrames / 16;

struct Playback
{
    gui::WaveOverview overview {.levels = {}, .frames = kFrames};
    gui::screens::SampleViews samples;
    snapshot::ShellFixture fx;
    std::uint16_t scope = 0;

    Playback()
    {
        samples.tracks[0] = {&overview, overview.frames};
        fx.views["samples"] = &samples;
        REQUIRE(fx.shell->open("track.menu"));
        fx.settle(1);
        REQUIRE(fx.shell->open("track.playback"));
        fx.settle(1);
        REQUIRE(fx.shell->state().selectedTrack == 1);
        scope = fx.shell->state().trackScope(1);
        fx.values.set("playback.length", scope, static_cast<float>(kFrames)); // as a load sets it
    }
    void knob(int n, int detents)
    {
        fx.shell->dispatch({Turn, hal::knob(n), static_cast<std::int16_t>(detents)}, ++fx.now);
    }
    void shift(bool down) { fx.shell->dispatch({down ? Press : Release, Shift}, ++fx.now); }
    float get(std::string_view key) const { return fx.values.get(key, scope); }
    std::int64_t start() const { return static_cast<std::int64_t>(get("playback.start")); }
    std::int64_t loopStart() const { return static_cast<std::int64_t>(get("playback.loopStart")); }
    std::int64_t end() const
    {
        const auto len = static_cast<std::int64_t>(get("playback.length"));
        return len > 0 ? std::min(kFrames, start() + len) : kFrames;
    }
    void touch(float x, float y, std::int16_t value)
    {
        hal::ControlEvent e;
        e.kind = Touch;
        e.control = Screen;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        e.value = value;
        fx.now += 10;
        fx.shell->dispatch(e, fx.now);
    }
};
} // namespace

TEST_CASE("snapshot.track_playback_gridsnap: GRID SNAP's rail toggle switches the track's flag",
          "[snapshot][playback]")
{
    Playback p;
    auto& shell = *p.fx.shell;
    shell.dispatch({Press, Shift}, ++p.fx.now); // SHIFT + push: the rail takes the rotary
    shell.dispatch({Press, SelectorPush}, ++p.fx.now);
    shell.dispatch({Release, SelectorPush}, ++p.fx.now);
    shell.dispatch({Release, Shift}, ++p.fx.now);
    REQUIRE(shell.focus().focused == 0);
    shell.dispatch({Turn, Selector, 3}, ++p.fx.now);
    REQUIRE(shell.focus().focused == 3); // GRID SNAP
    shell.dispatch({Press, SelectorPush}, ++p.fx.now);
    shell.dispatch({Release, SelectorPush}, ++p.fx.now);
    CHECK(p.get("playback.gridSnap") == 1.0f);
    shell.dispatch({Press, SelectorPush}, ++p.fx.now);
    shell.dispatch({Release, SelectorPush}, ++p.fx.now);
    CHECK(p.get("playback.gridSnap") == 0.0f);
}

TEST_CASE("snapshot.track_playback_gridsnap: knob turns of START / LOOP START / END step the grid",
          "[snapshot][playback]")
{
    Playback p;
    p.fx.values.set("playback.gridSnap", p.scope, 1.0f);
    p.fx.values.set("playback.loop", p.scope, 1.0f);

    SECTION("START: one point a detent either way, coarse and fine, from off the grid too")
    {
        p.knob(2, 1);
        CHECK(p.start() == kGrid);
        p.knob(2, 1);
        CHECK(p.start() == 2 * kGrid);
        p.knob(2, -1);
        CHECK(p.start() == kGrid);
        p.shift(true);
        p.knob(2, 1); // SHIFT: 1 frame a detent, still the next point
        CHECK(p.start() == 2 * kGrid);
        p.knob(2, -1);
        CHECK(p.start() == kGrid);
        p.shift(false);
        p.fx.values.set("playback.start", p.scope, 4000.0f); // set off the grid (snap turned on later)
        p.knob(2, 1);
        CHECK(p.start() == 2 * kGrid);
        p.fx.values.set("playback.start", p.scope, 4000.0f);
        p.knob(2, -1);
        CHECK(p.start() == kGrid);
        p.knob(2, -1);
        CHECK(p.start() == 0);
        p.knob(2, -1); // no point below 0: stays
        CHECK(p.start() == 0);
    }
    SECTION("A fast turn lands on the first point at or past its step, never between points")
    {
        p.knob(2, 20); // 20 × 441 = 8820 frames → 9000
        CHECK(p.start() == 3 * kGrid);
        p.knob(2, 100); // 44100 past 9000 → beyond the last START point (45000): the last one
        CHECK(p.start() == 15 * kGrid);
        p.knob(2, -14); // 6174 frames back → 38826 → 36000
        CHECK(p.start() == 12 * kGrid);
    }
    SECTION("Zoomed in, a turn still steps the grid")
    {
        p.fx.shell->dispatch({Turn, Selector, 6}, ++p.fx.now); // the rotary zooms the waveform
        p.knob(2, 1);
        CHECK(p.start() == kGrid);
        p.shift(true);
        p.knob(2, 1);
        p.shift(false);
        CHECK(p.start() == 2 * kGrid);
    }
    SECTION("LOOP START steps the grid from where it shows")
    {
        p.knob(2, 1);
        p.knob(2, 1); // START 6000; LOOP START shows at START
        REQUIRE(p.start() == 2 * kGrid);
        p.knob(3, 1);
        CHECK(p.loopStart() == 3 * kGrid);
        p.shift(true);
        p.knob(3, 1);
        p.shift(false);
        CHECK(p.loopStart() == 4 * kGrid);
        p.knob(3, -1);
        CHECK(p.loopStart() == 3 * kGrid);
        p.knob(3, -1);
        CHECK(p.loopStart() == p.start());
        p.knob(3, -1);
        CHECK(p.loopStart() == p.start());
    }
    SECTION("END steps the grid, reaches the sample end and never crosses START")
    {
        p.knob(4, -1);
        CHECK(p.end() == 15 * kGrid);
        p.shift(true);
        p.knob(4, -1);
        p.shift(false);
        CHECK(p.end() == 14 * kGrid);
        p.knob(4, 1);
        CHECK(p.end() == 15 * kGrid);
        p.knob(4, 1);
        CHECK(p.end() == kFrames);
        p.knob(4, 1); // no point past the sample end: stays
        CHECK(p.end() == kFrames);
        p.knob(2, 14); // START 6174 → 9000
        REQUIRE(p.start() == 3 * kGrid);
        p.knob(4, -100); // END back past START: the first point after START
        CHECK(p.end() == 4 * kGrid);
        p.knob(4, -1); // the next one down is START itself: stays
        CHECK(p.end() == 4 * kGrid);
    }
}

TEST_CASE("snapshot.track_playback_gridsnap: with GRID SNAP off a knob turn keeps its step", "[snapshot][playback]")
{
    Playback p;
    p.knob(2, 1);
    CHECK(p.start() == 441);
    p.shift(true);
    p.knob(2, 1);
    p.shift(false);
    CHECK(p.start() == 442);
    p.knob(4, -1);
    CHECK(p.get("playback.length") == static_cast<float>(kFrames - 441));
}

TEST_CASE("snapshot.track_playback_gridsnap: a dragged START flag lands on the nearest grid point",
          "[snapshot][playback]")
{
    Playback p;
    p.fx.values.set("playback.gridSnap", p.scope, 1.0f);
    // START at 0 is drawn at the plot's left edge (x 232); its handle sits 12 px right of it, in the top half.
    p.touch(244, 200, gui::touch::kDown);
    p.touch(244 + 1024.0f * 10000 / kFrames, 200, gui::touch::kDrag); // about frame 10000 → 9000
    p.touch(244 + 1024.0f * 10000 / kFrames, 200, gui::touch::kUp);
    CHECK(p.start() == 3 * kGrid);
}

TEST_CASE("snapshot.track_playback_gridsnap: dragging LOOP START and END uses only playable grid points",
          "[snapshot][playback]")
{
    Playback p;
    const bool custom = GENERATE(false, true);
    constexpr std::array<std::int64_t, 4> starts {0, 3900, 7800, 14000};
    gui::screens::SliceView slices;
    if (custom)
    {
        slices.starts = starts;
        slices.customPoints = true;
        p.fx.views["slices"] = &slices;
    }
    p.fx.values.set("playback.gridSnap", p.scope, 1.0f);
    p.fx.values.set("playback.loop", p.scope, 1.0f);
    p.fx.values.set("playback.start", p.scope, 5000.0f);
    p.fx.values.set("playback.loopStart", p.scope, 14000.0f);
    p.fx.values.set("playback.length", p.scope, 31000.0f);
    const auto x = [](float frame) { return 232.0f + 1024.0f * frame / static_cast<float>(kFrames); };
    const auto drag = [&](float from, float to) {
        p.touch(x(from), 450, gui::touch::kDown);
        p.touch(x(to), 450, gui::touch::kDrag);
        p.touch(x(to), 450, gui::touch::kUp);
    };
    const auto first = custom ? starts[2] : 2 * kGrid;

    SECTION("LOOP START stays in the region")
    {
        drag(14000, 2000);
        CHECK(p.loopStart() == first);
        drag(static_cast<float>(first), 45000);
        CHECK(p.loopStart() == (custom ? starts.back() : 11 * kGrid));
    }
    SECTION("END stays on the first grid point after START")
    {
        drag(36000, 2000);
        CHECK(p.end() == first);
    }
    SECTION("A short region with no loop marker on its grid keeps the existing value")
    {
        p.fx.values.set("playback.length", p.scope, 500.0f);
        p.fx.values.set("playback.loopStart", p.scope, 5100.0f);
        p.knob(3, -1);
        CHECK(p.loopStart() == 5100);
        p.knob(3, 1);
        CHECK(p.loopStart() == 5100);
    }
}

TEST_CASE("snapshot.track_playback: after panning, zoom keeps the new centre", "[snapshot][playback][wave-touch]")
{
    Playback p;
    const gui::WaveNav nav {gui::WaveformEditor::kOverview};
    const auto strip = nav.overview();
    const auto plus = nav.key(gui::WaveNav::Key::ZoomIn);
    const auto tap = [&](float x, float y) {
        p.touch(x, y, gui::touch::kDown);
        p.touch(x, y, gui::touch::kUp);
    };
    const auto zoom = [&] { tap(plus.x + plus.w / 2, plus.y + plus.h / 2); };
    const auto window = [&]() -> gui::RectF {
        for (const auto& c : p.fx.settle(1).commands())
            if (c.op == gui::DrawCmd::Op::Stroke && c.rect.y == strip.y + 2 && c.rect.h == strip.h - 4)
                return c.rect;
        return {};
    };
    const auto centre = [](gui::RectF r) { return r.x + r.w / 2; };
    const auto fromFraction = [&](float f) { return strip.x + 24 + (strip.w - 48) * f; };

    p.knob(2, 22); // the START flag takes the zoom anchor, near 20% of the sample
    zoom();
    zoom();
    REQUIRE(centre(window()) == Catch::Approx(fromFraction(22.0f * 441 / static_cast<float>(kFrames))).margin(2.0));
    const auto before = window();
    SECTION("Tapping outside the overview window")
    {
        tap(fromFraction(0.7f), strip.y + strip.h / 2);
    }
    SECTION("Dragging the overview window")
    {
        const float y = strip.y + strip.h / 2;
        p.touch(centre(before), y, gui::touch::kDown);
        p.touch(fromFraction(0.6f), y, gui::touch::kDrag);
        p.touch(fromFraction(0.6f), y, gui::touch::kUp);
    }
    SECTION("Dragging the waveform")
    {
        p.touch(1000, 306, gui::touch::kDown);
        p.touch(680, 306, gui::touch::kDrag);
        p.touch(680, 306, gui::touch::kUp);
    }
    const auto panned = window();
    REQUIRE(centre(panned) > centre(before) + 30);
    zoom();
    CHECK(window().w == Catch::Approx(panned.w / 2).margin(2.0));
    CHECK(centre(window()) == Catch::Approx(centre(panned)).margin(2.0));
}

TEST_CASE("snapshot.track_playback: ZERO SNAP puts markers on zero crossings, SHIFT leaves them free", "[snapshot][playback][zero]")
{
    std::vector<float> wave(static_cast<std::size_t>(kFrames));
    for (std::size_t i = 0; i < wave.size(); ++i)
        wave[i] = i / 100 % 2 == 0 ? 0.5f : -0.5f; // a crossing at every multiple of 100
    const void* channels[] = {wave.data()};
    Playback p;
    p.overview.data = channels;
    p.overview.channels = 1;
    p.fx.values.zeroSnap = true;

    p.knob(2, 1); // 441 → the next crossing up
    CHECK(p.start() == 500);
    p.knob(2, -1); // 59 → the next one down; frame 0 is the sample's own start
    CHECK(p.start() == 0);
    p.knob(2, 2);
    p.shift(true);
    p.knob(2, 1);
    p.shift(false);
    CHECK(p.start() == 901); // 882 → 900, then one frame
    p.knob(4, -1); // END = 48000 − 441 → 47500
    CHECK(p.end() % 100 == 0);

    // The END line, held in its middle rather than by its flag.
    const auto x = [](std::int64_t f) { return 232.0f + 1024.0f * static_cast<float>(f) / static_cast<float>(kFrames); };
    const auto end = p.end();
    p.touch(x(end) - 5, 300, gui::touch::kDown);
    p.touch(x(end) - 30, 300, gui::touch::kDrag); // a tap's drift
    p.touch(x(end) - 30, 300, gui::touch::kUp);
    CHECK(p.end() == end);
    p.fx.now += 1000;
    p.touch(x(end), 300, gui::touch::kDown);
    p.touch(x(30010), 300, gui::touch::kDrag);
    p.touch(x(30010), 300, gui::touch::kUp);
    CHECK(std::abs(p.end() - 30010) <= 110);
    CHECK(p.end() % 100 == 0);

    p.fx.values.set("playback.gridSnap", p.scope, 1.0f); // GRID SNAP decides while it is on
    p.knob(2, 1);
    CHECK(p.start() == kGrid);
}

TEST_CASE("snapshot.track_playback: a tapped flag is what the rotary zooms on, with none the middle of the screen",
          "[snapshot][playback][stock]")
{
    Playback p; // 48000 frames over the 1024 lpx of the plot from x 232
    const auto x = [](double f, double from, double window) { return 232.0f + 1024.0f * static_cast<float>((f - from) / window); };
    const auto rotary = [&](int detents) {
        p.fx.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(detents)}, ++p.fx.now);
        p.fx.settle();
    };
    const auto tap = [&](float at, float y) {
        p.fx.now += 1000;
        p.touch(at, y, gui::touch::kDown);
        p.touch(at, y, gui::touch::kUp);
    };
    const auto dragStartTo = [&](float from, float to) { // START's flag, in the top row
        p.fx.now += 1000;
        p.touch(from, 170, gui::touch::kDown);
        p.touch(to, 170, gui::touch::kDrag);
        p.touch(to, 170, gui::touch::kUp);
    };
    dragStartTo(x(0, 0, 48000) + 10, x(20000, 0, 48000) + 10);
    REQUIRE(std::abs(p.start() - 20000) <= 100);

    // It was dragged, so it is chosen; a tap lets go. x 4 about the middle: 18000 … 30000 is on the screen.
    tap(x(20000, 0, 48000) + 10, 170);
    rotary(4);
    dragStartTo(x(static_cast<double>(p.start()), 18000, 12000) + 10, x(24000, 18000, 12000) + 10);
    CHECK(std::abs(p.start() - 24000) <= 30);
    rotary(-4); // START (dragged) in the middle of the screen on the way out, all of it at x 1

    // END chosen by a tap: the zoom goes to it, the sample's own end stops the window.
    tap(x(48000, 0, 48000) - 20, 490);
    rotary(4);
    p.fx.now += 1000;
    p.touch(x(48000, 36000, 12000) - 20, 490, gui::touch::kDown);
    p.touch(x(42000, 36000, 12000) - 20, 490, gui::touch::kDrag);
    p.touch(x(42000, 36000, 12000) - 20, 490, gui::touch::kUp);
    CHECK(std::abs(p.end() - 42000) <= 30);
}

TEST_CASE("snapshot.track_playback: the zoom keys, UNDO and REDO stand beside the overview, a tap plays the region",
          "[snapshot][playback]")
{
    Playback p;
    std::vector<std::string> sent;
    p.fx.onCommand = [&](const gui::UiCommand& c) {
        sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " + std::to_string(c.c));
        return true;
    };
    const gui::WaveNav nav {gui::WaveformEditor::kOverview};
    using Key = gui::WaveNav::Key;
    const auto press = [&](Key k) {
        const auto r = nav.key(k);
        CHECK(r.right() <= 1264.5f);
        CHECK(r.w >= 72);
        p.touch(r.x + r.w / 2, r.y + r.h / 2, gui::touch::kDown);
        p.touch(r.x + r.w / 2, r.y + r.h / 2, gui::touch::kUp);
    };
    press(Key::Undo);
    p.shift(true);
    press(Key::Undo);
    p.shift(false);
    CHECK(sent == std::vector<std::string> {"wave.undo 0 0 0", "wave.redo 0 0 0"});
    press(Key::ZoomIn); // x 2 about the middle: 12000 … 36000
    sent.clear();
    p.fx.now += 1000;
    p.touch(700, 330, gui::touch::kDown);
    p.touch(700, 330, gui::touch::kUp);
    CHECK(sent == std::vector<std::string> {"wave.audition 0 0 48000"});
    p.fx.shell->back(); // and the screen silences what it started
    p.fx.settle();
    CHECK(sent.back() == "wave.stop 0 0 0");
}

namespace
{
// The overview's window as drawn (WaveformEditor::drawOverview): its 2-lpx frame inside the strip.
gui::RectF overviewWindow(snapshot::ShellFixture& fx, gui::RectF strip)
{
    fx.settle(1);
    for (const auto& c : fx.dl.commands())
        if (c.op == gui::DrawCmd::Op::Stroke && c.rect.y == strip.y + 2 && c.rect.h == strip.h - 4 &&
            c.rect.x >= strip.x && c.rect.right() <= strip.right() + 1)
            return c.rect;
    return {-1, 0, 0, 0};
}
} // namespace

TEST_CASE("snapshot.track_playback: the overview brings the window to the finger and drags it, inside the sample",
          "[snapshot][playback][wave-touch]")
{
    Playback p;
    const auto strip = gui::WaveNav {gui::WaveformEditor::kOverview}.overview();
    const float ix = strip.x + 24, iw = strip.w - 48; // the strip's plot
    const auto window = [&] { return overviewWindow(p.fx, strip); };
    REQUIRE(window().w == Catch::Approx(iw).margin(1.0)); // all of the sample
    p.fx.shell->dispatch({Turn, Selector, 4}, ++p.fx.now); // x 4 (where to is the zoom tests' business)
    auto w = window();
    REQUIRE(w.w == Catch::Approx(iw / 4).margin(1.0));

    REQUIRE(w.x > ix + iw * 0.5f); // zoomed onto END (LENGTH changed last): the window is at the right
    // A touch off the window brings it to the finger at once, before the lift.
    const float at = ix + iw * 0.3f;
    p.fx.now += 1000;
    p.touch(at, strip.y + strip.h / 2, gui::touch::kDown);
    w = window();
    CHECK(w.x + w.w / 2 == Catch::Approx(at).margin(2.0));
    // Dragged, it follows the finger 1:1, and stops with its edge on the sample's start.
    p.touch(at + 60, strip.y + strip.h / 2, gui::touch::kDrag);
    CHECK(window().x + window().w / 2 == Catch::Approx(at + 60).margin(2.0));
    p.touch(strip.x - 150, strip.y + strip.h / 2, gui::touch::kDrag);
    CHECK(window().x == Catch::Approx(ix).margin(2.0));
    p.touch(at + 60, strip.y + strip.h / 2, gui::touch::kDrag); // back where it was: the window too, no dead zone
    CHECK(window().x + window().w / 2 == Catch::Approx(at + 60).margin(2.0));
    p.touch(at + 60, strip.y + strip.h / 2, gui::touch::kUp);

    // A touch inside the window takes hold of it where it is: no jump.
    const auto before = window();
    p.fx.now += 1000;
    p.touch(before.x + before.w / 2 + 20, strip.y + strip.h / 2, gui::touch::kDown);
    CHECK(window().x == Catch::Approx(before.x).margin(0.5));
    p.touch(before.x + before.w / 2 + 20, strip.y + strip.h / 2, gui::touch::kUp);
    CHECK(window().x == Catch::Approx(before.x).margin(0.5));
}

TEST_CASE("snapshot.track_playback: a sideways drag pans the zoomed waveform past the tap drift, then 1:1",
          "[snapshot][playback][wave-touch]")
{
    Playback p; // the plot: 1024 lpx from x 232
    const auto strip = gui::WaveNav {gui::WaveformEditor::kOverview}.overview();
    const float ix = strip.x + 24, iw = strip.w - 48;
    const auto window = [&] { return overviewWindow(p.fx, strip); };
    p.fx.shell->dispatch({Turn, Selector, 4}, ++p.fx.now); // x 4 onto END (LENGTH changed last): START off screen
    const float x0 = window().x;
    const float perLpx = iw / 4 / 1024; // overview lpx per lpx of the plot at x 4

    p.fx.now += 1000;
    p.touch(700, 330, gui::touch::kDown);
    p.touch(730, 330, gui::touch::kDrag); // within the drift of a tap on the resistive panel: the view stays
    CHECK(window().x == Catch::Approx(x0).margin(0.5));
    p.touch(760, 330, gui::touch::kDrag); // past it: a pan, by the step that crossed it
    const float x1 = window().x;
    CHECK(x1 == Catch::Approx(x0 - 30 * perLpx).margin(1.0));
    p.touch(860, 330, gui::touch::kDrag); // from here on 1:1: the waveform follows the finger, the window goes back
    CHECK(window().x == Catch::Approx(x1 - 100 * perLpx).margin(1.0));

    p.touch(860, 330, gui::touch::kUp);

    // Pushed against the sample's end the window stops there, and turns back with the finger at once.
    p.fx.now += 1000;
    p.touch(ix + iw * 0.85f, strip.y + strip.h / 2, gui::touch::kDown); // the overview: near the end
    p.touch(ix + iw * 0.85f, strip.y + strip.h / 2, gui::touch::kUp);
    REQUIRE(window().right() < ix + iw - 10);
    p.fx.now += 1000;
    p.touch(900, 330, gui::touch::kDown);
    p.touch(850, 330, gui::touch::kDrag);
    p.touch(500, 330, gui::touch::kDrag); // 350 lpx: further than the sample goes
    const float atEnd = window().x;
    CHECK(window().right() == Catch::Approx(ix + iw).margin(1.0));
    p.touch(540, 330, gui::touch::kDrag);
    CHECK(window().x == Catch::Approx(atEnd - 40 * perLpx).margin(1.0));
    p.touch(540, 330, gui::touch::kUp);
}
