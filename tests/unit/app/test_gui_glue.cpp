// The application's GUI glue: the UTILITY settings store (defaults, persistence, unknown keys), the ParamSource over the
// command bus (catalogue reads, undoable writes, the settings fallback) and the HOME summaries from the model.
#include "app/GuiHost.h"
#include "app/ModelParamSource.h"
#include "app/PowerHost.h"
#include "app/SettingsValues.h"
#include "app/UiSync.h"

#include "domain/NoteSteps.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/PluginCategory.h"
#include "gui/core/PluginLabel.h"
#include "gui/core/Shell.h"
#include "gui/core/Timing.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/widgets/Progress.h"
#include "model/Project.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("glue-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("SettingsValues: defaults, clamping, persistence")
{
    const auto file = scratch("settings") / "settings.txt";
    {
        app::SettingsValues s(file);
        REQUIRE(s.spec("midi.portMode") != nullptr);
        CHECK(s.spec("no.such.key") == nullptr);
        CHECK(s.get("audio.bufferSize", 0) == 2.0f); // the table's default
        s.set("audio.bufferSize", 0, 1.0f);
        s.set("midi.portMode", 3, 1.0f);
        s.set("no.such.key", 0, 5.0f); // ignored
        CHECK(s.get("audio.bufferSize", 0) == 1.0f);
        CHECK(s.get("midi.portMode", 3) == 1.0f);
        CHECK(s.get("midi.portMode", 2) == 0.0f); // other scopes keep the default
        CHECK(s.size() == 2);
        CHECK(s.get("lamps.motionSteps", 0) == 0);
        s.set("lamps.motionSteps", 0, 1);
        CHECK(s.get("sequence.follow", 0) == 0); // AUTO on older settings files
        CHECK(s.get("lamps.padPalette", 0) == 0);     // PAD PALETTE: STOCK on older settings files
        CHECK(s.get("lamps.slicePadColour", 0) == 1); // SLICE PAD COLOR: TRACK COLOR unless PER SLICE was saved
        CHECK(s.get("lamps.trigFlash", 0) == 1);      // PAD TRIG FLASH: ON unless explicitly saved
        CHECK(s.get("ui.trackTrigFlash", 0) == 1);    // TRACK TRIG FLASH: ON on older settings files
        s.set("sequence.follow", 0, 2); // ON
    }
    REQUIRE(fs::exists(file));
    {
        std::ofstream(file, std::ios::app) << "garbage line\nno.such.key 0 3\npads.velocity 0 0\n";
        app::SettingsValues s(file); // the bad lines are skipped
        CHECK(s.spec("pads.velocity") == nullptr);
        CHECK(s.get("pads.velocityCurve", 0) == 3.0f); // LINEAR even with the old global switch saved OFF
        CHECK(s.get("audio.bufferSize", 0) == 1.0f);
        CHECK(s.get("midi.portMode", 3) == 1.0f);
        CHECK(s.get("lamps.motionSteps", 0) == 1);
        CHECK(s.get("sequence.follow", 0) == 2);
        CHECK(s.size() == 4);
        s.set("audio.bufferSize", 0, 1e9f); // clamped into range
        CHECK(s.get("audio.bufferSize", 0) <= s.spec("audio.bufferSize")->maxValue);
    }
}

TEST_CASE("SettingsValues: old meter.scopeTrail indices shift once for 1 FRAME")
{
    for (const auto& [oldIndex, newIndex] : {std::pair {0, 1}, {2, 3}, {7, 8}})
    {
        CAPTURE(oldIndex);
        const auto file = scratch("scope-trail-" + std::to_string(oldIndex)) / "settings.txt";
        std::ofstream(file) << "@meter.scopeTrail " << oldIndex << "\n";
        {
            app::SettingsValues s(file);
            CHECK(s.text("meter.scopeTrail") == std::to_string(newIndex));
            CHECK(s.text("settings.version") == "2");
            s.set("audio.bufferSize", 0, 1.0f); // writes the migrated value and the version line
        }
        {
            app::SettingsValues s(file);
            CHECK(s.text("meter.scopeTrail") == std::to_string(newIndex)); // not shifted twice
        }
    }
    // A fresh file written by this build is never shifted.
    const auto fresh = scratch("scope-trail-fresh") / "settings.txt";
    {
        app::SettingsValues s(fresh);
        s.setText("meter.scopeTrail", "0"); // 1 FRAME
    }
    {
        app::SettingsValues s(fresh);
        CHECK(s.text("meter.scopeTrail") == "0");
        CHECK(s.text("settings.version") == "2");
    }
}

