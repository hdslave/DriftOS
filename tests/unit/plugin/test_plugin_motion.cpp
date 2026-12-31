// MOTION RECORD of a plug-in's parameters in the instance (plugin/clap/Instance.h, "Parameters" and "Touch"): what a
// lane plays over the step locks and under the matrix, the own value when it stops, the plug-in's own gestures, which
// keep every automation off a control the player holds, and what the player moved for the recorder (takeMoved).
#include "PadRig.h"

#include "plugin/clap/RemoteControls.h"

#include "fixtures/clap/Screen1Introspect.h"

#include <clap/ext/params.h>

#include <catch_amalgamated.hpp>

using plugin::clap::Instance;
using plugin::clap::PluginScreen;
using plugintest::PadRig;

namespace
{
constexpr auto X = PadRig::X, Y = PadRig::Y;
constexpr clap_id kX = PadIntrospect::id(PadRig::X), kY = PadIntrospect::id(PadRig::Y);
// A canvas point of the pad's screen that gives X = Y / 10 = v / 99.
constexpr double at(int v) { return v / 99.0; }
} // namespace

TEST_CASE("plug-in motion: a lane sends one value a block at most and gives the own value back", "[plugin][motion]")
{
    PadRig h;
    REQUIRE(h.inst->setValue(kX, 0.3));
    h.run();
    h.inst->idle(0);
    h.inst->clearDirty();
    h.pad.forget();
    const auto edits = h.inst->stateEdits();

    h.lane(X, 0.8);
    h.run();
    CHECK(h.held(X) == 0.8);
    CHECK(h.sent(X) == 1);
    h.run(5); // where it was: nothing to send
    CHECK(h.sent(X) == 1);
    h.lane(X, 0.9);
    h.lane(PadRig::Mode, 2.0);
    h.run(2);
    CHECK(h.held(X) == 0.9);
    CHECK(h.held(PadRig::Mode) == 2.0);
    CHECK(h.sent(X) == 2);
    CHECK(h.pad.mostInBlock == 1);

    // The knob, the state's edits and a save keep the own value.
    CHECK(h.own(X) == 0.3);
    CHECK(h.inst->effectiveValue(kX) == 0.9);
    CHECK(h.inst->stateEdits() == edits);
    h.inst->idle(1);
    CHECK_FALSE(h.inst->stateDirty());
    auto saved = h.inst->saveSettledState(0);
    REQUIRE(saved);
    PadRig copy;
    REQUIRE(copy.inst->loadState(saved.value()));
    CHECK(copy.own(X) == 0.3);
    CHECK(copy.own(PadRig::Mode) == 0.0);

    // A turn of the knob meanwhile is the own value; the lane is still what sounds.
    REQUIRE(h.inst->setValue(kX, 0.4));
    h.run(2);
    CHECK(h.held(X) == 0.9);
    CHECK(h.own(X) == 0.4);

    h.stop(X); // the lane, its pattern or the transport ended
    h.run();
    CHECK(h.held(X) == 0.4);
    CHECK(h.inst->effectiveValue(kX) == 0.4);
    CHECK(h.held(PadRig::Mode) == 2.0); // the other one plays on
    h.pad.forget();
    h.run(5);
    CHECK(h.sent(X) == 0);
    h.lanes.clear();
    h.run();
    CHECK(h.held(PadRig::Mode) == 0.0);
}

TEST_CASE("plug-in motion: a turn still queued at a rescan is the own value the lane gives back", "[plugin][motion]")
{
    PadRig h;
    REQUIRE(h.inst->setValue(kX, 0.3)); // no block has run since: the plug-in still holds its default
    const auto* host = h.inst->host();
    const auto* params = static_cast<const clap_host_params_t*>(host->get_extension(host, CLAP_EXT_PARAMS));
    REQUIRE(params != nullptr);
    params->rescan(host, CLAP_PARAM_RESCAN_TEXT);
    h.inst->idle(0);
    CHECK(h.own(X) == 0.3);

    h.lane(X, 0.8); // plays from the block that would have taken the turn
    h.run(2);
    CHECK(h.held(X) == 0.8);
    params->rescan(host, CLAP_PARAM_RESCAN_TEXT); // the plug-in reports the lane's value now
    h.run();
    CHECK(h.own(X) == 0.3);
    h.stop(X);
    h.run();
    CHECK(h.held(X) == 0.3);
}

