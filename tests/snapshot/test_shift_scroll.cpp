// SHIFT + turn on the pages whose own suites hold their other controls: a screenful or a section for each detent, told
// by the row that the next push (or DETAILS) acts on.
#include "snapshot/Fixture.h"

#include "gui/core/Touch.h"
#include "gui/screens/controllers/ControllersView.h"
#include "gui/screens/motion/ClipEditor.h"
#include "gui/screens/motion/MatrixView.h"
#include "gui/screens/motion/MotionLanesView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/touchstrip/TouchStripView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace
{
using Kind = hal::ControlEvent::Kind;
using Control = hal::Control;

struct Rig
{
    snapshot::ShellFixture fx;
    std::string id; // the last command
    int a = 0, b = 0, c = 0;

    Rig()
    {
        fx.onCommand = [this](const gui::UiCommand& command)
        {
            id = command.id;
            a = command.a;
            b = command.b;
            c = command.c;
            return true;
        };
    }
    void open(std::string_view page)
    {
        REQUIRE(fx.shell->open(page));
        fx.settle();
    }
    void turn(int detents, bool shift = false)
    {
        fx.shell->state().shift = shift;
        fx.shell->dispatch({Kind::Turn, Control::Selector, static_cast<std::int16_t>(detents)}, fx.now += 10);
        fx.shell->state().shift = false;
        fx.settle();
    }
    void fast(int detents) { turn(detents, true); }
    void push()
    {
        id.clear();
        fx.shell->dispatch({Kind::Press, Control::SelectorPush, 1}, fx.now += 10);
        fx.settle();
    }
    void tap(int x, int y) // panel pixels
    {
        for (const auto value : {gui::touch::kDown, gui::touch::kUp})
        {
            hal::ControlEvent e {Kind::Touch, Control::Screen, value};
            e.x = static_cast<decltype(e.x)>(x);
            e.y = static_cast<decltype(e.y)>(y);
            fx.shell->dispatch(e, fx.now += 10);
        }
        fx.settle();
    }
    bool shows(std::string_view text)
    {
        const auto& dl = fx.settle();
        return std::ranges::any_of(dl.commands(), [&](const auto& cmd)
                                   { return cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == text; });
    }
};

struct Links final : gui::screens::MatrixView
{
    std::vector<gui::screens::MatrixRow> data;
    mutable std::string details; // the link DETAILS was asked for
    std::span<const gui::screens::MatrixRow> rows() const override { return data; }
    void edit(std::string link, Action action, int) const override
    {
        if (action == Details)
            details = std::move(link);
    }
    void add(int target, int source)
    {
        gui::screens::MatrixRow row;
        row.id = std::to_string(data.size());
        row.target = row.name = row.path = "TARGET " + std::to_string(target);
        row.device = "TRACK";
        row.label = "20";
        row.source = source;
        data.push_back(std::move(row));
    }
};

struct Clips final : gui::screens::ClipEditor
{
    mutable int details = -1;
    int count() const override { return 10; }
    int focus(int&) const override { return 0; }
    gui::screens::ClipRow row(int) const override
    {
        gui::screens::ClipRow r;
        r.name = "CUTOFF";
        r.device = "SYNTH";
        r.enabled = r.available = true;
        return r;
    }
    void edit(int index, int, Action action, int, unsigned) const override
    {
        if (action == Details)
            details = index;
    }
    bool accepts(std::string_view) const override { return false; }
    bool held(std::string_view, int, gui::ParamColumnModel*, int, bool) const override { return false; }
    int heldLocks(std::string_view, int, bool) const override { return -1; }
};
} // namespace

TEST_CASE("snapshot.fastscroll: KEYBOARD MAP goes nine keys at a time", "[snapshot][fast-scroll]")
{
    namespace sc = gui::screens::controllers;
    sc::KeyboardMapView map;
    for (int i = 0; i < 30; ++i)
        map.rows.push_back({"control", "K" + std::to_string(i)});
    Rig rig;
    rig.fx.views[std::string(sc::kKeyboardMapView)] = &map;
    rig.open("utility.keyboardMap");
    const auto row = [&]
    {
        rig.push();
        REQUIRE(rig.id == "keyboard.capture");
        return rig.a;
    };
    rig.fast(1);
    CHECK(row() == 9);
    rig.turn(1);
    CHECK(row() == 10);
    rig.fast(5);
    CHECK(row() == 29);
    rig.fast(-1);
    CHECK(row() == 20);
}