TEST_CASE("GuiHost: THEME starts as saved, SP-16 CLASSIC when nothing is saved")
{
    edit::CommandBus bus;
    {
        app::GuiHost fresh {bus, nullptr, ""}; // no settings file: the defaults
        CHECK(fresh.shell().state().skin == gui::theme::Skin::Classic);
        CHECK(fresh.shell().values().get("lamps.trigFlash", 0) == 1);
    }
    const auto file = scratch("theme") / "settings.txt";
    {
        app::SettingsValues s(file);
        s.set("lamps.trigFlash", 0, 0);
        s.set("ui.theme", 0, 2.0f); // DRIFTOS, the previous default, explicitly saved
    }
    app::GuiHost saved {bus, nullptr, "", file};
    CHECK(saved.shell().state().skin == gui::theme::Skin::DriftOS);
    CHECK(saved.shell().values().get("lamps.trigFlash", 0) == 0);
}

TEST_CASE("GuiHost: quiet meters stop redrawing and wake on new audio", "[meter-redraw]")
{
    const std::string_view screen = GENERATE("home", "mixer", "mixer.output");
    CAPTURE(screen);
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, APP_SOURCE_DIR "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    auto& feeds = host.shell().feeds();
    gui::MeterSnapshot meters;
    const bool send = screen == "mixer";
    auto& input = send ? meters.sendPeak : meters.masterPeak;
    const auto level = [&]() -> const gui::EngineFeeds::Level& { return send ? feeds.send() : feeds.master(); };
    const auto draw = [&](double nowMs)
    {
        feeds.supply(meters, {});
        return host.frame(surface, nowMs);
    };
    constexpr float floor = gui::EngineFeeds::kSilenceFloorDb;

    if (screen != "home")
        REQUIRE(host.shell().open(screen));
    REQUIRE(draw(1000));
    const auto quietFrames = surface.frames();
    CHECK_FALSE(draw(2000));
    input[1] = 5e-7f;
    CHECK_FALSE(draw(2010));
    CHECK(surface.frames() == quietFrames);

    input[1] = 1.0f;
    REQUIRE(draw(2020));
    CHECK(level().peakDb[0] == floor);
    CHECK(level().peakDb[1] == 0.0f);
    CHECK(level().clipAtMs[1] == 2020);

    input[1] = 0.0f;
    REQUIRE(draw(2120));
    CHECK(level().peakDb[1] == 0.0f);
    for (int elapsed = 200; elapsed <= 1900; elapsed += 100)
        draw(2020 + elapsed);
    CHECK(level().db[1] == floor);
    CHECK(level().peakDb[1] == floor);
    CHECK(level().peakAtMs[1] == 2020);
    CHECK_FALSE(draw(3970));

    CHECK(draw(5000)); // the clip indicator still clears after a delayed display frame
    CHECK_FALSE(draw(5020));
}

// A notice or popup can come while nothing has been drawn for a long time: it opens then, not at the last frame.
TEST_CASE("GuiHost: a toast on a screen that has been still is shown for its whole time")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, APP_SOURCE_DIR "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    REQUIRE(host.frame(surface, 1000));
    REQUIRE_FALSE(host.frame(surface, 2000));
    REQUIRE_FALSE(host.frame(surface, 9000));
    host.shell().showToast("USB audio disconnected");
    CHECK(host.frame(surface, 9016));
    CHECK(host.frame(surface, 10900)); // a toast on screen draws every tick
    CHECK(host.frame(surface, 11200)); // the frame that takes it away
    CHECK_FALSE(host.frame(surface, 11300));
}

TEST_CASE("GuiHost: a progress popup on a screen that has been still keeps its delay")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, APP_SOURCE_DIR "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    REQUIRE(host.frame(surface, 1000));
    REQUIRE_FALSE(host.frame(surface, 9000));
    const auto* progress = host.shell().showProgress({});
    REQUIRE(progress != nullptr);
    CHECK_FALSE(progress->visibleAt(9000 + gui::timing::progressDelayMs - 1));
    CHECK(progress->visibleAt(9000 + gui::timing::progressDelayMs));
}

TEST_CASE("GuiHost: hidden meters do not redraw Utility", "[meter-redraw]")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, APP_SOURCE_DIR "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    auto& feeds = host.shell().feeds();
    REQUIRE(host.shell().open("utility"));
    REQUIRE(host.frame(surface, 1000));
    REQUIRE_FALSE(host.frame(surface, 2000));
    const auto quietFrames = surface.frames();

    gui::MeterSnapshot meters;
    for (int frame = 1; frame <= 60; ++frame)
    {
        const float peak = frame % 2 == 0 ? 0.2f : 0.1f;
        meters.trackPeak[0][0] = meters.masterPeak[0] = meters.sendPeak[0] = peak;
        meters.masterHold[0] = peak;
        feeds.supply(meters, {});
        CHECK_FALSE(host.frame(surface, 2000.0 + frame * (1000.0 / 60.0)));
    }
    CHECK(surface.frames() == quietFrames);

    REQUIRE(host.shell().open("home"));
    REQUIRE(host.frame(surface, 3100));
    CHECK(feeds.master().db[0] > gui::EngineFeeds::kSilenceFloorDb);
}