TEST_CASE("plug-in motion: a lane's value is not read back as the own one", "[plugin][motion]")
{
    const bool ends = GENERATE(false, true);
    CAPTURE(ends);
    PadRig h;
    REQUIRE(h.inst->setValue(kX, 0.3));
    const auto* host = h.inst->host();
    const auto* params = static_cast<const clap_host_params_t*>(host->get_extension(host, CLAP_EXT_PARAMS));
    REQUIRE(params != nullptr);
    params->rescan(host, CLAP_PARAM_RESCAN_VALUES); // passed over for the turn: to be read again
    h.inst->idle(0);
    h.lane(X, 0.8);
    plugintest::Block out;
    h.audio.run([&] {
        base::ClipBlock clips;
        clips.motion = h.lanes;
        h.inst->syncClips(clips, -1);
        h.inst->process(h.ctx, nullptr, nullptr, out.l.data(), out.r.data());
        if (ends)
            h.inst->syncClips({}, -1); // the next block, which gives the own value back, has only begun
    });
    REQUIRE(h.held(X) == 0.8);
    h.inst->idle(h.now += 16);
    CHECK(h.own(X) == 0.3);
    h.stop(X);
    h.run();
    CHECK(h.held(X) == 0.3);
    CHECK(h.own(X) == 0.3);
}

TEST_CASE("plug-in motion: only the lane of this plug-in in this insert with this range plays", "[plugin][motion]")
{
    PadRig h;
    h.pad.forget();
    auto other = h.target(X);
    SECTION("another insert") { other.insert = 2; }
    SECTION("another plug-in") { ++other.plugin; }
    SECTION("another range") { other.high = 2.0; }
    SECTION("no such parameter") { other.id = 77; }
    h.lanes.push_back({other, 0.8, false});
    h.run(3);
    CHECK(h.sent(X) == 0);
    h.lanes = {{h.target(X), 0.8, true}}; // recorded as a stepped one
    h.run(3);
    CHECK(h.sent(X) == 0);
    h.lanes = {{h.target(X), 0.8, false}};
    h.run();
    CHECK(h.held(X) == 0.8);
}

TEST_CASE("plug-in motion: simultaneous releases never become a knob edit", "[plugin][motion][queued]")
{
    const bool rescanAtStop = GENERATE(false, true);
    CAPTURE(rescanAtStop);
    PadRig h;
    REQUIRE(h.inst->setValue(kX, 0.3));
    const auto* host = h.inst->host();
    const auto* params = static_cast<const clap_host_params_t*>(host->get_extension(host, CLAP_EXT_PARAMS));
    REQUIRE(params != nullptr);
    params->rescan(host, CLAP_PARAM_RESCAN_VALUES);
    h.inst->idle(0);
    h.lane(X, 0.7);
    h.offsets.push_back({h.target(X), 0.125f});
    const std::vector<base::PluginLane::Point> points {{2, 0.6, true}};
    h.locks.push_back({-1, h.inst->info().id, {}, kX, 0.0, 1.0, false, points});
    plugintest::Block out;
    h.audio.run([&] {
        base::ClipBlock clips;
        clips.lanes = h.locks;
        clips.motion = h.lanes;
        clips.offsets = h.offsets;
        clips.add(2, 0, true);
        h.inst->syncClips(clips, -1);
        h.inst->process(h.ctx, nullptr, nullptr, out.l.data(), out.r.data());
        h.inst->syncClips({}, -1); // STOP queued the releases but process has not applied them
    });
    REQUIRE(h.held(X) == Catch::Approx(0.825));
    if (rescanAtStop)
        params->rescan(host, CLAP_PARAM_RESCAN_VALUES);
    h.inst->idle(16);
    CHECK(h.own(X) == 0.3);
    h.audio.run([&] { h.inst->process(h.ctx, nullptr, nullptr, out.l.data(), out.r.data()); });
    h.inst->idle(32);
    CHECK(h.held(X) == 0.3);
    CHECK(h.own(X) == 0.3);
}

