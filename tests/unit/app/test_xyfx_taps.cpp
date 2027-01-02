// XY FX's effect list under a finger on the SP-16's resistive panel: the finger wanders while it rests and as it lifts,
// so a tap must still pick the effect it went down on, and a real drag must still scroll the list. The touches go
// through GuiHost as the panel sends them: down, a move for each new position, up.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "edit/CommandBus.h"
#include "gui/core/Touch.h"
#include "gui/screens/xyfx/XyFxView.h"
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
        path({{1020, 566}}); // lower edge of the taller button
        CHECK(values.get("xy.limiter", 0) == 0.0f);
        CHECK(values.get("xy.hold", 0) == 0.0f);
        CHECK(values.get("xy.strip", 0) == 0.0f);
        path({{1020, 558}});
        CHECK(values.get("xy.limiter", 0) == 1.0f);
    }
    SECTION("both generators have an independent ECHO row below their existing options")
    {
        const auto* v = static_cast<const gui::screens::XyFxView*>(host.router().view(gui::screens::kXyFxView));
        REQUIRE(v);
        path({{120, 600}, {120, 264}}); // seven rows up
        for (int i : {12, 13})
        {
            path({{120, 444.0f + 48.0f * (i - 12)}});
            REQUIRE(effect() == i);
            CHECK(v->option(i, 2) == 0);
            path({{1100, 414}});
            CHECK(v->option(i, 2) == 1);
            CHECK(v->option(i, 0) == 0);
            CHECK(v->option(i, 1) == 0);
            CHECK(v->option(12, 2) == 1);
        }
        path({{1008, 414}});
        CHECK(v->option(13, 2) == 0);
        CHECK(v->option(12, 2) == 1);
    }
    SECTION("MARBLE is accessible by touch and the selector without altering the other buttons")
    {
        auto& values = host.router().values();
        const auto shows = [&](std::string_view text) {
            for (const auto& c : dl.commands())
                if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
                    return true;
            return false;
        };
        CHECK_FALSE(shows("GRAVITY"));
        path({{1110, 618}}); // initially the entire row opens MARBLE
        REQUIRE(values.get("xy.marble", 0) == 1);
        CHECK(shows("GRAVITY"));
        CHECK(values.get("xy.gravity", 0) == 0);
        path({{1110, 618}}); // the same spot now hits GRAVITY
        CHECK(values.get("xy.gravity", 0) == 1);
        path({{1110, 618}});
        CHECK(values.get("xy.gravity", 0) == 2);
        CHECK(shows("ZERO"));
        path({{1110, 618}});
        CHECK(values.get("xy.gravity", 0) == 0);
        CHECK_FALSE(shows("ZERO"));
        path({{1060, 590}});
        CHECK(values.get("xy.gravity", 0) == 1);
        shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, ++now);
        CHECK(values.get("xy.gravity", 0) == 2);
        path({{952, 618}});
        CHECK_FALSE(shows("GRAVITY"));
        CHECK(values.get("xy.marble", 0) == 0);
        CHECK(values.get("xy.gravity", 0) == 0);
        CHECK(values.get("xy.hold", 0) == 0);
        CHECK(values.get("xy.limiter", 0) == 1);
        CHECK(values.get("xy.strip", 0) == 0);
        shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, ++now);
        REQUIRE(values.get("xy.marble", 0) == 1);
        hal::ControlEvent turn {hal::ControlEvent::Kind::Turn, hal::Control::Selector};
        turn.value = 1;
        shell.dispatch(turn, ++now);
        for (int expected : {1, 2, 0})
        {
            shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, ++now);
            CHECK(values.get("xy.gravity", 0) == expected);
        }
    }
    SECTION("one BYPASS tap resumes even if an empty assignment and bypass were both saved")
    {
        auto& values = host.router().values();
        values.set("xy.tracks", 0, 0.0f);
        values.set("xy.bypass", 0, 1.0f);
        path({{1000, 222}});
        path({{784, 222}});
        CHECK(values.get("xy.bypass", 0) == 0.0f);
        CHECK(values.get("xy.tracks", 0) == -1.0f);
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

TEST_CASE("XY FX sends pad flicks and gravity drops to the engine and follows their motion", "[app][xyfx][marble]")
{
    using K = hal::TouchEvent::Kind;
    edit::CommandBus bus;
    app::EngineHost engine(2, 0, 44100.0);
    app::GuiHost host(bus, &engine, {});
    auto& values = host.router().values();
    auto& xy = engine.engine().xyFx();
    gui::DrawList dl;
    double now = 1000.0;
    const auto frame = [&](int blocks) {
        engine::AudioIO io;
        io.frames = blocks * engine::kBlockFrames;
        engine.engine().process(io);
        now += 50;
        host.router().frame(now);
        dl.clear();
        host.shell().frame(dl, now);
    };
    REQUIRE(host.shell().open("xyfx"));
    for (int i = 0; i < 10; ++i)
        frame(1);
    const auto sample = [&](K kind, int x, int y, int ms) {
        // Different panel times even if the GUI drains the events in a single frame.
        host.touch({kind, x, y, 0, ms * 1'000'000LL}, now);
    };
    enum class Mode { Direct, Marble, Gravity, Zero };
    const auto mode = GENERATE(Mode::Direct, Mode::Marble, Mode::Gravity, Mode::Zero);
    const bool enabled = mode != Mode::Direct;
    if (enabled)
    {
        sample(K::Down, 637, 367, 100);
        sample(K::Up, 637, 367, 110);
        if (mode == Mode::Zero)
        {
            for (int ms : {120, 150})
            {
                sample(K::Down, 675, 375, ms);
                sample(K::Up, 675, 375, ms + 10);
            }
            REQUIRE(values.get("xy.gravity", 0) == 2);
        }
        if (mode == Mode::Gravity) // drop a stationary touch without inventing sideways motion
        {
            sample(K::Down, 675, 375, 120);
            sample(K::Up, 675, 375, 130);
            REQUIRE(values.get("xy.gravity", 0) == 1);
            sample(K::Down, 300, 180, 150);
            frame(16);
            const auto start = xy.y();
            const auto column = xy.x();
            sample(K::Up, 300, 180, 300);
            frame(32);
            CHECK(xy.rolling());
            CHECK(xy.y() < start);
            CHECK(xy.x() == column);
            sample(K::Down, 171, 388, 350); // rim touches both walls at the lower left
            frame(16);
            CHECK_FALSE(xy.rolling());
            CHECK(xy.x() == 0.0f);
            CHECK(xy.y() == 0.0f);
            REQUIRE(host.shell().open("home"));
            frame(16);
            CHECK_FALSE(xy.rolling());
            return;
        }
    }
    sample(K::Down, 260, 280, 200);
    frame(16);
    REQUIRE(xy.engaged());
    sample(K::Move, 300, 260, 245);
    sample(K::Move, 330, 245, 280);
    const float x = values.get("xy.x", 0), y = values.get("xy.y", 0);
    SECTION("lift while moving")
    {
        sample(K::Up, 330, 245, 285);
        frame(32);
        CHECK(xy.rolling() == enabled);
        if (enabled)
        {
            CHECK(xy.x() > x);
            CHECK(xy.y() > y);
            CHECK(xy.releaseMs() == 1500);
            CHECK(values.get("xy.x", 0) == xy.x());
            CHECK(values.get("xy.y", 0) == xy.y());
            const float after = xy.x();
            frame(32);
            CHECK(xy.x() > after);
            CHECK(xy.engaged() == (mode == Mode::Zero)); // only ZERO sustains itself
        }
        else
            CHECK(xy.x() == x);
        sample(K::Down, 210, 320, 400);
        sample(K::Move, 215, 322, 415); // lift wobble after catching the previous stroke
        sample(K::Up, 215, 322, 425);
    }
    SECTION("rest before lifting")
    {
        sample(K::Up, 330, 245, 490);
    }
    SECTION("leave without lifting")
    {
        REQUIRE(host.shell().open("home"));
    }
    frame(16);
    CHECK(values.get("xy.touch", 0) == 0);
    CHECK_FALSE(xy.rolling());
}

TEST_CASE("XY FX measures the last part of a flick even with a dense panel stream", "[app][xyfx][marble]")
{
    using K = hal::TouchEvent::Kind;
    edit::CommandBus bus;
    app::EngineHost engine(12, 4, 44100.0, app::EngineHost::ChannelMap::UnitCodecs);
    app::GuiHost host(bus, &engine, {});
    auto& values = host.router().values();
    auto& xy = engine.engine().xyFx();
    gui::DrawList dl;
    const auto frame = [&](int ms) {
        engine::AudioIO io;
        io.frames = engine::kBlockFrames;
        for (int i = 0; i < 12; ++i)
            engine.engine().process(io);
        host.router().frame(ms);
        dl.clear();
        host.shell().frame(dl, ms);
    };
    const auto sample = [&](K kind, int x, int y, int ms) {
        host.touch({kind, x, y, 0, ms * 1'000'000LL}, ms);
    };
    REQUIRE(host.shell().open("xyfx"));
    for (int i = 0; i < 10; ++i)
        frame(1000 + i * 50);
    sample(K::Down, 637, 367, 1500);
    sample(K::Up, 637, 367, 1510);
    frame(1512);
    REQUIRE(values.get("xy.marble", 0) == 1);
    REQUIRE(xy.releaseMs() == 1500);

    // The same swipe at two reporting rates. The longer stream wraps the
    // history. Its last 16 samples cover just 20 px after 8 px of lift wobble.
    const int stride = GENERATE(1, 2);
    CAPTURE(stride);
    sample(K::Down, 212, 240, 1528);
    for (int i = stride; i <= 50; i += stride)
    {
        sample(K::Move, 212 + 2 * i, 240, 1528 + 3 * i);
        if (i % 6 == 0)
            frame(1528 + 3 * i);
    }
    sample(K::Move, 304, 240, 1681);
    const float x = values.get("xy.x", 0);
    sample(K::Up, 304, 240, 1687);
    frame(1700);
    CHECK_FALSE(xy.held());
    CHECK(xy.rolling());
    CHECK(xy.x() > x);
    CHECK(values.get("xy.x", 0) == xy.x());
    const float after = xy.x();
    frame(1718);
    CHECK(values.get("xy.x", 0) > after);

    // Catch it, swipe, then rest with a little drift before lifting.
    sample(K::Down, 320, 240, 1730);
    sample(K::Move, 240, 240, 1790);
    frame(1800);
    CHECK_FALSE(xy.rolling());
    sample(K::Move, 244, 240, 1900);
    sample(K::Up, 244, 240, 1906);
    frame(1920);
    CHECK_FALSE(xy.rolling());
}