TEST_CASE("GuiHost: held peak readouts wake only Mixer", "[meter-redraw]")
{
    const std::string_view screen = GENERATE("home", "mixer", "mixer.output");
    CAPTURE(screen);
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, APP_SOURCE_DIR "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    auto& feeds = host.shell().feeds();
    if (screen != "home")
        REQUIRE(host.shell().open(screen));
    REQUIRE(host.frame(surface, 1000));
    REQUIRE_FALSE(host.frame(surface, 2000));

    gui::MeterSnapshot meters;
    meters.trackHold[0][0] = 0.5f;
    meters.masterHold[0] = 0.5f;
    meters.sendHold[0] = 0.5f;
    feeds.supply(meters, {});
    CHECK(host.frame(surface, 2010) == (screen == "mixer"));
    CHECK_FALSE(host.frame(surface, 2030));
}

TEST_CASE("GuiHost: Track Menu wakes for its selected audio meter", "[meter-redraw]")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, APP_SOURCE_DIR "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    auto& feeds = host.shell().feeds();
    REQUIRE(host.shell().open("track.menu"));
    REQUIRE(host.frame(surface, 1000));
    REQUIRE_FALSE(host.frame(surface, 2000));

    gui::MeterSnapshot meters;
    meters.trackPeak[1][0] = 0.5f; // the other track's meter is off screen
    feeds.supply(meters, {});
    CHECK_FALSE(host.frame(surface, 2010));
    meters.trackPeak[0][0] = 0.5f;
    feeds.supply(meters, {});
    CHECK(host.frame(surface, 2030));
}

TEST_CASE("GuiHost: a blank screen can idle with text scrolling pending")
{
    edit::CommandBus bus;
    auto project = model::newProject();
    project->samples.push_back({"sha256:tone", "$Lib/Samples/tone.wav", "Wavetable Synthesizer Performance Edition", {}});
    project->scenes[0].tracks[0].playback.sample = "sha256:tone";
    bus.replaceProject(std::move(project));
    app::SettingsValues settings;
    app::PowerHost power {nullptr, &settings, 0};
    app::AppContext context;
    context.power = &power;
    app::GuiHost host {bus, nullptr, APP_SOURCE_DIR "/resources/atlas", {}, context};
    platform::shared::MemorySurface surface({800, 480});

    REQUIRE(host.frame(surface, 1000));
    REQUIRE(host.shell().textScrollPending());
    CHECK_FALSE(host.canIdle());

    REQUIRE(host.frame(surface, 301000));
    REQUIRE(power.dimmed());
    CHECK(host.shell().textScrollPending());
    CHECK(host.canIdle());

    CHECK_FALSE(power.operation(302000));
    REQUIRE(host.frame(surface, 302000));
    CHECK_FALSE(host.canIdle());
}

TEST_CASE("ModelParamSource: catalogue values through the bus, settings through the fallback")
{
    edit::CommandBus bus;
    int pattern = 0;
    app::ModelParamSource src(bus, &pattern);
    app::SettingsValues settings;
    src.setFallback(&settings);

    const std::uint16_t track3 = 2; // scene 1, track 3
    REQUIRE(src.spec("track.volume") != nullptr);
    const float before = src.get("track.volume", track3);
    src.set("track.volume", track3, 42.0f);
    CHECK(src.get("track.volume", track3) == 42.0f);
    CHECK(src.get("track.volume", 3) == before); // another track is unchanged
    CHECK(bus.dirty());
    bus.undo();
    CHECK(src.get("track.volume", track3) == before);

    REQUIRE(src.spec("audio.bufferSize") != nullptr); // not in the catalogue: the fallback answers
    src.set("audio.bufferSize", 0, 0.0f);
    CHECK(settings.get("audio.bufferSize", 0) == 0.0f);
    CHECK(src.get("audio.bufferSize", 0) == 0.0f);
}

