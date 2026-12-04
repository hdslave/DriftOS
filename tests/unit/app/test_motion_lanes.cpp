// RECORDED MOTION (ported from tristantinus's SP-16 APP, its own design): the "motion.lanes" view of the selected
// track's MOTION RECORD lanes (names, the playback's own line, ON / OFF) and its commands (toggle, clear one, clear all;
// one undo step each).
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "edit/CommandBus.h"
#include "gui/screens/motion/MotionLanesView.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <string_view>

namespace
{
model::MotionLane lane(std::string key, int pattern, std::vector<model::MotionPoint> points, bool enabled = true)
{
    model::MotionLane l;
    l.param = std::move(key);
    l.pattern = pattern;
    l.points = std::move(points);
    l.enabled = enabled;
    return l;
}

model::Project& doc(edit::CommandBus& bus) { return const_cast<model::Project&>(bus.project()); } // set-up only

struct Area
{
    edit::CommandBus bus;
    app::AppContext ctx;
    app::UiRouter router;
    Area()
    {
        ctx.bus = &bus;
        app::registerTrackArea(router, ctx);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0) { return router.command({id, a, b, c}); }
    const gui::screens::MotionLanesView& view() const
    {
        const auto* v = static_cast<const gui::screens::MotionLanesView*>(router.view("motion.lanes"));
        REQUIRE(v != nullptr);
        return *v;
    }
};

} // namespace

TEST_CASE("RECORDED MOTION: the lanes of the track in the pattern with the line they play", "[app][motion-lanes]")
{
    Area a;
    auto& lanes = doc(a.bus).scenes[0].tracks[0].motion;
    lanes.push_back(lane("track.volume", 0, {{8, 127, {}}, {0, 0, {}}})); // unsorted, as MOTION RECORD appends
    lanes.push_back(lane("track.pan", 1, {{0, 10, {}}}));                // another pattern: not listed
    lanes.push_back(lane("fx1.p2", 0, {{4, 0.25, {}}}, false));
    lanes.push_back(lane("midi.cc2.p1", 0, {{0, 64, {}}}));

    const auto& v = a.view();
    CHECK(v.track == 0);
    CHECK(v.length == 16);
    CHECK(v.playStep < 0);
    REQUIRE(v.rows.size() == 3);
    CHECK(v.rows[0].lane == 0);
    CHECK(v.rows[0].name == "VOLUME");
    CHECK(v.rows[0].on);
    CHECK_FALSE(v.rows[0].recording);
    CHECK(v.rows[0].points == 2);
    REQUIRE(v.rows[0].curve.size() == 16 * 8 + 1);
    CHECK(v.rows[0].curve[0] == Catch::Approx(0.0f));
    CHECK(v.rows[0].curve[4 * 8] == Catch::Approx(0.5f)); // step 4: half way, linear as the playback plays it
    CHECK(v.rows[0].curve[8 * 8] == Catch::Approx(1.0f));
    CHECK(v.rows[0].curve[16 * 8] == Catch::Approx(1.0f)); // held after the last point
    CHECK(v.rows[1].lane == 2);
    CHECK(v.rows[1].name == "FX1 KNOB 2");
    CHECK_FALSE(v.rows[1].on);
    CHECK(v.rows[1].curve[0] == Catch::Approx(0.25f)); // held before the first point
    CHECK(v.rows[2].name == "CC2 P1");
}

TEST_CASE("RECORDED MOTION: ON / OFF, CLEAR and CLEAR ALL are undo steps", "[app][motion-lanes]")
{
    Area a;
    auto& lanes = doc(a.bus).scenes[0].tracks[0].motion;
    lanes.push_back(lane("track.volume", 0, {{0, 10, {}}}));
    lanes.push_back(lane("track.pan", 1, {{0, 10, {}}}));
    lanes.push_back(lane("send.amount", 0, {{0, 10, {}}}));
    const auto& track = a.bus.project().scenes[0].tracks[0];

    CHECK(a.cmd("motion.lanes.toggle", 0, 0));
    CHECK_FALSE(track.motion[0].enabled);
    REQUIRE(a.bus.undo());
    CHECK(track.motion[0].enabled);
    CHECK_FALSE(a.cmd("motion.lanes.toggle", 0, 7)); // no such lane

    CHECK(a.cmd("motion.lanes.clear", 0, 2)); // no shell: no question
    REQUIRE(track.motion.size() == 2);
    CHECK(track.motion[1].param == "track.pan");
    REQUIRE(a.bus.undo());
    CHECK(track.motion.size() == 3);

    CHECK(a.cmd("motion.lanes.clear", 0, -1)); // every lane of the track in this pattern; pattern 2's stays
    REQUIRE(track.motion.size() == 1);
    CHECK(track.motion[0].pattern == 1);
    CHECK(a.view().rows.empty());
    CHECK_FALSE(a.cmd("motion.lanes.clear", 0, -1)); // nothing left to clear
    REQUIRE(a.bus.undo());
    CHECK(track.motion.size() == 3);

    // A badge's tap: RECORDED MOTION asked to select the lane; SHIFT clears it.
    const auto before = a.view().focusRequest;
    CHECK(a.cmd("motion.open", 0, 2, 0));
    CHECK(a.view().focusLane == 2);
    CHECK(a.view().focusRequest == before + 1);
    CHECK(a.cmd("motion.open", 0, 2, 1));
    CHECK(track.motion.size() == 2);
}