TEST_CASE("snapshot.fastscroll: CONTROLLERS goes from port to port", "[snapshot][fast-scroll]")
{
    namespace sc = gui::screens::controllers;
    sc::ControllersView view;
    view.ports.resize(3);
    for (auto& port : view.ports)
        port.name = "PORT", port.connected = port.controller = true;
    Rig rig;
    rig.fx.views[std::string(sc::kControllersView)] = &view;
    rig.open("utility.controllers");
    rig.turn(2); // ROLE → PAD CURVE, which a screenful from would pass the next port's first row
    rig.fast(1);
    rig.push();
    CHECK(rig.id == "controllers.setRole");
    CHECK(rig.a == 1);
    rig.fast(1);
    rig.push();
    CHECK(rig.id == "controllers.setRole");
    CHECK(rig.a == 2);
    rig.turn(3);
    rig.fast(-1); // the port's own first row, then the one before it
    rig.push();
    CHECK(rig.id == "controllers.setRole");
    CHECK(rig.a == 2);
    rig.fast(-1);
    rig.push();
    CHECK(rig.id == "controllers.setRole");
    CHECK(rig.a == 1);
}

TEST_CASE("snapshot.fastscroll: a UTILITY page goes from section to section", "[snapshot][fast-scroll]")
{
    Rig rig;
    rig.open("utility.pads");
    const auto opens = [&](std::string_view page)
    {
        rig.push();
        CHECK(rig.fx.shell->current().id == page);
        rig.fx.shell->back();
        rig.fx.settle();
        REQUIRE(rig.fx.shell->current().id == "utility.pads");
    };
    rig.turn(-40);
    rig.fast(1); // past all of PADS
    opens("utility.touchStrip.user1");
    rig.turn(1);
    opens("utility.touchStrip.user2");
    rig.fast(-1); // the section's own first row
    opens("utility.touchStrip.user1");
}

TEST_CASE("snapshot.fastscroll: MOTION and MOTION LANES go four lanes at a time", "[snapshot][fast-scroll]")
{
    std::array<gui::screens::MotionLaneRow, 10> rows;
    for (std::size_t i = 0; i < rows.size(); ++i)
        rows[i].lane = static_cast<int>(i) + 20, rows[i].name = "VOLUME";
    gui::screens::MotionLanesView lanes;
    lanes.rows = rows;
    Rig rig;
    rig.fx.views["motion.lanes"] = &lanes;

    SECTION("MOTION: the lanes, then the buttons")
    {
        rig.open("track.motion");
        const auto lane = [&]
        {
            rig.push();
            REQUIRE(rig.id == "motion.open");
            return rig.b - 20;
        };
        rig.fast(1);
        CHECK(lane() == 4);
        rig.fast(1);
        CHECK(lane() == 8);
        rig.fast(2); // ADD PARAMETER, then the last button
        rig.push();
        CHECK(rig.id == "motion.recordedLanes");
        rig.fast(-2); // back to ADD PARAMETER, then four lanes up
        CHECK(lane() == 6);
        rig.fast(-2);
        CHECK(lane() == 0);
    }
    SECTION("AUTOMATION keeps the last lane reached before ADD PARAMETER")
    {
        rig.open("track.motion");
        SECTION("three single pages")
        {
            for (int i = 0; i < 3; ++i)
                rig.fast(1);
        }
        SECTION("three pages together")
        {
            rig.fast(3);
        }
        rig.turn(1); // Skip CLEAR STEP on a recorded-only lane.
        rig.push();
        REQUIRE(rig.id == "motion.clear");
        CHECK(rig.b == -1);
        CHECK(rig.c == 28); // The second page landed on lane nine.
    }
    SECTION("AUTOMATION keeps the first lane when scrolling back to MOTION RECORD")
    {
        rig.open("track.motion");
        rig.turn(8);
        rig.fast(-3);
        rig.tap(395, 365); // CLEAR PARAMETER
        REQUIRE(rig.id == "motion.clear");
        CHECK(rig.c == 20);
    }
    SECTION("MOTION LANES")
    {
        rig.open("track.motionLanes");
        const auto lane = [&]
        {
            rig.push();
            REQUIRE(rig.id == "motion.lanes.toggle");
            return rig.b - 20;
        };
        rig.fast(1);
        CHECK(lane() == 4);
        rig.turn(1);
        CHECK(lane() == 5);
        rig.fast(9);
        rig.push();
        CHECK(rig.id == "motion.lanes.clear"); // CLEAR ALL, the last item
        CHECK(rig.b == -1);
        rig.fast(-9); // MOTION RECORD, then the first lane
        rig.fast(1);
        CHECK(lane() == 0);
    }
}