TEST_CASE("ModelParamSource: LENGTH on held steps keeps the shape of a chord whose notes have their own length",
          "[chord-notes]")
{
    using model::LockSlot;
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    scene.tracks[0].type = model::TrackType::Midi;
    scene.tracks[0].midi.length = 1.0;
    auto& pat = scene.patterns[0];
    const auto lock = [&](int step, LockSlot slot, double v) {
        pat.setLock({static_cast<std::uint8_t>(step), 0, slot, v, model::LockChange::Revert});
    };
    for (const int step : {4, 8, 12})
    {
        pat.cells[0][static_cast<std::size_t>(step)] = {model::Trig::Full, 100, 0, 0};
        lock(step, LockSlot::Note2, 4);
        lock(step, LockSlot::Note3, 7);
    }
    // Step 5: a chord recorded with its keys let go one after the other. Step 9 takes the track's LENGTH, its root
    // is short. Step 13's notes are equal.
    lock(4, LockSlot::MidiLength, 2);
    lock(4, LockSlot::NoteLen2, 1.75);
    lock(4, LockSlot::NoteLen3, 1.5);
    lock(8, LockSlot::NoteLen1, 0.25);
    edit::CommandBus bus(std::move(project));
    int pattern = 0;
    app::ModelParamSource src(bus, &pattern);
    const auto lengths = [&](int step) {
        const auto& s = bus.project().scenes[0];
        std::array<double, 3> at {};
        for (int slot = 0; slot < 3; ++slot)
            at[static_cast<std::size_t>(slot)] =
                domain::stepNoteLengthTicks(s.patterns[0], s.tracks[0].midi, 0, step, slot) / 120.0;
        return at;
    };
    const auto own = [&](int step) { // notes of the step with a value of their own
        const auto& locks = bus.project().scenes[0].patterns[0].locks;
        return std::ranges::count_if(locks,
                                     [&](const auto& l) { return l.step == step && model::ownNoteSlot(l.slot); });
    };
    using Lengths = std::array<double, 3>;
    REQUIRE(lengths(4) == Lengths {2, 1.75, 1.5});
    REQUIRE(lengths(8) == Lengths {0.25, 1, 1});
    const auto before = bus.project();

    SECTION("one step, longer and shorter, the ends held")
    {
        src.setLock("midi.length", 0, 5, 4.0f);
        CHECK(lengths(4) == Lengths {4, 3.75, 3.5});
        src.setLock("midi.length", 0, 5, 1.0f);
        CHECK(lengths(4) == Lengths {1, 0.75, 0.5});
        src.setLock("midi.length", 0, 5, 64.0f);
        CHECK(lengths(4) == Lengths {64, 63.75, 63.5});
        src.setLock("midi.length", 0, 5, 0.25f);
        CHECK(lengths(4) == Lengths {0.25, 0.25, 0.25});
        CHECK(own(4) == 0); // equal notes again
        CHECK(lengths(8) == Lengths {0.25, 1, 1}); // another step
    }
    SECTION("a take's lengths: the knob goes on in its quarter steps, and a tap shorter than those stays one")
    {
        const edit::StepAt at {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {0}, 4};
        const auto put = [&](LockSlot slot, double v) {
            REQUIRE(bus.execute(std::make_unique<edit::SetStepLock>(at, slot, edit::SetStepLock::Lock {v})));
        };
        put(LockSlot::MidiLength, 1.4);
        put(LockSlot::NoteLen2, 0.1);
        put(LockSlot::NoteLen3, 1.2);
        REQUIRE(lengths(4) == Lengths {1.4, 0.1, 1.2});
        src.setLock("midi.length", 0, 5, 1.65f); // a detent up
        CHECK(lengths(4)[0] == 1.5); // the next quarter step
        CHECK(lengths(4)[1] == Catch::Approx(0.2).margin(0.005));
        CHECK(lengths(4)[2] == Catch::Approx(1.3).margin(0.005));
        bus.undo();
        REQUIRE(lengths(4) == Lengths {1.4, 0.1, 1.2});
        src.setLock("midi.length", 0, 5, 1.15f); // … and down
        CHECK(lengths(4)[0] == 1.25);
        CHECK(lengths(4)[1] == 0.1);
        src.setLock("midi.length", 0, 5, 0.25f);
        CHECK(lengths(4) == Lengths {0.25, 0.1, 0.25});
        put(LockSlot::MidiLength, 0.1);
        src.setLock("midi.length", 0, 5, 0.25f); // a detent down from a tap: the knob's least is longer
        CHECK(lengths(4)[0] == 0.1);
        src.setLock("midi.length", 0, 9, 3.0f);
        CHECK(lengths(8) == Lengths {2.25, 3, 3});
    }
    SECTION("two held steps: a turn of the knob is one undo step")
    {
        base::StepMask held;
        held.set(4).set(8);
        const auto* spec = src.spec("midi.length");
        REQUIRE(spec != nullptr);
        for (int tick = 0; tick < 3; ++tick)
            src.turnStepLocks("midi.length", 0, held, *spec, 1, false);
        const double by = 3 * static_cast<double>(spec->coarseStep);
        CHECK(lengths(4) == Lengths {2 + by, 1.75 + by, 1.5 + by});
        CHECK(lengths(8) == Lengths {0.25 + by, 1 + by, 1 + by});
        REQUIRE(bus.undo());
        CHECK(bus.project() == before);
        CHECK_FALSE(bus.canUndo());
    }
    SECTION("turned past the shortest note's end and back, still one undo step")
    {
        for (const float to : {0.75f, 1.0f, 1.25f})
            src.setLock("midi.length", 0, 9, to);
        CHECK(lengths(8) == Lengths {0.75, 1.25, 1.25});
        REQUIRE(bus.undo());
        CHECK(bus.project() == before);
        CHECK_FALSE(bus.canUndo());
    }
    SECTION("equal notes stay equal")
    {
        src.setLock("midi.length", 0, 13, 4.0f);
        CHECK(lengths(12) == Lengths {4, 4, 4});
        CHECK(own(12) == 0);
    }
}

