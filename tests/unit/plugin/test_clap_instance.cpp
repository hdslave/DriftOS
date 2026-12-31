// The CLAP instance (plugin/clap/Instance, plan §10.2): PR #16's port-layout and mono/stereo scenarios on its effect
// fixture, then the behaviour fixture for the lifecycle and its thread checks, both note dialects, parameters and
// the value cache, state, timers and on_main_thread. The audio side runs on a real-time-marked thread (no
// allocation allowed there).
#include "PluginTestUtil.h"
#include "base/Log.h"
#include "base/os/DynLib.h"
#include "fixtures/clap/FixtureProbe.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/OwnSequencer.h"

#include <clap/ext/params.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

#include <catch_amalgamated.hpp>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Lifecycle;
using plugin::clap::NoteDialect;
using plugin::clap::Role;
using plugintest::AudioThread;
using plugintest::Block;
using NK = engine::notes::NoteKind;

namespace
{
std::unique_ptr<Instance> make(DsoRegistry& reg, const std::string& path, const char* id, Role role = Role::Instrument)
{
    auto r = Instance::create(reg, path, id, role);
    INFO(id << ": " << (r ? std::string() : r.error().message + " " + r.error().detail));
    REQUIRE(r);
    auto inst = std::move(r.value());
    REQUIRE(inst->activate(44100.0));
    return inst;
}

engine::BlockContext context()
{
    engine::BlockContext c;
    c.bpm = 128.0;
    return c;
}
} // namespace

TEST_CASE("clap: effects respect descriptor roles and port layouts (PR #16)", "[plugin][clap][fx]")
{
    DsoRegistry reg;
    AudioThread audio;
    for (const char* id : {"test.stereo", "test.mono", "test.unsupported", "test.instrument"})
    {
        CAPTURE(id);
        const bool mono = std::string(id) == "test.mono";
        const bool usable = mono || std::string(id) == "test.stereo";
        auto r = Instance::create(reg, plugintest::effectFixture(), id, Role::Effect);
        REQUIRE(static_cast<bool>(r) == usable);
        if (! r)
            continue;
        auto& fx = *r.value();
        REQUIRE(fx.activate(44100.0));
        CHECK(fx.ports().inChannels == (mono ? 1u : 2u));
        Block in, out;
        const auto ctx = context();
        // The effect sleeps on silent input; fresh input while stopped must still be processed.
        audio.run([&] { out.wrote = fx.process(ctx, in.l.data(), in.r.data(), out.l.data(), out.r.data()); });
        CHECK_FALSE(out.wrote);
        in.l.fill(0.75f);
        in.r.fill(-0.25f);
        audio.run([&] { out.wrote = fx.process(ctx, in.l.data(), in.r.data(), out.l.data(), out.r.data()); });
        REQUIRE(out.wrote);
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            CHECK(out.l[static_cast<std::size_t>(i)] == (mono ? 0.0625f : 0.1875f));
            CHECK(out.r[static_cast<std::size_t>(i)] == (mono ? 0.0625f : -0.0625f));
        }
        CHECK(fx.hostThreadViolations() == 0);
    }
    CHECK(reg.loaded() == 1); // one load of the binary for every instance
}

