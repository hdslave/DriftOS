// app/UtilitySync: the touch strip's USER sets (targets, BOTTOM / TOP VALUE), STRIP ACTS ON, METRONOME VOLUME and
// RESTART FX LFOS ON PLAY reach the engine; only the differences are posted, undo included (RIB-004, SET-*).
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UtilitySync.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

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
    settings.set("ribbon.pitchMode", 0, 1);
    step();
    CHECK(ribbon.pitchMode() == engine::mod::RibbonPitchMode::Up);
    const auto idle = sync.posts();
    step();
    CHECK(sync.posts() == idle);
    CHECK(sync.wanted().applyTo == 2);
    CHECK(sync.wanted().metronomeVolume == 64);
}

TEST_CASE("UtilitySync: REPEAT settings reach the engine", "[ribbon]")
{
    app::EngineHost engine(2, 0, 44100.0);
    app::SettingsValues settings;
    app::UtilitySync sync(engine.bridge(), settings, nullptr);
    using engine::bridge::ControlId;
    using Priority = model::ribbon::RepeatPriority;
    REQUIRE(engine.bridge().control(ControlId::RibbonMode, 1));
    REQUIRE(engine.bridge().control(ControlId::RibbonStrip, 80, true));
    sync.frame();
    engine.engine().processBlock();
    const auto& ribbon = engine.engine().ribbon();
    CHECK(ribbon.ledMask() == 0x30);
    CHECK(ribbon.repeatPriority() == Priority::HeldFirst);

    settings.set("ribbon.repeatZones", 0, 2);
    settings.set("ribbon.repeatPriority", 0, 1);
    const auto before = sync.posts();
    sync.frame();
    engine.engine().processBlock();
    CHECK(sync.posts() - before == 2);
    CHECK(ribbon.ledMask() == 0x20);
    CHECK(ribbon.repeatPriority() == Priority::ModeOnly);
}

TEST_CASE("REPEAT targets a track selected in the same audio block as a pad press", "[ribbon]")
{
    app::EngineHost host(2, 0, 44100.0);
    app::SettingsValues settings;
    app::UtilitySync sync(host.bridge(), settings, nullptr);
    using engine::bridge::ControlId;
    auto& audio = host.engine();
    settings.set("ribbon.applyTo", 0, 1);
    settings.set("ribbon.repeatPriority", 0, 1);
    sync.frame();
    REQUIRE(host.bridge().control(ControlId::RibbonMode, 1));
    REQUIRE(host.bridge().control(ControlId::RibbonStrip, 0, true));
    audio.transport().command({engine::TransportCmd::Play, 0.0});
    for (int i = 0; i < 32; ++i)
        audio.processBlock();

    REQUIRE(host.bridge().control(ControlId::SelectedTrack, 0, false, 3));
    REQUIRE(host.bridge().postNote({.pad = 3, .track = 3, .velocity = 100}));
    audio.processBlock();
    CHECK(audio.ribbon().heldTracks() == (1u << 3));
    CHECK(std::ranges::none_of(audio.router().blockEvents(), [](const auto& e) {
        return e.track == 3 && e.kind == engine::notes::NoteKind::On && e.source == engine::notes::NoteSource::Pad;
    })); // the note waits for its REPEAT grid line
}

TEST_CASE("UtilitySync: USER2 XY FX makes the strip play the current XY FX in USER2 mode", "[ribbon][xyfx]")
{
    app::EngineHost engine(2, 0, 44100.0);
    app::SettingsValues settings;
    app::UtilitySync sync(engine.bridge(), settings, nullptr);
    using engine::bridge::ControlId;
    using engine::fxbank::XyField;
    auto& audio = engine.engine();
    auto& bridge = engine.bridge();
    REQUIRE(bridge.control(ControlId::Xy, 0.0f, false, static_cast<int>(XyField::Effect))); // FILTER
    REQUIRE(bridge.control(ControlId::RibbonMode, static_cast<float>(engine::mod::RibbonMode::User2)));
    const auto step = [&] {
        sync.frame();
        audio.processBlock();
    };
    step();
    // Off (the default): USER2 on the strip stays the ribbon's.
    REQUIRE(bridge.control(ControlId::RibbonStrip, 80.0f, true));
    step();
    CHECK(audio.ribbon().contact());
    CHECK_FALSE(audio.xyFx().engaged());
    REQUIRE(bridge.control(ControlId::RibbonStrip, 0.0f, false));
    step();

    settings.set("ribbon.user2Xy", 0, 1);
    step();
    CHECK(audio.ribbon().user2Xy());
    REQUIRE(bridge.control(ControlId::RibbonStrip, 10.0f, true));
    step();
    CHECK_FALSE(audio.ribbon().contact()); // the ribbon is not touched
    CHECK(audio.xyFx().x() == Catch::Approx(10.0f / 127.0f));
    CHECK(audio.xyFx().y() == Catch::Approx(10.0f / 127.0f));
    CHECK(audio.xyFx().engaged());
    REQUIRE(bridge.control(ControlId::RibbonStrip, 0.0f, false));
    step();
    CHECK_FALSE(audio.xyFx().engaged());
    // Another strip mode: the ribbon's again.
    REQUIRE(bridge.control(ControlId::RibbonMode, static_cast<float>(engine::mod::RibbonMode::User1)));
    step();
    REQUIRE(bridge.control(ControlId::RibbonStrip, 40.0f, true));
    step();
    CHECK(audio.ribbon().contact());
    CHECK_FALSE(audio.xyFx().engaged());
    REQUIRE(bridge.control(ControlId::RibbonStrip, 0.0f, false));
    step();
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