TEST_CASE("ModelParamSource: setting a sample track to LOOP turns its VELOCITY OFF, back to one-shot ON",
          "[velocity]")
{
    edit::CommandBus bus;
    int pattern = 0;
    app::ModelParamSource src(bus, &pattern);
    const std::uint16_t track3 = 2, track4 = 3; // scene 1

    CHECK(src.get("env.velocitySensitive", track3) == 1.0f); // a one-shot: ON, as stock
    src.set("playback.loop", track3, 1.0f);
    CHECK(src.get("playback.loop", track3) == 1.0f);
    CHECK(src.get("env.velocitySensitive", track3) == 0.0f); // a loop: OFF
    CHECK(src.get("env.velocitySensitive", track4) == 1.0f); // another track is unchanged

    src.set("env.velocitySensitive", track3, 1.0f); // the user's own choice on the loop stays
    src.set("playback.loop", track3, 1.0f); // no mode change
    CHECK(src.get("env.velocitySensitive", track3) == 1.0f);
    bus.undo();
    bus.undo(); // LOOP and its VELOCITY in one step
    CHECK(src.get("playback.loop", track3) == 0.0f);
    CHECK(src.get("env.velocitySensitive", track3) == 1.0f);

    src.set("env.velocitySensitive", track3, 0.0f);
    src.set("playback.loop", track3, 1.0f);
    src.set("playback.loop", track3, 0.0f); // back to one-shot: ON
    CHECK(src.get("env.velocitySensitive", track3) == 1.0f);

    // A PLUGIN track has no loop mode: LOOP leaves its VELOCITY alone.
    src.set("track.type", track4, static_cast<float>(model::TrackType::Plugin));
    REQUIRE(src.get("track.type", track4) == static_cast<float>(model::TrackType::Plugin));
    src.set("playback.loop", track4, 1.0f);
    CHECK(src.get("env.velocitySensitive", track4) == 1.0f);
}

TEST_CASE("ModelParamSource: changing a loop to PLUGIN enables velocity in the same undo step", "[velocity]")
{
    edit::CommandBus bus;
    int pattern = 0;
    app::ModelParamSource src(bus, &pattern);
    constexpr auto plugin = static_cast<float>(model::TrackType::Plugin);
    constexpr auto sample = static_cast<float>(model::TrackType::Sample);
    constexpr std::uint16_t scope = 0x13; // scene 2, track 4
    src.set("playback.loop", scope, 1);
    REQUIRE(src.get("env.velocitySensitive", scope) == 0);
    src.set("track.type", scope, plugin);
    REQUIRE(src.get("env.velocitySensitive", scope) == 1);
    REQUIRE(bus.undo());
    CHECK(src.get("track.type", scope) == sample);
    CHECK(src.get("env.velocitySensitive", scope) == 0);
    REQUIRE(bus.redo());
    CHECK(src.get("env.velocitySensitive", scope) == 1);
    src.set("track.type", scope, sample);
    CHECK(src.get("env.velocitySensitive", scope) == 0);
    REQUIRE(bus.undo());
    CHECK(src.get("track.type", scope) == plugin);
    src.set("env.velocitySensitive", scope, 0);
    src.set("track.type", scope, plugin); // reselecting the same type preserves an explicit OFF
    CHECK(src.get("env.velocitySensitive", scope) == 0);
    CHECK(src.get("env.velocitySensitive", 3) == 1);
}

