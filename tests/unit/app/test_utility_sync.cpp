// app/UtilitySync: the touch strip's USER sets (targets, BOTTOM / TOP VALUE), STRIP ACTS ON, METRONOME VOLUME and
// RESTART FX LFOS ON PLAY reach the engine; only the differences are posted, undo included (RIB-004, SET-*).
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UtilitySync.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

TEST_CASE("UtilitySync: ribbon user sets and the engine-side preferences")
{
    app::EngineHost engine(2, 0, 44100.0);
    app::SettingsValues settings;
    edit::CommandBus bus;
    settings.attachProject(&bus);
    CHECK(settings.get("ribbon.applyTo", 0) == 0.0f);
    app::UtilitySync sync(engine.bridge(), settings, &bus);
    const auto step = [&] {
        sync.frame();
        engine.engine().processBlock();
    };
    step();
    const auto& ribbon = engine.engine().ribbon();
    CHECK(ribbon.item(0, 0).target == engine::mod::kNoDest);

    namespace sys = domain::system;
    REQUIRE(sys::assignRibbonItem(bus, 1, 0, "playback.pitch"));
    REQUIRE(sys::assignRibbonItem(bus, 1, 1, "no.such.key")); // unknown targets stay empty in the engine
    settings.set("ribbon.userTop", 8, 0.75f);                 // USER2 place 1, through the settings layer
    sys::setRibbonRange(bus, 1, 0, false, 0.25);
    const auto before = sync.posts();
    step();
    CHECK(sync.posts() - before == 3);
    CHECK(ribbon.item(1, 0).target == params::find("playback.pitch")->id);
    CHECK(ribbon.item(1, 0).bottom01 == 0.25f);
    CHECK(ribbon.item(1, 0).top01 == 0.75f);
    CHECK(ribbon.item(1, 1).target == engine::mod::kNoDest);

    bus.undo(); // the bottom
    step();
    CHECK(ribbon.item(1, 0).bottom01 == 0.0f);

    settings.set("ribbon.applyTo", 0, 2);
    settings.set("transport.metronomeVolume", 0, 64);
    CHECK_FALSE(ribbon.scratchDirect());
    settings.set("ribbon.scratchLaw", 0, 1);
    step();
    CHECK(ribbon.scratchDirect());
    const auto idle = sync.posts();
    step();
    CHECK(sync.posts() == idle);
    CHECK(sync.wanted().applyTo == 2);
    CHECK(sync.wanted().metronomeVolume == 64);
}

TEST_CASE("UtilitySync: AT ATTACK and the AT RELEASE times reach the engine's pressure follower", "[aftertouch]")
{
    app::EngineHost engine(2, 0, 44100.0);
    app::SettingsValues settings;
    edit::CommandBus bus;
    settings.attachProject(&bus);
    app::UtilitySync sync(engine.bridge(), settings, &bus);
    const auto step = [&] {
        sync.frame();
        engine.engine().processBlock();
    };
    step();
    const auto& follow = engine.engine().pressureFollow();
    CHECK(follow.attackMs() == 0.0f); // the defaults: OFF, AUTO, the project's
    CHECK(follow.releaseMs() == -1.0f);
    CHECK(follow.placeReleaseMs(4) == -1.0f);
    settings.set("pads.atAttack", 0, 3);                                 // 20 ms
    settings.set("ribbon.atRelease", 0, 5);                              // 100 ms, the project's
    settings.set("ribbon.atPlaceRelease", model::kAftertouchMappings * model::kRibbonItems + 4, 1); // INSTANT
    CHECK(bus.project().ribbon.aftertouchRelease == 5);
    step();
    CHECK(follow.attackMs() == 20.0f);
    CHECK(follow.releaseMs() == 100.0f);
    CHECK(follow.placeReleaseMs(4) == 0.0f);
    bus.undo(); // the place's
    step();
    CHECK(follow.placeReleaseMs(4) == -1.0f);
}
