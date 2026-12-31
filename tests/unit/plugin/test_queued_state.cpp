// A plug-in's state taken while host edits still wait in the queue to the audio thread (plugin/clap/Instance.h
// "State"): such a save keeps the dirty flag (the next autosave writes the edits); an explicit save
// (saveSettledState) waits for the audio thread to take them, or, when nothing renders, saves through a temporary
// inactive instance that gets them by a main-thread flush. A plug-in without clap.state saves from the value cache,
// which holds them already, and the values the plug-in reported itself since the last UI frame. Through PluginTracks:
// an autosave right after a knob turn writes the turn on its next round; a settled save (a user SAVE) writes it at
// once.
#include "PluginTestUtil.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/Enums.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/clap/RemoteControls.h"
#include "plugin/host/PluginTracks.h"

#include "base/os/DynLib.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include "fixtures/clap/FixtureProbe.h"

#include <clap/ext/params.h>

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <thread>
#include <vector>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;
using plugintest::Hosted;

namespace
{
constexpr const char* kSynthId = "test.synth.clap";
constexpr clap_id kGain = 1;

// Gain in the behaviour fixture's clap.state ("TSY1" + a double); -1 when it is not one.
double gainIn(const std::vector<std::byte>& state)
{
    double g = 0.0;
    if (state.size() != 4 + sizeof g || std::memcmp(state.data(), "TSY1", 4) != 0)
        return -1.0;
    std::memcpy(&g, state.data() + 4, sizeof g);
    return g;
}
} // namespace

TEST_CASE("queued state: clearing a parameter discards its pending edits", "[plugin][state][queued]")
{
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    REQUIRE(h.inst->setValue(kGain, 0.5));
    constexpr clap_id restart = 2;
    REQUIRE(h.inst->setValue(restart, 0.0));
    const auto* host = h.inst->host();
    const auto* params = static_cast<const clap_host_params_t*>(host->get_extension(host, CLAP_EXT_PARAMS));
    REQUIRE(params != nullptr);
    params->clear(host, kGain, CLAP_PARAM_CLEAR_ALL);
    h.inst->idle(0);
    CHECK(h.inst->value(kGain) == 1.0);
    CHECK(h.inst->editsPending());
    h.block();
    CHECK_FALSE(h.inst->editsPending());
    const auto state = h.inst->saveState();
    REQUIRE(state);
    CHECK(gainIn(state.value()) == 1.0);
}

TEST_CASE("queued state: a save before the audio thread took a knob turn keeps the dirty flag; a settled one has it",
          "[plugin][state][queued]")
{
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    h.block();
    h.inst->clearDirty();
    REQUIRE(h.inst->setValue(kGain, 0.5)); // queued: no block has run since
    CHECK(h.inst->editsUndelivered());
    CHECK(h.inst->value(kGain) == 0.5); // the cache has it, the plug-in not yet

    auto stale = h.inst->saveState();
    REQUIRE(stale);
    CHECK(gainIn(stale.value()) == 1.0); // the plug-in's own state: without the turn
    CHECK(h.inst->stateDirty());         // so the next save writes it again

    // Nothing renders: no wait (0), the state through a temporary copy with the queued value applied.
    auto settled = h.inst->saveSettledState(0);
    REQUIRE(settled);
    CHECK(gainIn(settled.value()) == 0.5);
    CHECK(h.inst->stateDirty()); // the live plug-in itself has not taken it yet
    CHECK(h.inst->editsUndelivered());

    // The block takes it: now the plug-in's own state has it and a save clears the flag.
    h.block();
    CHECK_FALSE(h.inst->editsUndelivered());
    auto now = h.inst->saveState();
    REQUIRE(now);
    CHECK(gainIn(now.value()) == 0.5);
    CHECK_FALSE(h.inst->stateDirty());
    CHECK(plugintest::introspect(*h.inst).wrongThread == 0);
    CHECK(h.inst->hostThreadViolations() == 0);
}