TEST_CASE("clap: audio diagnostics time each process() call and log them when the instance goes",
          "[plugin][clap][diagnostics]")
{
    struct Off
    {
        ~Off() { Instance::setProcessTiming(false); }
    } off;
    const std::string log =
        (std::filesystem::temp_directory_path() / ("clap-process-timing-" + std::to_string(::getpid()) + ".log"))
            .string();
    std::filesystem::remove(log);
    REQUIRE(base::Log::instance().openFile(log));
    DsoRegistry reg;
    AudioThread audio;
    auto fx = make(reg, plugintest::effectFixture(), "test.stereo", Role::Effect);
    Block in, out;
    const auto ctx = context();
    const auto run = [&] {
        audio.run([&] { out.wrote = fx->process(ctx, in.l.data(), in.r.data(), out.l.data(), out.r.data()); });
        return out.wrote;
    };
    in.l.fill(0.5f);
    in.r.fill(0.5f);
    REQUIRE(run()); // off by default: not timed
    CHECK(fx->processTiming().count() == 0);

    Instance::setProcessTiming(true);
    for (int i = 0; i < 3; ++i)
        REQUIRE(run());
    CHECK(fx->processTiming().count() == 3);
    Instance::setProcessTiming(false);
    REQUIRE(run());
    CHECK(fx->processTiming().count() == 3);

    // A known tail: 1,986 quick calls, ten that busy-wait 4 ms in the plug-in and one 9 ms. The waits spin on the
    // monotonic clock, so load can only lengthen a call: the checks are lower bounds, and the line is
    // describeProcessTiming's for this histogram (its fields are checked with fixed times in the next test).
    auto lib = base::os::DynLib::open(plugintest::effectFixture());
    REQUIRE(lib);
    const auto probeFn = lib.value().function<ClapFixtureProbeFn>("clap_fixture_probe");
    REQUIRE(probeFn != nullptr);
    struct NoSpin
    {
        ClapFixtureProbe& probe;
        ~NoSpin() { probe.processSpinUs = 0; }
    } noSpin {*probeFn()};
    Instance::setProcessTiming(true);
    for (const auto& [calls, spinUs] : {std::pair {1986, 0}, std::pair {10, 4000}, std::pair {1, 9000}})
    {
        noSpin.probe.processSpinUs = spinUs;
        for (int i = 0; i < calls; ++i)
            REQUIRE(run());
    }
    noSpin.probe.processSpinUs = 0;
    Instance::setProcessTiming(false);
    const auto& t = fx->processTiming();
    REQUIRE(t.count() == 2000);
    CHECK(t.percentileUs(999) >= 4000); // eleven calls take at least 4 ms
    CHECK(t.maxUs() >= 9000);
    char fields[128];
    plugin::clap::describeProcessTiming(t, fields, sizeof fields);
    const std::string stereo = std::string("dsp: plugin process test.stereo (effect): ") + fields;

    fx.reset();

    // An instance RENDER AUDIO asked to render offline is labelled so, whether or not the plug-in takes the mode (this
    // fixture has no clap.render).
    auto r = Instance::create(reg, plugintest::effectFixture(), "test.mono", Role::Effect);
    REQUIRE(r);
    auto rendered = std::move(r.value());
    CHECK_FALSE(rendered->setOfflineRender(true));
    REQUIRE(rendered->activate(44100.0));
    Instance::setProcessTiming(true);
    audio.run([&] { out.wrote = rendered->process(ctx, in.l.data(), in.r.data(), out.l.data(), out.r.data()); });
    REQUIRE(out.wrote);
    rendered.reset();

    base::Log::instance().sync();
    std::ifstream file(log);
    std::string line;
    std::vector<std::string> found;
    while (std::getline(file, line))
        if (line.find("plugin process ") != std::string::npos)
            found.push_back(line);
    REQUIRE(found.size() == 2);
    CHECK(found[0].ends_with(stereo));
    CHECK(found[1].find("dsp: plugin process test.mono (effect, offline): n=1 ") != std::string::npos);
    std::filesystem::remove(log);
}

