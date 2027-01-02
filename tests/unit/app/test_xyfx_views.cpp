// XY FX (freesp16) in the Frame area (app/views/frame/XyFxViews.cpp): the xy.* values — the settings kept as
// preferences, the pad's position for the session — and the view "xyfx" (the effects, their knob captions and texts).
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "edit/CommandBus.h"
#include "gui/screens/xyfx/XyFxView.h"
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
    explicit Rig(std::string_view effect = {})
    {
        if (! effect.empty())
        {
            settings.setText("xy.effect", std::string(effect)); // a preference from an earlier run
            settings.setText("xy.output", "2");
            settings.setText("xy.tracks", "32769");
            settings.setText("xy.bypass", "1");
            settings.setText("xy.synth.echo", "1");
        }
        context.bus = &bus;
        context.settings = &settings;
        app::registerFrameArea(router, context);
    }
};
} // namespace

TEST_CASE("XY FX views: bypass and release survive a full bridge and resume the latest assignment", "[app][xyfx]")
{
    app::EngineHost host(2, 0, 44100.0);
    Rig r;
    r.context.engine = &host;
    auto& values = r.router.values();
    auto& audio = host.engine();
    auto& bridge = host.bridge();
    const auto fill = [&] {
        while (bridge.control(engine::bridge::ControlId::SelectedTrack, 0))
        {
        }
    };
    const auto drain = [&] {
        for (int i = 0; i < 32; ++i)
            audio.processBlock();
    };
    r.router.frame(0);
    values.set("xy.touch", 0, 1);
    drain();
    REQUIRE(audio.xyFx().held());
    REQUIRE(audio.xyFx().routedTracks() == -1);

    fill();
    values.set("xy.bypass", 0, 1);
    values.set("xy.touch", 0, 0);
    r.router.frame(16); // still full
    drain();
    r.router.frame(32);
    drain();
    CHECK_FALSE(audio.xyFx().held());
    CHECK(audio.xyFx().routedTracks() == 0);

    fill();
    values.set("xy.tracks", 0, 1);
    values.set("xy.bypass", 0, 0);
    values.set("xy.tracks", 0, 5);
    drain();
    r.router.frame(48);
    drain();
    CHECK(audio.xyFx().routedTracks() == 5);

    values.set("xy.marble", 0, 1);
    values.set("xy.touch", 0, 1);
    drain();
    values.set("xy.touch", 0, 0);
    const auto* view = static_cast<const gui::screens::XyFxView*>(r.router.view(gui::screens::kXyFxView));
    REQUIRE(view);
    view->fling(1, 0);
    drain();
    REQUIRE(audio.xyFx().rolling());
    fill();
    view->setOption(12, 2, 1);
    view->setOption(13, 2, 1);
    view->setOption(13, 2, 0);
    values.set("xy.x", 0, 0.25f);
    r.router.frame(64); // a stale marble position while the new knob value is waiting
    CHECK(values.get("xy.x", 0) == 0.25f);
    drain();
    r.router.frame(80);
    drain();
    CHECK(audio.xyFx().option(12, 2) == 1);
    CHECK(audio.xyFx().option(13, 2) == 0);
    CHECK(audio.xyFx().x() == 0.25f);
    CHECK_FALSE(audio.xyFx().rolling());
}

TEST_CASE("XY FX views: re-enabling MARBLE through a full bridge resets ZERO gravity", "[app][xyfx][marble]")
{
    app::EngineHost host(2, 0, 44100.0);
    Rig r;
    r.context.engine = &host;
    auto& values = r.router.values();
    auto& audio = host.engine();
    const auto render = [&](int blocks) {
        for (int i = 0; i < blocks; ++i)
            audio.processBlock();
    };
    r.router.frame(0);
    values.set("xy.release", 0, 100);
    values.set("xy.marble", 0, 1);
    values.set("xy.gravity", 0, 2);
    render(1);
    r.router.frame(16);
    while (host.bridge().control(engine::bridge::ControlId::SelectedTrack, 0))
    {
    }
    values.set("xy.marble", 0, 0);
    values.set("xy.marble", 0, 1);
    CHECK(values.get("xy.gravity", 0) == 0.0f);
    render(32);
    r.router.frame(32);
    render(1);

    const auto* view = static_cast<const gui::screens::XyFxView*>(r.router.view(gui::screens::kXyFxView));
    REQUIRE(view);
    values.set("xy.touch", 0, 1);
    render(16);
    values.set("xy.touch", 0, 0);
    view->fling(2, 0);
    render(1);
    REQUIRE(audio.xyFx().rolling());
    CHECK_FALSE(audio.xyFx().engaged());
    render(100);
    CHECK_FALSE(audio.xyFx().rolling());
    CHECK_FALSE(audio.xyFx().running());
}

