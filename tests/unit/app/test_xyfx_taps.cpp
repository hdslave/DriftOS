// XY FX's effect list under a finger on the SP-16's resistive panel: the finger wanders while it rests and as it lifts,
// so a tap must still pick the effect it went down on, and a real drag must still scroll the list. The touches go
// through GuiHost as the panel sends them: down, a move for each new position, up.
#include "app/GuiHost.h"
#include "edit/CommandBus.h"
#include "gui/core/Touch.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <initializer_list>
#include <utility>

TEST_CASE("a tap on XY FX's effect list that wanders as a finger does on the unit's panel still picks its effect",
          "[app][xyfx]")
{
    using TouchKind = hal::TouchEvent::Kind;
    edit::CommandBus bus;
    app::GuiHost host(bus, nullptr, "");
    auto& shell = host.shell();
    double now = 1000;
    gui::DrawList dl;
    const auto draw = [&] {
        now += 300;
        dl.clear();
        shell.frame(dl, now);
    };
    const auto point = [](float coord) { return static_cast<int>(std::lround(coord / gui::touch::kToCanvas)); };
    // Down at the first point, a move to each later one, up at the last (canvas lpx; the panel's points are lpx / 1.6).
    const auto path = [&](std::initializer_list<std::pair<float, float>> points) {
        auto it = points.begin();
        host.touch({TouchKind::Down, point(it->first), point(it->second)}, ++now);
        for (++it; it != points.end(); ++it)
            host.touch({TouchKind::Move, point(it->first), point(it->second)}, ++now);
        const auto last = *(points.end() - 1);
        host.touch({TouchKind::Up, point(last.first), point(last.second)}, ++now);
        draw();
    };
    const auto effect = [&] { return static_cast<int>(std::lround(host.router().values().get("xy.effect", 0))); };
    REQUIRE(shell.open("xyfx"));
    for (int frame = 0; frame < 4; ++frame) // past the screen's opening transition
        draw();
    REQUIRE(shell.current().id == "xyfx");
    REQUIRE(effect() == 0); // FILTER
    SECTION("LIMIT toggles independently of HOLD and STRIP")
    {
        auto& values = host.router().values();
        REQUIRE(values.get("xy.limiter", 0) == 1.0f);
        path({{1020, 558}});
        CHECK(values.get("xy.limiter", 0) == 0.0f);
        CHECK(values.get("xy.hold", 0) == 0.0f);
        CHECK(values.get("xy.strip", 0) == 0.0f);
        path({{1020, 558}});
        CHECK(values.get("xy.limiter", 0) == 1.0f);
    }
    SECTION("TRACKS edits the pad grid without touching the effect or changing XFADER")
    {
        const auto tracks = [&] { return host.router().values().get("xy.tracks", 0); };
        const auto bypass = [&] { return host.router().values().get("xy.bypass", 0); };
        REQUIRE(tracks() == -1.0f);
        REQUIRE(bypass() == 0.0f);
        path({{1000, 222}});
        path({{320, 512}}); // bottom left, track 1
        CHECK(tracks() == 1.0f);
        path({{760, 296}}); // top right, track 16
        CHECK(tracks() == 32769.0f);
        path({{784, 222}}); // BYPASS keeps the custom selection
        CHECK(bypass() == 1.0f);
        CHECK(tracks() == 32769.0f);
        path({{780, 588}});
        path({{1000, 222}});
        path({{784, 222}});
        CHECK(bypass() == 0.0f);
        CHECK(tracks() == 32769.0f);
        path({{320, 512}});
        CHECK(tracks() == 32768.0f);
        path({{492, 222}});
        CHECK(tracks() == -2.0f);
        path({{636, 222}});
        CHECK(tracks() == -3.0f);
        path({{784, 222}});
        CHECK(bypass() == 1.0f);
        CHECK(tracks() == -3.0f);
        path({{784, 222}});
        CHECK(bypass() == 0.0f);
        CHECK(tracks() == -3.0f);
        path({{784, 222}});
        path({{350, 222}}); // a new assignment leaves bypass
        CHECK(bypass() == 0.0f);
        CHECK(tracks() == -1.0f);
        CHECK(host.router().values().get("xy.x", 0) == 0.5f);
        CHECK(host.router().values().get("xy.y", 0) == 0.5f);
        CHECK(host.router().values().get("xy.touch", 0) == 0.0f);
        CHECK(effect() == 0);
        path({{780, 588}}); // DONE restores the live pad
        path({{320, 512}});
        CHECK(host.router().values().get("xy.x", 0) < 0.2f);
        CHECK(tracks() == -1.0f);
    }
    // The list's rows are x 24…240, 44 lpx tall, one every 48 lpx from y 184, nine of them in view: row 2 (REVERB) is
    // y 280…324, row 4 (PHASER) 376…420, row 6 (DISTORTION) 472…516. The pad starts at x 264.
    SECTION("a tap that wanders 16 lpx (10 px) down its row picks it")
    {
        path({{120, 288}, {120, 296}, {128, 304}});
        CHECK(effect() == 2);
    }
    SECTION("a tap that wanders 24 px down and lifts below its row picks the row it went down on")
    {
        path({{96, 384}, {100, 400}, {104, 416}, {104, 422}}); // 38 lpx; the lift is 2 lpx under PHASER's row
        CHECK(effect() == 4);
    }
    SECTION("a tap whose lift wanders past its row's right end picks it")
    {
        path({{232, 296}, {240, 296}, {256, 300}}); // the row ends at 240
        CHECK(effect() == 2);
    }
    SECTION("on a scrolled list a wandering tap picks its row and leaves the list where it was")
    {
        path({{120, 600}, {120, 400}, {120, 360}}); // 240 lpx up: five rows, LO-FI (5) now in the top row
        REQUIRE(effect() == 0);
        path({{120, 192}, {120, 216}, {124, 224}}); // 32 lpx down on the top row
        CHECK(effect() == 5);
        path({{120, 248}, {120, 248}}); // the second row is still DISTORTION (6)
        CHECK(effect() == 6);
    }
    SECTION("past 40 lpx up or down the touch scrolls the list and picks nothing")
    {
        path({{120, 496}, {120, 472}, {120, 448}}); // 48 lpx up: one row
        CHECK(effect() == 0);
        path({{120, 200}, {120, 200}}); // the top row is now DELAY (1)
        CHECK(effect() == 1);
    }
    SECTION("a slide along its row still picks it; a slide off the list onto the pad picks nothing")
    {
        path({{48, 296}, {128, 296}, {200, 300}});
        CHECK(effect() == 2);
        path({{120, 392}, {200, 392}, {296, 392}}); // PHASER's row, lifted 56 lpx past its right end
        CHECK(effect() == 2);
    }
    SECTION("a slide left off its row toward the bezel still picks it (the panel ends first)")
    {
        // The pick zone runs 40 lpx past each end of the row (x 24…240); left of it the slop reaches x −16, off the
        // panel, so a leftward slide can never leave the zone the way a rightward one onto the pad can.
        path({{120, 296}, {48, 296}, {8, 296}});
        CHECK(effect() == 2);
    }
}
