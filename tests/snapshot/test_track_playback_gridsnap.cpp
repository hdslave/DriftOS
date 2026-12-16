// PLAYBACK's GRID SNAP (PLY-004): with it on, every way of moving START / LOOP START / END lands on the drawn slice
// grid — a drag to the nearest grid point, a knob turn (coarse, SHIFT fine, a fast turn, zoomed or not) to the next
// grid point that way, END up to the sample end. With it off a knob turn keeps the catalogue's step.
#include "snapshot/Fixture.h"

#include "gui/core/Touch.h"
#include "gui/screens/playback/SampleView.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>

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
    p.touch(244 + 944.0f * 10000 / kFrames, 200, gui::touch::kDrag); // about frame 10000 → 9000
    p.touch(244 + 944.0f * 10000 / kFrames, 200, gui::touch::kUp);
    CHECK(p.start() == 3 * kGrid);
}