TEST_CASE("XY FX views: the xy.* values, the settings kept, the effect list with its knobs")
{
    Rig r;
    auto& v = r.router.values();
    REQUIRE(v.spec("xy.effect") != nullptr);
    REQUIRE(v.spec("xy.x") != nullptr);
    CHECK(v.get("xy.mix", 0) == 100.0f); // DRY / WET at 100 % by default
    CHECK(v.get("xy.xParam", 0) == -1.0f); // the effect's own pair
    CHECK(v.get("xy.output", 0) == 0.0f);  // default: MASTER
    CHECK(v.get("xy.limiter", 0) == 1.0f); // the safety limiter is on by default
    CHECK(v.get("xy.tracks", 0) == -1.0f); // default: the complete output
    v.set("xy.tracks", 0, 32769.0f);
    CHECK(v.get("xy.bypass", 0) == 0.0f);
    v.set("xy.bypass", 0, 1.0f);
    CHECK(r.settings.text("xy.bypass") == "1");
    CHECK(r.settings.text("xy.tracks") == "32769");
    v.set("xy.bypass", 0, 0.0f);
    v.set("xy.tracks", 0, -2.0f);
    CHECK(r.settings.text("xy.tracks") == "-2");
    v.set("xy.effect", 0, 2.0f);
    CHECK(v.get("xy.tracks", 0) == -2.0f);
    v.set("xy.x", 0, 1.7f); // clamped
    v.set("xy.output", 0, 7.0f);
    v.set("xy.limiter", 0, 0.0f);
    CHECK(v.get("xy.effect", 0) == 2.0f);
    CHECK(v.get("xy.x", 0) == 1.0f);
    CHECK(r.settings.text("xy.effect") == "2"); // a preference
    CHECK(r.settings.text("xy.x").empty());     // the pad's position is not
    CHECK(r.settings.text("xy.output") == "7");
    CHECK(r.settings.text("xy.limiter") == "0"); // the limiter is a preference too

    Rig again("3"); // a new start reads the preferences back
    CHECK(again.router.values().get("xy.effect", 0) == 3.0f);
    CHECK(again.router.values().get("xy.output", 0) == 2.0f);
    CHECK(again.router.values().get("xy.tracks", 0) == 32769.0f);
    CHECK(again.router.values().get("xy.bypass", 0) == 1.0f);

    const auto* view = static_cast<const gui::screens::XyFxView*>(r.router.view(gui::screens::kXyFxView));
    REQUIRE(view != nullptr);
    REQUIRE(view->effects.size() == 22);
    CHECK(view->effects[12].label == "NOISE SWEEP"); // XY FX's own transition effects after the pairs
    CHECK(view->effects[12].name == "NOISE SWEEP");
    CHECK(view->effects[12].knobs[0] == "FREQ");
    CHECK(view->effects[12].optionCount == 3); // TYPE, COLOR, ECHO
    CHECK(view->effects[19].label == "PING-PONG");
    CHECK(view->effects[20].label == "FREQ SHIFTER");
    CHECK(view->effects[21].label == "RESONATOR");
    {
        char b[32];
        const int k = view->format(15, 0, 0.0f, b, sizeof b); // GATE's DIVISION
        CHECK(std::string(b, static_cast<std::size_t>(k)) == "1/4");
    }
    CHECK(view->effects[13].label == "SYNTH SWEEP"); // after NOISE SWEEP
    CHECK(view->effects[13].knobs[0] == "PITCH");
    CHECK(view->effects[13].knobs[1] == "CUTOFF");
    CHECK(view->effects[13].optionCount == 3); // WAVE, STEP, ECHO
    for (int i : {12, 13})
    {
        const auto& echo = view->effects[i].options[2];
        CHECK(echo.label == "ECHO");
        REQUIRE(echo.values.size() == 2);
        CHECK(echo.values[0] == "OFF");
        CHECK(echo.values[1] == "ON");
        CHECK(view->option(i, 2) == 0);
    }
    view->setOption(12, 2, 1);
    CHECK(r.settings.text("xy.noiseSweep.echo") == "1");
    CHECK(view->option(13, 2) == 0);
    view->setOption(13, 2, 1);
    CHECK(r.settings.text("xy.synth.echo") == "1");
    const auto* restored = static_cast<const gui::screens::XyFxView*>(again.router.view(gui::screens::kXyFxView));
    REQUIRE(restored);
    CHECK(restored->option(12, 2) == 0);
    CHECK(restored->option(13, 2) == 1);
    {
        char b[32];
        const int k = view->format(13, 0, 0.5f, b, sizeof b); // PITCH: note 63
        CHECK(std::string(b, static_cast<std::size_t>(k)) == "D#4");
        const int a = view->format(13, 0, 0.0f, b, sizeof b);
        CHECK(std::string(b, static_cast<std::size_t>(a)) == "A1");
    }
    CHECK(view->effects[9].label == "LOOPER");
    CHECK(view->effects[9].knobs[0] == "LENGTH");
    CHECK(view->effects[9].knobs[1] == "DIRECTION");
    CHECK(view->effects[9].knobs[2] == "SPEED");
    CHECK(view->effects[0].label == "FILTER");
    CHECK(view->effects[0].knobs[0] == "CUT OFF");
    CHECK(view->effects[10].label == "FILTER / REVERB"); // the pairs after LOOPER
    CHECK(view->effects[10].name == "FILTER + REVERB");
    CHECK(view->effects[10].knobs[11] == "REV MIX RATIO"); // the second effect's knobs: 6–11, named
    CHECK(view->effects[11].label == "FILTER / DELAY"); // after LOOPER
    CHECK(view->effects[11].optionCount == 3);          // TYPE, SLOPE, SYNC
    CHECK(view->effects[11].options[2].label == "SYNC");
    CHECK(view->effects[1].label == "DELAY");
    CHECK(view->effects[2].label == "REVERB");
    for (const auto& e : view->effects)
        CHECK(e.label != "DUCKER");
    char buf[32];
    REQUIRE(view->format);
    const int n = view->format(0, 0, 0.566f, buf, sizeof buf); // the filter's Master default cutoff ≈ 1 kHz
    CHECK(std::string(buf, static_cast<std::size_t>(n)).find("Hz") != std::string::npos);

    view->format(0, 3, 0.0f, buf, sizeof buf);
    CHECK(std::string(buf) == "20 ms");
    view->format(10, 3, 1.0f, buf, sizeof buf);
    CHECK(std::string(buf) == "191 ms");
    const auto resonance = [&](int effect) {
        const int q = view->format(effect, 2, 1.0f, buf, sizeof buf);
        return std::string(buf, static_cast<std::size_t>(q));
    };
    v.set("xy.x", 0, 0.5f);
    for (int effect : {0, 10, 11})
        CHECK(resonance(effect) == "1.5");
    v.set("xy.x", 0, 1.0f);
    CHECK(resonance(0) == "0.9");
    v.set("xy.xParam", 0, 2.0f);
    v.set("xy.yParam", 0, 0.0f);
    v.set("xy.y", 0, 0.5f);
    CHECK(resonance(0) == "1.5");
    v.set("xy.y", 0, 0.0f);
    CHECK(resonance(0) == "0.9");
    view->setOption(0, 0, 2);
    CHECK(resonance(0) == "1.6"); // band-pass

    // DELAY SYNC ON: the delay's TIME reads in beats (the delay's own table).
    REQUIRE(view->setOption);
    view->setOption(1, 0, 1); // DELAY: SYNC ON
    CHECK(r.settings.text("xy.delayBus.sync") == "1");
    const int m = view->format(1, 0, 3.0f / 7.0f, buf, sizeof buf);
    CHECK(std::string(buf, static_cast<std::size_t>(m)) == "3/4 BEAT");
    CHECK(view->format(1, 0, 1.0f, buf, sizeof buf) > 0);
}

