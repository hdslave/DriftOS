// XFADER (freesp16) in the Frame area (app/views/frame/XfaderViews.cpp): the xf.* values — HP A / HP B / AUTO
// LENGTH / TOUCH STRIP kept as preferences, the fader for the session only — the view "xfader" toggling a track's
// group in the pattern (undoable).
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "edit/CommandBus.h"
#include "gui/screens/xfader/XfaderView.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <string>

namespace
{
struct Rig
{
    edit::CommandBus bus;
    app::SettingsValues settings;
    app::AppContext context;
    app::UiRouter router;
    Rig()
    {
        context.bus = &bus;
        context.settings = &settings;
        app::registerFrameArea(router, context);
    }
};
std::string text(app::UiRouter& r, std::string_view key)
{
    char buf[32];
    const auto* s = r.values().spec(key);
    REQUIRE(s != nullptr);
    REQUIRE(s->format != nullptr);
    const int n = s->format(nullptr, r.values().get(key, 0), buf, sizeof buf);
    return std::string(buf, static_cast<std::size_t>(n));
}
} // namespace

TEST_CASE("XFADER views: the xf.* values, the preferences, the fader for the session")
{
    Rig r;
    auto& v = r.router.values();
    REQUIRE(v.spec("xf.pos") != nullptr);
    CHECK(v.get("xf.pos", 0) == 0.0f); // starts at A
    CHECK(text(r.router, "xf.hpA") == "OFF");
    CHECK(text(r.router, "xf.autoLen") == "1 PTN");
    v.set("xf.pos", 0, 38.0f);
    v.set("xf.hpA", 0, 100.0f);
    v.set("xf.autoLen", 0, 1.0f);
    CHECK(text(r.router, "xf.pos") == "38");
    CHECK(text(r.router, "xf.hpA") == "4.0 kHz");
    CHECK(text(r.router, "xf.autoLen") == "2 PTN");
    CHECK(r.settings.text("xf.hpA") == "100");
    CHECK(r.settings.text("xf.autoLen") == "1");
    CHECK(r.settings.text("xf.pos").empty()); // not saved: every start is at A
    CHECK(v.get("xf.enabled", 0) == 1.0f); // XFADER ON by default …
    v.set("xf.enabled", 0, 0.0f);
    CHECK(r.settings.text("xf.enabled") == "0"); // … and its state kept
    CHECK(text(r.router, "xf.enabled") == "OFF");
    v.set("xf.resA", 0, 40.0f); // each group's resonance, kept
    CHECK(text(r.router, "xf.resA") == "40 %");
    CHECK(r.settings.text("xf.resA") == "40");
}

TEST_CASE("XFADER views: a tap moves the track to the other group of the pattern, one undo step")
{
    Rig r;
    const auto* view = static_cast<const gui::screens::XfaderView*>(r.router.view(gui::screens::kXfaderView));
    REQUIRE(view != nullptr);
    REQUIRE(view->toggle);
    view->toggle(0);
    CHECK(r.bus.project().scenes[0].patterns[0].xfadeB[0]);
    CHECK(((view->groupB >> 0) & 1u) != 0);
    REQUIRE(r.bus.undo());
    CHECK_FALSE(r.bus.project().scenes[0].patterns[0].xfadeB[0]);
}

TEST_CASE("performance views: XY FX and XFADER share one touch strip")
{
    Rig r;
    auto& v = r.router.values();
    v.set("xf.strip", 0, 1.0f);
    v.set("xy.strip", 0, 1.0f);
    CHECK(v.get("xy.strip", 0) == 1.0f);
    CHECK(v.get("xf.strip", 0) == 0.0f);
    CHECK(r.settings.text("xf.strip") == "0");

    v.set("xf.strip", 0, 1.0f);
    CHECK(v.get("xy.strip", 0) == 0.0f);
    CHECK(v.get("xf.strip", 0) == 1.0f);
    CHECK(r.settings.text("xy.strip") == "0");
}