TEST_CASE("plug-in motion: a plug-in can limit a turn to a past lane value", "[plugin][motion][queued]")
{
    PadRig h;
    REQUIRE(h.inst->setValue(kX, 0.25));
    h.lane(X, 0.75);
    h.run();
    h.stop(X);
    h.run();
    REQUIRE(h.held(X) == 0.25);
    REQUIRE(h.inst->setValue(kX, 0.5));
    const auto* host = h.inst->host();
    const auto* params = static_cast<const clap_host_params_t*>(host->get_extension(host, CLAP_EXT_PARAMS));
    REQUIRE(params != nullptr);
    params->rescan(host, CLAP_PARAM_RESCAN_VALUES);
    h.inst->idle(48);
    REQUIRE(h.own(X) == 0.5);
    h.block();
    REQUIRE(h.held(X) == 0.5);
    h.pad.values[X] = 0.25; // silently limited after taking the edit, no report
    h.inst->idle(64);
    CHECK(h.own(X) == 0.25);
}

TEST_CASE("plug-in motion: a lane plays above the held step lock and below the matrix", "[plugin][motion][matrix]")
{
    PadRig h;
    REQUIRE(h.inst->setValue(kX, 0.3));
    const std::vector<base::PluginLane::Point> points {{2, 0.6, true}, {4, 0.2, true}};
    h.locks.push_back({-1, h.inst->info().id, {}, kX, 0.0, 1.0, false, points});
    h.run(2, 2);
    REQUIRE(h.held(X) == 0.6);

    h.lane(X, 0.8);
    h.run(2);
    CHECK(h.held(X) == 0.8);
    h.offsets.push_back({h.target(X), 0.125f});
    h.run(2);
    CHECK(h.held(X) == Catch::Approx(0.925));
    h.pad.forget();
    h.run(1, 4); // the next lock: held for later, not heard now
    CHECK(h.held(X) == Catch::Approx(0.925));
    CHECK(h.pad.mostInBlock <= 1);
    h.stop(X);
    h.run();
    CHECK(h.held(X) == Catch::Approx(0.325)); // the lock of step 4, and the matrix on top
    h.offsets.clear();
    h.run();
    CHECK(h.held(X) == Catch::Approx(0.2));
    h.locks.clear();
    h.run();
    CHECK(h.held(X) == Catch::Approx(0.3));
    CHECK(h.inst->effectiveValue(kX) == Catch::Approx(0.3));
}