TEST_CASE("MIDI Program Change mode edits the current pattern or scene", "[midi-program-scope]")
{
    edit::CommandBus bus;
    int pattern = 0;
    app::ModelParamSource values(bus, &pattern);
    app::SettingsValues settings;
    settings.attachProject(&bus);
    values.setFallback(&settings);
    gui::UiState state;
    state.scene = 2;
    state.selectedTrack = 3;
    const auto track = state.trackScope();

    CHECK(values.get("midi.out.programScope", 0) == 0);
    values.set("midi.program", track, 37);
    values.set("midi.out.programScope", 0, 1);
    REQUIRE(bus.project().midi.output.programPerPattern);
    CHECK(values.get("midi.program", track) == 37);
    values.set("midi.program", track, 0);
    CHECK(values.get("midi.program", track) == 0);
    CHECK(bus.project().scenes[1].tracks[2].midi.program == 37);
    const auto pinned = state.patternTrackScope();
    pattern = 1;
    CHECK(values.get("midi.program", track) == 37);
    CHECK(values.get("midi.program", pinned) == 0);
    values.set("midi.bankLsb", pinned, 7);
    CHECK(values.get("midi.bankLsb", track) == 0);
    CHECK(values.get("midi.bankLsb", pinned) == 7);
    bus.undo();
    CHECK(values.get("midi.bankLsb", pinned) == 0);

    values.set("midi.out.programScope", 0, 0);
    CHECK(values.get("midi.program", track) == 37);
    CHECK(values.get("midi.program", pinned) == 0); // a picker still addresses the mode it opened in
    bus.undo();
    CHECK(values.get("midi.program", pinned) == 0);

    values.set("midi.program", pinned, -1); // USE SCENE
    CHECK(values.get("midi.program", pinned) == 37);
    values.set("midi.program", pinned, 37); // explicitly pin the current scene value
    values.set("midi.out.programScope", 0, 0);
    values.set("midi.program", track, 18);
    values.set("midi.out.programScope", 0, 1);
    CHECK(values.get("midi.program", pinned) == 37);
    CHECK(values.get("midi.program", track) == 18);
}

TEST_CASE("fillUiState: HOME summaries from the model")
{
    edit::CommandBus bus;
    gui::UiState st;
    app::fillUiState(st, bus.project(), nullptr);
    CHECK(st.tracks[0].typeBadge == "SMPL");
    CHECK(st.bpm.view() == "120.0");
    CHECK(st.scene == 1);
    CHECK(st.pattern == 1);
    CHECK_FALSE(st.playing);
}

TEST_CASE("fillUiState: a THRU track whose SOURCE the running devices lack is missing")
{
    edit::CommandBus bus;
    auto p = bus.project();
    auto& scene = p.scenes[0];
    scene.tracks[2].type = model::TrackType::Thru;
    scene.tracks[2].inputSource = 0; // LINE IN L/R
    scene.tracks[3].type = model::TrackType::Thru;
    scene.tracks[3].inputSource = gui::popups::usbPairCode(3); // USB 3/4
    gui::UiState st;
    app::fillUiState(st, p, nullptr); // nothing known: nothing marked
    CHECK_FALSE(st.tracks[2].missing);
    CHECK_FALSE(st.tracks[3].missing);

    gui::popups::InputSourcesView inputs;
    inputs.lineInputs = 2;
    inputs.interfaceName = "Scarlett 8i6 USB";
    inputs.state = gui::popups::InputSourcesView::State::NotConnected;
    app::fillUiState(st, p, nullptr, &inputs);
    CHECK_FALSE(st.tracks[2].missing);
    CHECK(st.tracks[3].missing);
    CHECK_FALSE(st.tracks[0].missing); // a SAMPLE track: its sample decides

    inputs.state = gui::popups::InputSourcesView::State::Running;
    inputs.usbInputs = 4;
    inputs.lineInputs = 0; // a desktop device without inputs
    app::fillUiState(st, p, nullptr, &inputs);
    CHECK(st.tracks[2].missing);
    CHECK_FALSE(st.tracks[3].missing);
}

TEST_CASE("fillUiState: a track's own name (freesp16) replaces its sample's on the tiles")
{
    edit::CommandBus bus;
    auto p = bus.project();
    auto& tr = p.scenes[0].tracks;
    tr[4].name = "KICK"; // no sample: the tile shows the name (dimmed by the tile, hasContent false)
    tr[5].type = model::TrackType::Midi;
    tr[5].name = "BASS SYNTH";
    gui::UiState st;
    app::fillUiState(st, p, nullptr);
    CHECK(st.tracks[4].name == "KICK");
    CHECK(st.tracks[4].ownName == "KICK");
    CHECK(st.tracks[4].sampleName.empty());
    CHECK_FALSE(st.tracks[4].hasContent);
    CHECK(st.tracks[5].name == "BASS SYNTH");
    CHECK(st.tracks[0].name.empty()); // nothing named, no sample
    CHECK(st.tracks[0].ownName.empty());
}