TEST_CASE("snapshot.fastscroll: AUTOMATION skips CLEAR STEP after leaving a lockable lane", "[snapshot][fast-scroll]")
{
    const gui::screens::MotionSlot slots[] = {{0, "track.volume"}};
    gui::screens::MotionView motion;
    motion.slots = slots;
    std::array<gui::screens::MotionLaneRow, 5> rows;
    for (std::size_t i = 0; i < rows.size(); ++i)
        rows[i].lane = static_cast<int>(i), rows[i].name = "CC";
    rows[0].lockSlot = 0;
    gui::screens::MotionLanesView lanes;
    lanes.rows = rows;
    Rig rig;
    rig.fx.views["motion"] = &motion;
    rig.fx.views["motion.lanes"] = &lanes;
    rig.open("track.motion");

    SECTION("two pages to ADD PARAMETER, then two clicks to CLEAR ALL")
    {
        rig.fast(2);
        rig.turn(2);
    }
    SECTION("seven ordinary clicks in one turn")
    {
        rig.turn(7);
    }
    rig.push();
    CHECK(rig.id == "motion.confirmClearAll");
}

TEST_CASE("snapshot.fastscroll: MATRIX goes a page of what it shows", "[snapshot][fast-scroll]")
{
    Links links;
    Rig rig;
    rig.fx.views["mod.matrix"] = static_cast<const gui::screens::MatrixView*>(&links);
    const auto selected = [&]
    {
        rig.push();
        return links.details;
    };

    SECTION("three links for each of twelve destinations")
    {
        for (int i = 0; i < 36; ++i)
            links.add(i / 3, i % 3);
        rig.open("track.motion");
        rig.tap(382, 112); // MATRIX, on GRID: five destinations
        CHECK(selected() == "0");
        rig.fast(1);
        CHECK(selected() == "15");
        CHECK(rig.shows("2 / 3"));
        rig.turn(1);
        CHECK(selected() == "16");
        rig.fast(1);
        CHECK(selected() == "30");
        rig.fast(1); // the last destination
        CHECK(selected() == "33");
        rig.turn(1);
        rig.fast(1); // no way on: the selection stays
        CHECK(selected() == "34");
        rig.fast(-1);
        CHECK(selected() == "18");
        rig.fast(-9);
        CHECK(selected() == "0");
        rig.tap(297, 112); // LIST: five links
        rig.fast(1);
        CHECK(selected() == "5");
        rig.fast(9);
        CHECK(selected() == "35");
    }
    SECTION("the last link belongs to the first destination")
    {
        for (int i = 0; i < 12; ++i)
            links.add(i, 0);
        links.add(0, 4);
        rig.open("track.motion");
        rig.tap(382, 112);
        rig.fast(2);
        CHECK(selected() == "10");
        rig.fast(1); // no wrap
        CHECK(selected() == "11");
        rig.fast(1);
        CHECK(selected() == "11");
        CHECK(rig.shows("3 / 3"));
        rig.fast(-1);
        CHECK(selected() == "6");
        rig.turn(20);
        CHECK(selected() == "12"); // link by link ends on the last link
        rig.fast(-1); // on the first line already: to its first link
        CHECK(selected() == "0");
    }
    SECTION("destinations that have only clips")
    {
        for (int i = 0; i < 12; ++i)
            links.add(i, -1);
        rig.open("track.motion");
        rig.tap(382, 112);
        rig.fast(1);
        CHECK(selected() == "5");
        rig.fast(5);
        CHECK(selected() == "11");
        rig.turn(1); // no link to go to
        CHECK(selected() == "11");
    }
    SECTION("a turn from a destination that has only a clip goes to the link beside it")
    {
        links.add(0, 0);
        links.add(0, 1);
        links.add(1, -1);
        links.add(2, 0);
        links.add(3, 0);
        links.add(4, 0);
        rig.open("track.motion");
        rig.tap(382, 112);
        rig.tap(60, 222); // GRID's second row
        CHECK(selected() == "2");
        rig.turn(1);
        CHECK(selected() == "3");
        rig.tap(60, 222);
        rig.turn(-1);
        CHECK(selected() == "1");
    }
    SECTION("a turn on stays on a last destination that has only a clip")
    {
        for (int i = 0; i < 10; ++i)
            links.add(i, 0);
        links.add(10, -1);
        rig.open("track.motion");
        rig.tap(382, 112);
        rig.fast(2);
        CHECK(selected() == "10");
        rig.fast(1);
        CHECK(selected() == "10");
        rig.turn(1);
        CHECK(selected() == "10");
        rig.turn(-1);
        CHECK(selected() == "9");
    }
}