TEST_CASE("plug-in motion: nothing moves a control the player holds on the plug-in's screen", "[plugin][motion][touch]")
{
    PadRig h;
    PluginScreen screen(*h.inst);
    REQUIRE(screen.open());
    const std::vector<base::PluginLane::Point> points {{2, 6.0, true}, {4, 2.0, true}};
    h.locks.push_back({-1, h.inst->info().id, {}, kY, 0.0, 10.0, false, points});
    h.offsets.push_back({h.target(Y), 0.125f});
    h.lane(X, 0.8);
    h.run(2, 2);
    REQUIRE(h.held(X) == 0.8);
    REQUIRE(h.held(Y) == Catch::Approx(7.25));
    CHECK(h.moved().empty()); // nothing of it is the player's

    REQUIRE(screen.touch(SIXTEEN_TOUCH_DOWN, 20, 40));
    h.run();
    h.pad.forget();
    for (int k = 0; k < 20; ++k) // the lane goes on, a step lock and the matrix come by
    {
        h.lane(X, 0.5 + k * 0.01);
        h.offsets[0].amount = 0.1f + static_cast<float>(k) * 0.01f;
        h.run(2, k == 10 ? 4 : -1);
    }
    CHECK(h.held(X) == at(20));
    CHECK(h.held(Y) == Catch::Approx(at(40) * 10));
    CHECK(h.pad.whileTouched == 0);
    CHECK(h.sent(X) + h.sent(Y) == 0);
    CHECK(h.own(X) == at(20)); // where the player put it: the own value

    REQUIRE(screen.touch(SIXTEEN_TOUCH_MOVE, 30, 50));
    h.run();
    CHECK(h.own(X) == at(30));
    REQUIRE(screen.touch(SIXTEEN_TOUCH_UP, 30, 50));
    h.lane(X, 0.7);
    h.run(); // the END is on its way to the UI
    CHECK(h.held(X) == at(30));
    for (int k = 0; k < 3; ++k) // saves between two UI frames take in the reports, and leave the touch to the UI
        REQUIRE(h.inst->saveState());
    h.run();
    CHECK(h.held(X) == at(30));
    h.frames(2);
    CHECK(h.held(X) == 0.7); // the lane again
    const double offset = static_cast<double>(h.offsets[0].amount) * 10;
    CHECK(h.held(Y) == Catch::Approx(at(50) * 10 + offset)); // the matrix on the player's value
    h.run(1, 2);
    CHECK(h.held(Y) == Catch::Approx(6.0 + offset)); // and the locks from their next step
    h.lanes.clear();
    h.offsets.clear();
    h.locks.clear();
    h.run(2);
    CHECK(h.held(X) == at(30));
    CHECK(h.held(Y) == Catch::Approx(at(50) * 10));
    CHECK(h.pad.whileTouched == 0);
}

TEST_CASE("plug-in motion: takeMoved gives what the player moved, a resting finger each time", "[plugin][motion][touch]")
{
    using Moves = std::vector<plugin::clap::ParamValue>;
    PadRig h;
    PluginScreen screen(*h.inst);
    REQUIRE(screen.open());
    const auto value = [](const Moves& moves, clap_id id) {
        const auto it = std::ranges::find(moves, id, &plugin::clap::ParamValue::id);
        return it != moves.end() ? it->value : -1.0;
    };
    CHECK(h.moved().empty());

    REQUIRE(screen.touch(SIXTEEN_TOUCH_DOWN, 20, 40));
    REQUIRE(screen.touch(SIXTEEN_TOUCH_MOVE, 30, 40));
    h.run();
    auto moves = h.moved();
    CHECK(moves.size() == 2);
    CHECK(value(moves, kX) == at(30)); // the latest
    CHECK(value(moves, kY) == Catch::Approx(at(40) * 10));
    for (int k = 0; k < 4; ++k) // the finger rests: no event from the plug-in, still a move
    {
        h.run();
        moves = h.moved();
        CHECK(moves.size() == 2);
        CHECK(value(moves, kX) == at(30));
    }
    REQUIRE(screen.touch(SIXTEEN_TOUCH_MOVE, 35, 40));
    REQUIRE(screen.touch(SIXTEEN_TOUCH_UP, 35, 40));
    h.run();
    CHECK(value(h.moved(), kX) == at(35)); // the last value of a finger that has left
    h.run();
    CHECK(h.moved().empty());

    // A plug-in that reports a value without a gesture; one that asks for it not to be recorded.
    h.pad.reportValue = 0.25;
    h.pad.report = PadRig::Drift;
    h.run();
    CHECK(value(h.moved(), PadIntrospect::id(PadRig::Drift)) == 0.25);
    h.pad.reportValue = 0.75;
    h.pad.reportFlags = CLAP_EVENT_DONT_RECORD;
    h.pad.report = PadRig::Drift;
    h.run();
    CHECK(h.own(PadRig::Drift) == 0.75);
    CHECK(h.moved().empty());

    // The host's own controls; a state is no move.
    REQUIRE(h.inst->setValue(kY, 1.0));
    REQUIRE(h.inst->setValue(kY, 2.0));
    moves = h.moved();
    CHECK(moves.size() == 1);
    CHECK(value(moves, kY) == 2.0);
    h.run();
    CHECK(h.moved().empty());
    auto state = PadRig().inst->saveState();
    REQUIRE(state);
    REQUIRE(h.inst->loadState(state.value()));
    h.run();
    CHECK(h.own(Y) == 5.0);
    CHECK(h.moved().empty());

    // What a lane plays is no move either, though the plug-in reports it back.
    h.pad.echo = true;
    h.lane(X, 0.8);
    h.run(3);
    h.lane(X, 0.6);
    h.run(3);
    CHECK(h.moved().empty());
    CHECK(h.own(X) == 0.5);
}