TEST_CASE("fillUiState: a renamed plug-in shows its current name, whatever the project saved", "[plugin][names]")
{
    struct Row
    {
        std::string id, saved, shown;
    };
    const std::vector<Row> rows {
        {"com.hdslave.fonic", "Minitonic", "Fonic"},
        {"com.hdslave.mist", "hdslave Riptide", "Mist"},
        {"com.hdslave.zilla", "Syllable", "Zilla"},
        {"com.hdslave.slink", "hdslave TB-MPC-3-P-0", "Slink"},
        {"com.hdslave.pro1", "", "PRO1"},
        {"com.hdslave.slink", "", "Slink"}, // saved without a name
        {"com.hdslave.anvil", "hdslave Anvil", "Anvil"},
        {"org.other.riptide", "Riptide", "Riptide"}, // somebody else's
        {"org.other.unnamed", "", "org.other.unnamed"},
    };
    edit::CommandBus bus;
    auto p = bus.project();
    for (std::size_t i = 0; i < rows.size(); ++i)
    {
        auto& track = p.scenes[0].tracks[i];
        track.type = model::TrackType::Plugin;
        track.plugin.id = rows[i].id;
        track.plugin.name = rows[i].saved;
    }
    gui::UiState st;
    app::fillUiState(st, p, nullptr);
    for (std::size_t i = 0; i < rows.size(); ++i)
    {
        INFO(rows[i].id << " saved as '" << rows[i].saved << "'");
        CHECK(st.tracks[i].pluginName == rows[i].shown);
    }
}

TEST_CASE("plug-in pickers: the order is A to Z by the names they show", "[plugin][names]")
{
    using Row = std::pair<std::string, std::string>;
    std::vector<Row> rows {{"com.hdslave.fonic", "Minitonic"}, {"org.b.bass", "bass"},
                           {"com.hdslave.zilla", "Syllable"},           {"com.hdslave.anvil", "hdslave Anvil"},
                           {"org.k.kerf", "Kerf"},                         {"com.hdslave.mist", "hdslave Mist"}};
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        return gui::pluginBefore(a.first, a.second, b.first, b.second);
    });
    std::string shown;
    for (const auto& [id, name] : rows)
        shown.append(gui::pluginName(id, name)).append(" ");
    CHECK(shown == "Anvil bass Fonic Kerf Mist Zilla ");
}

TEST_CASE("plug-in pickers: SELECT PLUGIN's category comes from the list of synths, then the plug-in's own tags",
          "[plugin][names]")
{
    using enum gui::PluginCategory;
    using Tags = std::vector<std::string>;
    const Tags synth {"instrument", "synthesizer", "stereo"};
    CHECK(gui::pluginCategory("com.hdslave.kerf", synth) == Mono);
    CHECK(gui::pluginCategory("com.hdslave.slink", synth) == Mono);
    CHECK(gui::pluginCategory("com.hdslave.reverie", synth) == Poly);
    CHECK(gui::pluginCategory("com.hdslave.latenightfm", synth) == Poly);
    CHECK(gui::pluginCategory("com.hdslave.kerf.presets", synth) == Other); // the whole id
    CHECK(gui::pluginCategory("org.other.kick", Tags {"instrument", "drum", "stereo"}) == Drum);
    CHECK(gui::pluginCategory("org.other.kit", Tags {"instrument", "synthesizer", "drum-machine"}) == Drum);
    CHECK(gui::pluginCategory("org.other.vocoder", Tags {"instrument", "audio-effect"}) == SynthFx);
    CHECK(gui::pluginCategory("org.other.beatbox", Tags {"audio-effect", "instrument", "drum"}) == Drum);
    CHECK(gui::pluginCategory("org.other.synth", synth) == Other);
    CHECK(gui::pluginCategory("org.other.synth", Tags {"instrument", "mono"}) == Other); // one output, not one voice
    CHECK(gui::pluginCategory("org.other.untagged", {}) == Other);
}

TEST_CASE("plug-in pickers: what a plug-in is, in the app's words or its own first line", "[plugin][names]")
{
    const auto says = [](std::string_view text) { return gui::pluginDescription("org.test.any", text); };
    CHECK(gui::pluginDescription("com.hdslave.anvil", "Two VCOs, noise and a filter") ==
          "Morphing percussion synthesizer");
    CHECK(gui::pluginDescription("com.hdslave.anvil", "") == "Morphing percussion synthesizer");
    CHECK(gui::pluginDescription("com.hdslave.re-encode", "A 12-bit memory whose read address two instructions bend") ==
          "Rhythmic echo and beat cutter");
    CHECK(says("").empty());
    CHECK(says(" \r\n\t ").empty());
    CHECK(says("A bass") == "A bass");
    CHECK(says("\n  A \t warm\x01 bass \r\nMade in 2026") == "A warm bass");
    // As much as is worth scrolling, in whole characters.
    const std::string ascii(gui::kDescriptionBytes, 'a');
    CHECK(says(ascii) == ascii);
    CHECK(says(ascii + "b") == ascii + "\xE2\x80\xA6");
    const std::string umlaut = ascii.substr(1) + "\xC3\xBC"; // ü across the limit
    CHECK(says(umlaut) == umlaut);
    CHECK(says(umlaut + "b") == umlaut + "\xE2\x80\xA6");
}

