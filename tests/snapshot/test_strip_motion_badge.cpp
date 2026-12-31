// The M badge stays inside the same encoder column that receives its taps in every theme.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/widgets/KnobStrip.h"
#include "gui/widgets/ParamColumn.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace
{
void tap(snapshot::ShellFixture& fx, float x, float y)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
    e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
    for (const auto value : {gui::touch::kDown, gui::touch::kUp})
    {
        e.value = value;
        fx.now += 10;
        fx.shell->dispatch(e, fx.now);
    }
}

int badgeTaps(const snapshot::ShellFixture& fx, int lane)
{
    const auto line = "INPUT motion badge " + std::to_string(lane);
    return static_cast<int>(std::count(fx.log.begin(), fx.log.end(), line));
}
} // namespace

TEST_CASE("snapshot.strip: a tap at the right edge of a motion badge opens its own lane", "[snapshot][strip]")
{
    using gui::theme::Skin;
    for (const auto skin : {Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic, Skin::Noir, Skin::CloudPop})
    {
        CAPTURE(static_cast<int>(skin));
        snapshot::ShellFixture fx;
        fx.shell->state().skin = skin;
        fx.values.motionLanes = {{"playback.loop", 1}, {"track.triggerMode", 2}}; // HOME's columns 5 and 6
        fx.settle();
        REQUIRE(fx.shell->current().id == "home");
        const auto& columns = fx.shell->strip().model().columns;
        REQUIRE(columns[4].motionLane == 1);
        REQUIRE(columns[5].motionLane == 2);
        const auto& p = gui::theme::palette(skin);
        for (const int n0 : {4, 5})
        {
            const auto badge = gui::ParamColumn::motionBadge(n0, p);
            const float columnRight = gui::layout::columnX(n0) + gui::layout::columnW;
            REQUIRE(badge.right() <= columnRight);
            const int lane = columns[static_cast<std::size_t>(n0)].motionLane;
            const int before = badgeTaps(fx, lane);
            tap(fx, badge.right() - 2, badge.y + badge.h / 2);
            CHECK(badgeTaps(fx, lane) == before + 1);
            fx.shell->home();
            fx.settle();
        }
    }
}

TEST_CASE("snapshot.strip: six readouts share the centred touch grid in every skin", "[snapshot][strip][theme]")
{
    using gui::theme::Skin;
    gui::KnobStrip strip;
    for (const auto skin : {Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic, Skin::Noir, Skin::CloudPop})
        for (int n = 0; n < base::kKnobs; ++n)
        {
            CAPTURE(static_cast<int>(skin), n);
            const auto& p = gui::theme::palette(skin);
            const float cx = gui::ParamColumn::readoutCentre(n, p);
            CHECK(cx / gui::touch::kToCanvas == Catch::Approx(75 + 130 * n));
            const auto slot = gui::layout::column(n);
            CHECK(cx - slot.x == slot.right() - cx);
            CHECK(strip.columnAt(slot.x, slot.y + 1) == n);
            CHECK(strip.columnAt(slot.right() - 1, slot.y + 1) == n);
            const auto badge = gui::ParamColumn::motionBadge(n, p);
            CHECK(badge.x >= slot.x);
            CHECK(badge.right() <= slot.right());
        }
}