TEST_CASE("plug-in motion: takeMoved keeps the press of a button that springs back in the same frame", "[plugin][motion]")
{
    using Moves = std::vector<plugin::clap::ParamValue>;
    constexpr clap_id kMode = PadIntrospect::id(PadRig::Mode);
    PadRig h;
    const auto values = [](const Moves& moves) {
        std::vector<double> out;
        for (const auto& m : moves)
            out.push_back(m.id == kMode ? m.value : -1.0);
        return out;
    };
    h.pad.springs = PadRig::Mode;
    REQUIRE(h.inst->setValue(kMode, 1.0));
    h.run();
    CHECK(h.own(PadRig::Mode) == 0.0);
    CHECK(values(h.moved()) == std::vector<double> {1.0, 0.0});
    CHECK(h.moved().empty());
    // Pressed in one frame, back in the next.
    REQUIRE(h.inst->setValue(kMode, 1.0));
    CHECK(values(h.moved()) == std::vector<double> {1.0});
    h.run();
    CHECK(values(h.moved()) == std::vector<double> {0.0});
    // A choice that goes on, and a continuous parameter that comes back: the latest value alone.
    h.pad.springs = -1;
    for (const double v : {1.0, 2.0, 3.0})
        REQUIRE(h.inst->setValue(kMode, v));
    CHECK(values(h.moved()) == std::vector<double> {3.0});
    const double x = h.own(X);
    REQUIRE(h.inst->setValue(kX, 0.9));
    REQUIRE(h.inst->setValue(kX, x));
    CHECK(h.moved().size() == 1);
}

TEST_CASE("plug-in motion: a gesture whose END never comes ends with the screen, a restart or a loaded state",
          "[plugin][motion][touch]")
{
    PadRig h;
    h.pad.loseEnds = true;
    auto state = h.inst->saveState();
    REQUIRE(state);
    PluginScreen screen(*h.inst);
    REQUIRE(screen.open());
    h.lane(X, 0.8);
    h.run();
    REQUIRE(screen.touch(SIXTEEN_TOUCH_DOWN, 20, 40));
    REQUIRE(screen.touch(SIXTEEN_TOUCH_UP, 20, 40));
    h.run(4);
    REQUIRE(h.held(X) == at(20));
    REQUIRE(h.moved().size() == 2);

    SECTION("the screen closes")
    {
        screen.close();
        h.frames(10);
        CHECK(h.held(X) == 0.8);
        CHECK(h.own(X) == at(20));
    }
    SECTION("a state is loaded")
    {
        REQUIRE(h.inst->loadState(state.value()));
        h.run(2);
        CHECK(h.held(X) == 0.8);
        CHECK(h.own(X) == 0.5);
    }
    SECTION("the plug-in restarts")
    {
        while (! h.inst->detach())
            h.run();
        h.inst->deactivate();
        REQUIRE(h.inst->activate(44100.0));
        h.run(4);
        CHECK(h.held(X) == 0.8);
    }
    static_cast<void>(h.moved());
    h.run();
    CHECK(h.moved().empty());
    h.lanes.clear();
    h.run();
    CHECK(h.held(X) == h.own(X));

    // The next touch counts again.
    h.pad.loseEnds = false;
    REQUIRE(screen.open());
    h.lane(X, 0.8);
    h.run();
    h.pad.forget();
    REQUIRE(screen.touch(SIXTEEN_TOUCH_DOWN, 60, 40));
    h.lane(X, 0.7);
    h.frames(12);
    CHECK(h.held(X) == at(60));
    CHECK(h.moved().size() == 2);
    REQUIRE(screen.touch(SIXTEEN_TOUCH_UP, 60, 40));
    h.frames(3);
    CHECK(h.held(X) == 0.7);
}