TEST_CASE("XY FX views: MARBLE offers a temporary release at the minimum and respects edits", "[xyfx][marble]")
{
    Rig r;
    auto& v = r.router.values();
    REQUIRE(v.spec("xy.marble") != nullptr);
    REQUIRE(v.spec("xy.gravity") != nullptr);
    v.set("xy.gravity", 0, 1);
    CHECK(v.get("xy.gravity", 0) == 0.0f);
    CHECK(v.get("xy.marble", 0) == 0.0f);
    CHECK(v.get("xy.release", 0) == 10.0f);
    v.set("xy.marble", 0, 1);
    CHECK(v.get("xy.release", 0) == 1500.0f);
    CHECK(r.settings.text("xy.release").empty());
    v.set("xy.gravity", 0, 1);
    CHECK(v.get("xy.gravity", 0) == 1.0f);
    v.set("xy.gravity", 0, 2);
    CHECK(v.get("xy.gravity", 0) == 2.0f);
    CHECK(r.settings.text("xy.gravity").empty());
    v.set("xy.marble", 0, 0);
    CHECK(v.get("xy.gravity", 0) == 0.0f);
    CHECK(v.get("xy.release", 0) == 10.0f);
    v.set("xy.marble", 0, 1);
    v.set("xy.release", 0, 750);
    CHECK(v.get("xy.release", 0) == 750.0f);
    CHECK(r.settings.text("xy.release") == "750");
    v.set("xy.marble", 0, 0);
    CHECK(v.get("xy.release", 0) == 750.0f);
    v.set("xy.marble", 0, 1);
    CHECK(v.get("xy.release", 0) == 750.0f);
    CHECK(r.settings.text("xy.marble").empty());
}