TEST_CASE("clap: the plugin process line gives the count, p99, p99.9 and maximum, in that order", "[plugin][clap]")
{
    // Fixed times, three different results in 25 µs steps: 1,989 calls of 10 µs (p99 in the first step), ten of 4 ms
    // (p99.9 in the step from 4,000 µs) and one of 9 ms (the maximum).
    base::rt::TimingHistogram t;
    for (int i = 0; i < 1989; ++i)
        t.add(10'000);
    for (int i = 0; i < 10; ++i)
        t.add(4'000'000);
    t.add(9'000'000);
    char fields[128];
    plugin::clap::describeProcessTiming(t, fields, sizeof fields);
    CHECK(std::string(fields) == "n=2000 p99_us=24 p999_us=4024 max_us=9000");
}

TEST_CASE("clap: an instrument gets silent inputs and its mono output on both sides (PR #16)", "[plugin][clap]")
{
    DsoRegistry reg;
    AudioThread audio;
    auto inst = make(reg, plugintest::effectFixture(), "test.instrument");
    CHECK(inst->ports().outChannels == 1);
    CHECK(inst->noteDialect() == NoteDialect::Clap); // no note-ports extension: CLAP notes, as PR #16 sent
    Block out;
    const auto ctx = context();
    audio.run([&] {
        inst->pushNote(plugintest::note(NK::On, 0, 60, 127, 1));
        out.wrote = inst->process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
    });
    REQUIRE(out.wrote);
    CHECK(out.l.front() == 0.25f);
    CHECK(out.r == out.l);
}

TEST_CASE("clap: lifecycle on the right threads, and a wrong-thread call is counted", "[plugin][clap][threads]")
{
    DsoRegistry reg;
    AudioThread audio;
    auto r = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(r);
    auto& inst = *r.value();
    auto& fx = plugintest::introspect(inst);
    fx.reset();
    CHECK(inst.lifecycle() == Lifecycle::Inited);
    REQUIRE(inst.activate(44100.0));
    CHECK(inst.lifecycle() == Lifecycle::Activated);
    CHECK(fx.activates == 1);

    Block out;
    const auto ctx = context();
    audio.run([&] {
        inst.pushNote(plugintest::note(NK::On, 10, 64, 127, 7));
        out.wrote = inst.process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
    });
    REQUIRE(out.wrote);
    CHECK(inst.lifecycle() == Lifecycle::Processing);
    CHECK(fx.starts == 1);
    CHECK(fx.lastTempo == 128.0);
    CHECK(fx.lastSteadyTime == 0);
    // Sample-accurate: silence before frame 10, the note from frame 10 on.
    CHECK(out.l[9] == 0.0f);
    CHECK(out.l[10] == 0.5f);
    CHECK(out.r[10] == 0.25f);
    CHECK(fx.lastKey == 64);
    CHECK(fx.lastNoteId == 7);
    CHECK(fx.lastEventTime == 10);

    inst.idle(0);
    CHECK(fx.mainThreadCallbacks == 1); // activate asked for a main-thread callback
    for (std::uint32_t t = 0; t <= 100; t += 5)
        inst.idle(t);
    CHECK(fx.timerTicks >= 9); // a 10 ms timer pumped by the UI frame

    CHECK(fx.wrongThread == 0);
    CHECK(inst.hostThreadViolations() == 0);
    CHECK(inst.pluginThreadViolations() == 0);

    // A main-thread call from another thread is a host error, a main-thread callback from the audio thread a
    // plug-in error: both counted.
    std::thread([&] { (void) inst.setOfflineRender(true); }).join();
    CHECK(inst.hostThreadViolations() == 1);
    const auto* hostParams =
        static_cast<const clap_host_params_t*>(inst.host()->get_extension(inst.host(), CLAP_EXT_PARAMS));
    audio.run([&] { hostParams->rescan(inst.host(), CLAP_PARAM_RESCAN_VALUES); });
    CHECK(inst.pluginThreadViolations() == 1);
}

TEST_CASE("clap: notes in the plug-in's dialect (note-ports)", "[plugin][clap][notes]")
{
    DsoRegistry reg;
    AudioThread audio;
    const auto ctx = context();
    Block out;
    const auto play = [&](Instance& inst, std::initializer_list<engine::notes::NoteEvent> events) {
        audio.run([&] {
            for (const auto& e : events)
                inst.pushNote(e);
            out.wrote = inst.process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
    };
    auto bend = plugintest::note(NK::Bend, 3, 60, 0, 0);
    bend.value = 1.0f;
    auto cc = plugintest::note(NK::Cc, 4, 7, 0, 0);
    cc.value = 100.0f;

    SECTION("CLAP dialect: note events with ids, bend as a tuning expression, CC dropped")
    {
        auto inst = make(reg, plugintest::behaviourFixture(), "test.synth.clap");
        auto& fx = plugintest::introspect(*inst);
        fx.reset();
        CHECK(inst->noteDialect() == NoteDialect::Clap);
        auto on = plugintest::note(NK::On, 2, 67, 64, 42);
        on.channel = 3;
        play(*inst, {on, bend, cc});
        CHECK(fx.noteOns == 1);
        CHECK(fx.lastKey == 67);
        CHECK(fx.lastNoteId == 42);
        CHECK(fx.lastChannel == 3);
        CHECK(fx.expressions == 1);
        CHECK(fx.midiCcs == 0);
        CHECK(inst->droppedEvents() == 1);
        play(*inst, {plugintest::note(NK::Off, 0, 67, 0, 42), plugintest::note(NK::AllOff, 1, 60, 0, 0)});
        CHECK(fx.noteOffs == 2); // the note's, then all notes off as a wildcard NOTE_OFF (tails ring)
        CHECK(fx.lastOffKey == -1);
        CHECK(fx.lastOffNoteId == -1);
        CHECK(fx.chokes == 0);
        play(*inst, {plugintest::note(NK::Choke, 0, 60, 0, 0)});
        CHECK(fx.chokes == 1);
        CHECK(fx.lastOffNoteId == -1);
        play(*inst, {plugintest::note(NK::On, 0, 62, 90, 77), plugintest::note(NK::Choke, 4, 62, 0, 77)});
        CHECK(fx.chokes == 2);
        CHECK(fx.lastOffNoteId == 77); // one note choked by its id
        CHECK(fx.lastOffKey == 62);
    }
    SECTION("MIDI dialect: channel messages")
    {
        auto inst = make(reg, plugintest::behaviourFixture(), "test.synth.midi");
        auto& fx = plugintest::introspect(*inst);
        fx.reset();
        CHECK(inst->noteDialect() == NoteDialect::Midi);
        auto on = plugintest::note(NK::On, 0, 48, 100, 5);
        on.channel = 9;
        play(*inst, {on, bend, cc});
        CHECK(fx.midiNoteOns == 1);
        CHECK(fx.lastKey == 48);
        CHECK(fx.lastMidiStatus == 0xb0); // the CC (channel 1) came last
        CHECK(fx.midiBends == 1);
        CHECK(fx.midiCcs == 1);
        CHECK(out.l[0] == Catch::Approx(0.5f * 100.0f / 127.0f));
        play(*inst, {plugintest::note(NK::Off, 0, 48, 0, 5), plugintest::note(NK::AllOff, 1, 60, 0, 0)});
        CHECK(fx.midiNoteOffs == 1);
        CHECK(fx.midiCcs == 2); // all notes off: CC 123 (a release; CC 120 is for chokes)
        CHECK(fx.lastMidiStatus == 0xb9); // wildcard reaches the channel that received the note
        play(*inst, {plugintest::note(NK::Choke, 0, 60, 0, 0)});
        CHECK(fx.midiCcs == 3);
        CHECK(fx.noteOns == 0);
    }
    SECTION("both: notes in CLAP, channel messages in MIDI")
    {
        auto inst = make(reg, plugintest::behaviourFixture(), "test.synth.both");
        auto& fx = plugintest::introspect(*inst);
        fx.reset();
        CHECK(inst->noteDialect() == NoteDialect::Clap);
        CHECK(inst->acceptsMidi());
        play(*inst, {plugintest::note(NK::On, 0, 60, 100, 9), bend, cc});
        CHECK(fx.noteOns == 1);
        CHECK(fx.midiBends == 1);
        CHECK(fx.midiCcs == 1);
        CHECK(fx.expressions == 0);
    }
    SECTION("no note port: nothing is sent")
    {
        auto inst = make(reg, plugintest::behaviourFixture(), "test.synth.nonotes");
        auto& fx = plugintest::introspect(*inst);
        fx.reset();
        CHECK(inst->noteDialect() == NoteDialect::None);
        play(*inst, {plugintest::note(NK::On, 0, 60, 100, 9)});
        CHECK(fx.noteOns == 0);
        CHECK(fx.midiNoteOns == 0);
    }
}

TEST_CASE("clap: host edits as gestures, the plug-in's output events update the value cache", "[plugin][clap][params]")
{
    DsoRegistry reg;
    AudioThread audio;
    auto inst = make(reg, plugintest::behaviourFixture(), "test.synth.clap");
    auto& fx = plugintest::introspect(*inst);
    fx.reset();
    REQUIRE(inst->params().size() == 3);
    CHECK(inst->param(1)->name == "Gain");
    CHECK(inst->param(5)->readOnly());
    CHECK(inst->valueText(1, 0.5) == "x0.5");
    CHECK(inst->valueText(5, 0.25) == "0.25"); // the host's fallback

    CHECK_FALSE(inst->setValue(5, 1.0)); // read-only
    CHECK_FALSE(inst->setValue(99, 1.0));
    REQUIRE(inst->setValue(1, 5.0)); // clamped to the range
    CHECK(inst->value(1) == 2.0);
    REQUIRE(inst->setValue(1, 0.5));
    CHECK(inst->editsPending());
    Block out;
    const auto ctx = context();
    audio.run([&] {
        inst->pushNote(plugintest::note(NK::On, 0, 60, 127, 1));
        out.wrote = inst->process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
    });
    CHECK_FALSE(inst->editsPending());
    CHECK(fx.gestures == 4);
    CHECK(fx.paramValues == 2);
    CHECK(out.l[0] == 0.25f); // 0.5 × gain 0.5
    CHECK(inst->value(5) == 0.0);
    inst->idle(0);
    CHECK(inst->value(5) == 1.0); // the plug-in's own Velocity output event

    // Not active: flushed on the main thread at once.
    auto idleOne = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(idleOne);
    REQUIRE(idleOne.value()->setValue(1, 1.5));
    CHECK_FALSE(idleOne.value()->editsPending());
    double v = 0.0;
    const auto* params = static_cast<const clap_plugin_params_t*>(idleOne.value()->extension(CLAP_EXT_PARAMS));
    REQUIRE(params->get_value(idleOne.value()->plugin(), 1, &v));
    CHECK(v == 1.5);
}

TEST_CASE("matrix: temporary modulation follows held points and base edits without saving the offset", "[matrix]")
{
    DsoRegistry reg;
    AudioThread audio;
    auto inst = make(reg, plugintest::behaviourFixture(), "test.synth.clap");
    const auto* gain = inst->param(1);
    REQUIRE(gain);
    base::PluginOffset off {{base::routeToken(inst->info().id), 0, 1, -1, gain->minValue, gain->maxValue}, 0.25f};
    const std::array points {base::PluginLane::Point {2, 0.5, false}};
    const std::array lanes {base::PluginLane {-1, inst->info().id, {}, 1, gain->minValue, gain->maxValue, false, points}};
    const double delta = (gain->maxValue - gain->minValue) * 0.25;
    const auto ctx = context();
    Block out;
    auto render = [&](int step, bool active) {
        base::ClipBlock clip;
        clip.revision = 1; // stable immutable clip while the input changes between edges
        if (active)
            clip.offsets = {&off, 1};
        clip.lanes = lanes;
        if (step >= 0)
            clip.add(step, 0, true);
        audio.run([&] {
            if (step == 0)
                inst->pushNote(plugintest::note(NK::On, 0, 60, 127, 1));
            inst->syncClips(clip, -1);
            inst->process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
        inst->idle(0);
        return out.l[0];
    };
    REQUIRE(inst->setValue(1, 1.0));
    CHECK(render(0, true) == Catch::Approx((1 + delta) * 0.5));
    CHECK(inst->value(1) == 1.0);
    CHECK(render(2, true) == Catch::Approx((0.5 + delta) * 0.5));
    off.amount = -0.125f;
    CHECK(render(-1, true) == Catch::Approx(std::max(0.5 - delta * 0.5, gain->minValue) * 0.5));
    off.amount = 0.25f;
    REQUIRE(inst->setValue(1, 0.8));
    CHECK(render(-1, true) == Catch::Approx((0.5 + delta) * 0.5));
    auto saved = inst->saveSettledState(0);
    REQUIRE(saved);
    auto copy = make(reg, plugintest::behaviourFixture(), "test.synth.clap");
    REQUIRE(copy->loadState(saved.value()));
    CHECK(copy->value(1) == Catch::Approx(0.8));
    CHECK(render(-1, false) == Catch::Approx(0.25));
    CHECK(render(3, true) == Catch::Approx((0.8 + delta) * 0.5));
    CHECK(render(-1, false) == Catch::Approx(0.4));
    off.target.insert = 1;
    CHECK(render(-1, true) == Catch::Approx(0.4));
    off.target.insert = -1;
    ++off.target.plugin;
    CHECK(render(-1, true) == Catch::Approx(0.4));
}

TEST_CASE("insert clips: same plug-in on another slot stays dry, removing the lane restores gain", "[plugin-clips]")
{
    DsoRegistry reg;
    AudioThread audio;
    auto inst = make(reg, plugintest::effectFixture(), "test.stereo", Role::Effect);
    const auto* gain = inst->param(42);
    REQUIRE(gain);
    const std::array points {base::PluginLane::Point {2, 75, true}};
    const std::array lanes {base::PluginLane {1, inst->info().id, {}, gain->id, gain->minValue, gain->maxValue,
                                               gain->stepped(), points}};
    Block in, out;
    in.l.fill(1);
    in.r.fill(1);
    const auto ctx = context();
    base::ClipBlock clips;
    clips.lanes = lanes;
    clips.add(2, 0, true);
    auto render = [&](int slot) {
        audio.run([&] {
            inst->syncClips(clips, slot);
            inst->process(ctx, in.l.data(), in.r.data(), out.l.data(), out.r.data());
        });
        return out.l[0];
    };
    CHECK(render(0) == Catch::Approx(0.25));
    CHECK(render(1) == Catch::Approx(0.75));
    CHECK(inst->value(42) == 25.0);
    clips = {};
    CHECK(render(1) == Catch::Approx(0.25));
}

TEST_CASE("clip values precede notes and a save keeps the latest unmodulated base", "[plugin-clips][clap]")
{
    DsoRegistry reg;
    AudioThread audio;
    auto inst = make(reg, plugintest::behaviourFixture(), "test.synth.clap");
    const auto* gain = inst->param(1);
    REQUIRE(gain);
    const std::array points {base::PluginLane::Point {0, 0.5, false}, base::PluginLane::Point {2, 1.5, true}};
    const std::array lanes {base::PluginLane {-1, inst->info().id, {}, 1, gain->minValue, gain->maxValue, false, points}};
    const auto ctx = context();
    Block out;
    auto block = [&](int step, bool enabled) {
        base::ClipBlock clips {};
        if (enabled)
            clips.lanes = lanes;
        if (step >= 0)
            clips.add(step, 0, true);
        audio.run([&] {
            inst->syncClips(clips, -1);
            if (step == 0)
                inst->pushNote(plugintest::note(NK::On, 0, 60, 127, 1));
            inst->process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
        inst->idle(0);
        return out.l[0];
    };
    REQUIRE(inst->setValue(1, 1.0));
    CHECK(block(0, true) == Catch::Approx(0.25f));
    CHECK(inst->value(1) == 1.0);
    CHECK(block(1, true) == Catch::Approx(0.5f));
    CHECK(block(2, true) == Catch::Approx(0.75f));
    REQUIRE(inst->setValue(1, 0.8));
    CHECK(block(3, true) == Catch::Approx(0.75f));
    auto saved = inst->saveSettledState(0);
    REQUIRE(saved);
    auto copy = make(reg, plugintest::behaviourFixture(), "test.synth.clap");
    REQUIRE(copy->loadState(saved.value()));
    CHECK(copy->value(1) == Catch::Approx(0.8));
    CHECK(block(-1, false) == Catch::Approx(0.4f));
}

TEST_CASE("clap: state saves and loads as binary", "[plugin][clap][state]")
{
    DsoRegistry reg;
    auto a = make(reg, plugintest::behaviourFixture(), "test.synth.clap");
    REQUIRE(a->setValue(1, 1.25)); // not processed yet: the cache holds it, the plug-in not yet
    auto r = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(r);
    auto& b = *r.value();
    REQUIRE(b.setValue(1, 0.75)); // inactive: flushed
    auto bytes = b.saveState();
    REQUIRE(bytes);
    CHECK(bytes.value().size() == 12);
    REQUIRE(a->loadState(bytes.value()));
    CHECK(a->value(1) == 0.75);
    CHECK_FALSE(a->loadState(std::span<const std::byte>()));
    auto other = make(reg, plugintest::effectFixture(), "test.instrument");
    auto params = other->saveState(); // no state extension: the host keeps its parameters (test_params_state)
    REQUIRE(params);
    CHECK(std::string(reinterpret_cast<const char*>(params.value().data()), params.value().size()) ==
          "params-v1:[[42, 25]]");
}

TEST_CASE("clap: engine automation (PARAM_VALUE, into the cache) and modulation (PARAM_MOD) from the audio thread",
          "[plugin][clap][params]")
{
    plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
    auto& fx = plugintest::introspect(*h.inst);
    fx.reset();
    plugintest::Block out;
    const auto edits = h.inst->stateEdits();
    h.inst->clearDirty();
    // A sleeping plug-in wakes for them; frames are kept (sample-accurate automation).
    h.audio.run([&] {
        REQUIRE(h.inst->automate(1, 1.5, 12));
        REQUIRE(h.inst->modulate(1, -0.25, 40));
        h.inst->process(h.ctx, nullptr, nullptr, out.l.data(), out.r.data());
    });
    CHECK(fx.paramValues == 1);
    CHECK(fx.paramMods == 1);
    CHECK(fx.lastModAmount == -0.25);
    CHECK(fx.lastParamTime == 40);
    CHECK(fx.gestures == 0); // automation is not a user gesture
    h.inst->idle(0);
    CHECK(h.inst->value(1) == 1.5); // the value cache follows automation; modulation is not stored
    CHECK(h.inst->stateEdits() == edits); // and it is no edit: the sequence plays it again
    CHECK_FALSE(h.inst->stateDirty());
    while (! h.inst->detach())
        h.block();
    h.audio.run([&] { CHECK_FALSE(h.inst->automate(1, 0.5)); }); // detached: refused
}

TEST_CASE("clap: library() is one key per loaded binary, null without one", "[plugin][clap]")
{
    // The fork-join groups plug-in tracks by this key (engine/mix/TrackSlot): every instance of one file shares it,
    // however the path was spelled; another file's differs; an LV2 instance loads no DSO, so its key is null.
    DsoRegistry reg;
    const std::filesystem::path fx(plugintest::effectFixture());
    auto stereo = make(reg, fx.string(), "test.stereo", Role::Effect);
    auto mono = make(reg, fx.string(), "test.mono", Role::Effect);
    REQUIRE(stereo->library() != nullptr);
    CHECK(mono->library() == stereo->library());
    auto respelled = make(reg, (fx.parent_path() / "." / fx.filename()).string(), "test.stereo", Role::Effect);
    CHECK(respelled->library() == stereo->library());
    auto synth = make(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(synth->library() != nullptr);
    CHECK(synth->library() != stereo->library());
    auto lv2 = Instance::create(reg, LV2_FIXTURE_DIR, "lv2:urn:hdslave:test:gain", Role::Effect);
    INFO((lv2 ? std::string() : lv2.error().message + ": " + lv2.error().detail));
    REQUIRE(lv2);
    CHECK(lv2.value()->library() == nullptr);
}

TEST_CASE("clap: a sequencer of the plug-in's own is found by what its control says", "[plugin][clap][params]")
{
    using plugin::clap::ParamInfo;
    struct Row
    {
        ParamInfo info;
        const char *low, *high;
    };
    const auto control = [](clap_id id, const char* module, const char* low, const char* high, double max = 1.0,
                            std::uint32_t flags = CLAP_PARAM_IS_STEPPED)
    { return Row{{.id = id, .name = "Control", .module = module, .maxValue = max, .flags = flags}, low, high}; };
    const auto find = [](const std::vector<Row>& rows)
    {
        std::vector<ParamInfo> params;
        for (const auto& r : rows)
            params.push_back(r.info);
        return plugin::clap::ownSequencer(params,
                                          [&](clap_id id, double value) -> std::string
                                          {
                                              for (const auto& r : rows)
                                                  if (r.info.id == id)
                                                      return value == r.info.minValue ? r.low : r.high;
                                              return {};
                                          });
    };
    const auto mode = find({control(1, "Voice", "Saw", "Square"), control(9, "Sequencer", "Sequence", "Notes")});
    CHECK(mode.param == 9);
    CHECK(mode.pattern == 0.0);
    CHECK(mode.notes == 1.0);
    const auto run = find({control(4, "Main/SEQUENCER", "Stop", "Run")});
    CHECK(run.param == 4);
    CHECK(run.pattern == 1.0);
    CHECK(run.notes == 0.0);
    CHECK_FALSE(find({control(4, "LFO", "Stop", "Run")}).found());                  // an LFO that runs or stops
    CHECK_FALSE(find({control(4, "Sequencer", "Off", "On")}).found());              // it does not say what it switches
    CHECK_FALSE(find({control(4, "Sequencer", "Sequence", "Notes", 2.0)}).found()); // more than the two choices
    CHECK_FALSE(find({control(4, "Sequencer", "Sequence", "Notes", 1.0, 0)}).found()); // a knob
    CHECK_FALSE(
        find({control(4, "Sequencer", "Sequence", "Notes", 1.0, CLAP_PARAM_IS_STEPPED | CLAP_PARAM_IS_READONLY)})
            .found());

    const plugintest::Hosted plain(plugintest::behaviourFixture(), "test.synth.clap");
    CHECK_FALSE(plugin::clap::ownSequencer(*plain.inst).found());
    const plugintest::Hosted own(plugintest::behaviourFixture(), "test.synth.sequencer");
    CHECK(plugin::clap::ownSequencer(*own.inst).param == 7);
}

TEST_CASE("clap: a value the plug-in reports as derived (DONT_RECORD) changes its state, but is no edit",
          "[plugin][clap][params][state]")
{
    // The sequencer of the behaviour fixture takes a new Seed at every bar line it plays past, as a generative
    // sequencer chooses one, and reports it. Reported without the flag (as from its own screen), the same is an edit.
    plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.sequencer");
    auto& fx = plugintest::introspect(*h.inst);
    fx.reset();
    struct Restore
    {
        FixtureIntrospect& fx;
        ~Restore() { fx.reset(); }
    } restore{fx};
    constexpr clap_id kSeed = 6;
    REQUIRE(h.inst->params().size() == 5);
    REQUIRE_FALSE(h.inst->param(kSeed)->readOnly());
    fx.seedEveryBar = true;
    h.ctx.bpm = 120.0;
    h.ctx.playing = true;
    const auto toBar = [&] // the blocks up to its next bar line (88200 frames at 120 BPM)
    {
        const int seeds = fx.liveSeeds;
        for (int i = 0; i < 2000 && fx.liveSeeds == seeds; ++i)
            h.block();
        REQUIRE(fx.liveSeeds == seeds + 1);
    };
    h.block();
    h.inst->idle(0);
    h.inst->clearDirty();
    const auto changes = h.inst->stateChanges(), edits = h.inst->stateEdits();
    toBar();
    h.inst->idle(0);
    CHECK(h.inst->value(kSeed) == 1.0);
    CHECK(h.inst->stateChanges() == changes + 1); // what a save holds changed
    CHECK(h.inst->stateEdits() == edits);         // but nobody edited it
    CHECK_FALSE(h.inst->stateDirty());            // so it leaves nothing to save, however long the sequence plays
    // The same report as an edit (as from its own screen) is one.
    fx.seedDerived = false;
    toBar();
    h.inst->idle(0);
    CHECK(h.inst->value(kSeed) == 2.0);
    CHECK(h.inst->stateEdits() == edits + 1);
    CHECK(h.inst->stateDirty());
    h.inst->clearDirty();
    // An edit and a derived value taken in by the same UI frame: an edit.
    fx.seedDerived = true;
    fx.selfGain = 0.5; // the next block reports Gain as an edit
    toBar();
    h.inst->idle(0);
    CHECK(h.inst->value(1) == 0.5);
    CHECK(h.inst->value(kSeed) == 3.0);
    CHECK(h.inst->stateEdits() == edits + 2);
    CHECK(h.inst->stateChanges() == changes + 3);
    CHECK(h.inst->stateDirty());
    h.inst->clearDirty();
    // A derived value with reports that change nothing taken in by the same UI frame (Gain as it is, and the read-only
    // Velocity of a note): no edit.
    fx.seedEveryBar = false;
    fx.derivedSeed = 9.0;
    fx.selfGain = 0.5;
    plugintest::Block out;
    REQUIRE(h.block({plugintest::note(NK::On, 0, 60, 127, 1)}, out));
    h.inst->idle(0);
    CHECK(h.inst->value(kSeed) == 9.0);
    CHECK(h.inst->value(5) == 1.0); // the note's Velocity, reported
    CHECK(h.inst->stateEdits() == edits + 2);
    CHECK(h.inst->stateChanges() == changes + 4);
    CHECK_FALSE(h.inst->stateDirty());
}

TEST_CASE("clap: the controller messages from MIDI IN a plug-in gets are counted (liveControls), no other",
          "[plugin][clap][notes]")
{
    plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.both"); // CLAP and MIDI notes
    plugintest::Hosted clapOnly(plugintest::behaviourFixture(), "test.synth.clap");
    using engine::notes::NoteSource;
    const auto message = [](NK kind, NoteSource source)
    {
        auto e = plugintest::note(kind, 0, 74, 100, 1);
        e.source = source;
        e.value = 0.5f;
        return e;
    };
    plugintest::Block out;
    h.block({message(NK::On, NoteSource::Midi), message(NK::Cc, NoteSource::Sequencer)}, out);
    CHECK(h.inst->liveControls() == 0); // a MIDI IN key, the sequencer's CC
    h.block({message(NK::Cc, NoteSource::Midi), message(NK::Program, NoteSource::Midi),
             message(NK::Bend, NoteSource::Midi), message(NK::Pressure, NoteSource::Midi),
             message(NK::PolyPressure, NoteSource::Midi)},
            out);
    CHECK(h.inst->liveControls() == 5);
    clapOnly.block({message(NK::Cc, NoteSource::Midi)}, out);
    CHECK(clapOnly.inst->liveControls() == 0); // a CC has no CLAP counterpart: not delivered
}

TEST_CASE("clap: live main input with CLAP or MIDI notes, auxiliary silence and effect routing", "[plugin][clap]")
{
    DsoRegistry reg;
    AudioThread audio;
    std::array<float, engine::kBlockFrames> left {}, right {};
    left.fill(0.5f);
    right.fill(0.25f);
    auto disconnected = make(reg, plugintest::behaviourFixture(), "test.live.nonotes");
    REQUIRE(disconnected->noteDialect() == NoteDialect::None);
    REQUIRE(disconnected->ports().inChannels == 0);
    auto& disconnectedFixture = plugintest::introspect(*disconnected);
    disconnectedFixture.reset();
    Block silentOutput;
    audio.run([&] {
        silentOutput.wrote = disconnected->process(context(), left.data(), right.data(),
                                                  silentOutput.l.data(), silentOutput.r.data());
    });
    CHECK_FALSE(silentOutput.wrote);
    CHECK(disconnectedFixture.processes == 0);
    for (const bool mono : {false, true})
    {
        CAPTURE(mono);
        const char* id = mono ? "test.live.midi" : "test.live.clap";
        auto inst = make(reg, plugintest::behaviourFixture(), id);
        auto& fx = plugintest::introspect(*inst);
        fx.reset();
        REQUIRE(inst->ports().inChannels == (mono ? 1 : 2));
        REQUIRE(inst->noteDialect() == (mono ? NoteDialect::Midi : NoteDialect::Clap));
        Block out;
        auto ctx = context();
        ctx.frames = 15;
        audio.run([&] {
            inst->pushNote(plugintest::note(NK::On, 7, 60, 127, 1));
            out.wrote = inst->process(ctx, left.data(), right.data(), out.l.data(), out.r.data());
        });
        REQUIRE(out.wrote);
        CHECK(out.l[6] == 0.0f);
        CHECK(out.l[7] == (mono ? 0.375f : 0.5f));
        CHECK(out.r[7] == (mono ? 0.375f : 0.25f));
        if (mono)
            continue;
        auto effect = make(reg, plugintest::behaviourFixture(), id, Role::Effect);
        audio.run([&] {
            out.wrote = effect->process(ctx, left.data(), nullptr, out.l.data(), out.r.data());
        });
        REQUIRE(out.wrote);
        CHECK(out.l[0] == 0.5f);
        CHECK(out.r[0] == 0.0f);
    }
}