TEST_CASE("plug-in motion: a state loaded under a lane becomes the own value, and the lane plays on",
          "[plugin][motion][state]")
{
    PadRig preset;
    REQUIRE(preset.inst->setValue(kX, 0.1));
    preset.run();
    auto state = preset.inst->saveState();
    REQUIRE(state);

    PadRig h;
    h.lane(X, 0.8);
    h.run(2);
    REQUIRE(h.inst->loadState(state.value()));
    CHECK(h.held(X) == 0.1);
    h.run();
    CHECK(h.held(X) == 0.8); // though the lane has not moved
    CHECK(h.own(X) == 0.1);
    h.lanes.clear();
    h.run();
    CHECK(h.held(X) == 0.1);
}

TEST_CASE("plug-in motion: a state's value counts though a lane has played the same one", "[plugin][motion][state]")
{
    PadRig preset;
    REQUIRE(preset.inst->setValue(kX, 0.0));
    REQUIRE(preset.inst->setValue(PadIntrospect::id(PadRig::Mode), 1.0));
    preset.run();
    auto state = preset.inst->saveState();
    REQUIRE(state);

    PadRig h;
    REQUIRE(h.inst->setValue(PadIntrospect::id(PadRig::Mode), 3.0));
    h.lane(X, 0.8);
    h.lane(PadRig::Mode, 1.0);
    h.run();
    h.lane(PadRig::Mode, 2.0);
    h.run();
    std::vector<double> before;
    h.inst->pluginValues(before);
    SECTION("a loaded state")
    {
        REQUIRE(h.inst->loadState(state.value()));
        CHECK(h.own(X) == 0.0); // the lane has sent one value so far
        CHECK(h.own(PadRig::Mode) == 1.0);
    }
    SECTION("the plug-in's own screen")
    {
        h.pad.values[PadRig::Mode] = 1.0;
        CHECK(h.inst->adoptPluginValues(before) == 1);
        h.run();
        CHECK(h.own(PadRig::Mode) == 1.0);
    }
    SECTION("nothing changed")
    {
        CHECK(h.inst->adoptPluginValues(before) == 0);
        CHECK(h.own(PadRig::Mode) == 3.0);
    }
}

TEST_CASE("plug-in motion: the host's pad and a reset count under a lane though the own value stays",
          "[plugin][motion][remote][plugin-xy]")
{
    using Moves = std::vector<plugin::clap::ParamValue>;
    const auto only = [](const Moves& moves, clap_id id, double value) {
        return moves.size() == 1 && moves[0].id == id && moves[0].value == value;
    };
    PadRig h;
    REQUIRE(h.inst->setValue(kX, 0.3));
    h.run();
    h.lane(X, 0.8);
    h.run(2);
    REQUIRE(h.held(X) == 0.8);
    CHECK(h.inst->automated(kX));
    CHECK_FALSE(h.inst->automated(kY));
    h.moved();

    plugin::clap::RemoteControls controls(*h.inst);
    controls.movePad({kX, kY}, {0.3, 5.0}); // where both controls stand; no lane plays Y
    h.run();
    CHECK(only(h.moved(), kX, 0.3));
    h.run();
    CHECK(only(h.moved(), kX, 0.3)); // the finger rests
    controls.releasePad();
    h.run();
    CHECK(h.moved().empty());

    REQUIRE(h.inst->setValue(kX, 0.5));
    h.run();
    h.moved();
    REQUIRE(controls.resetParam(kX)); // at its default already
    CHECK(only(h.moved(), kX, 0.5));
    h.stop(X);
    h.run();
    REQUIRE(controls.resetParam(kX));
    CHECK(h.moved().empty());
}

