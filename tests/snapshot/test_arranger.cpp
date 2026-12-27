// ARRANGER against v1's frame (tests/snapshot/v1/arranger.dl): the empty arrangement (END OF ARRANGEMENT only), the
// rail and the END strip (knobs 1–4 served as screen-local columns, ArrangerColumns.h), opened from HOME. And the
// playing row's REPEAT, which counts the passes up.
#include "gui/screens/arranger/ArrangerColumns.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "snapshot/LocalColumns.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <string>
#include <utility>
#include <vector>

namespace
{
snapshot::LocalColumn rowColumn(std::string_view key)
{
    return {gui::screens::arrangerColumn(key), gui::screens::arrangerDefault(key)};
}
} // namespace

TEST_CASE("snapshot.arranger: ARRANGER is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::LocalFixture fx(&rowColumn);
    REQUIRE(fx.shell->open("arranger"));
    const auto d = fx.against("arranger");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}

TEST_CASE("arranger: the playing row's REPEAT counts its passes up", "[snapshot][arranger]")
{
    snapshot::LocalFixture fx(&rowColumn);
    std::array<gui::screens::ArrangerRow, 2> rows {};
    rows[0].repeats = 2;
    rows[1].repeats = 3;
    const auto& state = fx.shell->state();
    gui::screens::ArrangerView view {.rows = rows};
    fx.base.views["arranger"] = &view;
    REQUIRE(fx.shell->open("arranger"));
    // The one "pass / repeats" on the screen, empty when no row shows one.
    const auto shown = [&](int playing, int remaining, int repeats) {
        view.playing = playing;
        view.remaining = remaining;
        view.repeats = repeats;
        std::string found;
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c).find(" / ") != std::string_view::npos)
                found += dl.textOf(c);
        return found;
    };
    CHECK(shown(0, 2, 2) == "1 / 2");
    CHECK(shown(0, 1, 2) == "2 / 2");
    CHECK(shown(1, 3, 3) == "1 / 3");
    CHECK(shown(1, 2, 3) == "2 / 3");
    CHECK(shown(1, 1, 3) == "3 / 3");
    CHECK(state.sceneLocked);
    CHECK(shown(-1, 0, 0).empty());
    CHECK_FALSE(state.sceneLocked);
    CHECK_FALSE(fx.shell->dirty(fx.now + 1000));
    CHECK(shown(-1, 1, 0).empty()); // the playing row was deleted: the song still plays
    CHECK(state.sceneLocked);
    CHECK(fx.shell->dirty(fx.now + 1000)); // and the next row is shown when it starts
    CHECK(shown(0, 5, 5) == "1 / 5"); // a frame in which REPEAT was turned before the engine heard of it
    rows[0].repeats = 0;              // damaged: plays once, as the engine takes it
    CHECK(shown(0, 1, 1) == "1 / 1");
}

TEST_CASE("ARRANGER moves one row when a SHIFT batch starts at END OF ARRANGEMENT", "[snapshot][arranger]")
{
    using hal::Control;
    using Kind = hal::ControlEvent::Kind;
    std::array<gui::screens::ArrangerRow, 6> rows {};
    gui::screens::ArrangerView view {.rows = rows};
    std::vector<std::pair<int, int>> moves;
    snapshot::ShellFixture fx;
    fx.views["arranger"] = &view;
    fx.onCommand = [&](const gui::UiCommand& cmd)
    {
        if (cmd.id != "arranger.move")
            return false;
        moves.emplace_back(cmd.a, cmd.b);
        return true;
    };
    REQUIRE(fx.shell->open("arranger"));
    fx.settle();
    fx.shell->dispatch({Kind::Turn, Control::Selector, 6}, ++fx.now); // END OF ARRANGEMENT
    fx.shell->dispatch({Kind::Press, Control::Shift, 1}, ++fx.now);
    fx.shell->dispatch({Kind::Turn, Control::Selector, -3}, ++fx.now);
    fx.shell->dispatch({Kind::Release, Control::Shift}, ++fx.now);
    REQUIRE(moves.size() == 1);
    CHECK(moves.front().first == 5);
    CHECK(moves.front().second == 3);
}