TEST_CASE("ModelParamSource: the SP16 and 2000 project flags switch in one undo step",
          "[stock-playback][mode2000]")
{
    edit::CommandBus bus;
    app::ModelParamSource values(bus);
    values.set("project.mode2000", 0, 1.0f);
    values.set("project.stockPlayback", 0, 1.0f);
    CHECK(bus.project().settings.stockPlayback);
    CHECK_FALSE(bus.project().settings.mode2000);
    REQUIRE(bus.undo());
    CHECK_FALSE(bus.project().settings.stockPlayback);
    CHECK(bus.project().settings.mode2000);
    REQUIRE(bus.redo());
    CHECK(bus.project().settings.stockPlayback);
    CHECK_FALSE(bus.project().settings.mode2000);
    values.set("project.mode2000", 0, 1.0f);
    CHECK_FALSE(bus.project().settings.stockPlayback);
    CHECK(bus.project().settings.mode2000);
}

TEST_CASE("UTILITY AUDIO: Sound Mode edits one project choice on commit", "[stock-playback][mode2000]")
{
    gui::screens::utility::forgetUtilityFocus();
    edit::CommandBus bus;
    app::GuiHost host(bus, nullptr, "");
    auto& shell = host.shell();
    using Kind = hal::ControlEvent::Kind;
    using hal::Control;
    double now = 1000;
    const auto press = [&](Control control) {
        host.control({Kind::Press, control}, ++now);
        host.control({Kind::Release, control}, ++now);
    };
    const auto turn = [&](std::int16_t detents) { host.control({Kind::Turn, Control::Selector, detents}, ++now); };
    const auto expectMode = [&](std::string_view label, bool stock, bool mode2000) {
        gui::DrawList draw;
        shell.frame(draw, now += 400);
        CHECK(std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == label;
        }));
        CHECK(bus.project().settings.stockPlayback == stock);
        CHECK(bus.project().settings.mode2000 == mode2000);
    };

    REQUIRE(shell.open("utility.audio"));
    expectMode("Drift", false, false);
    press(Control::SelectorPush);
    turn(1);
    expectMode("SP16", false, false); // preview leaves the project alone
    press(Control::Back);
    expectMode("Drift", false, false);
    CHECK_FALSE(bus.canUndo());

    press(Control::SelectorPush);
    turn(1);
    press(Control::SelectorPush);
    expectMode("SP16", true, false);
    press(Control::SelectorPush);
    turn(1);
    press(Control::SelectorPush);
    expectMode("2000", false, true);
    press(Control::SelectorPush);
    turn(-2);
    press(Control::SelectorPush);
    expectMode("Drift", false, false);

    REQUIRE(bus.undo());
    expectMode("2000", false, true);
    REQUIRE(bus.undo());
    expectMode("SP16", true, false);
    REQUIRE(bus.undo());
    expectMode("Drift", false, false);
    CHECK_FALSE(bus.canUndo());
}

TEST_CASE("2000 SAMPLE: AMP encoders edit each held step in MPC units and preserve the base values",
          "[mode2000]")
{
    edit::CommandBus bus;
    app::GuiHost host(bus, nullptr, "");
    auto& shell = host.shell();
    const int pattern = 0;
    app::ModelParamSource values(bus, &pattern);
    const auto scope = shell.state().trackScope();
    values.set("project.mode2000", scope, 1);
    values.set("env.attack", scope, 2); // ATTACK 2
    values.set("env.hold", scope, 50);  // START
    values.set("env.release", scope, 128); // DECAY 100
    values.setLock("env.attack", scope, 2, 57); // ATTACK 45
    REQUIRE(shell.open("track.ampEnvelope"));
    gui::DrawList draw;
    shell.frame(draw, 1000);
    shell.state().setStepKeyHeld(1, true);
    shell.state().setStepKeyHeld(2, true);
    using hal::Control;
    using Kind = hal::ControlEvent::Kind;
    shell.dispatch({Kind::Turn, Control::Knob2, 1}, 1100);
    shell.dispatch({Kind::Turn, Control::Knob3, 1}, 1200);
    shell.dispatch({Kind::Turn, Control::Knob4, -1}, 1300);
    draw.clear();
    shell.frame(draw, 1500);
    const auto& c = shell.strip().model().columns;
    CHECK(c[1].locked);
    CHECK(c[1].valueText.starts_with("46 "));
    CHECK(c[2].valueText == "END");
    CHECK(c[3].valueText.starts_with("99 "));
    for (const int step : {1, 2})
    {
        float raw = 0;
        REQUIRE(values.lockOf("env.attack", scope, step, raw));
        CHECK(raw == (step == 1 ? 4.0f : 58.0f));
        REQUIRE(values.lockOf("env.hold", scope, step, raw));
        CHECK(raw == 128);
        REQUIRE(values.lockOf("env.release", scope, step, raw));
        CHECK(raw == 126);
    }
    CHECK(values.get("env.attack", scope) == 2);
    CHECK(values.get("env.hold", scope) == 50);
    CHECK(values.get("env.release", scope) == 128);
}