TEST_CASE("plug-in motion: a lane rests while its parameter is recorded or taken over", "[plugin][motion]")
{
    PadRig h;
    REQUIRE(h.inst->setValue(kX, 0.3));
    h.lane(X, 0.8);
    h.lane(Y, 8.0);
    h.run(2);
    h.inst->setMotionRest(kX, Instance::MotionLive, true);
    h.run();
    CHECK(h.held(X) == 0.3);
    CHECK(h.held(Y) == 8.0);
    h.inst->setMotionRest(kX, Instance::MotionTaken, true);
    h.inst->setMotionRest(kX, Instance::MotionLive, false);
    h.run();
    CHECK(h.held(X) == 0.3); // still taken over
    h.inst->setMotionRest(kX, Instance::MotionTaken, false);
    h.run();
    CHECK(h.held(X) == 0.8);
}

TEST_CASE("plug-in motion: an insert that sleeps on silence does not pile lane values up", "[plugin][motion][fx]")
{
    plugin::clap::DsoRegistry reg;
    plugintest::AudioThread audio;
    auto made = Instance::create(reg, plugintest::padFixture(), "test.pad.fx", plugin::clap::Role::Effect);
    REQUIRE(made);
    auto& inst = *made.value();
    REQUIRE(inst.activate(44100.0));
    auto& pad = plugintest::pad(inst);
    plugintest::Block in, out;
    in.l.fill(1.0f);
    in.r.fill(1.0f);
    engine::BlockContext ctx {};
    base::PluginMotion lane {{base::routeToken("test.pad.fx"), 0, kX, 1, 0.0, 1.0}, 0.0, false};
    base::ClipBlock clips;
    clips.motion = {&lane, 1};
    audio.run([&] {
        for (int k = 0; k < 2000; ++k) // no process(): the engine does not run it
        {
            lane.value = k / 2000.0;
            inst.syncClips(clips, 1);
        }
        for (int k = 0; k < 2; ++k)
        {
            lane.value = 0.75;
            inst.syncClips(clips, 1);
            inst.process(ctx, in.l.data(), in.r.data(), out.l.data(), out.r.data());
        }
    });
    CHECK(out.l[0] == 0.75f);
    CHECK(pad.mostInBlock == 1);
    CHECK(pad.count[0] <= 2);
}

TEST_CASE("plug-in motion: a finger on an org.sixteen.screen/1 screen counts as a move until it leaves",
          "[plugin][motion][touch][v1]")
{
    plugintest::Hosted h(plugintest::fixture("clap_screen1_fixture.clap"), "test.screen1");
    PluginScreen screen(*h.inst);
    REQUIRE(screen.open());
    std::vector<plugin::clap::ParamValue> moves;
    constexpr clap_id kCutoff = 10;
    REQUIRE(screen.touch(SIXTEEN_TOUCH_V1_DOWN, SIXTEEN_SCREEN_V1_WIDTH - 1, 100));
    for (std::uint32_t k = 0; k < 3; ++k)
    {
        h.block();
        h.inst->idle(16 * k);
        h.inst->takeMoved(moves);
        REQUIRE(moves.size() == 1); // not its read-only Meter
        CHECK(moves[0].id == kCutoff);
        CHECK(moves[0].value == 1.0);
    }
    screen.touch(SIXTEEN_TOUCH_V1_UP, SIXTEEN_SCREEN_V1_WIDTH - 1, 100);
    h.inst->takeMoved(moves);
    CHECK(moves.empty());

    // What a lane sets between the two readings of an input is not taken for the player's.
    const base::PluginMotion lane {{base::routeToken("test.screen1"), 0, 11, -1, 0.0, 1.0}, 0.75, false};
    base::ClipBlock clips;
    clips.motion = {&lane, 1};
    std::vector<double> before;
    h.inst->pluginValues(before);
    plugintest::Block out;
    h.audio.run([&] {
        h.inst->syncClips(clips, -1);
        h.inst->process(h.ctx, nullptr, nullptr, out.l.data(), out.r.data());
    });
    CHECK(h.inst->effectiveValue(11) == 0.75);
    CHECK(h.inst->adoptPluginValues(before) == 0);
    h.inst->takeMoved(moves);
    CHECK(moves.empty());
    CHECK(h.inst->value(11) == 0.25);
}