TEST_CASE("snapshot.fastscroll: CLIPS goes four lanes at a time", "[snapshot][fast-scroll]")
{
    Clips clips;
    Rig rig;
    rig.fx.views["plugin.clips"] = static_cast<const gui::screens::ClipEditor*>(&clips);
    rig.open("track.motion");
    const auto selected = [&]
    {
        rig.tap(727, 375); // DETAILS
        return clips.details;
    };
    rig.fast(1);
    CHECK(selected() == 4);
    rig.turn(1);
    CHECK(selected() == 5);
    rig.fast(3);
    CHECK(selected() == 9);
    rig.fast(-1);
    CHECK(selected() == 5);
}

TEST_CASE("snapshot.fastscroll: CLIPS stops where the track's own motion lanes begin", "[snapshot][fast-scroll]")
{
    std::array<gui::screens::MotionLaneRow, 3> rows;
    for (std::size_t i = 0; i < rows.size(); ++i)
        rows[i].lane = static_cast<int>(i) + 20, rows[i].name = "VOLUME";
    gui::screens::MotionLanesView lanes;
    lanes.rows = rows;
    Clips clips; // ten lanes
    Rig rig;
    rig.fx.views["motion.lanes"] = &lanes;
    rig.fx.views["plugin.clips"] = static_cast<const gui::screens::ClipEditor*>(&clips);
    rig.open("track.motion");
    rig.fast(3); // the fifth, the ninth, the first motion lane
    rig.push();  // MOTION, on that lane
    rig.push();
    CHECK(rig.id == "motion.open");
    CHECK(rig.b == 20);
}

TEST_CASE("snapshot.fastscroll: PROJECT goes from end to end", "[snapshot][fast-scroll]")
{
    Rig rig;
    rig.open("project");
    rig.turn(-20);
    rig.fast(1);
    rig.push(); // COPY SCENE's destinations
    REQUIRE(rig.fx.shell->popupOpen());
    CHECK(rig.shows("SCENE 2")); // the first scene but the open one
    rig.fx.shell->back();
    rig.fx.settle();
    REQUIRE_FALSE(rig.fx.shell->popupOpen());
    rig.fast(-1);
    rig.turn(1);
    rig.push(); // one below the first row
    CHECK(rig.fx.shell->current().id == "project.open");
}

TEST_CASE("snapshot.fastscroll: the touch strip's parameter picker goes nine at a time", "[snapshot][fast-scroll]")
{
    namespace ts = gui::screens::touchstrip;
    ts::TouchStripView view;
    static constexpr std::string_view keys[] = {"track.volume", "track.pan"};
    for (std::size_t i = 0; i < 24; ++i)
        view.targets.push_back({keys[i % 2], "P" + std::to_string(i), "MIXER"});
    Rig rig;
    rig.fx.shell->state().stripMode = view.mode = 2;
    rig.fx.views[std::string(ts::kTouchStripView)] = &view;
    rig.open("utility.touchStrip.live");
    int assigned = -1; // the choice of the last ribbon.assignItem (a ribbon.selectPlace follows it)
    rig.fx.onCommand = [&](const gui::UiCommand& command)
    {
        if (command.id == "ribbon.assignItem")
            assigned = command.c;
        return true;
    };
    const auto open = [&]
    {
        rig.tap(335, 110); // ASSIGN
        rig.tap(195, 271); // the first place's parameter
        REQUIRE(rig.shows("CANCEL"));
    };
    open();
    rig.fast(1);
    rig.push();
    CHECK(assigned == 9);
    open();
    rig.fast(1);
    rig.turn(1);
    rig.fast(1);
    rig.push();
    CHECK(assigned == 19);
}
