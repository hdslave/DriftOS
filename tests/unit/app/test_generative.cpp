// GENERATE and SEQUENCE use the same track, pattern, settings and edit history.
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/track/TrackShared.h"
#include "edit/CommandBus.h"
#include "gui/screens/sequence/GenerateView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

namespace
{
struct GenerateArea
{
    edit::CommandBus bus;
    app::SettingsValues settings;
    app::AppContext ctx;
    app::track::Shared shared{ctx};
    app::UiRouter router;
    model::Scene& scene = const_cast<model::Project&>(bus.project()).scenes[0];
    model::Pattern& pat = scene.patterns[0];
    model::GenerativeSettings& gen = scene.tracks[0].seq.gen;

    GenerateArea()
    {
        ctx.bus = &bus;
        ctx.settings = &settings;
        app::track::registerSequence(router, shared);
        gen.enabled = true;
        gen.woggle = 0;
        pat.length = 16;
    }
    const gui::screens::GenerateView& preview()
    {
        return *static_cast<const gui::screens::GenerateView*>(router.view("generate"));
    }
};
} // namespace

TEST_CASE_METHOD(GenerateArea, "GENERATE writes only the played bars and undoes separately from RATE",
                 "[app][generative]")
{
    settings.set("seq.barMode", 0, 0);
    pat.length = 128;
    gen.length = 0;
    pat.cells[0][65].trig = model::Trig::Full;
    pat.setLock({65, 0, model::LockSlot::Volume, 77.0});
    double now = 10;
    bus.setClock([&] { return now; });
    REQUIRE(router.command({"seq.rate", 0, 4, 0}));
    const auto before = pat;
    now += 500;
    const auto& v = preview();
    CHECK(v.patternLength == 64);
    CHECK(v.added.count() == 4);
    CHECK(v.gated.none());
    REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
    CHECK(pat.length == 128);
    CHECK(pat.cells[0][65] == before.cells[0][65]);
    CHECK(pat.locks == before.locks);
    for (std::size_t i = 0; i < 128; ++i)
        CHECK(! pat.cells[0][i].empty() == (i == 65 || (i < 64 && i % 16 == 0)));
    REQUIRE(bus.undo());
    CHECK(pat == before);
    REQUIRE(bus.undo());
    CHECK(pat.loops.rate[0] == model::TrackRate::Sixteenth);
}

TEST_CASE_METHOD(GenerateArea, "GENERATE rejects step edits outside the displayed loop", "[app][generative]")
{
    pat.length = 12;
    pat.loops.start[0] = 2;
    pat.loops.length[0] = 6;
    pat.cells[0][9].trig = model::Trig::Full;
    pat.setLock({9, 0, model::LockSlot::Volume, 32.0});
    const auto before = pat;
    for (int step : {-1, 0, 1, 8, 9, 14, 128})
        CHECK_FALSE(router.command({"seq.toggleStep", 0, step, 0}));
    CHECK(pat == before);
    REQUIRE(router.command({"seq.toggleStep", 0, 2, 0}));
    CHECK_FALSE(pat.cells[0][2].empty());
}

TEST_CASE_METHOD(GenerateArea, "GENERATE separates the edit from audible notes and shows preset counts",
                 "[app][generative]")
{
    gen.route = model::GenRoute::Add;
    pat.cells[0][1].trig = model::Trig::Full;
    pat.cells[0][1].velocity = 22;
    pat.cells[0][2].trig = model::Trig::Param;
    pat.setLock({0, 0, model::LockSlot::Probability, 0.0});
    pat.setLock({4, 0, model::LockSlot::RetriggerCount, 3.0});
    pat.cells[0][5].trig = model::Trig::Half;
    pat.setLock({5, 0, model::LockSlot::RetriggerCount, 2.0});
    const auto& v = preview();
    CHECK(v.added[0]);
    CHECK_FALSE(v.output[0]);
    CHECK(v.output[1]);
    CHECK(v.stepVel[1] == 22);
    CHECK(v.param[2]);
    CHECK_FALSE(v.output[2]);
    CHECK(v.stepBurst[4] == 3);
    CHECK(v.stepBurst[5] == 2);
    gen.cell = 7; // BEMBE
    const auto& preset = preview();
    const auto* badge = static_cast<const gui::screens::SequenceView*>(router.view("sequence"));
    REQUIRE(badge);
    CHECK(preset.cellName == "BEMBE");
    CHECK(preset.liveHits == 7);
    CHECK(preset.effectiveLength == 12);
    CHECK(badge->genCell == preset.cellName);
    CHECK(badge->genHits == preset.liveHits);
    CHECK(badge->genLength == preset.effectiveLength);
    CHECK(preset.added[2]);
    CHECK(preset.output[2]);
}