TEST_CASE("queued state: a settled save waits for a rendering audio thread to take the turn", "[plugin][state][queued]")
{
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    h.block();
    h.inst->clearDirty();
    std::atomic<bool> stop {false};
    std::thread renderer([&] {
        while (! stop.load())
        {
            h.block();
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
    });
    REQUIRE(h.inst->setValue(kGain, 1.25));
    auto settled = h.inst->saveSettledState(2000);
    stop = true;
    renderer.join();
    REQUIRE(settled);
    CHECK(gainIn(settled.value()) == 1.25);
    CHECK_FALSE(h.inst->stateDirty()); // the live plug-in's own state, delivered: no copy was needed
    CHECK(h.inst->hostThreadViolations() == 0);
}

TEST_CASE("queued state: a plug-in without clap.state saves the queued turn from the cache", "[plugin][state][queued]")
{
    Hosted h(plugintest::effectFixture(), "test.instrument");
    h.block();
    h.inst->clearDirty();
    REQUIRE(h.inst->setValue(42, 80.0));
    auto st = h.inst->saveState();
    REQUIRE(st);
    CHECK(std::string(reinterpret_cast<const char*>(st.value().data()), st.value().size()) == "params-v1:[[42, 80]]");
    CHECK_FALSE(h.inst->stateDirty());

    plugin::clap::RemoteControls controls(*h.inst);
    unsigned count = 0;
    while (count < 2048 && h.inst->edit(42, 60.0))
        ++count;
    REQUIRE(count < 2048);
    controls.movePad({42, CLAP_INVALID_ID}, {93.0, 0});
    controls.releasePad();
    auto saved = controls.saveSettledState();
    REQUIRE(saved);
    CHECK(std::string(reinterpret_cast<const char*>(saved.value().data()), saved.value().size()) == "params-v1:[[42, 93]]");
    CHECK(h.inst->value(42) == 60.0);
}

TEST_CASE("queued state: a save right after the plug-in changed a value itself has the new value",
          "[plugin][state][queued]")
{
    Hosted h(plugintest::effectFixture(), "test.instrument"); // no clap.state: params-v1 from the value cache
    auto lib = base::os::DynLib::open(plugintest::effectFixture());
    REQUIRE(lib);
    const auto probeFn = lib.value().function<ClapFixtureProbeFn>("clap_fixture_probe");
    REQUIRE(probeFn != nullptr);
    ClapFixtureProbe* probe = probeFn();
    plugintest::Block b;
    h.block({plugintest::note(engine::notes::NoteKind::On, 0, 60, 127, 1)}, b); // processing
    h.inst->idle(0);
    h.inst->clearDirty();
    probe->outputGain = 66; // its own interface moves it: an output event of the next block
    h.block();
    auto st = h.inst->saveState(); // in the same UI frame: no idle() took the event into the cache yet
    REQUIRE(st);
    CHECK(std::string(reinterpret_cast<const char*>(st.value().data()), st.value().size()) == "params-v1:[[42, 66]]");
    CHECK(h.inst->value(42) == 66.0);
    h.inst->idle(1);
    CHECK_FALSE(h.inst->stateDirty()); // saved with it: nothing left for the autosave
}

TEST_CASE("queued state: a value a plug-in with clap.state changed itself is there to save, without its mark_dirty",
          "[plugin][state][queued]")
{
    // CLAP (ext/state.h): a parameter value that changes says by itself that the state is dirty.
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    auto& fx = plugintest::introspect(*h.inst);
    plugintest::Block b;
    h.block({plugintest::note(engine::notes::NoteKind::On, 0, 60, 127, 1)}, b);
    h.inst->idle(0);
    h.inst->clearDirty();
    h.block();
    h.inst->idle(1);
    REQUIRE_FALSE(h.inst->stateDirty()); // it plays, and changes nothing
    fx.selfGain = 0.25;                  // its own screen moves Gain: a value among the next block's events
    h.block();
    h.inst->idle(2);
    REQUIRE(h.inst->value(kGain) == 0.25);
    CHECK(h.inst->stateDirty());
    auto state = h.inst->saveState();
    REQUIRE(state);
    CHECK(gainIn(state.value()) == 0.25);
    CHECK_FALSE(h.inst->stateDirty());
    fx.selfGain = 0.25; // where it is already
    h.block();
    h.inst->idle(3);
    CHECK_FALSE(h.inst->stateDirty());
}

namespace
{
// What a plug-in does when the texts or values of its parameters are others: params.rescan on the main thread, which
// the next UI frame answers by reading all of them again.
void rescan(Instance& inst, clap_param_rescan_flags flags)
{
    const auto* host = inst.host();
    const auto* params = static_cast<const clap_host_params_t*>(host->get_extension(host, CLAP_EXT_PARAMS));
    REQUIRE(params != nullptr);
    params->rescan(host, flags);
    inst.idle(0);
}
} // namespace

TEST_CASE("queued state: a rescan keeps the knob turns the audio thread has not taken yet", "[plugin][state][queued]")
{
    const auto flags = GENERATE(as<clap_param_rescan_flags> {}, CLAP_PARAM_RESCAN_TEXT, CLAP_PARAM_RESCAN_VALUES);
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    h.block();
    REQUIRE(h.inst->setValue(kGain, 0.5)); // queued: the plug-in still reports 1.0
    rescan(*h.inst, flags);
    CHECK(h.inst->editsUndelivered());
    CHECK(h.inst->value(kGain) == 0.5);
    REQUIRE(h.inst->setValue(kGain, h.inst->value(kGain) + 0.25)); // the encoder's next step goes on from there
    rescan(*h.inst, flags);
    CHECK(h.inst->value(kGain) == 0.75); // the last one queued
    h.block();
    auto state = h.inst->saveState();
    REQUIRE(state);
    CHECK(gainIn(state.value()) == 0.75);

    // Delivered: from here on the plug-in's own value counts again.
    plugintest::introspect(*h.inst).selfGain = 0.25;
    plugintest::Block b;
    h.block({plugintest::note(engine::notes::NoteKind::On, 0, 60, 127, 1)}, b);
    rescan(*h.inst, flags);
    CHECK(h.inst->value(kGain) == 0.25);
}

TEST_CASE("queued state: a value a rescan read before the plug-in reported it is an edit still",
          "[plugin][state][queued]")
{
    // A plug-in whose own screen moves a value can ask for a rescan too (the texts read otherwise now), and the next
    // UI frame can come before the block that reports the value.
    const auto flags = GENERATE(as<clap_param_rescan_flags> {}, CLAP_PARAM_RESCAN_TEXT, CLAP_PARAM_RESCAN_VALUES);
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    auto& fx = plugintest::introspect(*h.inst);
    plugintest::Block b;
    h.block({plugintest::note(engine::notes::NoteKind::On, 0, 60, 127, 1)}, b);
    REQUIRE(h.inst->setValue(kGain, 0.25));
    h.block();
    const auto quarter = h.inst->saveState();
    REQUIRE(quarter);
    REQUIRE(h.inst->setValue(kGain, 1.0));
    h.block();
    h.inst->idle(0);
    REQUIRE(h.inst->saveState());
    REQUIRE_FALSE(h.inst->stateDirty());
    fx.quietGain = 0.25; // it has the value, and has not said so yet
    h.block();
    const auto edits = h.inst->stateEdits();
    rescan(*h.inst, flags);
    REQUIRE(h.inst->value(kGain) == 0.25);
    CHECK_FALSE(h.inst->stateDirty()); // it can be one its own sequence chose
    SECTION("the report marks it")
    {
        rescan(*h.inst, flags); // read once more, as it was
        fx.selfGain = 0.25;
        h.block();
        h.inst->idle(1);
        CHECK(h.inst->stateDirty());
        CHECK(h.inst->stateEdits() == edits + 1);
        h.inst->clearDirty();
        fx.selfGain = 0.25; // said again: no edit
        h.block();
        h.inst->idle(2);
        CHECK_FALSE(h.inst->stateDirty());
        CHECK(h.inst->stateEdits() == edits + 1);
    }
    SECTION("it went back to what it was before it said anything")
    {
        fx.quietGain = 1.0;
        h.block();
        rescan(*h.inst, flags);
        fx.selfGain = 1.0;
        h.block();
        h.inst->idle(1);
        CHECK(h.inst->value(kGain) == 1.0);
        CHECK_FALSE(h.inst->stateDirty());
        CHECK(h.inst->stateEdits() == edits);
    }
    SECTION("a state loaded meanwhile brought it")
    {
        REQUIRE(h.inst->loadState(quarter.value()));
        const auto loaded = h.inst->stateEdits();
        fx.selfGain = 0.25;
        h.block();
        h.inst->idle(1);
        CHECK_FALSE(h.inst->stateDirty());
        CHECK(h.inst->stateEdits() == loaded);
    }
    SECTION("a save meanwhile has it already")
    {
        const auto state = h.inst->saveState();
        REQUIRE(state);
        REQUIRE(gainIn(state.value()) == 0.25);
        fx.selfGain = 0.25;
        h.block();
        h.inst->idle(1);
        CHECK_FALSE(h.inst->stateDirty());
        CHECK(h.inst->stateEdits() == edits);
    }
}

TEST_CASE("queued state: a value a rescan reads to another rounding is no edit", "[plugin][state][queued]")
{
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    auto& fx = plugintest::introspect(*h.inst);
    plugintest::Block b;
    h.block({plugintest::note(engine::notes::NoteKind::On, 0, 60, 127, 1)}, b);
    h.inst->idle(0);
    h.inst->clearDirty();
    const double rounded = 1.0 + 1.0e-8; // as from a plug-in that keeps it as a float
    fx.quietGain = rounded;
    h.block();
    rescan(*h.inst, CLAP_PARAM_RESCAN_TEXT);
    REQUIRE(h.inst->value(kGain) == rounded);
    fx.selfGain = rounded;
    h.block();
    h.inst->idle(1);
    CHECK_FALSE(h.inst->stateDirty());
    CHECK(h.inst->stateEdits() == 0);
}

TEST_CASE("queued state: a save takes in what the plug-in reported since the last UI frame", "[plugin][state][queued]")
{
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    auto& fx = plugintest::introspect(*h.inst);
    plugintest::Block b;
    h.block({plugintest::note(engine::notes::NoteKind::On, 0, 60, 127, 1)}, b);
    h.inst->idle(0);
    h.inst->clearDirty();
    fx.selfGain = 0.25;
    h.block();
    const auto state = h.inst->saveState();
    REQUIRE(state);
    REQUIRE(gainIn(state.value()) == 0.25);
    CHECK_FALSE(h.inst->stateDirty());
    const auto edits = h.inst->stateEdits();
    h.inst->idle(1);
    CHECK_FALSE(h.inst->stateDirty()); // the report was in that save: nothing to write again
    CHECK(h.inst->stateEdits() == edits);
}

TEST_CASE("queued state: a restart keeps the knob turns the audio thread has not taken yet", "[plugin][state][queued]")
{
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    REQUIRE(h.inst->setValue(kGain, 0.5));
    h.inst->host()->request_restart(h.inst->host());
    h.inst->idle(0);
    REQUIRE(h.inst->restarts() == 1);
    CHECK(h.inst->editsUndelivered());
    CHECK(h.inst->value(kGain) == 0.5);
    h.block();
    auto state = h.inst->saveState();
    REQUIRE(state);
    CHECK(gainIn(state.value()) == 0.5);
}

TEST_CASE("queued state: a value the plug-in reported before a knob turn does not undo it", "[plugin][state][queued]")
{
    const bool taken = GENERATE(false, true); // the turn reached the plug-in before the UI frame read the report
    CAPTURE(taken);
    constexpr clap_id restart = 2;
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    auto& fx = plugintest::introspect(*h.inst);
    plugintest::Block b;
    h.block({plugintest::note(engine::notes::NoteKind::On, 0, 60, 127, 1)}, b);
    h.inst->idle(0);
    fx.selfGain = 0.25;
    h.block();                             // its own screen moves Gain, and it says so
    REQUIRE(h.inst->setValue(kGain, 0.5)); // the player turns the same knob before the UI frame
    if (taken)
        h.block();
    REQUIRE(h.inst->setValue(restart, 0.0)); // and another one
    h.inst->idle(1);
    CHECK(h.inst->value(kGain) == 0.5);
    h.block();
    h.inst->idle(2);
    CHECK(h.inst->value(kGain) == 0.5);
    auto state = h.inst->saveState();
    REQUIRE(state);
    CHECK(gainIn(state.value()) == 0.5);

    // What it reports once it has taken the turn counts, also from the block that brought it.
    REQUIRE(h.inst->setValue(kGain, 1.0));
    fx.selfGain = 0.25;
    h.block();
    h.inst->idle(3);
    CHECK(h.inst->value(kGain) == 0.25);
    fx.selfGain = 0.75;
    h.block();
    h.inst->idle(4);
    CHECK(h.inst->value(kGain) == 0.75);
}

// The plug-in's own value is passed over for a queued turn, and then it changes the value in the block that takes the
// turn without a report: from a main-thread edit it announces by a rescan alone, or as it limits the turn to what it
// had already reported.
TEST_CASE("queued state: a value passed over for a turn is read again once the plug-in has the turn",
          "[plugin][state][queued]")
{
    const bool byRescan = GENERATE(false, true);
    CAPTURE(byRescan);
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    auto& fx = plugintest::introspect(*h.inst);
    plugintest::Block b;
    h.block({plugintest::note(engine::notes::NoteKind::On, 0, 60, 127, 1)}, b);
    h.inst->idle(0);
    if (! byRescan)
    {
        fx.selfGain = 0.25;
        h.block();
    }
    REQUIRE(h.inst->setValue(kGain, 0.5));
    if (byRescan)
        rescan(*h.inst, CLAP_PARAM_RESCAN_VALUES);
    else
        h.inst->idle(1);
    CHECK(h.inst->value(kGain) == 0.5);
    h.block();
    REQUIRE(h.inst->setValue(kGain, 0.625)); // still turning: the plug-in has the first turn, not the last
    h.inst->idle(2);
    CHECK(h.inst->value(kGain) == 0.625);
    fx.quietGain = 0.25;
    h.block();
    h.inst->idle(3);
    CHECK(h.inst->value(kGain) == 0.25);
}

TEST_CASE("queued state: what comes after a failed restart is not overtaken by a turn from before it",
          "[plugin][state][queued]")
{
    const bool load = GENERATE(false, true); // a turn, or a loaded state
    CAPTURE(load);
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    auto& fx = plugintest::introspect(*h.inst);
    struct Restore
    {
        std::atomic<bool>& refuse;
        ~Restore() { refuse = false; }
    } restore {fx.refuseActivate};
    REQUIRE(h.inst->setValue(kGain, 0.25));
    h.block();
    const auto quarter = h.inst->saveState();
    REQUIRE(quarter);
    fx.refuseActivate = true;
    h.inst->host()->request_restart(h.inst->host());
    h.inst->idle(0);
    h.block(); // the audio thread lets go of it
    fx.gestures = 0;
    REQUIRE(h.inst->setValue(kGain, 0.75));
    h.inst->idle(1);
    REQUIRE_FALSE(h.inst->active());
    REQUIRE(h.inst->editsUndelivered());
    CHECK(h.inst->value(kGain) == 0.75);
    if (load)
        REQUIRE(h.inst->loadState(quarter.value()));
    else
        REQUIRE(h.inst->setValue(kGain, 0.25)); // by a flush on this thread
    CHECK_FALSE(h.inst->editsUndelivered());
    CHECK(fx.gestures == 2); // the waiting turn's
    rescan(*h.inst, CLAP_PARAM_RESCAN_VALUES);
    CHECK(h.inst->value(kGain) == 0.25);
    auto saved = h.inst->saveSettledState(0);
    REQUIRE(saved);
    CHECK(gainIn(saved.value()) == 0.25);

    fx.refuseActivate = false;
    h.inst->host()->request_restart(h.inst->host());
    h.inst->idle(2);
    REQUIRE(h.inst->active());
    h.block();
    h.inst->idle(3);
    CHECK(h.inst->value(kGain) == 0.25);
    saved = h.inst->saveState();
    REQUIRE(saved);
    CHECK(gainIn(saved.value()) == 0.25);
}

TEST_CASE("queued state: the engine's automation counts over the turns that go in before it", "[plugin][state][queued]")
{
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    h.block();
    plugintest::Block b;
    const auto automate = [&](double v) {
        h.audio.run([&] {
            REQUIRE(h.inst->automate(kGain, v, 12));
            h.inst->process(h.ctx, nullptr, nullptr, b.l.data(), b.r.data());
        });
    };
    REQUIRE(h.inst->setValue(kGain, 0.5)); // at frame 0 of the block it is automated in
    automate(0.75);
    h.inst->idle(0);
    CHECK(h.inst->value(kGain) == 0.75);
    automate(0.25);
    REQUIRE(h.inst->setValue(kGain, 0.5)); // after it
    h.inst->idle(1);
    CHECK(h.inst->value(kGain) == 0.5);
}

TEST_CASE("queued state: a burst on another control cannot revive a stale report", "[plugin][state][queued]")
{
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    auto& fx = plugintest::introspect(*h.inst);
    plugintest::Block b;
    h.block({plugintest::note(engine::notes::NoteKind::On, 0, 60, 127, 1)}, b);
    h.inst->idle(0);
    fx.selfGain = 0.25;
    h.block();
    REQUIRE(h.inst->edit(kGain, 0.5));
    h.block();
    // More than two queue lengths between UI drains. The report still predates the Gain turn.
    constexpr clap_id restart = 2;
    for (int round = 0; round < 6; ++round)
    {
        for (int k = 0; k < 200; ++k)
            REQUIRE(h.inst->edit(restart, 0.0));
        h.block();
    }
    h.inst->idle(1);
    CHECK(h.inst->value(kGain) == 0.5);
    auto state = h.inst->saveState();
    REQUIRE(state);
    CHECK(gainIn(state.value()) == 0.5);
}

TEST_CASE("queued state: more turns than are kept in one UI frame lose none still queued", "[plugin][state][queued]")
{
    Hosted h(plugintest::behaviourFixture(), kSynthId);
    h.block();
    for (int round = 0; round < 6; ++round) // (the queue takes 512 events at a time)
    {
        for (int k = 0; k < 300; ++k)
            REQUIRE(h.inst->edit(kGain, 0.25 + 0.001 * k));
        h.block();
        h.block();
        REQUIRE_FALSE(h.inst->editsUndelivered());
    }
    REQUIRE(h.inst->edit(kGain, 0.75));
    rescan(*h.inst, CLAP_PARAM_RESCAN_VALUES);
    CHECK(h.inst->editsUndelivered());
    CHECK(h.inst->value(kGain) == 0.75);
}

TEST_CASE("queued state: a plug-in without clap.state saves the queued turn after a rescan too",
          "[plugin][state][queued]")
{
    Hosted h(plugintest::effectFixture(), "test.instrument");
    h.block();
    REQUIRE(h.inst->setValue(42, 80.0));
    rescan(*h.inst, CLAP_PARAM_RESCAN_VALUES);
    auto st = h.inst->saveState();
    REQUIRE(st);
    CHECK(std::string(reinterpret_cast<const char*>(st.value().data()), st.value().size()) == "params-v1:[[42, 80]]");
}

namespace
{
struct Rig
{
    plugintest::AudioThread audio;
    std::unique_ptr<engine::Engine> e = std::make_unique<engine::Engine>();
    std::unique_ptr<engine::bridge::EngineBridge> bridge;
    std::vector<float> l = std::vector<float>(engine::kBlockFrames), r = std::vector<float>(engine::kBlockFrames);
    Rig()
    {
        e->prepare(engine::EngineConfig {});
        bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
        e->router().setTrackParam(0, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    }
    void block()
    {
        std::array<float*, engine::Engine::kOutputs> out {};
        out[0] = l.data();
        out[1] = r.data();
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        audio.run([&] { e->process(io); });
    }
};
} // namespace

TEST_CASE("queued state: an autosave right after a knob turn writes it on its next round; a settled save at once",
          "[plugin][state][queued][tracks]")
{
    namespace fs = std::filesystem;
    const fs::path dir =
        fs::path(base::os::tempDirectory()) / ("queued-state-" + std::to_string(base::os::processId()));
    fs::remove_all(dir);
    const plugin::clap::StateStore store((dir / "states").string());
    DsoRegistry reg;
    Rig rig;
    {
        plugin::host::PluginTracks tracks(reg, *rig.bridge, 44100.0);
        tracks.setScenes(0, -1);
        REQUIRE(tracks.mount(0, 0, plugintest::behaviourFixture(), kSynthId));
        REQUIRE(tracks.live(0, 0));
        for (int k = 0; k < 4; ++k)
            rig.block();
        tracks.idle(0);
        auto& inst = tracks.node(0, 0)->instance();
        const auto stored = [&] { return gainIn(store.get(tracks.ref(0, 0)->stateFile).value()); };

        // Autosave in the same frame as the turn: the plug-in's state without it, but still dirty.
        REQUIRE(inst.setValue(kGain, 0.25));
        auto n = tracks.saveDirty(store);
        REQUIRE(n);
        CHECK(n.value() == 1);
        CHECK(stored() == 1.0);
        CHECK(inst.stateDirty());
        // The audio thread takes the turn; the next autosave writes it.
        rig.block();
        n = tracks.saveDirty(store);
        REQUIRE(n);
        CHECK(n.value() == 1);
        CHECK(stored() == 0.25);
        CHECK_FALSE(inst.stateDirty());

        // A user SAVE right after a turn (settle): written with it at once.
        REQUIRE(inst.setValue(kGain, 1.5));
        n = tracks.saveDirty(store, true);
        REQUIRE(n);
        CHECK(n.value() == 1);
        CHECK(stored() == 1.5);
        // The slot's state for a caller (PluginTracks::state) has a queued turn too.
        REQUIRE(inst.setValue(kGain, 0.75));
        auto st = tracks.state(0, 0);
        REQUIRE(st);
        CHECK(gainIn(st.value()) == 0.75);
        rig.block();
    }
    rig.block();
    rig.bridge->collect();
    fs::remove_all(dir);
}
