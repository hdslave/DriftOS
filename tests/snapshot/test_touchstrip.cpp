// TOUCH STRIP SETTING (USER1 / USER2) against v1's frames (tests/snapshot/v1/utility_touchStrip_user1.dl, …user2.dl):
// the default project's ribbon (every place empty), the strip not touched; the knob strip's BOTTOM / TOP VALUE disabled.
#include "snapshot/Fixture.h"

#include "gui/screens/touchstrip/TouchStripView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace
{
void checkSet(std::string_view id, std::string_view golden)
{
    static const gui::screens::touchstrip::TouchStripView view {}; // the default project: no place assigned
    snapshot::ShellFixture fx;
    fx.views[std::string(gui::screens::touchstrip::kTouchStripView)] = &view;
    REQUIRE(fx.shell->open(id));
    const auto d = fx.against(golden);
    INFO(golden << ": differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1
                << "]");
    CHECK(d.sameBelowStatusRow()); // the breadcrumb names the UTILITY category
}
} // namespace

TEST_CASE("snapshot.touchstrip: TOUCH STRIP SETTING (USER1) is v1's frame below the breadcrumb", "[snapshot]")
{
    checkSet("utility.touchStrip.user1", "utility_touchStrip_user1");
}
TEST_CASE("snapshot.touchstrip: TOUCH STRIP SETTING (USER2) is v1's frame below the breadcrumb", "[snapshot]")
{
    checkSet("utility.touchStrip.user2", "utility_touchStrip_user2");
}

TEST_CASE("snapshot.touchstrip: AFTERTOUCH SETTING lists each place's RELEASE; encoders 3 and 4 set it",
          "[snapshot][aftertouch]")
{
    using Kind = hal::ControlEvent::Kind;
    namespace ts = gui::screens::touchstrip;
    static ts::TouchStripView view {};
    view.user[ts::kAftertouchMappingBank][0] = {"track.pan", "MIXER \xE2\x80\xBA PAN"};
    snapshot::ShellFixture fx;
    fx.views[std::string(ts::kTouchStripView)] = &view;
    const std::uint16_t place0 = ts::kAftertouchMappingBank * ts::kPlaces;
    fx.values.set("ribbon.atPlaceRelease", place0, 5); // 100 ms
    REQUIRE(fx.shell->open("utility.aftertouch"));
    const auto texts = [&] {
        std::vector<std::string> out;
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text)
                out.emplace_back(dl.textOf(c));
        return out;
    };
    const auto has = [](const std::vector<std::string>& all, std::string_view t) {
        return std::find(all.begin(), all.end(), t) != all.end();
    };
    auto shown = texts();
    CHECK(has(shown, "RELEASE"));
    CHECK(has(shown, "100 ms"));
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob3, .value = -5}, fx.now); // → PROJECT
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob4, .value = 3}, fx.now);  // → 25 ms
    shown = texts();
    CHECK(fx.values.get("ribbon.atPlaceRelease", place0) == 0.0f);
    CHECK(fx.values.get("ribbon.atRelease", 0) == 3.0f);
    CHECK(has(shown, "PROJECT"));
    CHECK(has(shown, "25 ms")); // the knob strip's AT RELEASE column
}
