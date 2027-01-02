// The Track area through app::UiRouter (app/views/track/): the screens' commands do the real model edits through the
// CommandBus (undoable) and the views follow the model — SEQUENCE, the FX slots / SELECT FX / effect knob keys,
// BROWSE (library tree, load to track, unload), MOTION, SET SLICE, LFO destinations, SELECT CH and the samples view.
// No shell (AppContext::host null): questions are answered with their affirmative button.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/ModelParamSource.h"
#include "app/SampleHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/UiSync.h"
#include "app/views/Areas.h"

#include "base/os/File.h"
#include "base/threads/ThreadMap.h"
#include "domain/FxEdits.h"
#include "domain/FxPresets.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "fx/EffectRegistryOrder.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/popups/FxSelectView.h"
#include "gui/screens/Screens.h"
#include "gui/screens/browse/BrowseView.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/miditrack/SynthPresetView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/popups/MidiChannelsView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "gui/widgets/CcCard.h"
#include "gui/widgets/Dialog.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/ModuleCard.h"
#include "gui/widgets/SettingPopup.h"
#include "gui/widgets/Progress.h"
#include "gui/widgets/SoftwareKeyboard.h"
#include "gui/widgets/WaveNav.h"
#include "gui/widgets/WaveTouch.h"
#include "model/DrumPads.h"
#include "model/Project.h"
#include "params/Params.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/store/Bundle.h"

#include "platform/shared/audio/WavWriter.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace
{
struct Area
{
    edit::CommandBus bus;
    app::AppContext ctx;
    app::UiRouter router;
    explicit Area(app::SampleHost* samples = nullptr)
    {
        ctx.bus = &bus;
        ctx.samples = samples;
        app::registerTrackArea(router, ctx);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0) { return router.command({id, a, b, c}); }
    template <class T>
    const T* view(std::string_view name) const
    {
        return static_cast<const T*>(router.view(name));
    }
    model::Project& edit() { return const_cast<model::Project&>(bus.project()); } // test set-up only
};

void put32(std::ofstream& f, std::uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); }
void put16(std::ofstream& f, std::uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); }
void writeWav(const fs::path& file, int frames)
{
    std::ofstream f(file, std::ios::binary);
    f.write("RIFF", 4);
    put32(f, static_cast<std::uint32_t>(36 + frames * 2));
    f.write("WAVEfmt ", 8);
    put32(f, 16);
    put16(f, 1);
    put16(f, 1);
    put32(f, 44100);
    put32(f, 44100 * 2);
    put16(f, 2);
    put16(f, 16);
    f.write("data", 4);
    put32(f, static_cast<std::uint32_t>(frames * 2));
    for (int i = 0; i < frames; ++i)
        put16(f, static_cast<std::uint16_t>(static_cast<std::int16_t>(8000.0 * std::sin(i * 0.05))));
}
// The mixer's DEVICE CHAIN packs a device's options to the right of its title row: the panel point (800 x 480) of the
// option whose caption reads `caption`, found where the frame drew it.
std::pair<int, int> rackOption(const gui::DrawList& draw, std::string_view caption)
{
    for (const auto& c : draw.commands())
        if (c.op == gui::DrawCmd::Op::Text && draw.textOf(c) == caption && c.rect.y > 270 && c.rect.y < 370)
            return {static_cast<int>((c.rect.x + 4) / gui::touch::kToCanvas),
                    static_cast<int>((c.rect.y + 4) / gui::touch::kToCanvas)};
    return {-1, -1};
}
} // namespace

TEST_CASE("track area: BAR MODE 4 BARS shows a long pattern's first four bars and keeps the rest", "[app][track][bar-mode]")
{
    Area a;
    app::SettingsValues settings;
    a.ctx.settings = &settings;
    a.edit().scenes[0].patterns[0].length = base::kStepsPerPattern; // made in 8 BARS
    const auto* v = a.view<gui::screens::SequenceView>("sequence");
    REQUIRE(v != nullptr);
    CHECK(v->length == base::kStepsPerPattern); // 8 BARS by default
    CHECK(v->maxBars == base::kBarsPerPattern);

    settings.set("seq.barMode", 0, 0); // 4 BARS
    v = a.view<gui::screens::SequenceView>("sequence");
    REQUIRE(v != nullptr);
    CHECK(v->length == 64);
    CHECK(v->maxBars == 4);
    CHECK(v->loopLength == 64);
    // A loop as long as the played pattern is the whole pattern: nothing is stored.
    CHECK(a.cmd("seq.loop", 0, 0, 64));
    CHECK(a.bus.project().scenes[0].patterns[0].loops.length[0] == 0);
    CHECK(a.bus.project().scenes[0].patterns[0].length == base::kStepsPerPattern); // bars 5-8 stay stored

    settings.set("seq.barMode", 0, 1); // back to 8 BARS: the same 64 steps are a loop of half the pattern
    v = a.view<gui::screens::SequenceView>("sequence");
    REQUIRE(v != nullptr);
    CHECK(v->length == base::kStepsPerPattern);
    CHECK(a.cmd("seq.loop", 0, 0, 64));
    CHECK(a.bus.project().scenes[0].patterns[0].loops.length[0] == 64);
}

TEST_CASE("track area: SEQUENCE view and commands edit the current pattern", "[app][track]")
{
    Area a;
    auto& pat = a.edit().scenes[0].patterns[0];
    pat.cells[0][0].trig = model::Trig::Full;
    pat.cells[0][1].trig = model::Trig::Half;
    pat.cells[0][1].offset = 5;
    pat.setLock({2, 0, model::LockSlot::RetriggerCount, 4.0, {}});

    const auto* v = a.view<gui::screens::SequenceView>("sequence");
    REQUIRE(v != nullptr);
    CHECK(v->length == 16);
    CHECK(v->cells[0].kind == gui::StepKind::Full);
    CHECK(v->cells[1].kind == gui::StepKind::Half);
    CHECK(v->cells[1].offset48 == 5);
    CHECK(v->cells[2].locked);
    CHECK(v->cells[2].retrigCount == 4);
    CHECK(v->playStep == 0);

    CHECK(a.cmd("seq.shift", 0, 0, 1));
    CHECK(a.bus.project().scenes[0].patterns[0].cells[0][1].trig == model::Trig::Full);
    CHECK(a.bus.project().scenes[0].patterns[0].lock(3, 0, model::LockSlot::RetriggerCount) != nullptr);
    CHECK(a.cmd("seq.quantize", 0, 0, 0)); // mask 0 = the whole bar
    CHECK(a.bus.project().scenes[0].patterns[0].cells[0][2].offset == 0);
    CHECK(a.cmd("seq.confirmClear", 0, 0, 0b110)); // steps 2–3 hold the shifted triggers
    CHECK(a.bus.project().scenes[0].patterns[0].cells[0][1].empty());
    CHECK_FALSE(a.cmd("seq.confirmClear", 0, 0, 0b110)); // nothing left to clear: the screen's toast
    REQUIRE(a.bus.undo());
    CHECK(a.bus.project().scenes[0].patterns[0].cells[0][1].trig == model::Trig::Full);
    CHECK(a.cmd("seq.triggerType", 1));
}

TEST_CASE("track area: seq.quantizeNotes snaps the roll's notes and seq.confirmClear b=-1 clears every bar",
          "[app][track]")
{
    Area a;
    a.edit().scenes[0].tracks[0].type = model::TrackType::Midi;
    auto& pat = a.edit().scenes[0].patterns[0];
    pat.length = 32;
    pat.cells[0][1].trig = model::Trig::Full;
    pat.cells[0][1].offset = 18; // nearest 1/32 line: +24
    pat.cells[0][17].trig = model::Trig::Full;
    // b = grid ticks & 255 | (swing + 50) << 8 | (grid ticks >> 8) << 16, 0 = ORIGINAL; c = (bar << 16) | mask.
    CHECK(a.cmd("seq.quantizeNotes", 0, 60 | (50 << 8), 0b10));
    CHECK(a.bus.project().scenes[0].patterns[0].cells[0][1].offset == 24);
    CHECK(a.bus.project().scenes[0].patterns[0].cells[0][17].offset == 0);
    CHECK_FALSE(a.cmd("seq.quantizeNotes", 0, 60 | (50 << 8), 0b10)); // already on the grid: no undo step
    CHECK(a.cmd("seq.confirmClear", 0, -1, 0)); // SHIFT + CLEAR: every bar of the track's pattern
    CHECK(a.bus.project().scenes[0].patterns[0].cells[0][1].empty());
    CHECK(a.bus.project().scenes[0].patterns[0].cells[0][17].empty());
    CHECK_FALSE(a.cmd("seq.confirmClear", 0, -1, 0)); // nothing left to clear
    REQUIRE(a.bus.undo()); // the all-bars clear was one undo step
    CHECK(a.bus.project().scenes[0].patterns[0].cells[0][17].trig == model::Trig::Full);
}

TEST_CASE("track area: the roll moves notes in ticks and steps, by pitch, and back to where they were played",
          "[app][track][roll]")
{
    Area a;
    a.edit().scenes[0].tracks[0].type = model::TrackType::Midi;
    auto& pat = a.edit().scenes[0].patterns[0];
    pat.length = 32;
    pat.cells[0][4].trig = pat.cells[0][20].trig = model::Trig::Full;
    pat.cells[0][20].offset = 18;
    pat.setLock({4, 0, model::LockSlot::Note2, 4.0});
    using Shown = std::vector<std::array<int, 4>>; // step, slot, pitch, start in ticks
    const auto shown = [&] {
        Shown notes;
        for (const auto& n : a.view<gui::screens::SequenceView>("sequence")->notes)
            notes.push_back({n.step, n.slot, n.note, n.start});
        return notes;
    };
    REQUIRE(shown() == Shown {{4, 0, 60, 480}, {4, 1, 64, 480}, {20, 0, 60, 2445}});
    // b = the step | (the chord slot + 1) << 8, bit 16 = c counts ticks.
    CHECK(a.cmd("seq.rollShift", 0, 4 | 2 << 8 | 1 << 16, 1));
    CHECK(shown() == Shown {{4, 0, 60, 480}, {4, 1, 64, 481}, {20, 0, 60, 2445}});
    CHECK(a.cmd("seq.rollShift", 0, 4 | 2 << 8, 1)); // out of its chord
    CHECK(shown() == Shown {{4, 0, 60, 480}, {5, 0, 64, 601}, {20, 0, 60, 2445}});
    CHECK(a.cmd("seq.rollPitch", 0, 5 | 1 << 8, -1));
    CHECK(shown() == Shown {{4, 0, 60, 480}, {5, 0, 63, 601}, {20, 0, 60, 2445}});
    CHECK(a.cmd("seq.transposeNotes", 0, 0, 12));
    CHECK(shown() == Shown {{4, 0, 72, 480}, {5, 0, 75, 601}, {20, 0, 72, 2445}});
    // One bar's selected step on a grid wider than 255 ticks, then every bar.
    CHECK(a.cmd("seq.quantizeNotes", 0, (480 & 255) | 50 << 8 | (480 >> 8) << 16, 1 << 16 | 1 << 4));
    CHECK(shown() == Shown {{4, 0, 72, 480}, {5, 0, 75, 601}, {20, 0, 72, 2400}});
    CHECK(a.cmd("seq.quantizeNotes", 0, 120 | 50 << 8, -1));
    CHECK(shown() == Shown {{4, 0, 72, 480}, {5, 0, 75, 600}, {20, 0, 72, 2400}});
    CHECK(a.cmd("seq.quantizeNotes", 0, 50 << 8, -1)); // ORIGINAL
    CHECK(shown() == Shown {{4, 0, 72, 480}, {5, 0, 75, 601}, {20, 0, 72, 2445}});
    CHECK_FALSE(a.cmd("seq.quantizeNotes", 0, 50 << 8, -1));
    CHECK_FALSE(a.cmd("seq.rollShift", 0, 9 | 1 << 8, 1)); // no note there
    CHECK_FALSE(a.cmd("seq.rollPitch", 0, 9 | 1 << 8, 1));
    a.router.command({"seq.confirmClear", 0, -1, 0});
    CHECK_FALSE(a.cmd("seq.transposeNotes", 0, 0, 1));
}

TEST_CASE("track area: the roll shows and edits each chord note's own velocity and length", "[app][track][chord-notes]")
{
    using model::LockSlot;
    Area a;
    auto& scene = a.edit().scenes[0];
    scene.tracks[0].type = model::TrackType::Plugin;
    auto& pat = scene.patterns[0];
    pat.cells[0][4] = {model::Trig::Full, 100, 0, 0};
    pat.setLock({4, 0, LockSlot::Note2, 4.0});
    pat.setLock({4, 0, LockSlot::Note3, 7.0});
    pat.setLock({4, 0, LockSlot::MidiLength, 4.0});
    pat.setLock({4, 0, LockSlot::NoteVel2, 0.5});
    pat.setLock({4, 0, LockSlot::NoteLen3, 1.5});
    using Shown = std::vector<std::array<int, 3>>; // slot, velocity, ticks
    const auto shown = [&] {
        Shown notes;
        for (const auto& n : a.view<gui::screens::SequenceView>("sequence")->notes)
            notes.push_back({n.slot, n.velocity, n.length});
        return notes;
    };
    CHECK(shown() == Shown {{0, 100, 480}, {1, 50, 480}, {2, 100, 180}});
    // b = the step | (the chord slot + 1) << 8, without a slot the whole chord; c = the velocity, or quarter steps.
    CHECK(a.cmd("seq.rollVelocity", 0, 4 | 3 << 8, 20));
    CHECK(shown() == Shown {{0, 100, 480}, {1, 50, 480}, {2, 20, 180}});
    CHECK(a.cmd("seq.rollVelocity", 0, 4 | 3 << 8, 30));
    CHECK(a.cmd("seq.rollLength", 0, 4 | 1 << 8, 3));
    CHECK(shown() == Shown {{0, 100, 90}, {1, 50, 480}, {2, 30, 180}});
    CHECK(a.cmd("seq.rollVelocity", 0, 4, 50)); // the whole chord, its balance kept
    CHECK(shown() == Shown {{0, 50, 90}, {1, 25, 480}, {2, 15, 180}});
    CHECK_FALSE(a.cmd("seq.rollVelocity", 0, 4 | 5 << 8, 50)); // no note there
    CHECK(a.cmd("seq.rollLength", 0, 4, 10)); // the longest note's; the others go as far down, to a quarter step
    CHECK(shown() == Shown {{0, 50, 30}, {1, 25, 300}, {2, 15, 30}});
    CHECK_FALSE(a.cmd("seq.rollLength", 0, 5, 8)); // no note on that step
    CHECK(a.cmd("seq.rollPitch", 0, 4, 1));
    CHECK(a.cmd("seq.rollShift", 0, 4, 1));
    CHECK(a.view<gui::screens::SequenceView>("sequence")->notes[2].step == 5);
    CHECK(a.cmd("seq.rollDelete", 0, 5, -1));
    CHECK(shown().empty());
    REQUIRE(a.bus.undo());
    REQUIRE(a.bus.undo());
    REQUIRE(a.bus.undo());
    REQUIRE(a.bus.undo());
    REQUIRE(a.bus.undo());
    REQUIRE(a.bus.undo());
    REQUIRE(a.bus.undo()); // both turns of the third note's velocity are one step
    CHECK(shown() == Shown {{0, 100, 480}, {1, 50, 480}, {2, 100, 180}});
    CHECK_FALSE(a.bus.canUndo());
}

TEST_CASE("EXTERNAL MIDI: a synth preset fills named CC pages and can be undone", "[app][track][midi-guide]")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "synth-presets";
    fs::create_directories(dir);
    app::AppContext context;
    context.synthPresetFile = dir / "presets.tsv";
    std::ofstream(context.synthPresetFile) << "MIDI Guide presets 1\n"
                                            "@Maker/Device Pro\n"
                                            "0\t20\t15\tFilter\tResonance\n"
                                            "@Maker/Device\n"
                                            "0\t0\t0\tGlobal\tBank Select\n"
                                            "0\t74\t42\tFilter\tCutoff\n"
                                            "1\t1\t1024\tModulation\tMod Wheel\n"
                                            "2\t800\t100\tOscillator\tShape\n";
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, "", {}, context};
    auto& shell = host.shell();
    const auto scope = shell.state().trackScope();
    const auto& track = bus.project().scenes[0].tracks[0];
    const auto originalType = track.type;
    const auto originalMidi = track.midi;
    shell.values().set("track.type", scope, static_cast<float>(model::TrackType::Midi));
    REQUIRE(track.type == model::TrackType::Midi); // a new EXTERNAL MIDI track is Generic MIDI
    CHECK(track.midi == originalMidi);
    const auto* preset = shell.viewAs<gui::screens::SynthPresetView>(gui::screens::kSynthPresetView);
    REQUIRE(preset != nullptr);
    CHECK(preset->name == "Generic MIDI");
    CHECK_FALSE(preset->as1);
    const auto before = track.midi;
    REQUIRE(bus.undo());
    CHECK(track.type == originalType);
    REQUIRE(bus.redo());
    CHECK(track.type == model::TrackType::Midi);
    CHECK(track.midi == before);
    REQUIRE(shell.open("track.menu"));
    gui::DrawList draw;
    shell.frame(draw, 1000);
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    host.control({Turn, Selector, -1}, 1001);
    host.control({Press, SelectorPush}, 1002);
    REQUIRE(dynamic_cast<gui::ListPopup*>(shell.topPopup()) != nullptr);
    auto* picker = dynamic_cast<gui::ListPopup*>(shell.topPopup());
    REQUIRE(picker != nullptr);
    CHECK(picker->coversStrip());
    gui::SoftwareKeyboard keyboard;
    int m = 0;
    while (m < keyboard.kKeyCount && keyboard.key(m).text != "m")
        ++m;
    REQUIRE(m < keyboard.kKeyCount);
    const auto tapKey = [&](int index, double now) {
        const auto key = keyboard.key(index).rect;
        const auto panel = [](float px) { return static_cast<int>(px / gui::touch::kToCanvas); };
        const int x = panel(key.x + key.w / 2), y = panel(key.y + key.h / 2);
        host.touch({hal::TouchEvent::Kind::Down, x, y}, now);
        host.touch({hal::TouchEvent::Kind::Up, x, y}, now + 1);
    };
    int done = 0;
    while (done < keyboard.kKeyCount && keyboard.key(done).kind != gui::SoftwareKeyboard::KeyKind::Done)
        ++done;
    REQUIRE(done < keyboard.kKeyCount);
    REQUIRE(shell.typeText("missing"));
    CHECK(picker->rowCount() == 0);
    tapKey(done, 1003);
    CHECK(shell.topPopup() == picker);
    for (std::size_t i = 0; i < std::string_view("missing").size(); ++i)
        REQUIRE(shell.textKey(gui::TextKey::Backspace));
    tapKey(m, 1005);
    REQUIRE(shell.typeText("AKER dev"));
    CHECK(picker->rowCount() == 2);
    draw.clear();
    shell.frame(draw, 1007);
    const auto visible = [&](std::string_view text) {
        return std::any_of(draw.commands().begin(), draw.commands().end(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == text;
        });
    };
    CHECK(visible("Device"));
    CHECK(visible("Maker"));
    CHECK(visible("ENTER"));
    CHECK_FALSE(picker->dirty(1007));
    CHECK(picker->dirty(1100)); // the key highlight expires
    draw.clear();
    shell.frame(draw, 1100);
    CHECK_FALSE(picker->dirty(1100));
    CHECK(picker->dirty(1510)); // the caret blinks
    tapKey(done, 1511);
    REQUIRE(shell.topPopup() == nullptr);
    REQUIRE(track.midi.synthPreset == "Maker/Device");
    CHECK(track.type == model::TrackType::As1);
    CHECK(shell.values().get("track.type", scope) == static_cast<float>(model::TrackType::Midi)); // one type on screen
    CHECK_FALSE(track.usesAs1());
    CHECK(track.midi.cc1[0] == model::MidiCc {74, 42, false, {}});
    CHECK(track.midi.cc3[0] == model::MidiControl {model::MidiControlMode::Cc14, 1, 1024, false, {}});
    CHECK(track.midi.cc3[1] == model::MidiControl {model::MidiControlMode::Nrpn, 800, 100, false, {}});
    const auto* names = shell.viewAs<gui::screens::SynthCcNames>(gui::screens::kSynthCcNamesView);
    REQUIRE(names != nullptr);
    CHECK((*names)[0][2] == "Cutoff");
    CHECK((*names)[2][1] == "Shape");
    REQUIRE(shell.open("track.note"));
    draw.clear();
    shell.frame(draw, 1513);
    REQUIRE(shell.strip().model().columns[3].spec != nullptr);
    CHECK(shell.strip().model().columns[3].spec->label == "NOTE 2");
    REQUIRE(bus.undo()); // the preset, its controllers and the stored type in one step
    CHECK(track.type == model::TrackType::Midi);
    CHECK(track.midi == before);
    REQUIRE(bus.redo());
    CHECK(track.type == model::TrackType::As1);
    CHECK(track.midi.synthPreset == "Maker/Device");

    auto& values = shell.values();
    values.set("midi.cc3.p1.active", scope, 1);
    const auto edited = track.midi;
    REQUIRE(shell.command({gui::screens::kSynthPresetCommand}));
    REQUIRE(shell.textKey(gui::TextKey::Return));
    CHECK(track.midi == edited); // picking the current device preserves knob edits

    REQUIRE(shell.command({gui::screens::kSynthParameterCommand, 3, 0}));
    host.control({Turn, Selector, 3}, 1514);
    host.control({Press, SelectorPush}, 1515);
    CHECK(track.midi.cc3[0] == model::MidiControl {model::MidiControlMode::Nrpn, 800, 100, false, {}});
    REQUIRE(bus.undo());
    CHECK(track.midi == edited);
}

TEST_CASE("Track Menu routes all four CC cards to the strip and guide actions assign a controller", "[app][track][midi-guide]")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "cc-strip";
    fs::create_directories(dir);
    app::AppContext context;
    context.synthPresetFile = dir / "presets.tsv";
    std::ofstream(context.synthPresetFile) << "MIDI Guide presets 1\n"
                                            "@Maker/Device\n"
                                            "0\t74\t42\tFilter\tCutoff\n"
                                            "2\t800\t100\tOscillator\tShape\n";
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, "", {}, context};
    auto& shell = host.shell();
    auto& values = shell.values();
    const auto scope = shell.state().trackScope();
    values.set("track.type", scope, static_cast<float>(model::TrackType::Midi));
    const auto& track = bus.project().scenes[0].tracks[0];
    REQUIRE(shell.command({gui::screens::kSynthPresetCommand}));
    REQUIRE(shell.typeText("as-1"));
    REQUIRE(shell.textKey(gui::TextKey::Return));
    REQUIRE(track.usesAs1());
    CHECK(track.midi.cc1[0] == model::MidiCc {70, 64, false, {}});
    CHECK(track.midi.cc2[0] == model::MidiCc {47, 64, false, {}});
    REQUIRE(shell.open("track.menu"));
    gui::DrawList draw;
    double now = 1000;
    const auto frame = [&] {
        draw.clear();
        shell.frame(draw, now);
        now += 300;
    };
    const auto tap = [&](float x, float y) {
        const int px = static_cast<int>(x / gui::touch::kToCanvas);
        const int py = static_cast<int>(y / gui::touch::kToCanvas);
        host.touch({hal::TouchEvent::Kind::Down, px, py}, now++);
        host.touch({hal::TouchEvent::Kind::Up, px, py}, now++);
        frame();
    };
    frame();
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    for (int page = 1; page <= 4; ++page)
    {
        CAPTURE(page);
        // CC1–CC4: 2 × 2 tiles, 139 × 80, from the EXTERNAL MIDI row's second place (the DEVICE CHAIN beside them).
        const auto place = gui::ModuleCard::rect(1, true);
        tap(place.x + ((page - 1) % 2 == 0 ? 69.0f : 216.0f), place.y + ((page - 1) / 2 == 0 ? 40.0f : 128.0f));
        REQUIRE(shell.current().id == "track.menu");
        CHECK(shell.strip().model().tab == ("CC" + std::to_string(page)));
        REQUIRE(shell.strip().model().columns[2].spec != nullptr);
        if (page == 1)
            CHECK(shell.strip().model().columns[2].spec->label == "Osc1 Shape");
        host.control({Turn, Knob3, 1}, now++);
        frame();
    }
    CHECK(track.midi.cc1[0].value == 65);
    CHECK(track.midi.cc2[2].value == 1);
    CHECK(track.midi.cc3[2].value == 1);
    CHECK(track.midi.cc4[2].value == 1);
    const auto place = gui::ModuleCard::rect(1, true); // CC3: the 2 × 2 tiles' bottom left
    tap(place.x + 69, place.y + 128);
    tap(place.x + 69, place.y + 128);
    REQUIRE(shell.current().id == "track.cc3");
    const auto cc = gui::CcCard::card(0);
    tap(cc.x + cc.w / 2, cc.y + cc.h / 2);
    const auto* settings = dynamic_cast<gui::SettingPopup*>(shell.topPopup());
    REQUIRE(settings != nullptr);
    const auto popup = settings->bounds();
    const auto row = [&](int index) {
        return popup.y + gui::layout::popupTitleH + gui::layout::rowH * (static_cast<float>(index) + 0.5f);
    };
    tap(popup.x + 40, row(2)); // the row label is an action target
    REQUIRE(dynamic_cast<gui::ListPopup*>(shell.topPopup()) != nullptr);
    REQUIRE(shell.typeText("maker device"));
    REQUIRE(shell.textKey(gui::TextKey::Return));
    REQUIRE(dynamic_cast<gui::ListPopup*>(shell.topPopup()) != nullptr);
    REQUIRE(shell.textKey(gui::TextKey::Down));
    REQUIRE(shell.textKey(gui::TextKey::Return));
    REQUIRE(shell.topPopup() == nullptr);
    CHECK(track.midi.cc3[0] == model::MidiControl {model::MidiControlMode::Nrpn, 800, 100, false, {}});
    CHECK(track.midi.synthPreset == model::kAs1SynthPreset);

    tap(cc.x + cc.w / 2, cc.y + cc.h / 2);
    settings = dynamic_cast<gui::SettingPopup*>(shell.topPopup());
    REQUIRE(settings != nullptr);
    tap(settings->bounds().x + 40, row(3));
    REQUIRE(dynamic_cast<gui::ListPopup*>(shell.topPopup()) != nullptr);
    REQUIRE(shell.textKey(gui::TextKey::Return));
    REQUIRE(shell.topPopup() == nullptr);
    CHECK(track.midi.cc3[0].mode == model::MidiControlMode::Cc7);
    CHECK(track.midi.cc3[0].number == 3);

    REQUIRE(bus.undo());
    REQUIRE(shell.open("track.menu"));
    frame();
    REQUIRE(shell.strip().model().tab == "CC3");
    host.control({Turn, Knob1, 1}, now++);
    CHECK(track.midi.cc3[0].value == 228);
    host.control({Press, Shift}, now++);
    host.control({Turn, Knob1, 1}, now++);
    host.control({Release, Shift}, now++);
    CHECK(track.midi.cc3[0].value == 229);
}

TEST_CASE("Instrument Guide names follow their assigned address through undo and manual remaps", "[app][track][midi-guide]")
{
    const auto data = fs::path(APP_ARTIFACT_DIR) / "app" / "guide-labels";
    app::Document document({.dataDir = data, .resume = false, .autosave = false});
    (void) document.start(0);
    auto& bus = document.bus();
    const auto guides = document.projectsDir().parent_path() / "MIDI" / "Guides" / "Maker";
    fs::create_directories(guides);
    std::ofstream(guides / "Device.csv") << "parameter_name,nrpn_msb,nrpn_lsb\nGuide Envelope,8,6\n";
    app::SampleHost samples(base::threads::ThreadMap {}, data, [] { return fs::path {}; });
    app::AppContext context;
    context.document = &document;
    context.samples = &samples;
    context.synthPresetFile = fs::path(APP_SOURCE_DIR) / "resources/midi-guide/presets.tsv";
    app::GuiHost host {bus, nullptr, "", {}, context};
    auto& shell = host.shell();
    shell.values().set("track.type", shell.state().trackScope(), static_cast<float>(model::TrackType::Midi));
    REQUIRE(shell.command({gui::screens::kSynthPresetCommand}));
    samples.workers().drain();
    REQUIRE(shell.typeText("toraiz"));
    REQUIRE(shell.textKey(gui::TextKey::Return));

    const auto assignCutoff = [&] {
        REQUIRE(shell.command({"midi.guide", 2, 0}));
        samples.workers().drain();
        REQUIRE(shell.typeText("Access Virus B"));
        REQUIRE(shell.textKey(gui::TextKey::Return));
        REQUIRE(shell.textKey(gui::TextKey::Return)); // the first Virus B control is Filter 1 Cutoff
    };
    const auto scope = shell.state().trackScope();
    shell.values().set("midi.cc2.p1.cc", scope, 40); // the AS-1 already uses this address under a different name
    assignCutoff();

    const auto& track = bus.project().scenes[0].tracks[0];
    REQUIRE(track.usesAs1());
    REQUIRE(track.midi.cc2[0].cc == 40);
    const auto label = [&] {
        const auto* names = shell.viewAs<gui::screens::SynthCcNames>(gui::screens::kSynthCcNamesView);
        REQUIRE(names != nullptr);
        return (*names)[1][0];
    };
    CHECK(label() == "Filter 1 Cutoff");
    REQUIRE(bus.undo());
    CHECK(label() == "AMP Env Amount");
    REQUIRE(bus.redo());
    CHECK(label() == "Filter 1 Cutoff");

    shell.values().set("midi.cc2.p1.cc", scope, 39);
    CHECK(label() == "Volume");
    REQUIRE(bus.undo());
    CHECK(label() == "Filter 1 Cutoff");

    shell.values().set("midi.cc2.p1.active", scope, 1);
    shell.values().set("midi.cc2.p1", scope, 71);
    assignCutoff(); // selecting the same address keeps the active state and value
    CHECK(track.midi.cc2[0] == model::MidiCc {40, 71, true, {}});
    CHECK(label() == "Filter 1 Cutoff");

    shell.values().set("track.type", scope, static_cast<float>(model::TrackType::Sample));
    shell.values().set("track.type", scope, static_cast<float>(model::TrackType::Midi)); // back as it was
    REQUIRE(track.usesAs1());
    CHECK(label() == "Filter 1 Cutoff");
    REQUIRE(shell.command({"midi.guide", 2, 0}));
    REQUIRE(shell.typeText("Pioneer AS-1"));
    REQUIRE(shell.textKey(gui::TextKey::Return));
    REQUIRE(shell.textKey(gui::TextKey::Return));
    CHECK_FALSE(label().empty());
    CHECK(label() != "Filter 1 Cutoff");
    REQUIRE(bus.undo());
    CHECK(label() == "Filter 1 Cutoff");

    REQUIRE(shell.command({"midi.guide", 3, 0})); // opens on the track's preset, the TORAIZ AS-1
    REQUIRE(shell.textKey(gui::TextKey::Up));
    REQUIRE(shell.textKey(gui::TextKey::Return)); // Library / USB Guides
    samples.workers().drain();
    REQUIRE(shell.textKey(gui::TextKey::Return)); // Device.csv
    samples.workers().drain();
    REQUIRE(shell.textKey(gui::TextKey::Return)); // Guide Envelope
    CHECK(track.midi.cc3[0] == model::MidiControl {model::MidiControlMode::Nrpn, 1030, 0, false, {}});
    const auto* names = shell.viewAs<gui::screens::SynthCcNames>(gui::screens::kSynthCcNamesView);
    REQUIRE(names != nullptr);
    CHECK((*names)[2][0] == "Guide Envelope");
    REQUIRE(bus.undo());
    CHECK(track.midi.cc3[0] == model::MidiControl {});
}

TEST_CASE("EXTERNAL MIDI can cancel or finish a cold catalog load", "[app][track][midi-guide]")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "synth-catalog-load";
    fs::create_directories(dir);
    app::SampleHost samples(base::threads::ThreadMap {}, dir, [] { return fs::path {}; });
    app::AppContext context;
    context.samples = &samples;
    context.synthPresetFile = dir / "presets.tsv";
    std::ofstream(context.synthPresetFile) << "MIDI Guide presets 1\n"
                                            "@Manufacturer/Model-8\n"
                                            "0\t74\t42\tFilter\tCutoff\n";
    auto project = model::newProject();
    project->scenes[0].tracks[0].type = model::TrackType::As1;
    project->scenes[0].tracks[1].type = model::TrackType::Midi;
    edit::CommandBus bus {std::move(project)};
    app::GuiHost host {bus, nullptr, "", {}, context};
    auto& shell = host.shell();
    using gui::screens::kSynthPresetCommand;

    REQUIRE(shell.command({kSynthPresetCommand}));
    REQUIRE(dynamic_cast<gui::Progress*>(shell.topPopup()) != nullptr);
    REQUIRE(shell.textKey(gui::TextKey::Escape));
    REQUIRE(shell.topPopup() == nullptr);
    SECTION("canceling never reopens the picker")
    {
        samples.workers().drain();
        CHECK(shell.topPopup() == nullptr);
        REQUIRE(shell.command({kSynthPresetCommand}));
    }
    SECTION("the picker opens on worker completion")
    {
        REQUIRE(shell.command({kSynthPresetCommand}));
        REQUIRE(dynamic_cast<gui::Progress*>(shell.topPopup()) != nullptr);
        samples.workers().drain();
    }
    SECTION("switching tracks discards the pending picker")
    {
        REQUIRE(shell.command({kSynthPresetCommand}));
        shell.selectTrack(2);
        REQUIRE(shell.state().selectedTrack == 2);
        samples.workers().drain();
        CHECK(shell.topPopup() == nullptr);
        REQUIRE(shell.command({kSynthPresetCommand}));
    }
    auto* picker = dynamic_cast<gui::ListPopup*>(shell.topPopup());
    REQUIRE(picker != nullptr);
    REQUIRE(shell.typeText("model8 manu"));
    REQUIRE(picker->rowCount() == 1);
    REQUIRE(shell.textKey(gui::TextKey::Return));
    const auto track = static_cast<std::size_t>(shell.state().selectedTrack - 1);
    CHECK(bus.project().scenes[0].tracks[track].midi.synthPreset == "Manufacturer/Model-8");
}

TEST_CASE("EXTERNAL MIDI retains a stock AS-1 profile when switching track types", "[app][track][midi-guide]")
{
    auto project = model::newProject();
    project->scenes[0].tracks[0].type = model::TrackType::As1;
    project->scenes[0].tracks[0].midi.cc1[0] = {70, 80, true, {}};
    edit::CommandBus bus {std::move(project)};
    app::GuiHost host {bus, nullptr, ""};
    auto& shell = host.shell();
    const auto scope = shell.state().trackScope();
    const auto& track = bus.project().scenes[0].tracks[0];
    REQUIRE(track.usesAs1());
    CHECK(shell.values().get("track.type", scope) == static_cast<float>(model::TrackType::Midi));
    shell.values().set("track.type", scope, static_cast<float>(model::TrackType::Midi)); // already one
    CHECK_FALSE(bus.canUndo());
    CHECK(track.usesAs1());
    shell.values().set("track.type", scope, static_cast<float>(model::TrackType::Sample));
    REQUIRE(track.type == model::TrackType::Sample);
    shell.values().set("track.type", scope, static_cast<float>(model::TrackType::Midi));
    CHECK(track.usesAs1());
    CHECK(track.midi.cc1[0] == model::MidiCc {70, 80, true, {}});
}

TEST_CASE("EXTERNAL MIDI: a stock MIDI track shows as Generic MIDI and the screens leave it as it is", "[app][track][external-midi]")
{
    auto project = model::newProject();
    auto& stored = project->scenes[0].tracks[0];
    stored.type = model::TrackType::Midi;
    stored.midi.synthPreset = "Maker/Device"; // left by an older version: neither is played
    stored.synthInput = 2;
    edit::CommandBus bus {std::move(project)};
    const auto before = bus.project();
    app::GuiHost host {bus, nullptr, ""};
    auto& shell = host.shell();
    const auto scope = shell.state().trackScope();
    gui::DrawList draw;
    for (const auto* screen : {"home", "track.menu", "track.note", "track.cc1", "mixer"})
    {
        REQUIRE(shell.open(screen));
        draw.clear();
        shell.frame(draw, 1000);
    }
    const auto* preset = shell.viewAs<gui::screens::SynthPresetView>(gui::screens::kSynthPresetView);
    REQUIRE(preset != nullptr);
    CHECK(preset->name == "Generic MIDI");
    CHECK(shell.values().get("track.synthInput", scope) == 0.0f);
    shell.values().set("track.type", scope, static_cast<float>(model::TrackType::Midi));
    shell.values().set("track.synthInput", scope, 0.0f);
    CHECK_FALSE(bus.canUndo());
    CHECK(bus.project() == before);

    // AUDIO IN through the parameter source, alone and in a group of edits (a parameter page's reset or paste).
    const auto& track = bus.project().scenes[0].tracks[0];
    SECTION("alone") { shell.values().set("track.synthInput", scope, 1.0f); }
    SECTION("in a group")
    {
        const gui::ParamSource::ParamEdit edits[] = {{"track.synthInput", 1.0f}};
        shell.values().setParams(scope, edits);
    }
    CHECK(track.type == model::TrackType::As1);
    CHECK(shell.values().get("track.type", scope) == static_cast<float>(model::TrackType::Midi));
    CHECK(shell.values().get("track.synthInput", scope) == 1.0f);
    preset = shell.viewAs<gui::screens::SynthPresetView>(gui::screens::kSynthPresetView);
    REQUIRE(preset != nullptr);
    CHECK(preset->name == "Generic MIDI");
    REQUIRE(bus.undo());
    CHECK(bus.project() == before);
}

TEST_CASE("track area: SEQUENCE randomizes only targeted slice locks in the displayed bar", "[app][track][slice]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "randomize-slices";
    fs::create_directories(lib);
    const auto file = lib / "loop.wav";
    writeWav(file, 4410);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });

    Area a(&samples);
    auto& scene = a.edit().scenes[0];
    scene.tracks[0].slices.gridCount = 2;
    const model::StepCell full {model::Trig::Full, 92, -5, 3};
    auto& pattern = scene.patterns[0];
    pattern.length = 32;
    pattern.cells[0][0] = full; // whole sample
    pattern.cells[0][16] = full;
    pattern.cells[0][17] = full;
    pattern.cells[0][19] = {model::Trig::Half};
    pattern.cells[0][20] = full; // slice that does not exist
    pattern.cells[0][32] = full; // past pattern length
    pattern.cells[1][16] = full; // another track
    using enum model::LockSlot;
    pattern.setLock({16, 0, Slice, 0.0});
    pattern.setLock({16, 0, RetriggerSpeed, 4.0});
    pattern.setLock({17, 0, Slice, 1.0});
    pattern.setLock({18, 0, Slice, 0.0}); // dormant lock on a rest
    pattern.setLock({19, 0, Slice, 0.0});
    pattern.setLock({20, 0, Slice, 2.0});
    pattern.setLock({32, 0, Slice, 0.0});
    pattern.setLock({16, 1, Slice, 0.0});
    const auto before = pattern;

    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    gui::Shell shell({.screens = &screens, .bodies = &bodies, .values = &a.router.values(),
                      .commands = [&](const gui::UiCommand& c) { return a.router.command(c); },
                      .views = [&](std::string_view key) { return a.router.view(key); }});
    REQUIRE(shell.open("track.sequence"));
    double now = 1000;
    gui::DrawList draw;
    const auto hasRandomize = [&] {
        draw.clear();
        shell.frame(draw, ++now);
        return std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == "RANDOMIZE";
        });
    };
    const auto tap = [&](float x, float y) {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
        e.y = static_cast<std::int16_t>(y / gui::touch::kToCanvas);
        e.value = gui::touch::kDown;
        shell.dispatch(e, ++now);
        e.value = gui::touch::kUp;
        shell.dispatch(e, ++now);
    };

    CHECK_FALSE(hasRandomize());
    tap(660, 550); // BAR2
    REQUIRE(shell.state().bars.shown() == 1);
    CHECK_FALSE(hasRandomize()); // the sample is still unavailable
    samples.tracks().loadFile(base::SceneIndex {0}, base::TrackIndex {0}, file, base::kEngineRate);
    samples.workers().drain();
    samples.frame();
    REQUIRE(samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0}) != nullptr);
    CHECK(shell.dirty(now + 1000)); // the button appears even with the transport stopped
    CHECK(hasRandomize());
    shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Shift}, ++now);
    CHECK(hasRandomize()); // draw the disabled upper bank
    tap(480, 550); // BAR5 is outside this pattern
    CHECK(shell.state().bars.shown() == 1);
    shell.dispatch({hal::ControlEvent::Kind::Release, hal::Control::Shift}, ++now);
    CHECK(hasRandomize());
    tap(243, 230);  // target only the rest
    tap(1180, 550);
    CHECK(pattern == before);
    CHECK(a.bus.history().undoDepth() == 0);
    tap(243, 230);
    tap(98, 230);   // target the first step of BAR2
    tap(1180, 550); // RANDOMIZE SLICES
    auto expected = before;
    expected.setLock({16, 0, Slice, 1.0});
    CHECK(pattern == expected);
    CHECK(a.bus.history().undoDepth() == 1);
    REQUIRE(a.bus.undo());
    CHECK(pattern == before);

    tap(98, 230); // clear the target and reroll the bar
    tap(1180, 550);
    expected.setLock({17, 0, Slice, 0.0});
    CHECK(pattern == expected);
    REQUIRE(a.bus.undo());
    CHECK(pattern == before);
    tap(480, 550); // BAR1 has only a whole-sample trigger
    CHECK(shell.state().bars.shown() == 0);
    CHECK_FALSE(hasRandomize());
}

TEST_CASE("track area: SELECT FX, bypass, FX mode and the effect knob keys", "[app][track]")
{
    Area a;
    const auto* sel = a.view<gui::popups::FxSelectView>("fx.select");
    REQUIRE(sel != nullptr);
    REQUIRE(sel->insert.size() > 1);
    CHECK(sel->insert[0].label == "NONE");
    CHECK(sel->current[0] == 0);
    for (const auto list : {sel->insert, sel->send, sel->master})
    {
        REQUIRE_FALSE(list.empty());
        CHECK(list.back().label == "PLUGIN");
        CHECK(list.back().picker);
        const auto pitch = std::ranges::find(list, "VINTAGE PITCH", &gui::popups::FxChoice::label);
        REQUIRE(pitch != list.end());
        CHECK(std::ranges::count(list, true, &gui::popups::FxChoice::picker) == 1);
        CHECK(std::ranges::count(list, "DELAY", &gui::popups::FxChoice::label) == 1);
        CHECK(std::ranges::find(list, "TRACK DELAY", &gui::popups::FxChoice::label) == list.end());
        // SELECT FX's groups: STOCK is the same eleven effects in the same order in every slot; the others are NEW.
        INFO((list.data() == sel->insert.data() ? "insert" : "bus"));
        CHECK(list.front().stock < 0);
        CHECK(list.back().stock < 0);
        std::vector<std::pair<int, std::string_view>> stock;
        for (const auto& c : list)
            if (c.stock >= 0)
                stock.emplace_back(c.stock, c.label);
        std::ranges::sort(stock);
        std::vector<std::string_view> labels;
        for (const auto& [place, label] : stock)
            labels.push_back(label);
        CHECK(labels == std::vector<std::string_view>{"CHORUS", "FLANGER", "2 BAND EQ", "MULTI MODE FILTER", "DELAY",
                                                      "REVERB", "LO-FI", "DISTORTION", "COMPRESSOR", "PHASER",
                                                      "DUCKER"});
        for (const auto* label : {"VINTAGE PITCH", "PLATE REVERB", "TAPE ECHO", "PING PONG DELAY", "STEREO IMAGER"})
        {
            const auto it = std::ranges::find(list, label, &gui::popups::FxChoice::label);
            REQUIRE(it != list.end());
            CHECK(it->stock < 0);
        }
    }
    for (const auto bus : {base::FxSlot::Send, base::FxSlot::Master})
    {
        const int address = static_cast<int>(bus);
        const auto list = bus == base::FxSlot::Send ? sel->send : sel->master;
        const auto it = std::ranges::find(list, "DELAY", &gui::popups::FxChoice::label);
        REQUIRE(it != list.end());
        CHECK(a.cmd("fx.select", address, 0, static_cast<int>(it - list.begin())));
        CHECK(domain::fxSlotOf(a.bus.project(), address, 0, 0).type == model::EffectType::SendDelay);
    }
    // Pick the insert list's delay (FX1 of track 1, scene 1).
    int delay = -1;
    for (std::size_t i = 0; i < sel->insert.size(); ++i)
        if (sel->insert[i].icon == "delay")
            delay = static_cast<int>(i);
    REQUIRE(delay > 0);
    CHECK(a.cmd("fx.select", 0, 0, delay));
    const auto& slot = a.bus.project().scenes[0].tracks[0].insertFx[0];
    CHECK(slot.type == model::EffectType::InsertDelay);
    CHECK(a.view<gui::popups::FxSelectView>("fx.select")->current[0] == delay);

    const auto* fxv = a.view<gui::screens::FxSlotsView>("fx.slots");
    REQUIRE(fxv != nullptr);
    const auto& s0 = fxv->slots[0];
    CHECK(s0.effect == "delay");
    REQUIRE(s0.columns[0] == "fx1.delay.time");
    auto& values = a.router.values();
    REQUIRE(values.spec("fx1.delay.time") != nullptr);
    const float before = values.get("fx1.delay.time", 0);
    CHECK(before == Catch::Approx(slot.params[0]));
    values.set("fx1.delay.time", 0, 0.25f);
    CHECK(slot.params[0] == Catch::Approx(0.25));
    char text[32];
    CHECK(values.spec("fx1.delay.time")->formatValue(0.25f, text, sizeof text) > 0);
    // Each knob reads its own value: knob 2 never shows on knob 4, nor knob 1 on knob 3 (k & 5 aliased them).
    for (int n = 0; n < 4; ++n)
        if (! s0.columns[static_cast<std::size_t>(n)].empty())
            values.set(s0.columns[static_cast<std::size_t>(n)], 0, 0.1f * static_cast<float>(n + 1));
    for (int n = 0; n < 4; ++n)
        if (! s0.columns[static_cast<std::size_t>(n)].empty())
        {
            INFO("knob " << n + 1);
            CHECK(values.get(s0.columns[static_cast<std::size_t>(n)], 0) == Catch::Approx(0.1f * (n + 1)));
            CHECK(slot.params[static_cast<std::size_t>(n)] == Catch::Approx(0.1f * (n + 1)));
        }
    values.set("fx1.delay.time", 0, 0.25f);
    // A lock on step 3 of the current pattern (FX1 knob 1 = Fx1P1).
    values.setLock("fx1.delay.time", 0, 3, 0.5f);
    float lock = 0;
    CHECK(values.lockOf("fx1.delay.time", 0, 3, lock));
    CHECK(lock == Catch::Approx(0.5f));
    CHECK(a.bus.project().scenes[0].patterns[0].lock(2, 0, model::LockSlot::Fx1P1) != nullptr);

    CHECK(a.cmd("fx.toggleBypass", 0, 0, 0));
    CHECK(slot.bypass);
    CHECK(a.cmd("fx.setMode", 0, 2));
    CHECK(a.bus.project().scenes[0].routing.fxMode == model::FxMode::Master);
    REQUIRE(a.bus.undo()); // mode
    REQUIRE(a.bus.undo()); // bypass
    CHECK_FALSE(slot.bypass);

    // NONE, then the delay again: its last values come back (FX-006/007).
    CHECK(a.cmd("fx.select", 0, 0, 0));
    CHECK(slot.type == model::EffectType::Off);
    CHECK(a.cmd("fx.select", 0, 0, delay));
    CHECK(slot.params[0] == Catch::Approx(0.25));
}

TEST_CASE("track area: Ducker SOURCE selects a trigger track by touch or selector", "[app][track][ducker]")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, ""};
    auto& shell = host.shell();
    constexpr int scene = 1, track = 4; // scene 2, track 5
    shell.state().scene = scene + 1;
    shell.selectTrack(track + 1);
    gui::DrawList draw;
    double now = 1000;
    const auto tap = [&](int x, int y) {
        host.touch({hal::TouchEvent::Kind::Down, x, y}, ++now);
        host.touch({hal::TouchEvent::Kind::Up, x, y}, ++now);
    };
    using enum hal::ControlEvent::Kind;
    using hal::Control::Back, hal::Control::Selector, hal::Control::SelectorPush;
    using enum base::FxSlot;
    struct Page { base::FxSlot slot; std::string_view screen; };
    constexpr Page pages[] = {{Fx1, "track.fx1"}, {Fx2, "track.fx2"}, {Fx3, "track.fx3"},
                              {Send, "mixer.busFx"}, {Master, "mixer.busFx"}};
    for (const auto& [slot, screen] : pages)
    {
        const int index = static_cast<int>(slot);
        CAPTURE(index);
        REQUIRE(domain::selectFxType(bus, index, scene, track, model::EffectType::Ducker));
        const auto& effect = domain::fxSlotOf(bus.project(), index, scene, track);
        const int initial = effect.type1;
        shell.home();
        if (slot == Master || slot == Send)
            shell.state().rackSlot = slot; // the mixer's DEVICE CHAIN shows rackSlot's device
        REQUIRE(shell.open(screen));
        draw.clear();
        shell.frame(draw, ++now);

        if (slot == Fx3)
        {
            host.control({Turn, Selector, 4}, ++now); // SELECT FX, BYPASS, SYNC, SOURCE
            host.control({Press, SelectorPush}, ++now);
        }
        else if (slot == Master || slot == Send)
        {
            const auto [x, y] = rackOption(draw, "SOURCE");
            tap(x, y);
        }
        else
            tap(205, 175); // SOURCE option on the 800 x 480 panel
        auto* list = dynamic_cast<gui::ListPopup*>(shell.topPopup());
        REQUIRE(list != nullptr);
        CHECK(list->rowCount() == base::kTracks);
        CHECK(list->focusedItem() == initial);
        if (slot == Fx1)
        {
            const auto b = list->bounds();
            const auto panel = [](float v) { return static_cast<int>(v / gui::touch::kToCanvas); };
            const int rowY = panel(b.bottom() - gui::layout::rowH / 2);
            tap(panel(b.right() - 8), rowY); // page down via the scrollbar
            tap(panel(b.right() - 8), rowY);
            REQUIRE(list->firstVisibleRow() == base::kTracks - gui::layout::listVisibleRows);
            tap(panel(b.x + b.w / 2), rowY - panel(gui::layout::rowH)); // focus track 15
            tap(panel(b.x + b.w / 2), rowY); // focus track 16
            CHECK(list->focusedItem() == base::kTracks - 1);
            CHECK(effect.type1 == initial);
            tap(panel(b.x + b.w / 2), rowY); // choose track 16 by touch
        }
        else
        {
            host.control({Turn, Selector, base::kTracks - 1}, ++now);
            CHECK(list->focusedItem() == base::kTracks - 1);
            CHECK(effect.type1 == initial);
            host.control({Press, SelectorPush}, ++now);
        }
        REQUIRE(shell.popupDepth() == 0);
        CHECK(effect.type1 == base::kTracks - 1);
        if (slot == Master || slot == Send)
        {
            draw.clear();
            shell.frame(draw, ++now);
            const auto [x, y] = rackOption(draw, "SOURCE");
            tap(x, y);
        }
        else
            tap(205, 175);
        list = dynamic_cast<gui::ListPopup*>(shell.topPopup());
        REQUIRE(list != nullptr);
        CHECK(list->focusedItem() == base::kTracks - 1);
        host.control({Turn, Selector, -1}, ++now);
        host.control({Press, Back}, ++now);
        CHECK(effect.type1 == base::kTracks - 1);
        REQUIRE(bus.undo());
        CHECK(effect.type1 == initial);
    }
}

TEST_CASE("track area: Ducker ATTACK starts at 1 ms and steps by magnitude", "[app][track][ducker][knobs]")
{
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, ""};
    auto& shell = host.shell();
    constexpr int scene = 0, track = 0;
    REQUIRE(domain::selectFxType(bus, 0, scene, track, model::EffectType::Ducker));
    REQUIRE(shell.open("track.fx1"));
    gui::DrawList draw;
    shell.frame(draw, 1000);
    const auto scope = shell.state().trackScope();
    auto& values = shell.values(); // non-const: the test sets values to stage the tiers
    const auto* attack = values.spec("fx1.ducker.attack");
    const auto* release = values.spec("fx1.ducker.release");
    REQUIRE(attack != nullptr);
    REQUIRE(release != nullptr);
    REQUIRE(attack->coarseFor != nullptr);
    REQUIRE(release->coarseFor != nullptr);
    const float a0 = values.get("fx1.ducker.attack", scope);
    CHECK(a0 == Catch::Approx(0.001f));
    char text[32];
    REQUIRE(attack->formatValue(a0, text, sizeof text) > 0);
    CHECK(std::string_view(text) == "1.0 ms");
    CHECK(attack->step(a0, -1, false) == Catch::Approx(0.0005f)); // 0.5 ms
    CHECK(attack->step(a0, 1, false) == Catch::Approx(0.0015f));
    CHECK(attack->step(a0, 1, true) == Catch::Approx(0.0011f));   // SHIFT: one 0.1 ms grid step
    values.set("fx1.ducker.attack", scope, 0.03f);                    // 30 ms
    CHECK(attack->step(values.get("fx1.ducker.attack", scope), 1, false) == Catch::Approx(0.031f));   // 1 ms
    values.set("fx1.ducker.attack", scope, 0.5f);                     // 500 ms
    CHECK(attack->step(values.get("fx1.ducker.attack", scope), 1, false) == Catch::Approx(0.51f));    // 10 ms
    const float r0 = values.get("fx1.ducker.release", scope); // the 300 ms default
    CHECK(release->step(r0, 1, false) == Catch::Approx(r0 + 10.0f / 8000.0f)); // 10 ms a detent
}

TEST_CASE("track area: every effect option list opens and selects by touch and rotary", "[app][track][fx-lists]")
{
    using enum base::FxSlot;
    const auto slot = GENERATE(Fx1, Fx2, Fx3, Send, Master);
    const int index = static_cast<int>(slot);
    CAPTURE(index);
    edit::CommandBus bus;
    app::GuiHost host {bus, nullptr, ""};
    auto& shell = host.shell();
    shell.state().scene = 2;
    shell.selectTrack(5);
    const auto scope = shell.state().trackScope();
    const bool insert = base::insertFxUnit(slot) >= 0;
    const auto* menu = shell.viewAs<gui::popups::FxSelectView>("fx.select");
    REQUIRE(menu != nullptr);
    const auto choices = insert ? menu->insert : slot == Send ? menu->send : menu->master;
    gui::DrawList draw;
    double now = 1000;
    const auto tap = [&](int x, int y) {
        host.touch({hal::TouchEvent::Kind::Down, x, y}, ++now);
        host.touch({hal::TouchEvent::Kind::Up, x, y}, ++now);
    };
    if (! insert)
        shell.state().rackSlot = slot; // the mixer's DEVICE CHAIN shows rackSlot's device
    REQUIRE(shell.open(slot == Fx1 ? "track.fx1" : slot == Fx2 ? "track.fx2" :
                       slot == Fx3 ? "track.fx3" : "mixer.busFx"));
    shell.frame(draw, ++now);

    int eqBands = 0;
    for (int choice = 0; choice < static_cast<int>(choices.size()); ++choice)
    {
        REQUIRE(shell.command({"fx.select", index, scope, choice}));
        const auto* slots = shell.viewAs<gui::screens::FxSlotsView>("fx.slots");
        REQUIRE(slots != nullptr);
        const auto effect = gui::screens::fxSlotOf(slots, slot);
        for (const auto& option : effect.options)
        {
            if (option.control != gui::screens::FxOptionView::Control::Selector)
                continue;
            CAPTURE(option.key);
            const auto* spec = shell.values().spec(option.key);
            REQUIRE(spec != nullptr);
            const int initial = static_cast<int>(shell.values().get(option.key, scope));
            if (insert)
                tap(75 + 130 * option.cell, 175); // centre of each option on the 800 x 480 screen
            else
            {
                draw.clear();
                shell.frame(draw, now += 250);
                // Each EQ band has its own compact type selector beside the Q slider.
                const auto caption = effect.effect == "eq2" ? (option.key.ends_with(".type1") ? "B1" : "B2")
                                                            : spec->label;
                const auto [x, y] = rackOption(draw, caption);
                REQUIRE(x >= 0);
                tap(x, y);
            }
            auto* list = dynamic_cast<gui::ListPopup*>(shell.topPopup());
            REQUIRE(list != nullptr);
            if (effect.effect == "eq2")
            {
                ++eqBands;
                draw.clear();
                shell.frame(draw, now += 250);
                for (auto label : {"HPF", "LPF", "PEAK", "HI-SHELF", "LO-SHELF"})
                {
                    CAPTURE(label);
                    CHECK(std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
                        return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == label;
                    }));
                }
            }
            CHECK(list->rowCount() == static_cast<int>(spec->maxValue - spec->minValue) + 1);
            CHECK(list->focusedItem() == initial - static_cast<int>(spec->minValue));
            const int row = list->focusedItem() == list->firstVisibleRow() ? 1 : 0;
            const int selected = static_cast<int>(spec->minValue) + list->firstVisibleRow() + row;
            const float y = list->bounds().y + gui::layout::popupTitleH + (row + 0.5f) * gui::layout::rowH;
            tap(400, static_cast<int>(y / gui::touch::kToCanvas)); // focus
            CHECK(shell.values().get(option.key, scope) == initial);
            tap(400, static_cast<int>(y / gui::touch::kToCanvas)); // choose
            REQUIRE(shell.popupDepth() == 0);
            CHECK(shell.values().get(option.key, scope) == selected);

            using enum hal::ControlEvent::Kind;
            using enum hal::Control;
            if (insert)
            {
                host.control({Turn, Selector, -16}, ++now); // back to SELECT FX
                host.control({Turn, Selector, static_cast<std::int16_t>(2 + option.cell)}, ++now);
            }
            // In the DEVICE CHAIN the selector stays on the option the touch chose.
            host.control({Press, SelectorPush}, ++now);
            list = dynamic_cast<gui::ListPopup*>(shell.topPopup());
            REQUIRE(list != nullptr);
            CHECK(list->focusedItem() == selected - static_cast<int>(spec->minValue));
            host.control({Turn, Selector, static_cast<std::int16_t>(initial - selected)}, ++now);
            host.control({Press, SelectorPush}, ++now);
            REQUIRE(shell.popupDepth() == 0);
            CHECK(shell.values().get(option.key, scope) == initial);
        }
    }
    CHECK(eqBands == 2);
}

TEST_CASE("track area: Reverse Reverb is selectable on all slot kinds", "[app][track][reversereverb]")
{
    Area a;
    const auto* select = a.view<gui::popups::FxSelectView>("fx.select");
    REQUIRE(select != nullptr);
    const auto isReverse = [](const auto& choice) { return choice.label == "REVERSE REVERB"; };
    const auto item = std::find_if(select->insert.begin(), select->insert.end(), isReverse);
    REQUIRE(item != select->insert.end());
    CHECK(item->icon == "reversereverb");
    const auto send = std::find_if(select->send.begin(), select->send.end(), isReverse);
    REQUIRE(send != select->send.end());
    CHECK(std::any_of(select->master.begin(), select->master.end(), isReverse));

    for (int insert = 0; insert < base::kInsertsPerTrack; ++insert)
    {
        const auto address = static_cast<int>(base::insertFxSlot(insert));
        REQUIRE(a.cmd("fx.select", address, 0, static_cast<int>(item - select->insert.begin())));
        const auto& slot = a.bus.project().scenes[0].tracks[0].insertFx[static_cast<std::size_t>(insert)];
        CHECK(slot.type == model::EffectType::ReverseReverb);
        CHECK(slot.params[0] == 0.375);
        const auto* slots = a.view<gui::screens::FxSlotsView>("fx.slots");
        REQUIRE(slots != nullptr);
        const auto& view = slots->slots[static_cast<std::size_t>(address)];
        CHECK(view.visual == "reverseCurve");
        CHECK(view.columns[0] == "fx" + std::to_string(insert + 1) + ".reversereverb.time");
    }

    REQUIRE(a.cmd("fx.select", static_cast<int>(base::FxSlot::Send), 0,
                  static_cast<int>(send - select->send.begin())));
    const auto& sendFx = a.bus.project().scenes[0].sendFx;
    CHECK(sendFx.type == model::EffectType::ReverseReverb);
    CHECK(sendFx.params[base::kKnobs - 1] == 1.0);
}

TEST_CASE("track area: SELECT FX lists the SP-16 APP effects after the core effects", "[app][track]")
{
    Area a;
    const auto* sel = a.view<gui::popups::FxSelectView>("fx.select");
    REQUIRE(sel != nullptr);
    auto at = [](std::span<const gui::popups::FxChoice> list, std::string_view icon)
    {
        for (std::size_t i = 0; i < list.size(); ++i)
            if (list[i].icon == icon)
                return static_cast<int>(i);
        return -1;
    };
    // DriftOS's order, each with its own icon and no EXT badge; also listed on the expanded SEND and MASTER pickers
    constexpr std::string_view ids[] = {"channeleq", "transient", "tapeecho", "limiter",    "ringmod",
                                        "tremolo",   "autopan",   "autowah",  "parameq",    "platereverb"};
    constexpr std::string_view names[] = {"CHANNEL EQ", "TRANSIENT", "TAPE ECHO", "LIMITER",  "RING MOD",
                                          "TREMOLO",    "AUTO PAN",  "AUTO WAH",  "PARAM EQ", "PLATE REVERB"};
    const int reverb = at(sel->insert, "reverb");
    REQUIRE(reverb > 0);
    for (std::size_t k = 0; k < std::size(ids); ++k)
    {
        INFO(ids[k]);
        const int i = at(sel->insert, ids[k]);
        REQUIRE(i == reverb + 1 + static_cast<int>(k));
        CHECK(sel->insert[static_cast<std::size_t>(i)].label == names[k]);
        CHECK_FALSE(sel->insert[static_cast<std::size_t>(i)].picker);
        CHECK(at(sel->send, ids[k]) > at(sel->send, "phaser"));
        CHECK(at(sel->master, ids[k]) > at(sel->master, "phaser"));
    }
    // TAPE ECHO in FX2 of track 1: SYNC on, its TIME knob on the DIV form at the original's 1/8D
    const int te = at(sel->insert, "tapeecho");
    CHECK(a.cmd("fx.select", 1, 0, te));
    const auto& slot = a.bus.project().scenes[0].tracks[0].insertFx[1];
    CHECK(slot.type == model::EffectType::TapeEcho);
    CHECK(slot.sync);
    const auto& s1 = a.view<gui::screens::FxSlotsView>("fx.slots")->slots[1];
    CHECK(s1.effect == "tapeecho");
    REQUIRE(s1.columns[0] == "fx2.tapeecho.time.div");
    auto& values = a.router.values();
    REQUIRE(values.spec("fx2.tapeecho.time.div") != nullptr);
    char text[32];
    values.spec("fx2.tapeecho.time.div")->formatValue(values.get("fx2.tapeecho.time.div", 0), text, sizeof text);
    CHECK(std::string(text) == "1/8D");
}

TEST_CASE("track area: the delays' MODE is DIGITAL or TAPE, an option of the delay that holds the slot", "[app][track]")
{
    Area a;
    REQUIRE(domain::selectFxType(a.bus, 0, 0, 0, model::EffectType::InsertDelay));
    REQUIRE(domain::selectFxType(a.bus, 2, 0, 0, model::EffectType::SendDelay));
    REQUIRE(domain::selectFxType(a.bus, 3, 0, 0, model::EffectType::SendDelay));
    const auto* fxv = a.view<gui::screens::FxSlotsView>("fx.slots");
    REQUIRE(fxv != nullptr);
    auto& values = a.router.values();
    const auto& sc = a.bus.project().scenes[0];
    const model::EffectSlot* slots[] = {&sc.tracks[0].insertFx[0], &sc.sendFx, &sc.masterFx};
    constexpr std::string_view keys[] = {"fx1.delay.type1", "send.delayBus.type1", "master.delayBus.type1"};
    constexpr std::size_t views[] = {0, 2, 3}; // FX1, SEND, MASTER
    for (std::size_t i = 0; i < std::size(keys); ++i)
    {
        INFO(keys[i]);
        // the slot offers MODE in option cell 1, beside SYNC, as two segments
        const auto& o = fxv->slots[views[i]].options[1];
        CHECK(o.key == keys[i]);
        CHECK(o.cell == 1);
        CHECK(o.control == gui::screens::FxOptionView::Control::Segmented);
        const auto* spec = values.spec(keys[i]);
        REQUIRE(spec != nullptr);
        CHECK(spec->label == "MODE");
        char text[16];
        spec->formatValue(0.0f, text, sizeof text);
        CHECK(std::string(text) == "DIGITAL");
        spec->formatValue(1.0f, text, sizeof text);
        CHECK(std::string(text) == "TAPE");
        CHECK(values.get(keys[i], 0) == 0.0f); // a new delay is DIGITAL
        values.set(keys[i], 0, 1.0f);
        CHECK(slots[i]->type1 == 1);
        CHECK(values.get(keys[i], 0) == 1.0f);
    }
    REQUIRE(a.bus.undo()); // the MASTER's MODE
    CHECK(sc.masterFx.type1 == 0);
    CHECK(sc.sendFx.type1 == 1);
    // REVERB in the delay's place starts from its own type1; an edit meant for the delay (a late knob turn, a MIDI
    // learn) leaves it alone, and the delay comes back in TAPE (FX-007)
    REQUIRE(domain::selectFxType(a.bus, 0, 0, 0, model::EffectType::Reverb));
    CHECK(sc.tracks[0].insertFx[0].type1 == 0);
    values.set("fx1.delay.type1", 0, 1.0f);
    CHECK(sc.tracks[0].insertFx[0].type1 == 0);
    REQUIRE(domain::selectFxType(a.bus, 0, 0, 0, model::EffectType::InsertDelay));
    CHECK(sc.tracks[0].insertFx[0].type1 == 1);
}

TEST_CASE("track area: the delays' KILL INPUT is a momentary Bool option in cell 2 (model type2)", "[app][track]")
{
    Area a;
    REQUIRE(domain::selectFxType(a.bus, 0, 0, 0, model::EffectType::InsertDelay));
    REQUIRE(domain::selectFxType(a.bus, 2, 0, 0, model::EffectType::SendDelay));
    REQUIRE(domain::selectFxType(a.bus, 3, 0, 0, model::EffectType::SendDelay));
    const auto* fxv = a.view<gui::screens::FxSlotsView>("fx.slots");
    REQUIRE(fxv != nullptr);
    auto& values = a.router.values();
    const auto& sc = a.bus.project().scenes[0];
    const model::EffectSlot* slots[] = {&sc.tracks[0].insertFx[0], &sc.sendFx, &sc.masterFx};
    constexpr std::string_view keys[] = {"fx1.delay.type2", "send.delayBus.type2", "master.delayBus.type2"};
    constexpr std::size_t views[] = {0, 2, 3}; // FX1, SEND, MASTER
    for (std::size_t i = 0; i < std::size(keys); ++i)
    {
        INFO(keys[i]);
        const auto& o = fxv->slots[views[i]].options[2];
        CHECK(o.key == keys[i]);
        CHECK(o.cell == 2);
        CHECK(o.control == gui::screens::FxOptionView::Control::Toggle);
        CHECK(o.momentary);
        const auto* spec = values.spec(keys[i]);
        REQUIRE(spec != nullptr);
        CHECK(spec->label == "KILL INPUT");
        CHECK(spec->kind == gui::ColumnSpec::Kind::Bool);
        CHECK(values.get(keys[i], 0) == 0.0f); // a new delay takes input
        values.set(keys[i], 0, 1.0f);
        CHECK(slots[i]->type2 == 1);
    }
}

TEST_CASE("track area: stock loops with identical audio keep their own tempo through save and reopen",
          "[app][source-bpm][stock-project]")
{
    namespace sp = services::interop::sp16;
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "stock-loop-copy";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    for (int i = 0; i < 2; ++i)
    {
        writeWav(lib / "Samples" / (i == 0 ? "a.wav" : "b.wav"), 88200);
        sp::Node dat;
        dat.type = "SampleAdjunctData";
        dat.props = {{"bar", sp::Var::ofDouble(i == 0 ? 1.0 : 0.5)}, {"bpm", sp::Var::ofDouble(i == 0 ? 120 : 60)}};
        REQUIRE(base::os::writeFileSynced((lib / "Samples" / (i == 0 ? "A.WAV.DAT" : "b.wav.dat")).string(),
                                          sp::encodeTree(dat)));
    }
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    REQUIRE(a.cmd("browse.open", 0));
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    const auto rowOf = [&](std::string_view name) {
        const auto* view = a.view<gui::screens::BrowseView>("browse");
        for (std::size_t i = 0; i < view->rows.size(); ++i)
            if (view->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    for (int i = 0; i < 2; ++i)
    {
        REQUIRE(a.cmd("browse.load", i, rowOf(i == 0 ? "a.wav" : "b.wav"), 0));
        samples.workers().drain();
        samples.frame();
    }
    const auto& tracks = a.bus.project().scenes[0].tracks;
    REQUIRE(tracks[0].playback.sample != tracks[1].playback.sample);
    CHECK(tracks[0].playback.stretch == model::StretchMode::MasterTempo);
    CHECK(tracks[1].playback.stretch == model::StretchMode::MasterTempo);
    const auto bundle = lib / "Loops.sixteen";
    REQUIRE(services::store::saveBundle(a.bus.project(), bundle));
    const auto reopened = services::store::openBundle(bundle);
    REQUIRE(reopened);
    app::SampleHost fresh(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    fresh.tracks().syncAll(*reopened->project, 44100.0);
    fresh.workers().drain();
    fresh.frame();
    CHECK(fresh.sourceBpm(base::SceneIndex {0}, base::TrackIndex {0}) == 120.0f);
    CHECK(fresh.sourceBpm(base::SceneIndex {0}, base::TrackIndex {1}) == 60.0f);

    // SAVE leaves the pad alone, numbers the next proposal, and keeps the corrected source tempo.
    app::Document::Config config;
    config.dataDir = lib / "data";
    config.autosave = false;
    app::Document doc(config);
    REQUIRE(doc.open(bundle));
    a.ctx.document = &doc;
    const auto first = tracks[0].playback.sample;
    const auto* name = a.view<std::string>("sampling.saveName");
    REQUIRE(name != nullptr);
    CHECK(*name == "RE000000");
    REQUIRE(a.cmd("sampling.bars", 0, 1000));
    REQUIRE(a.cmd("sampling.select", 0, 0, 44100));
    REQUIRE(a.cmd("sampling.saveSelection.RE000000", 0, 0, 0));
    samples.edits().drain();
    CHECK(tracks[0].playback.sample == first);
    const auto saved = lib / "Samples" / "Saved" / "Loops" / "RE000000.wav";
    REQUIRE(fs::is_regular_file(saved));
    const auto bytes = base::os::readFile(saved.string() + ".dat", sp::kMaxWavDatBytes);
    REQUIRE(bytes);
    const auto tag = sp::parseWavDat(bytes.value());
    REQUIRE(tag);
    CHECK(tag->bpm == 120.0);
    CHECK(tag->bar == 0.5);
    CHECK(*a.view<std::string>("sampling.saveName") == "RE000001");
}

TEST_CASE("track area: BROWSE cancels, retries and drops scans from another project", "[file-workflows][browse]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "browse-async";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeWav(lib / "Samples" / "kick.wav", 4410);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    app::GuiHost ui(a.bus, nullptr, "");
    auto& shell = ui.shell();
    a.ctx.host = &shell;
    const auto browser = [&] { return a.view<gui::screens::BrowseView>("browse"); };
    REQUIRE(a.cmd("browse.open", 0));
    REQUIRE(browser()->rows.size() == 1);
    REQUIRE(a.cmd("browse.toggle", 0));
    REQUIRE(shell.topPopup());
    CHECK(browser()->rows.size() == 1);
    REQUIRE(shell.textKey(gui::TextKey::Escape));
    CHECK_FALSE(shell.topPopup());
    REQUIRE(a.cmd("browse.search.kick"));
    REQUIRE(shell.topPopup());
    samples.workers().drain();
    REQUIRE_FALSE(shell.topPopup());
    REQUIRE(browser()->rows.size() == 1);
    CHECK(browser()->rows[0].name == "kick.wav");
    REQUIRE(a.cmd("browse.search.missing"));
    a.bus.replaceProject(model::newProject());
    samples.workers().drain();
    CHECK_FALSE(shell.topPopup());
    CHECK(browser()->rows[0].name == "kick.wav");
    a.router.values().set("browse.filterType", 0, 0);
    samples.workers().drain();
    REQUIRE(browser()->rows.size() == 1);
    REQUIRE(a.cmd("browse.toggle", 0));
    samples.workers().drain();
    CHECK(browser()->rows.size() > 1);
    CHECK_FALSE(shell.topPopup());
    fs::remove_all(lib);
}

TEST_CASE("track area: BROWSE lists the library, loads a file onto a track and unloads it", "[app][track]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-browse";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples" / "Drums");
    writeWav(lib / "Samples" / "Drums" / "kick.wav", 4410);
    writeWav(lib / "Samples" / "Drums" / "snare.wav", 2205);
    fs::last_write_time(lib / "Samples/Drums/snare.wav",
                        fs::last_write_time(lib / "Samples/Drums/kick.wav") + std::chrono::hours(1));
    std::ofstream(lib / "Samples/Drums/kick.wav.dat") << "sidecar";
    std::ofstream(lib / "Samples/Drums/.hidden.wav") << "hidden";
    std::ofstream(lib / "Samples/Drums/notes.txt") << "notes";
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);

    REQUIRE(a.cmd("browse.open", 0));
    const auto* v = a.view<gui::screens::BrowseView>("browse");
    REQUIRE(v != nullptr);
    REQUIRE(v->rows.size() == 1); // the library location
    CHECK(v->assignedEmpty);
    REQUIRE(v->folderCount);
    CHECK(v->folderCount(0).empty());
    samples.workers().drain();
    CHECK(v->folderCount(0) == "3"); // Samples, Recordings and RenderedAudio
    auto rowOf = [&](std::string_view name) {
        const auto* b = a.view<gui::screens::BrowseView>("browse");
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    REQUIRE(rowOf("Samples") > 0);
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    REQUIRE(v->folderCount(rowOf("Drums")).empty());
    samples.workers().drain();
    REQUIRE(v->folderCount(rowOf("Drums")) == "2"); // exclude dotfiles, sidecars and non-audio files
    REQUIRE(a.cmd("browse.toggle", rowOf("Drums"), 0));
    const int kick = rowOf("kick.wav");
    REQUIRE(kick > 0);
    v = a.view<gui::screens::BrowseView>("browse");
    CHECK(v->info[static_cast<std::size_t>(kick)].loadable);
    CHECK(v->info[static_cast<std::size_t>(kick)].seconds == Catch::Approx(0.1f).margin(1e-3));

    REQUIRE(a.cmd("browse.focus", kick));
    for (const int order : {1, 2, 3, 4, 0})
    {
        a.router.values().set("browse.sort", 0, static_cast<float>(order));
        REQUIRE(rowOf("kick.wav") > rowOf("Drums"));
        CHECK((rowOf("kick.wav") < rowOf("snare.wav")) == (order == 0 || order == 3));
        CHECK(a.view<gui::screens::BrowseView>("browse")->focusRow == rowOf("kick.wav"));
    }
    REQUIRE(rowOf("kick.wav") == kick);
    REQUIRE(a.cmd("browse.resume", 5));
    CHECK(a.view<gui::screens::BrowseView>("browse")->focusRow == kick);
    REQUIRE(a.cmd("browse.search.snare"));
    a.router.values().set("browse.filterType", 0, 0.0f);
    REQUIRE(rowOf("kick.wav") == kick);
    CHECK(a.view<gui::screens::BrowseView>("browse")->focusRow == kick);

    // A second tap can supersede the first decode before the worker is pumped.
    a.ctx.nameSample = [](auto) { return true; };
    a.ctx.trashSample = [](auto, auto) { return true; };
    REQUIRE(a.cmd("browse.load", 2, rowOf("snare.wav"), 0));
    REQUIRE(a.cmd("browse.load", 2, kick, 0));
    CHECK_FALSE(a.view<gui::screens::BrowseView>("browse")->canRename);
    samples.workers().drain();
    samples.frame();
    v = a.view<gui::screens::BrowseView>("browse");
    CHECK(v->canRename);
    CHECK(v->canTrash);
    CHECK(v->loadingRow == -1);
    const auto& tr = a.bus.project().scenes[0].tracks[2];
    REQUIRE_FALSE(tr.playback.sample.empty());
    CHECK(tr.playback.length == 4410);
    REQUIRE(a.bus.project().sample(tr.playback.sample) != nullptr);
    CHECK(a.bus.project().sample(tr.playback.sample)->path == "$Lib/Samples/Drums/kick.wav");

    // FOLDER → TRACKS from the snare row: both files of Drums onto tracks 5 and 6.
    REQUIRE(a.cmd("browse.load", 4, rowOf("snare.wav"), 2));
    samples.workers().drain();
    samples.frame();
    CHECK_FALSE(a.bus.project().scenes[0].tracks[4].playback.sample.empty());
    CHECK_FALSE(a.bus.project().scenes[0].tracks[5].playback.sample.empty());

    // Re-opening on track 3 opens the tree down to its file and asks the screen to focus it (LIB-018).
    const auto serial = a.view<gui::screens::BrowseView>("browse")->focusSerial;
    REQUIRE(a.cmd("browse.open", 2));
    v = a.view<gui::screens::BrowseView>("browse");
    CHECK(v->focusSerial == serial + 1);
    REQUIRE(v->focusRow >= 0);
    CHECK(v->rows[static_cast<std::size_t>(v->focusRow)].name == "kick.wav");

    REQUIRE(a.cmd("browse.unload", 2));
    CHECK(a.bus.project().scenes[0].tracks[2].playback.sample.empty());
    REQUIRE(a.bus.undo());
    CHECK_FALSE(a.bus.project().scenes[0].tracks[2].playback.sample.empty());

    REQUIRE(a.cmd("browse.load", 2, rowOf("snare.wav"), 0));
    (void) a.bus.replaceProject(model::newProject());
    samples.workers().drain();
    samples.frame();
    CHECK(a.bus.project().scenes[0].tracks[2].playback.sample.empty());
    CHECK(a.view<gui::screens::BrowseView>("browse")->canRename);
}

TEST_CASE("track area: BROWSE opens at the track's sample, else the last folder, else the roots",
          "[app][track][browse-start]")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "track-browse-start";
    const auto lib = dir / "lib", usb = dir / "usb";
    fs::remove_all(dir);
    fs::create_directories(lib / "Samples" / "Drums" / "Kicks");
    fs::create_directories(lib / "Samples" / "Loops");
    fs::create_directories(usb / "Sounds" / "Pads");
    writeWav(lib / "Samples" / "Drums" / "Kicks" / "kick.wav", 441);
    writeWav(lib / "Samples" / "Loops" / "a.wav", 441);
    writeWav(lib / "Samples" / "Loops" / "b.wav", 441);
    writeWav(usb / "Sounds" / "Pads" / "pad.wav", 441);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    samples.library().addLocation({"$Ext:USB", usb, "USB", true, false});
    Area a(&samples);
    // Track 1: a file in a nested folder; 2: empty; 3: its folder is gone; 4: its file is gone; 5: an absolute path
    // on the stick (an imported stock sample used where it is); 6: a bundle file with no project open.
    const std::pair<int, std::string> refs[] = {{0, "$Lib/Samples/Drums/Kicks/kick.wav"},
                                                {2, "$Lib/Samples/Gone/kick.wav"},
                                                {3, "$Lib/Samples/Loops/missing.wav"},
                                                {4, (usb / "Sounds" / "Pads" / "pad.wav").string()},
                                                {5, "$Bundle/samples/kick.wav"}};
    for (const auto& [track, path] : refs)
    {
        const std::string id = "sha256:test" + std::to_string(track);
        a.edit().samples.push_back({id, path, "s"});
        a.edit().scenes[0].tracks[static_cast<std::size_t>(track)].playback.sample = id;
    }
    auto rowOf = [&](std::string_view name) {
        const auto* b = a.view<gui::screens::BrowseView>("browse");
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    auto focused = [&]() -> std::string {
        const auto* b = a.view<gui::screens::BrowseView>("browse");
        if (b->focusRow < 0 || b->focusRow >= static_cast<int>(b->rows.size()))
            return "-";
        return std::string(b->rows[static_cast<std::size_t>(b->focusRow)].name);
    };
    auto serial = [&] { return a.view<gui::screens::BrowseView>("browse")->focusSerial; };

    SECTION("an empty track on the first entry: the roots")
    {
        REQUIRE(a.cmd("browse.resume", 1));
        const auto* b = a.view<gui::screens::BrowseView>("browse");
        REQUIRE(b->rows.size() == 2); // the library and the stick, closed
        CHECK(b->rows[0].kind == gui::TreeRowModel::Kind::ClosedFolder);
        CHECK(b->rows[1].kind == gui::TreeRowModel::Kind::ClosedFolder);
    }
    SECTION("a missing file on the first entry: the roots, nothing half-opened")
    {
        REQUIRE(a.cmd("browse.resume", 3));
        CHECK(a.view<gui::screens::BrowseView>("browse")->rows.size() == 2);
    }
    SECTION("the track's file, else the last folder")
    {
        // The first entry on track 1 opens down to its file in a nested folder and focuses it.
        auto s = serial();
        REQUIRE(a.cmd("browse.resume", 0));
        CHECK(serial() == s + 1);
        CHECK(focused() == "kick.wav");
        const int kick = rowOf("kick.wav");
        CHECK(a.view<gui::screens::BrowseView>("browse")->rows[static_cast<std::size_t>(kick)].level == 4);
        CHECK(a.view<gui::screens::BrowseView>("browse")->rows[static_cast<std::size_t>(kick)].assigned);

        // The user browses to Loops and focuses b.wav, then leaves.
        REQUIRE(a.cmd("browse.toggle", rowOf("Loops"), 0));
        REQUIRE(a.cmd("browse.focus", rowOf("b.wav")));

        // An empty track: the last folder, as left.
        s = serial();
        REQUIRE(a.cmd("browse.resume", 1));
        CHECK(serial() == s + 1);
        CHECK(focused() == "b.wav");

        // Back to track 1: its file again, not the last folder.
        REQUIRE(a.cmd("browse.resume", 0));
        CHECK(focused() == "kick.wav");
        CHECK(rowOf("b.wav") < 0); // the tree was opened afresh down to the file

        REQUIRE(a.cmd("browse.toggle", rowOf("Loops"), 0));
        REQUIRE(a.cmd("browse.focus", rowOf("b.wav")));
        // A file whose folder is gone, a file that is gone, a bundle file with no bundle: the last folder.
        for (const int track : {2, 3, 5})
        {
            CAPTURE(track);
            s = serial();
            REQUIRE(a.cmd("browse.resume", track));
            CHECK(serial() == s + 1);
            CHECK(focused() == "b.wav");
            CHECK(rowOf("Gone") < 0);
        }
        // ASSIGNED SAMPLE (browse.open) on a missing file keeps the tree as it was.
        REQUIRE(a.cmd("browse.open", 3));
        CHECK(focused() == "b.wav");

        // An absolute path inside a browsable location: opened on the stick, the file focused.
        REQUIRE(a.cmd("browse.resume", 4));
        CHECK(focused() == "pad.wav");
        CHECK(rowOf("Pads") >= 0);

        // Copied into the project by a SAVE: still the folder it was loaded from, with the file marked.
        const auto before = a.bus.project().samples;
        auto saved = before;
        saved[0].path = "$Bundle/kick.wav";
        a.bus.adoptSamplePaths(before, saved);
        REQUIRE(a.bus.project().samples[0].path == "$Bundle/kick.wav");
        REQUIRE(a.cmd("browse.resume", 0));
        CHECK(focused() == "kick.wav");
        CHECK(a.view<gui::screens::BrowseView>("browse")->rows[static_cast<std::size_t>(rowOf("kick.wav"))].assigned);
        REQUIRE(a.cmd("browse.resume", 4));
        CHECK(focused() == "pad.wav");

        // The file deleted after it was assigned: the last folder (the stick's Pads), not a half-opened tree.
        fs::remove(lib / "Samples" / "Drums" / "Kicks" / "kick.wav");
        REQUIRE(a.cmd("browse.resume", 0));
        CHECK(focused() == "pad.wav");
    }
}

TEST_CASE("track area: MOTION lists the track's lanes and clears them", "[app][track]")
{
    Area a;
    auto& pat = a.edit().scenes[0].patterns[0];
    pat.setLock({1, 0, model::LockSlot::Volume, 50.0, {}});
    pat.setLock({4, 0, model::LockSlot::Volume, 60.0, {}});
    pat.setLock({4, 0, model::LockSlot::Pan, 10.0, {}});
    const int volume = static_cast<int>(model::LockSlot::Volume);
    const int pan = static_cast<int>(model::LockSlot::Pan);

    const auto* v = a.view<gui::screens::MotionView>("motion");
    REQUIRE(v != nullptr);
    CHECK(v->lanes == ((std::uint64_t {1} << volume) | (std::uint64_t {1} << pan)));
    CHECK(v->stepsMask == ((std::uint64_t {1} << 1) | (std::uint64_t {1} << 4)));
    bool hasVolume = false;
    for (const auto& s : v->slots)
        hasVolume = hasVolume || (s.slot == volume && ! s.key.empty());
    CHECK(hasVolume);

    // ADD PARAMETER: an empty lane until a point is written.
    const int start = static_cast<int>(model::LockSlot::Start);
    CHECK(a.cmd("motion.addLane", 0, start));
    CHECK((a.view<gui::screens::MotionView>("motion")->added >> start & 1u) == 1u);

    CHECK(a.cmd("motion.clearStep", 0, volume, 4));
    CHECK(a.bus.project().scenes[0].patterns[0].lock(4, 0, model::LockSlot::Volume) == nullptr);
    CHECK(a.cmd("motion.clear", 0, volume));
    CHECK((a.view<gui::screens::MotionView>("motion")->lanes >> volume & 1u) == 0u);
    CHECK(a.cmd("motion.confirmClearAll", 0, 1));
    CHECK(a.view<gui::screens::MotionView>("motion")->lanes == 0);
    CHECK(a.view<gui::screens::MotionView>("motion")->added == 0);
    REQUIRE(a.bus.undo());
    CHECK(a.bus.project().scenes[0].patterns[0].lock(4, 0, model::LockSlot::Pan) != nullptr);
}

TEST_CASE("track area: SET SLICE over the loaded sample, the samples view and SELECT CH", "[app][track]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-slices";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeWav(lib / "Samples" / "loop.wav", 16000);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    auto rowOf = [&](std::string_view name) {
        const auto* b = a.view<gui::screens::BrowseView>("browse");
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    REQUIRE(a.cmd("browse.open", 0));
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    REQUIRE(a.cmd("browse.load", 0, rowOf("loop.wav"), 0));
    samples.workers().drain();
    samples.frame();
    samples.workers().drain(); // the overview
    samples.frame();

    const auto* sv = a.view<gui::screens::SampleViews>("samples");
    REQUIRE(sv != nullptr);
    const auto& s0 = sv->tracks[0];
    REQUIRE_FALSE(s0.empty());
    CHECK(s0.frames == 16000 * base::kEngineRate / 44100);
    CHECK(s0.name == "loop");
    CHECK(sv->tracks[1].empty());

    const auto frames = s0.frames;
    const auto* v = a.view<gui::screens::SliceView>("slices");
    REQUIRE(v != nullptr);
    CHECK(v->gridCount == 16);
    REQUIRE(v->starts.size() == 16);
    CHECK_FALSE(v->customPoints);
    CHECK(v->canAdd);

    CHECK(a.cmd("slice.cut", 0, static_cast<int>(frames / 16 / 2))); // the middle of slice 1
    v = a.view<gui::screens::SliceView>("slices");
    REQUIRE(v->starts.size() == 17);
    CHECK(v->starts[1] == (frames / 16) / 2);
    CHECK(v->customPoints);
    CHECK(a.cmd("slice.move", 0, 1, static_cast<int>(v->starts[1] + 3)));
    CHECK(a.view<gui::screens::SliceView>("slices")->starts[1] == (frames / 16) / 2 + 3);
    CHECK(a.cmd("slice.move", 0, 2, static_cast<int>(frames / 16 + 100))); // a grid point
    CHECK((a.view<gui::screens::SliceView>("slices")->edited >> 2 & 1u) == 1u);
    CHECK(a.cmd("slice.delete", 0, 1));
    CHECK(a.view<gui::screens::SliceView>("slices")->starts.size() == 16);
    CHECK_FALSE(a.cmd("slice.delete", 0, 0)); // slice 1 has none before it
    CHECK(a.cmd("slice.delete", 0, 3)); // a grid point: its slice joins the one before
    CHECK(a.view<gui::screens::SliceView>("slices")->starts.size() == 15);
    REQUIRE(a.bus.undo());
    CHECK(a.cmd("slice.setCount", 0, 32));
    CHECK(a.view<gui::screens::SliceView>("slices")->starts.size() == 32);
    CHECK(a.cmd("slice.area", 0, 1));
    CHECK(a.view<gui::screens::SliceView>("slices")->area == 1);
    REQUIRE(a.bus.undo()); // the 32 slices: where the pads are is no undo step
    CHECK(a.view<gui::screens::SliceView>("slices")->gridCount == 16);

    const auto* ch = a.view<gui::popups::MidiChannelsView>("midi.outChannels");
    REQUIRE(ch != nullptr);
    CHECK(ch->out[3] == 4);
    CHECK(a.cmd("midi.outChannel", 3, 10));
    CHECK(a.bus.project().midi.output.channels[3] == 10);
    CHECK(a.view<gui::popups::MidiChannelsView>("midi.outChannels")->out[3] == 10);
    CHECK_FALSE(a.cmd("midi.outChannel", 3, 17));
    REQUIRE(a.bus.undo());
    CHECK(a.bus.project().midi.output.channels[3] == 4);
}

TEST_CASE("track area: LFO destinations follow the catalogue and the inserts' effects", "[app][track]")
{
    Area a;
    const auto* v = a.view<gui::screens::LfoTargetsView>("lfo.targets");
    REQUIRE(v != nullptr);
    REQUIRE(v->targets.size() > 3);
    CHECK(v->targets[0].id == -1);
    CHECK(v->none);
    auto indexOf = [&](int id) {
        const auto* t = a.view<gui::screens::LfoTargetsView>("lfo.targets");
        for (std::size_t i = 0; i < t->targets.size(); ++i)
            if (t->targets[i].id == id)
                return static_cast<int>(i);
        return -1;
    };
    const int pitch = static_cast<int>(params::ParamId::PlaybackPitch);
    const int fx1 = static_cast<int>(params::ParamId::Fx1P1);
    // PLAYBACK comes first, with targets in catalogue order.
    CHECK(indexOf(static_cast<int>(params::ParamId::PlaybackStart)) == 1);
    CHECK(indexOf(static_cast<int>(params::ParamId::PlaybackLength)) == 2);
    CHECK(indexOf(pitch) == 3);
    CHECK(indexOf(fx1) < 0);    // no effect in FX1
    CHECK(indexOf(static_cast<int>(params::ParamId::MidiVelocity)) < 0);

    // A delay in FX1: its knobs join the list, named by the effect.
    a.edit().scenes[0].tracks[0].insertFx[0].type = model::EffectType::InsertDelay;
    REQUIRE(indexOf(fx1) > indexOf(pitch));
    CHECK(a.view<gui::screens::LfoTargetsView>("lfo.targets")->targets[static_cast<std::size_t>(indexOf(fx1))].name
              .substr(0, 4) == "FX1 ");

    CHECK(a.cmd("lfo.setDestination", 0, fx1));
    CHECK(a.bus.project().scenes[0].tracks[0].lfo.destination == "fx1.p1");
    v = a.view<gui::screens::LfoTargetsView>("lfo.targets");
    CHECK_FALSE(v->none);
    CHECK(v->current == indexOf(fx1));
    CHECK_FALSE(v->stale);

    // The effect leaves its slot: the destination stays, stale (LFO-013).
    a.edit().scenes[0].tracks[0].insertFx[0].type = model::EffectType::Off;
    v = a.view<gui::screens::LfoTargetsView>("lfo.targets");
    CHECK(v->stale);
    CHECK(v->name == "FX1 P1");

    CHECK(a.cmd("lfo.setDestination", 0, -1));
    CHECK(a.bus.project().scenes[0].tracks[0].lfo.destination.empty());
    CHECK(a.bus.history().undoDepth() == 0); // round-trip back to empty cancels the dead undo step
    const int pan = static_cast<int>(params::ParamId::TrackPan);
    REQUIRE(a.cmd("lfo.setDestination", 0, pitch));
    REQUIRE(a.cmd("lfo.setDestination", 0, pan));
    CHECK(a.bus.history().undoDepth() == 1); // non-round-trip column-4 walk coalesces into one step
}

TEST_CASE("track area: each LFO destination keeps a separate selection and undo step", "[app][track][lfo2]")
{
    Area a;
    const int pitch = static_cast<int>(params::ParamId::PlaybackPitch);
    const int pan = static_cast<int>(params::ParamId::TrackPan);
    REQUIRE(a.cmd("lfo.setDestination", 0, pitch));
    REQUIRE(a.cmd("lfo.setDestination", 0, pan, 1));
    const auto& lfo = a.bus.project().scenes[0].tracks[0].lfo;
    CHECK(lfo.destination == "playback.pitch");
    REQUIRE_FALSE(lfo.destination2.empty());
    const auto* second = a.view<gui::screens::LfoTargetsView>("lfo.targets2");
    REQUIRE(second != nullptr);
    REQUIRE_FALSE(second->stale);
    CHECK(second->targets[static_cast<std::size_t>(second->current)].id == pan);
    REQUIRE(a.bus.undo());
    CHECK(lfo.destination == "playback.pitch");
    CHECK(lfo.destination2.empty());
}

TEST_CASE("track area: the second LFO only offers playable destinations", "[app][track][lfo2]")
{
    Area a;
    auto& track = a.edit().scenes[0].tracks[0];
    track.type = model::TrackType::Midi;
    const auto* second = a.view<gui::screens::LfoTargetsView>("lfo.targets2");
    REQUIRE(second != nullptr);
    REQUIRE(second->targets.size() == 3);
    CHECK(second->targets[1].name == "STEP PROB");
    CHECK(second->targets[2].name == "STEP MUTE");
    CHECK(second->targets.front().id == -1);
    CHECK_FALSE(a.cmd("lfo.setDestination", 0, static_cast<int>(params::ParamId::MidiVelocity), 1));
    CHECK(track.lfo.destination2.empty());
}

TEST_CASE("track area: START and LENGTH are available in both Sample LFO slots only", "[app][sample-region-lfo]")
{
    Area a;
    auto& track = a.edit().scenes[0].tracks[0];
    track.type = GENERATE(model::TrackType::Sample, model::TrackType::Thru, model::TrackType::Plugin,
                          model::TrackType::Midi, model::TrackType::As1);
    const bool sample = track.type == model::TrackType::Sample;
    const int start = static_cast<int>(params::ParamId::PlaybackStart);
    const int length = static_cast<int>(params::ParamId::PlaybackLength);
    for (auto view : {"lfo.targets", "lfo.targets2", "lfo.envelopeTargets", "lfo.aftertouchTargets"})
    {
        const auto* v = a.view<gui::screens::LfoTargetsView>(view);
        REQUIRE(v != nullptr);
        const std::string_view id = view;
        const bool expected = sample && (id == "lfo.targets" || id == "lfo.targets2");
        for (const auto targetId : {start, length})
            CHECK(std::count_if(v->targets.begin(), v->targets.end(),
                                [targetId](const auto& target) { return target.id == targetId; }) == (expected ? 1 : 0));
    }
    CHECK(a.cmd("lfo.setDestination", 0, start, 0) == sample);
    CHECK(a.cmd("lfo.setDestination", 0, length, 1) == sample);
    CHECK(track.lfo.destination == (sample ? "playback.start" : ""));
    CHECK(track.lfo.destination2 == (sample ? "playback.length" : ""));
    CHECK_FALSE(a.cmd("lfo.setDestination", 0, start, 2));
    CHECK_FALSE(a.cmd("lfo.setDestination", 0, length, 3));
}

TEST_CASE("track area: step modulation goes to either LFO slot only", "[app][step-lfo]")
{
    Area a;
    auto& track = a.edit().scenes[0].tracks[0];
    track.type = GENERATE(model::TrackType::Sample, model::TrackType::Thru, model::TrackType::Plugin,
                          model::TrackType::Midi, model::TrackType::As1);
    const int prob = static_cast<int>(params::ParamId::SeqProbability);
    const int mute = static_cast<int>(params::ParamId::TrackMute);
    for (auto view : {"lfo.targets", "lfo.targets2", "lfo.envelopeTargets", "lfo.aftertouchTargets"})
    {
        const auto* v = a.view<gui::screens::LfoTargetsView>(view);
        REQUIRE(v != nullptr);
        const bool expected = std::string_view(view) == "lfo.targets" || std::string_view(view) == "lfo.targets2";
        for (const auto id : {prob, mute})
            CHECK(std::count_if(v->targets.begin(), v->targets.end(),
                                [id](const auto& target) { return target.id == id; }) == (expected ? 1 : 0));
    }
    REQUIRE(a.cmd("lfo.setDestination", 0, prob, 0));
    REQUIRE(a.cmd("lfo.setDestination", 0, mute, 1));
    CHECK(track.lfo.destination == "seq.probability");
    CHECK(track.lfo.destination2 == "track.mute");
    CHECK_FALSE(track.mute);
    CHECK_FALSE(a.cmd("lfo.setDestination", 0, prob, 2));
    CHECK_FALSE(a.cmd("lfo.setDestination", 0, mute, 3));
    REQUIRE(a.bus.undo());
    CHECK(track.lfo.destination2.empty());
    CHECK(track.lfo.destination == "seq.probability");
}

TEST_CASE("track area: envelope and aftertouch route to the track's own audio controls", "[mod-routes]")
{
    Area a;
    auto& track = a.edit().scenes[0].tracks[0];
    track.type = model::TrackType::Plugin;
    track.insertFx[2].type = model::EffectType::Chorus;
    const int pitch = static_cast<int>(params::ParamId::PlaybackPitch);
    const int pan = static_cast<int>(params::ParamId::TrackPan);
    const int effect = static_cast<int>(params::ParamId::Fx3P1);
    CHECK_FALSE(a.cmd("lfo.setDestination", 0, pitch, 2));
    REQUIRE(a.cmd("lfo.setDestination", 0, effect, 2));
    REQUIRE(a.cmd("lfo.setDestination", 0, pan, 3));
    CHECK(track.lfo.envelopeDestination == "fx3.p1");
    CHECK(track.lfo.aftertouchDestination == "track.pan");
    REQUIRE(a.bus.undo());
    CHECK(track.lfo.aftertouchDestination.empty());
    CHECK(track.lfo.envelopeDestination == "fx3.p1");
}

TEST_CASE("track area: SAMPLING turns a finished take into the track's sample; DISCARD puts the old one back",
          "[app][track]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-sampling";
    fs::remove_all(lib);
    fs::create_directories(lib);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    CHECK(a.cmd("sampling.screen", 1));
    CHECK(a.cmd("sampling.set", gui::screens::kSmpLength, 1));
    const auto* v = a.view<gui::screens::SamplingView>("sampling");
    REQUIRE(v != nullptr);
    REQUIRE(v->hub != nullptr); // status is available for metering
    CHECK(v->hub->ring.capacity() == 0);
    CHECK(v->settings[gui::screens::kSmpLength] == 1.0f);

    REQUIRE(a.cmd("sampling.record", 1, 0));
    v = a.view<gui::screens::SamplingView>("sampling");
    REQUIRE(v->hub != nullptr);
    REQUIRE(v->hub->ring.capacity() > 0);
    // What the engine's SamplingStage would do (no engine here): fill the ring, publish a finished take on track 2.
    auto* hub = const_cast<base::capture::CaptureHub*>(v->hub); // test only: the stage's side
    std::vector<float> block(4096);
    for (int b = 0; b < 18; ++b)
    {
        for (std::size_t i = 0; i < block.size(); ++i)
            block[i] = 0.25f * static_cast<float>(std::sin(0.01 * static_cast<double>(b * 4096 + static_cast<int>(i))));
        hub->ring.write(block.data(), nullptr, 4096);
    }
    auto& st = hub->status;
    st.takeStart = 100;
    st.takeEnd = 72100; // one bar at 147 BPM and 44.1 kHz
    st.takeTrack = 1;
    st.takeScene = 0;
    st.takeChannels = 1;
    st.takeBars = 1;
    st.takeBpm = 147.0f;
    st.takeSeq = 1;
    st.state = static_cast<std::int32_t>(base::capture::RecState::Done);
    CHECK(a.view<gui::screens::SamplingView>("sampling")->finishingTrack == 1);
    a.router.frame(0);
    CHECK(a.view<gui::screens::SamplingView>("sampling")->finishingTrack == -1);
    const auto file = lib / "Recordings" / "REC S01 T02 001.wav";
    REQUIRE(fs::exists(file));
    const auto sidecar = file.string() + ".dat";
    const auto bytes = base::os::readFile(sidecar, 65536);
    REQUIRE(bytes);
    const auto tempo = services::interop::sp16::parseWavDat(bytes.value());
    REQUIRE(tempo);
    CHECK(tempo.value().bpm == Catch::Approx(147.0));
    CHECK(tempo.value().bar == Catch::Approx(1.0));
    CHECK(tempo.value().sampleNum == 72000);
    samples.workers().drain();
    samples.frame();
    const auto& tr = a.bus.project().scenes[0].tracks[1];
    REQUIRE_FALSE(tr.playback.sample.empty());
    CHECK(tr.playback.length == 72000);
    CHECK(samples.sourceBpm(base::SceneIndex {0}, base::TrackIndex {1}) == Catch::Approx(147.0f));
    CHECK((a.view<gui::screens::SamplingView>("sampling")->unsaved >> 1 & 1u) == 1u);
    a.router.frame(0); // the same take is built once
    CHECK_FALSE(fs::exists(lib / "Recordings" / "REC S01 T02 002.wav"));

    CHECK(a.cmd("sampling.discard", 1, 0));
    CHECK(a.bus.project().scenes[0].tracks[1].playback.sample.empty());
    CHECK_FALSE(fs::exists(file));
    CHECK_FALSE(fs::exists(sidecar));
    CHECK(a.view<gui::screens::SamplingView>("sampling")->unsaved == 0);
    CHECK_FALSE(a.cmd("sampling.discard", 1, 0));

    // A take whose selection went to another pad: DISCARD leaves the file that pad plays.
    st.state = static_cast<std::int32_t>(base::capture::RecState::Idle);
    a.router.frame(0);
    st.takeStart = 200;
    st.takeEnd = 8200;
    st.takeBars = 0; // REC LENGTH OFF has no known source tempo
    st.takeSeq = 2;
    st.state = static_cast<std::int32_t>(base::capture::RecState::Done);
    a.router.frame(0);
    samples.workers().drain();
    samples.frame();
    REQUIRE(fs::exists(file)); // the freed name again
    CHECK_FALSE(fs::exists(sidecar));
    REQUIRE(a.cmd("sampling.toPad", 1, 0, 6));
    REQUIRE(a.cmd("sampling.discard", 1, 0));
    CHECK(a.bus.project().scenes[0].tracks[1].playback.sample.empty());
    CHECK_FALSE(a.bus.project().scenes[0].tracks[6].playback.sample.empty());
    CHECK(fs::exists(file));

    // LIVE SAMPLING: a complete window (with its one-beat margins) becomes the live take of track 4.
    CHECK(a.cmd("live.screen", 1));
    REQUIRE(a.cmd("live.arm", 0, 3));
    auto& lane = st.lane(3);
    lane.liveStart = 2000;
    lane.liveLength = 4000;
    lane.liveMargin = 500;
    lane.liveTrack = 3;
    lane.liveScene = 0;
    st.ringChannels = 1;
    st.lastLiveSeq = 1;
    lane.liveSeq = 1;
    lane.liveState = static_cast<std::int32_t>(base::capture::LiveState::Done);
    st.writeFinished({1, 2000, 4000, 500, 3, 0, 1}); // the record the take is built from (mono)
    lane.liveArmAck = 1; // the engine had the arm (its echo): the take ran between two frames, never seen armed
    a.router.frame(0);
    samples.workers().drain();
    samples.frame();
    const auto& region = a.bus.project().scenes[0].tracks[3].playback;
    CHECK(region.start == 500);
    CHECK(region.loopStart == 500);
    CHECK(region.length == 4000); // one beat on each side of the WAV is for NUDGE only
    v = a.view<gui::screens::SamplingView>("sampling");
    CHECK(v->liveTrack == 3);
    CHECK(v->liveUnsaved);
    CHECK(a.cmd("live.save", 0));
    CHECK_FALSE(a.view<gui::screens::SamplingView>("sampling")->liveUnsaved);
    CHECK(a.cmd("live.unload", 0, 3));
    CHECK(a.bus.project().scenes[0].tracks[3].playback.sample.empty());
    CHECK(a.cmd("live.screen", 0));
}

TEST_CASE("track area: BROWSE's PREVIEW MONITOR and VOLUME are saved and applied again after a power-off",
          "[app][track][preview]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-preview-memory";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    const auto file = lib / "settings.cfg";
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    const auto runBlock = [](app::EngineHost& host) {
        std::vector<float> l(64), r(64);
        float* outs[2] = {l.data(), r.data()};
        engine::AudioIO io;
        io.out = outs;
        io.numOut = 2;
        io.frames = 64;
        host.engine().process(io);
    };
    const auto attach = [&samples](app::AppContext& ctx, edit::CommandBus& bus, app::SettingsValues& settings,
                                   app::EngineHost& engine) {
        ctx.bus = &bus;
        ctx.samples = &samples;
        ctx.settings = &settings;
        ctx.engine = &engine;
    };
    {
        app::SettingsValues settings(file);
        app::EngineHost engine {2, 2, 44100.0};
        edit::CommandBus bus;
        app::AppContext ctx;
        attach(ctx, bus, settings, engine);
        app::UiRouter router;
        app::registerTrackArea(router, ctx);
        auto& values = router.values();
        REQUIRE(values.spec("browse.previewMonitor") != nullptr);
        CHECK(values.get("browse.previewMonitor", 0) == 0.0f); // MASTER + HEADPHONES by default
        values.set("browse.previewMonitor", 0, 1.0f);
        values.set("browse.previewVolume", 0, 90.0f);
        char text[32];
        CHECK(std::string_view(text, static_cast<std::size_t>(
                                         values.spec("browse.previewMonitor")->formatValue(1.0f, text, 32))) ==
              "HEADPHONES");
        runBlock(engine);
        CHECK(engine.engine().previewPhonesOnly());
        REQUIRE(settings.save());
    }
    // Power on again: a fresh settings store from the same file, a fresh engine.
    app::SettingsValues settings(file);
    CHECK(settings.get("browse.previewMonitor", 0) == 1.0f);
    CHECK(settings.get("browse.previewVolume", 0) == 90.0f);
    app::EngineHost engine {2, 2, 44100.0};
    edit::CommandBus bus;
    app::AppContext ctx;
    attach(ctx, bus, settings, engine);
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    CHECK(router.values().get("browse.previewMonitor", 0) == 1.0f);
    CHECK(router.values().get("browse.previewVolume", 0) == 90.0f);
    CHECK_FALSE(engine.engine().previewPhonesOnly());
    runBlock(engine); // what the part posted at start reaches the engine
    CHECK(engine.engine().previewPhonesOnly());
    CHECK(engine.engine().preview().gain() == Catch::Approx(90.0f / 127.0f));
}

TEST_CASE("track area: the first preview uses the saved gain even when startup fills the bridge",
          "[app][preview-retry]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-preview-retry";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    app::SettingsValues settings(lib / "settings.cfg");
    settings.set("browse.previewVolume", 0, 5);
    settings.set("browse.previewMonitor", 0, 1);
    app::EngineHost engine {2, 2, 44100.0};
    edit::CommandBus bus;
    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.samples = &samples;
    ctx.settings = &settings;
    ctx.engine = &engine;
    int posted = 0;
    while (posted < 10000 && engine.bridge().transport(engine::TransportCmd::SetTempo, 120.0))
        ++posted;
    REQUIRE(posted < 10000);
    const auto dropped = engine.bridge().dropped();
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    SECTION("Restore the saved controls without a knob turn")
    {
        CHECK(router.values().get("browse.previewVolume", 0) == 5.0f);
    }
    SECTION("A turn before the queue drains supersedes the saved level")
    {
        router.values().set("browse.previewVolume", 0, 27.0f);
    }
    const auto volume = router.values().get("browse.previewVolume", 0);
    for (int i = 0; i < 32; ++i)
    {
        float l[64] {}, r[64] {};
        float* outs[] = {l, r};
        engine::AudioIO io;
        io.out = outs;
        io.numOut = 2;
        io.frames = 64;
        engine.engine().process(io);
        router.frame(16.0 * i);
    }
    CHECK(engine.bridge().dropped() == dropped);
    CHECK(engine.engine().preview().gain() == Catch::Approx(volume / 127.0f));
    CHECK(engine.engine().previewPhonesOnly());
}

TEST_CASE("track area: BROWSE preferences are a parameter layer; SEARCH lists the hits", "[app][track]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-search";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples" / "Drums");
    writeWav(lib / "Samples" / "Drums" / "kick 01.wav", 441);
    writeWav(lib / "Samples" / "Drums" / "snare.wav", 441);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    auto& values = a.router.values();
    REQUIRE(values.spec("browse.loadTo") != nullptr);
    CHECK(values.get("browse.previewVolume", 0) == 50.0f);
    values.set("browse.loadTo", 0, 1.0f);
    CHECK(values.get("browse.loadTo", 0) == 1.0f);
    char text[32];
    CHECK(std::string_view(text, static_cast<std::size_t>(values.spec("browse.loadTo")->formatValue(1.0f, text, 32))) ==
          "SLICES");

    const auto* browseBy = values.spec("browse.filterType");
    REQUIRE(browseBy != nullptr);
    CHECK(browseBy->label == "BROWSE BY");
    CHECK(std::string_view(text, static_cast<std::size_t>(browseBy->formatValue(0.0f, text, 32))) == "FOLDERS");
    CHECK(std::string_view(text, static_cast<std::size_t>(browseBy->formatValue(1.0f, text, 32))) == "SEARCH");
    REQUIRE(a.cmd("browse.search.kick"));
    const auto* v = a.view<gui::screens::BrowseView>("browse");
    REQUIRE(v->rows.size() == 1);
    CHECK(v->rows[0].name == "kick 01.wav");
    CHECK(v->title == "SEARCH: \"kick\"");
    CHECK(values.get("browse.filterType", 0) == 1.0f);
    fs::create_directories(lib / "Samples" / "Bass");
    writeWav(lib / "Samples" / "Bass" / "kick 02.wav", 882);
    REQUIRE(a.cmd("browse.search.kick"));
    REQUIRE(a.view<gui::screens::BrowseView>("browse")->rows.size() == 2);
    REQUIRE(a.cmd("browse.load", 0, 0, 2)); // FOLDER → TRACKS stays in the selected folder
    samples.workers().drain();
    samples.frame();
    CHECK(a.bus.project().scenes[0].tracks[0].playback.length == 441);
    CHECK(a.bus.project().scenes[0].tracks[1].playback.sample.empty());
    REQUIRE(a.cmd("browse.search.zzz"));
    v = a.view<gui::screens::BrowseView>("browse");
    REQUIRE(v->rows.size() == 1);
    CHECK(v->rows[0].kind == gui::TreeRowModel::Kind::Message);
    values.set("browse.filterType", 0, 0.0f); // FOLDERS restores the tree
    v = a.view<gui::screens::BrowseView>("browse");
    CHECK(v->title.empty());
    CHECK(v->rows.size() == 1); // the library location
}

TEST_CASE("track area: ZERO SNAP is one switch for every track, ON at start", "[app][track]")
{
    Area a;
    auto& values = a.router.values();
    REQUIRE(values.spec("wave.zeroSnap") != nullptr);
    CHECK(values.get("wave.zeroSnap", 0x12) == 1.0f);
    values.set("wave.zeroSnap", 0x12, 0.0f);
    CHECK(values.get("wave.zeroSnap", 0x03) == 0.0f);
}

TEST_CASE("track area: PLAYBACK's GRID SNAP is a per-track session value", "[app][track]")
{
    Area a;
    auto& values = a.router.values();
    REQUIRE(values.spec("playback.gridSnap") != nullptr);
    CHECK(values.get("playback.gridSnap", 0x12) == 0.0f);
    values.set("playback.gridSnap", 0x12, 1.0f); // scene 2, track 3
    CHECK(values.get("playback.gridSnap", 0x12) == 1.0f);
    CHECK(values.get("playback.gridSnap", 0x13) == 0.0f);
    CHECK(values.get("playback.gridSnap", 0x02) == 0.0f);
}

TEST_CASE("track area: SAMPLING's EDIT normalizes / fades the selection and saves it as a new sample",
          "[app][track]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-sampling-edit";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeWav(lib / "Samples" / "tone.wav", 8000);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    auto rowOf = [&](std::string_view name) {
        const auto* b = a.view<gui::screens::BrowseView>("browse");
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    REQUIRE(a.cmd("browse.open", 0));
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    REQUIRE(a.cmd("browse.load", 0, rowOf("tone.wav"), 0));
    samples.workers().drain();
    samples.frame();
    const auto frames = a.bus.project().scenes[0].tracks[0].playback.length;
    REQUIRE(frames > 4000);
    const auto selection = [&] { return a.view<gui::screens::SamplingView>("sampling")->selection; };
    CHECK(selection().start == 0); // all of it at first
    CHECK(selection().end == frames);
    CHECK_FALSE(a.cmd("sampling.select", 0, 3000, 3000));
    CHECK_FALSE(a.cmd("sampling.select", 0, 0, static_cast<int>(frames) + 1));
    const auto steps = a.bus.history().state();
    REQUIRE(a.cmd("sampling.select", 0, 1000, 3000));
    CHECK(a.bus.history().state() == steps); // the screen's own, no edit of the project
    const auto before = a.bus.project().scenes[0].tracks[0].playback.sample;
    const auto* original = samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0});
    REQUIRE(original);
    const float first = dsp::sampleAt(*original, 0, 1000), last = dsp::sampleAt(*original, 0, 2999);

    REQUIRE(a.cmd("sampling.normalize", 0, 0));
    samples.edits().drain();
    samples.workers().drain();
    samples.frame();
    CHECK(fs::exists(lib / "Recordings" / "tone.wav"));
    const auto& tr = a.bus.project().scenes[0].tracks[0];
    CHECK(tr.playback.sample != before);
    CHECK(tr.playback.start == 0); // what the pad plays stays PLAYBACK's, as on the stock unit
    CHECK(tr.playback.length == frames);
    CHECK(selection().start == 1000); // and the next edit acts on the same stretch
    CHECK(selection().end == 3000);
    const auto* buf = samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0});
    REQUIRE(buf != nullptr);
    float peak = 0;
    for (std::int64_t i = 1000; i < 3000; ++i)
        peak = std::max(peak, std::abs(dsp::sampleAt(*buf, 0, i)));
    CHECK(peak == Catch::Approx(0.988553f).margin(1e-3));
    CHECK(dsp::sampleAt(*buf, 0, 1000) == Catch::Approx(first).margin(0.0001));
    CHECK(dsp::sampleAt(*buf, 0, 2999) == Catch::Approx(last).margin(0.0001));
    CHECK(std::abs(dsp::sampleAt(*buf, 0, 3100)) < 0.3f); // outside the selection: untouched (tone peak 8000 / 32768)

    REQUIRE(a.cmd("sampling.fadeIn", 0, 0));
    samples.edits().drain();
    samples.workers().drain();
    samples.frame();
    buf = samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0});
    REQUIRE(buf != nullptr);
    CHECK(std::abs(dsp::sampleAt(*buf, 0, 1000)) < 1e-3f);

    REQUIRE(a.cmd("sampling.saveSelection.my take.WAV", 0, 0, 1)); // SAVE & REPLACE
    samples.edits().drain();
    samples.workers().drain();
    samples.frame();
    CHECK(fs::exists(lib / "Recordings" / "my take.wav"));
    CHECK(a.bus.project().scenes[0].tracks[0].playback.length == 2000);
    CHECK(a.bus.project().scenes[0].tracks[0].playback.start == 0);
    CHECK(selection().end == 2000); // another sound: all of it again
    CHECK_FALSE(a.cmd("sampling.saveSelection.", 0, 0, 0)); // no name
    CHECK_FALSE(a.cmd("sampling.normalize", 5, 0));         // no sample there
}


TEST_CASE("track area: SAVE SAMPLE keeps the chosen name across edits and numbers only the files",
          "[app][track][sampling][edit-name]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "sample-edit-name";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeWav(lib / "Samples" / "Break 2.wav", 8000);
    edit::CommandBus bus;
    auto& project = const_cast<model::Project&>(bus.project());
    project.samples.push_back({"source", "$Lib/Samples/Break 2.wav", "Break 2", {}});
    auto& pb = project.scenes[0].tracks[0].playback;
    pb.sample = "source";
    pb.length = 8000;
    app::SampleHost samples({}, lib, [] { return fs::path {}; });
    samples.tracks().sync(project, base::SceneIndex {0}, base::TrackIndex {0}, 44100);
    samples.workers().drain();
    app::AppContext ctx;
    ctx.samples = &samples;
    app::GuiHost host(bus, nullptr, "", {}, ctx);
    auto& shell = host.shell();
    shell.state().reduceMotion = true;
    const auto field = [&] {
        const auto* dialog = dynamic_cast<const gui::Dialog*>(shell.topPopup());
        REQUIRE(dialog);
        return std::string(dialog->field().text());
    };
    const auto accept = [&] {
        REQUIRE(shell.textKey(gui::TextKey::Return));
        samples.edits().drain();
        samples.workers().drain();
        samples.frame();
    };
    for (const auto* file : {"Break 2.wav", "Break 2 2.wav", "Break 2 3.wav"})
    {
        REQUIRE(host.router().command({"sampling.fadeIn", 0, 0}));
        CHECK(field() == "Break 2");
        accept();
        REQUIRE(project.sample(pb.sample));
        CHECK(project.sample(pb.sample)->path == std::string("$Lib/Recordings/") + file);
        CHECK(fs::is_regular_file(lib / "Recordings" / file));
    }
    REQUIRE(shell.open("sampling.saveSelection"));
    CHECK(field() == "RE000000");
    REQUIRE(shell.textKey(gui::TextKey::Escape));
    REQUIRE(host.router().command({"sampling.normalize", 0, 0}));
    CHECK(field() == "Break 2");
    REQUIRE(shell.typeText("Custom FADE IN"));
    accept();
    REQUIRE(host.router().command({"sampling.reverse", 0, 0}));
    CHECK(field() == "Custom FADE IN"); // never strip words that the user entered
    REQUIRE(shell.textKey(gui::TextKey::Escape));
    CHECK_FALSE(fs::exists(lib / "Recordings" / "Custom FADE IN 2.wav"));
}

TEST_CASE("track area: SAMPLING's EDIT keeps a sample's own format", "[app][track]")
{
    using platform::shared::WavSampleFormat;
    constexpr int frames = 4000, start = 500, length = 3000;
    const struct
    {
        WavSampleFormat file;
        dsp::SampleFormat format;
        double full;    // steps in full scale (float: none)
        float loudest;  // a float sample may go over 0 dBFS
        const char* name;
    } kinds[] = {{WavSampleFormat::Pcm16, dsp::SampleFormat::Int16, 32768.0, 0.5f, "sixteen"},
                 {WavSampleFormat::Pcm24, dsp::SampleFormat::Int24, 8388608.0, 0.5f, "twentyfour"},
                 {WavSampleFormat::Float32, dsp::SampleFormat::Float32, 0.0, 1.5f, "floating"}};
    for (const auto& kind : kinds)
        for (const std::string_view op : {"sampling.saveSelection.kept", "sampling.normalize", "sampling.fadeIn",
                                          "sampling.fadeOut"})
        {
            CAPTURE(kind.name, std::string(op));
            const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-sampling-format";
            fs::remove_all(lib);
            fs::create_directories(lib / "Samples");
            // Detail that 16 bits cannot hold on a slow wave, left and right apart (interleaved).
            std::vector<float> samples2;
            for (int i = 0; i < frames; ++i)
                for (int c = 0; c < 2; ++c)
                {
                    const double wave = 0.999 * std::sin(0.01 * i + c), detail = 1e-6 * (i % 97);
                    const double x = static_cast<double>(kind.loudest) * wave + detail;
                    samples2.push_back(static_cast<float>(kind.full > 0 ? std::round(x * kind.full) / kind.full : x));
                }
            platform::shared::WavWriter writer;
            REQUIRE(writer.open((lib / "Samples" / "tone.wav").string(), 44100, 2, kind.file));
            REQUIRE(writer.write(std::span<const float>(samples2)));
            REQUIRE(writer.close());

            app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
            Area a(&samples);
            const auto rowOf = [&](std::string_view name)
            {
                const auto* b = a.view<gui::screens::BrowseView>("browse");
                for (std::size_t i = 0; i < b->rows.size(); ++i)
                    if (b->rows[i].name == name)
                        return static_cast<int>(i);
                return -1;
            };
            REQUIRE(a.cmd("browse.open", 0));
            REQUIRE(a.cmd("browse.toggle", 0, 0));
            REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
            REQUIRE(a.cmd("browse.load", 1, rowOf("tone.wav"), 0));
            const auto current = [&]
            {
                samples.workers().drain();
                samples.frame();
                return samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {1});
            };
            const auto* loaded = current();
            REQUIRE(loaded != nullptr);
            REQUIRE(loaded->format == kind.format);
            REQUIRE(a.cmd("sampling.select", 1, start, start + length));
            const bool save = op == "sampling.saveSelection.kept";
            REQUIRE(a.cmd(std::string(op), 1, 0, save ? 1 : 0));
            samples.edits().drain();
            const auto* edited = current();
            REQUIRE(edited != nullptr);
            CHECK(edited->format == kind.format);
            REQUIRE(edited->frames == (save ? length : frames));

            float peak = 0;
            for (int i = start; i < start + length; ++i)
                for (int c = 0; c < 2; ++c)
                    peak = std::max(peak, std::abs(samples2[static_cast<std::size_t>(2 * i + c)]));
            const double step = kind.full > 0 ? 0.501 / kind.full + 1e-7 : 1e-6;
            double worst = 0;
            for (int i = 0; i < edited->frames; ++i)
                for (int c = 0; c < 2; ++c)
                {
                    const int from = save ? i + start : i, at = from - start;
                    double gain = 1.0;
                    if (! save && at >= 0 && at < length)
                    {
                        const double way = static_cast<double>(at) / (length - 1);
                        const double edge = std::min(1.0, std::min(at, length - 1 - at) / 88.0); // 2 ms
                        const double normal = 0.9885530946569389 / static_cast<double>(peak); // to -0.1 dBFS
                        gain = op == "sampling.fadeIn"    ? way
                               : op == "sampling.fadeOut" ? 1.0 - way
                                                          : 1.0 + (normal - 1.0) * edge;
                    }
                    const auto source = static_cast<double>(samples2[static_cast<std::size_t>(2 * from + c)]);
                    const double expected = source * gain;
                    worst = std::max(worst, std::abs(static_cast<double>(dsp::sampleAt(*edited, c, i)) - expected));
                }
            CHECK(worst <= (save ? 0.0 : step));
        }
}

TEST_CASE("track area: SHIFT pages turn immediately and preserve ordinary fine adjust", "[app][track][fx-shift]")
{
    Area a;
    REQUIRE(domain::selectFxType(a.bus, 0, 0, 0, model::EffectType::ParametricEqFour));
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    auto& values = a.router.values();
    gui::Shell shell({.screens = &screens, .bodies = &bodies, .values = &values,
                      .views = [&](std::string_view key) { return a.router.view(key); }});
    REQUIRE(shell.open("track.fx1"));
    gui::DrawList draw;
    shell.frame(draw, 1000);

    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    constexpr std::string_view main = "fx1.parameq.b1freq", shifted = "fx1.parameq.b3freq";
    REQUIRE(values.spec(main) != nullptr);
    REQUIRE(values.spec(shifted) != nullptr);
    REQUIRE_FALSE(values.spec(shifted)->lockable);
    const float startMain = values.get(main, 0);
    const float startShifted = values.get(shifted, 0);
    CHECK(startShifted == Catch::Approx(0.667f));
    shell.dispatch({Press, Shift}, 1001);
    shell.dispatch({Turn, Knob1, 1}, 1002); // no frame between SHIFT and the encoder
    CHECK(values.get(shifted, 0) == Catch::Approx(startShifted + values.spec(shifted)->coarseStep));
    CHECK(values.get(main, 0) == startMain);
    CHECK(shell.strip().model().tab == "FX1 · SHIFT");
    shell.dispatch({Release, Shift}, 1003);
    shell.dispatch({Turn, Knob1, 1}, 1004);
    CHECK(values.get(main, 0) == Catch::Approx(startMain + values.spec(main)->coarseStep));
    CHECK(shell.strip().model().tab == "FX1");

    const float edited = values.get(shifted, 0);
    float lock = 0;
    values.setLock(shifted, 0, 1, 1.0f);
    CHECK_FALSE(values.lockOf(shifted, 0, 1, lock));
    CHECK(a.bus.project().scenes[0].patterns[0].lock(0, 0, model::LockSlot::Fx2P1) == nullptr);
    REQUIRE(domain::selectFxType(a.bus, 0, 0, 0, model::EffectType::Off));
    CHECK_FALSE(domain::fxSlotOf(a.bus.project(), 0, 0, 0).shiftParams);
    REQUIRE(domain::selectFxType(a.bus, 0, 0, 0, model::EffectType::ParametricEqFour));
    CHECK(values.get(shifted, 0) == edited);

    REQUIRE(domain::selectFxType(a.bus, 0, 0, 0, model::EffectType::Distortion));
    draw.clear();
    shell.frame(draw, 2000);
    const auto* view = a.view<gui::screens::FxSlotsView>("fx.slots");
    const auto key = view->slots[0].columns[1];
    const auto* spec = values.spec(key);
    REQUIRE(spec != nullptr);
    REQUIRE(spec->fineStep < spec->coarseStep);
    const float before = values.get(key, 0);
    shell.dispatch({Press, Shift}, 2001);
    shell.dispatch({Turn, Knob2, 1}, 2002);
    CHECK(values.get(key, 0) == Catch::Approx(spec->step(before, 1, true)));
    CHECK(shell.strip().model().tab == "FX1");
}


TEST_CASE("track area: FX3 has its own panel, locks and LFO targets; bus effects expose SHIFT", "[app][track][fx3]")
{
    Area a;
    constexpr int fx3 = static_cast<int>(base::FxSlot::Fx3);
    constexpr int send = static_cast<int>(base::FxSlot::Send);
    constexpr int master = static_cast<int>(base::FxSlot::Master);
    REQUIRE(domain::selectFxType(a.bus, fx3, 0, 0, model::EffectType::ParametricEqFour));
    REQUIRE(domain::selectFxType(a.bus, send, 0, 0, model::EffectType::ChannelEq));
    REQUIRE(domain::selectFxType(a.bus, master, 0, 0, model::EffectType::InsertDelay));
    CHECK(a.bus.project().scenes[0].tracks[0].insertFx[2].type == model::EffectType::ParametricEqFour);
    CHECK(a.bus.project().scenes[0].tracks[0].insertFx[0].type == model::EffectType::Off);

    auto& values = a.router.values();
    constexpr std::string_view frequency = "fx3.parameq.b1freq";
    REQUIRE(values.spec(frequency) != nullptr);
    REQUIRE(values.spec(frequency)->lockable);
    values.setLock(frequency, 0, 1, 0.25f);
    const auto& pattern = a.bus.project().scenes[0].patterns[0];
    const auto* lock = pattern.lock(0, 0, model::LockSlot::Fx3P1);
    REQUIRE(lock != nullptr);
    CHECK(lock->value == 0.25);
    CHECK(pattern.lock(0, 0, model::LockSlot::Fx1P1) == nullptr);

    const auto* lfo = a.view<gui::screens::LfoTargetsView>("lfo.targets");
    REQUIRE(lfo != nullptr);
    const auto dest = static_cast<int>(params::ParamId::Fx3P1);
    CHECK(std::any_of(lfo->targets.begin(), lfo->targets.end(), [dest](const auto& t) { return t.id == dest; }));

    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    gui::Shell shell({.screens = &screens, .bodies = &bodies, .values = &values,
                      .views = [&](std::string_view key) { return a.router.view(key); }});
    REQUIRE(shell.open("track.fx3"));
    gui::DrawList draw;
    shell.frame(draw, 1000);
    CHECK(shell.strip().model().tab == "FX3");
    const auto* view = a.view<gui::screens::FxSlotsView>("fx.slots");
    REQUIRE(view != nullptr);
    CHECK(view->slots[send].columns[0] == "send.channeleq.locut");
    CHECK(view->slots[send].shiftColumns[0] == "send.channeleq.hicut");
    CHECK(values.get("send.channeleq.hicut", 0) == 1.0f);
    CHECK(view->slots[master].name == "DELAY");
    const auto* picker = a.view<gui::popups::FxSelectView>("fx.select");
    REQUIRE(picker != nullptr);
    const int selected = picker->current[master];
    REQUIRE(selected >= 0);
    REQUIRE(picker->master[static_cast<std::size_t>(selected)].label == "DELAY");
    const auto saved = a.bus.project().scenes[0].masterFx;
    CHECK(a.cmd("fx.select", master, 0, selected));
    CHECK(a.bus.project().scenes[0].masterFx == saved);
    CHECK(view->slots[master].effect == "delay");
    CHECK_FALSE(a.cmd("fx.select", base::kFxSlotCount, 0, 0));
}


TEST_CASE("track area: the MIXER card binds the track controls before opening MIXER", "[app][track][fx3]")
{
    edit::CommandBus bus;
    app::GuiHost guiHost {bus, nullptr, ""};
    auto& shell = guiHost.shell();
    shell.selectTrack(7);
    REQUIRE(shell.open("track.menu"));
    gui::DrawList draw;
    shell.frame(draw, 1000);

    const auto tap = [&](double now) {
        const auto x = static_cast<std::int16_t>(980.0f / gui::touch::kToCanvas);
        const auto y = static_cast<std::int16_t>(336.0f / gui::touch::kToCanvas);
        shell.dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kDown, 0, 0, x, y}, now);
        shell.dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kUp, 0, 0, x, y}, now + 1);
    };
    tap(1001);
    draw.clear();
    shell.frame(draw, 1004);
    CHECK(shell.strip().model().tab == "MIXER");
    REQUIRE(shell.strip().model().columns[0].spec != nullptr);
    CHECK(shell.strip().model().columns[0].spec->label == "VOLUME");
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob1, -1}, 1005);
    CHECK(bus.project().scenes[0].tracks[6].volume == 99);

    tap(1006);
    REQUIRE(shell.current().id == "mixer");
    draw.clear();
    shell.frame(draw, 1100);
    REQUIRE(shell.navigator().backTarget() != nullptr);
    CHECK(shell.navigator().backTarget()->id == "track.menu");
    shell.selectTrack(12);
    REQUIRE(shell.open("mixer.output"));
    shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Back}, 1150);
    REQUIRE(shell.current().id == "mixer");
    CHECK(shell.state().selectedTrack == 12);

    // Use the on-screen Back arrow for the return to the calling track.
    constexpr auto x = static_cast<std::int16_t>(70 / gui::touch::kToCanvas);
    constexpr auto y = static_cast<std::int16_t>(100 / gui::touch::kToCanvas);
    draw.clear();
    shell.frame(draw, 1300);
    shell.dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kDown, 0, 0, x, y}, 1301);
    shell.dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kUp, 0, 0, x, y}, 1302);
    CHECK(shell.current().id == "track.menu");
    CHECK(shell.state().selectedTrack == 7);
    draw.clear();
    shell.frame(draw, 1400);
    CHECK(shell.strip().model().tab == "MIXER");

    // HOME abandons a track's return path. A fresh top-level MIXER goes back to HOME.
    REQUIRE(shell.open("mixer"));
    shell.home();
    shell.selectTrack(4);
    REQUIRE(shell.open("mixer"));
    shell.back();
    CHECK(shell.current().id == "home");
    CHECK(shell.state().selectedTrack == 4);
}

TEST_CASE("track area: analog filter controller knobs are the three named LFO destinations", "[app][afs-control]")
{
    Area area;
    for (int unit = 0; unit < base::kInsertsPerTrack; ++unit)
    {
        const auto slot = base::insertFxSlot(unit);
        REQUIRE(domain::selectFxType(area.bus, static_cast<int>(slot), 0, 0, model::EffectType::AnalogFilterControl));
        const auto* lfo = area.view<gui::screens::LfoTargetsView>("lfo.targets");
        REQUIRE(lfo != nullptr);
        constexpr std::string_view knobs[] = {"HP CUTOFF", "DRIVE", "ACTIVE"};
        for (int k = 0; k < base::kKnobs; ++k)
        {
            const auto id = static_cast<int>(params::fxParamId(unit, k));
            const auto it = std::find_if(lfo->targets.begin(), lfo->targets.end(), [id](const auto& t) { return t.id == id; });
            if (k < 3)
            {
                REQUIRE(it != lfo->targets.end());
                CHECK(it->name == std::string(base::effectSlotTab(slot)) + " " + std::string(knobs[k]));
            }
            else
                CHECK(it == lfo->targets.end());
        }
    }
}

TEST_CASE("track area: the analog filter controller shows its knobs without compressor metering", "[app][afs-control]")
{
    edit::CommandBus bus;
    REQUIRE(domain::selectFxType(bus, 0, 0, 0, model::EffectType::AnalogFilterControl));
    REQUIRE(domain::selectFxType(bus, 1, 0, 0, model::EffectType::AnalogFilterControl));
    app::EngineHost host(2, 0, 44100.0);
    auto& engine = host.engine();
    const int type = fx::typeIndexOf(engine.fx().types(fx::SlotKind::Insert), "afsControl");
    REQUIRE(type >= 0);
    engine.setFxType(0, 0, type);
    engine.setFxType(0, 1, type);
    engine::AudioIO period {};
    period.frames = engine::kBlockFrames;
    engine.process(period);
    app::GuiHost guiHost {bus, &host, ""};
    auto& shell = guiHost.shell();
    const auto page = GENERATE(std::string_view("track.fx2"), std::string_view("track.rack"));
    shell.state().rackSlot = base::FxSlot::Fx2;
    REQUIRE(shell.open(page));
    gui::DrawList draw;
    shell.frame(draw, 1000);
    draw.clear();
    shell.frame(draw, 2000);
    const auto drew = [&](std::string_view label) {
        return std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == label;
        });
    };
    REQUIRE(drew("ANALOG FILTER CTRL"));
    CHECK(drew("HP CUTOFF"));
    CHECK(drew("DRIVE"));
    CHECK(drew("ACTIVE"));
    CHECK(drew("CONTROLLED BY TRACK 1 · FX1"));
    CHECK(drew("PASS THROUGH") == (page == "track.rack"));
    CHECK_FALSE(drew("TRANSFER"));
    CHECK_FALSE(drew("GR"));

    engine.setFxBypass(0, 0, true);
    engine.process(period);
    draw.clear();
    shell.frame(draw, 3000);
    CHECK(drew("NO ANALOG LOOP"));
    CHECK_FALSE(drew("CONTROLLED BY TRACK 1 · FX1"));
}

TEST_CASE("track area: BROWSE dispatches Trash for the selected file and refreshes the list", "[app][track]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-browse-trash";
    fs::create_directories(lib / "Samples");
    const auto file = lib / "Samples" / "trash-fixture.wav";
    writeWav(file, 3000);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    std::function<void()> complete;
    a.ctx.trashSample = [&](const fs::path& selected, std::function<void()> done) {
        CHECK(selected == file);
        complete = std::move(done);
        return true;
    };
    REQUIRE(a.cmd("browse.search.trash-fixture"));
    const auto* view = a.view<gui::screens::BrowseView>("browse");
    REQUIRE(view != nullptr);
    REQUIRE(view->canTrash);
    REQUIRE(view->rows.size() == 1);
    REQUIRE(view->rows.front().kind == gui::TreeRowModel::Kind::File);
    CHECK_FALSE(a.cmd("browse.trash", -1));
    REQUIRE(a.cmd("browse.trash", 0));
    REQUIRE(complete);
    REQUIRE(fs::remove(file));
    complete();
    view = a.view<gui::screens::BrowseView>("browse");
    REQUIRE(view->rows.size() == 1);
    CHECK(view->rows.front().kind == gui::TreeRowModel::Kind::Message);
}

TEST_CASE("MIXER binds MIDI track and SHIFT controller assignments on the first turn", "[app][midi-mix]")
{
    auto project = model::newProject();
    project->scenes[0].tracks[0].type = GENERATE(model::TrackType::Midi, model::TrackType::As1);
    edit::CommandBus bus {std::move(project)};
    app::GuiHost guiHost {bus, nullptr, ""};
    auto& shell = guiHost.shell();
    REQUIRE(shell.open("mixer"));
    gui::DrawList draw;
    shell.frame(draw, 1000);
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    const auto& tr = bus.project().scenes[0].tracks[0];
    CHECK(tr.midi.mixValue[0] == -1);
    shell.dispatch({Turn, Knob1, 1}, 1001);
    CHECK(tr.midi.mixValue[0] == 101);
    CHECK(tr.volume == 100);
    shell.dispatch({Press, Shift}, 1002);
    shell.dispatch({Turn, Knob2, 1}, 1003);
    CHECK(tr.midi.mixCc[1] == 11);
    CHECK(tr.midi.mixValue[1] == -1);
    shell.dispatch({Release, Shift}, 1004);
    shell.values().set("midi.mixCc.volume", 0, -1);
    draw.clear();
    shell.frame(draw, 1004);
    CHECK(shell.strip().model().columns[0].valueText == "OFF");
    CHECK(shell.strip().model().columns[1].subReadout == "CC 11");
    shell.selectTrack(2);
    shell.dispatch({Turn, Knob1, -1}, 1005);
    CHECK(bus.project().scenes[0].tracks[1].volume == 99);
    CHECK(tr.midi.mixValue[0] == 101);
}

TEST_CASE("MIDI meter holds a sounding note, warns while stopped and decays after release", "[midi-mix]")
{
    gui::EngineFeeds feeds;
    gui::MeterSnapshot input;
    input.midi[0] = {1, 120, 2};
    input.playing = true;
    auto poll = [&](double ms) { feeds.supply(input, {}); feeds.poll(ms, nullptr); return feeds.midi(1); };
    CHECK(poll(0).velocity == 120);
    CHECK_FALSE(poll(100).hanging); // the next poll comes after a long UI pause
    input.playing = false;
    CHECK_FALSE(poll(5050).hanging);
    CHECK(poll(9100).hanging);
    input.midi[0].notes = 0;
    CHECK(poll(9150).notes == 0);
    CHECK(poll(9300).velocity == 60);
    CHECK(poll(9450).velocity == 0);
    ++input.midi[0].attacks; // a gate entirely between two UI polls
    CHECK(poll(9500).velocity == 120);
}

TEST_CASE("track area: SLICE's knob 3 START moves slice 1's start; GRID SLICE keeps it", "[app][track][slice1]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-slice-start";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeWav(lib / "Samples" / "loop.wav", 16000);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    REQUIRE(a.cmd("browse.open", 0));
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    const auto* b = a.view<gui::screens::BrowseView>("browse");
    int row = -1;
    for (std::size_t i = 0; i < b->rows.size(); ++i)
        if (b->rows[i].name == "Samples")
            row = static_cast<int>(i);
    REQUIRE(a.cmd("browse.toggle", row, 0));
    b = a.view<gui::screens::BrowseView>("browse");
    row = -1;
    for (std::size_t i = 0; i < b->rows.size(); ++i)
        if (b->rows[i].name == "loop.wav")
            row = static_cast<int>(i);
    REQUIRE(a.cmd("browse.load", 0, row, 0));
    samples.workers().drain();
    samples.frame();
    samples.workers().drain();
    samples.frame();
    const std::int64_t frames = a.view<gui::screens::SampleViews>("samples")->tracks[0].frames;
    REQUIRE(frames > 0);
    const auto firstStart = [&] { return a.view<gui::screens::SliceView>("slices")->starts[0]; };

    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    gui::Shell shell({.screens = &screens, .bodies = &bodies, .values = &a.router.values(),
                      .commands = [&](const gui::UiCommand& c) { return a.router.command(c); },
                      .views = [&](std::string_view key) { return a.router.view(key); }});
    shell.state().slicePlaces[0].page = 1; // CUTS
    REQUIRE(shell.open("track.playback.setSlice"));
    gui::DrawList draw;
    shell.frame(draw, 1000);
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    REQUIRE(firstStart() == 0);
    shell.dispatch({Press, Shift}, 1001); // fine: one frame a detent
    shell.dispatch({Turn, Knob3, 5}, 1002);
    shell.dispatch({Release, Shift}, 1003);
    CHECK(firstStart() == 5);
    draw.clear();
    shell.frame(draw, 1004);
    shell.dispatch({Turn, Knob3, 1}, 1005); // coarse: frames / 128, snapped to a zero crossing within ±5 ms
    const std::int64_t coarse = firstStart();
    CHECK(coarse > 5);
    CHECK(std::abs(coarse - (5 + frames / 128)) <= static_cast<std::int64_t>(base::kEngineRate * 0.005) + 1);
    CHECK(a.view<gui::screens::SliceView>("slices")->starts.size() == 16);

    // GRID SLICE keeps it and makes its equal parts from there; the engine's table plays slice 1 from it.
    REQUIRE(a.cmd("slice.setCount", 0, 8));
    const auto* v = a.view<gui::screens::SliceView>("slices");
    REQUIRE(v->starts.size() == 8);
    CHECK(v->starts[0] == coarse);
    CHECK(v->starts[1] == coarse + (frames - coarse) / 8);
    CHECK(a.bus.project().scenes[0].tracks[0].slices.gridStart == coarse);

    REQUIRE(a.cmd("slice.selectPad", 2));
    draw.clear();
    shell.frame(draw, 1010);
    CHECK(shell.strip().model().columns[5].valueText == "AUTO");
    shell.dispatch({Turn, Knob6, 2}, 1011);
    v = a.view<gui::screens::SliceView>("slices");
    CHECK(v->lastPadSlice == 2);
    CHECK(v->colours[2] == 1);
    CHECK(v->colourOverrides == (std::uint64_t {1} << 2));
    REQUIRE(a.bus.undo());
    CHECK(a.view<gui::screens::SliceView>("slices")->colourOverrides == 0);
    CHECK_FALSE(a.cmd("slice.selectPad", 8)); // unassigned pad

    // Zoomed (issue #26), a coarse detent is 1/128 of the window shown, not of the sample: six zoom detents are × 8,
    // 16000 / (128 × 8) ≈ 16 frames, with ZERO SNAP off.
    a.router.values().set("wave.zeroSnap", 0, 0.0f);
    for (int i = 0; i < 6; ++i)
        shell.dispatch({Turn, Selector, 1}, 1020 + i);
    draw.clear();
    shell.frame(draw, 1040);
    const auto slice2 = [&] { return a.view<gui::screens::SliceView>("slices")->starts[2]; };
    const std::int64_t from = slice2();
    shell.dispatch({Turn, Knob3, 3}, 1041); // START, three coarse detents
    CHECK(slice2() == from + 3 * 16);
    a.router.values().set("wave.zeroSnap", 0, 1.0f); // on: the next zero crossing (one every 63 frames), never back
    const auto* sample = a.view<gui::screens::SampleViews>("samples")->tracks[0].overview;
    for (int i = 0; i < 3; ++i)
    {
        const auto at = slice2();
        shell.dispatch({Turn, Knob3, 1}, 1042 + i);
        CHECK(slice2() > at);
        CHECK(slice2() <= at + 16 + 63);
        CHECK(gui::onZero(sample, slice2()));
    }
}

TEST_CASE("track area: a track's cuts go to CHOP's file editor, and each onto a zero crossing", "[app][track][chop]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-chop";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeWav(lib / "Samples" / "loop.wav", 16000); // a sine with a zero crossing every 62.8 frames
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    const auto rowOf = [&](std::string_view name) {
        const auto* b = a.view<gui::screens::BrowseView>("browse");
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    REQUIRE(a.cmd("browse.open", 0));
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    REQUIRE(a.cmd("browse.load", 0, rowOf("loop.wav"), 0));
    samples.workers().drain();
    samples.frame();
    samples.workers().drain();
    samples.frame();
    const auto starts = [&] {
        const auto v = a.view<gui::screens::SliceView>("slices")->starts;
        return std::vector<std::int64_t>(v.begin(), v.end());
    };
    const auto* overview = a.view<gui::screens::SampleViews>("samples")->tracks[0].overview;
    const auto grid = starts();
    REQUIRE(grid.size() == 16);

    // The file itself, not its library alias, with the track's cuts.
    fs::path opened;
    app::AppContext::ChopCuts given({});
    const auto& cuts = given.starts;
    a.ctx.openChopAt = [&](const fs::path& file, app::AppContext::ChopCuts at) {
        opened = file;
        given = std::move(at);
        return true;
    };
    REQUIRE(a.cmd("slice.setReverse", 0, 5, 1));
    REQUIRE(a.cmd("slice.setPitch", 0, 5, -150));
    REQUIRE(a.cmd("slice.setLevel", 0, 5, 25));
    REQUIRE(a.cmd("slice.process", 0, 5));
    CHECK(given.selected == 5);
    REQUIRE(given.sounds.size() == 16);
    CHECK(given.sounds[5] == model::SliceSound {.reverse = true, .pitchCents = -150, .levelTenths = 25});
    CHECK(given.sounds[4] == model::SliceSound {});
    CHECK(fs::exists(opened));
    CHECK(opened.filename() == "loop.wav");
    REQUIRE(cuts.size() == 16);
    CHECK(cuts[4] == Catch::Approx(0.25));

    // One undo step.
    REQUIRE(a.cmd("slice.snapAll", 0));
    CHECK(starts() != grid);
    for (const auto f : starts())
        CHECK(gui::onZero(overview, f));
    REQUIRE(a.bus.undo());
    CHECK(starts() == grid);
}

TEST_CASE("track area: SAMPLING/EDIT silences the selection and sends it to a pad", "[app][track][chop]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-silence";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeWav(lib / "Samples" / "tone.wav", 8000);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    const auto rowOf = [&](std::string_view name) {
        const auto* b = a.view<gui::screens::BrowseView>("browse");
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    REQUIRE(a.cmd("browse.open", 0));
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    REQUIRE(a.cmd("browse.load", 0, rowOf("tone.wav"), 0));
    samples.workers().drain();
    samples.frame();
    auto& tracks = a.edit().scenes[0].tracks;
    const auto whole = tracks[0].playback.length;
    REQUIRE(a.cmd("sampling.select", 0, 1000, 3000));
    REQUIRE(a.cmd("sampling.toPad", 0, 0, 4));
    CHECK(tracks[4].playback.sample == tracks[0].playback.sample);
    CHECK(tracks[4].playback.start == 1000);
    CHECK(tracks[4].playback.length == 2000);
    CHECK_FALSE(a.cmd("sampling.toPad", 0, 0, 0));
    const auto kept = tracks[4].playback.sample;
    REQUIRE(a.cmd("sampling.silence", 0, 0));
    samples.edits().drain();
    samples.workers().drain();
    samples.frame();
    const auto* b = samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0});
    REQUIRE(b != nullptr);
    CHECK(tracks[0].playback.start == 0); // its own pad plays what it played
    CHECK(tracks[0].playback.length == whole);
    float inside = 0, outside = 0;
    for (std::int64_t i = 1100; i < 2900; ++i)
        inside = std::max(inside, std::abs(dsp::sampleAt(*b, 0, i)));
    for (std::int64_t i = 3000; i < 3200; ++i)
        outside = std::max(outside, std::abs(dsp::sampleAt(*b, 0, i)));
    CHECK(inside == 0);
    CHECK(outside > 0.2f);
    CHECK(tracks[4].playback.sample == kept); // the pad keeps the untouched sample

    // PAD PLAYS SELECTION: only now, in one undo step of its own.
    REQUIRE(a.cmd("sampling.usePlayback", 0, 0));
    CHECK(tracks[0].playback.start == 1000);
    CHECK(tracks[0].playback.loopStart == 1000);
    CHECK(tracks[0].playback.length == 2000);
    CHECK_FALSE(a.cmd("sampling.usePlayback", 0, 0)); // it does already
    REQUIRE(a.cmd("wave.undo"));
    CHECK(tracks[0].playback.start == 0);
    REQUIRE(a.cmd("wave.redo"));
    CHECK(tracks[0].playback.start == 1000);

    // REC silences the audition: it would sound through the take, and into it with RESAMPLE.
    int stops = 0;
    samples.preview().onAudition = [](const dsp::SampleBuffer*, std::int64_t, std::int64_t, bool, bool) { return true; };
    samples.preview().onPlay = [&](const dsp::SampleBuffer* played) {
        stops += played == nullptr;
        return true;
    };
    REQUIRE(a.cmd("wave.loop", 0, 0, 2000));
    CHECK(a.view<gui::screens::SampleViews>("samples")->auditionTrack == 1);
    CHECK(a.view<gui::screens::SampleViews>("samples")->auditionLoop);
    CHECK_FALSE(a.cmd("wave.region", 1, 0, 1000)); // another track's ends
    CHECK(a.cmd("wave.region", 0, 0, 1000));
    CHECK(stops == 0);
    a.cmd("sampling.record", 0, 0);
    CHECK(stops == 1);
    CHECK(a.view<gui::screens::SampleViews>("samples")->auditionTrack == 0);
    samples.preview().onAudition = {};
    samples.preview().onPlay = {};
}

TEST_CASE("track area: SAMPLING/EDIT's BAR and BPM follow the selection and are saved with the file", "[app][track][chop]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "track-tempo";
    fs::remove_all(lib);
    fs::create_directories(lib / "Samples");
    writeWav(lib / "Samples" / "loop.wav", 88200); // 2 s: a bar at 120 BPM
    writeWav(lib / "Samples" / "other.wav", 88200);
    {
        std::ofstream other(lib / "Samples" / "other.wav", std::ios::binary | std::ios::in);
        other.seekp(1000);
        put16(other, 12345); // as long, but another sound (a sample's id is its content)
    }
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    Area a(&samples);
    const auto rowOf = [&](std::string_view name) {
        const auto* b = a.view<gui::screens::BrowseView>("browse");
        for (std::size_t i = 0; i < b->rows.size(); ++i)
            if (b->rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    const auto load = [&](std::string_view name) {
        REQUIRE(a.cmd("browse.load", 0, rowOf(name), 0));
        samples.workers().drain();
        samples.frame();
    };
    REQUIRE(a.cmd("browse.open", 0));
    REQUIRE(a.cmd("browse.toggle", 0, 0));
    REQUIRE(a.cmd("browse.toggle", rowOf("Samples"), 0));
    load("loop.wav");
    const auto sel = [&] { return a.view<gui::screens::SamplingView>("sampling")->selection; };
    const auto dat = [&](std::string_view name) {
        const auto bytes = base::os::readFile((lib / "Recordings" / name).string() + ".dat", 65536);
        return bytes ? services::interop::sp16::parseWavDat(bytes.value()).value() : services::interop::sp16::WavDat {};
    };

    // A file without a tempo: one bar is the guess, held while the selection moves, as on the stock unit.
    CHECK(sel().bars == Catch::Approx(1.0));
    CHECK(sel().bpm == Catch::Approx(120.0));
    CHECK_FALSE(sel().holdBpm);
    const auto& playback = a.bus.project().scenes[0].tracks[0].playback;
    const auto original = playback;
    const auto stamp = fs::last_write_time(lib / "Samples" / "loop.wav");
    REQUIRE(a.cmd("sampling.bpm", 0, 9560));
    CHECK(playback.sourceBpm == Catch::Approx(95.6));
    CHECK(playback.stretch == model::StretchMode::MasterTempo);
    CHECK(playback.sample == original.sample);
    CHECK_FALSE(fs::exists(lib / "Samples" / "loop.wav.dat"));
    CHECK(fs::last_write_time(lib / "Samples" / "loop.wav") == stamp);
    CHECK(a.bus.project().samples.size() == 1);
    REQUIRE(a.bus.undo());
    CHECK(playback == original);
    CHECK_FALSE(sel().known);
    REQUIRE(a.bus.redo());
    CHECK(sel().bpm == Catch::Approx(95.6));
    REQUIRE(a.cmd("sampling.screen", 0));
    REQUIRE(a.cmd("sampling.screen", 1));
    CHECK(sel().sourceBpm == Catch::Approx(95.6));
    REQUIRE(a.cmd("sampling.autoBpm", 0));
    CHECK_FALSE(sel().known);
    CHECK(playback.sourceBpm == 0);
    CHECK_FALSE(a.cmd("sampling.bars", 0, 5000)); // 600 BPM is outside the source range
    REQUIRE(a.cmd("sampling.select", 0, 0, 44100));
    CHECK(sel().bars == Catch::Approx(1.0));
    CHECK(sel().bpm == Catch::Approx(240.0));
    REQUIRE(a.cmd("sampling.fadeOut", 0, 0)); // … and a guess is not written as if it were known
    samples.edits().drain();
    samples.workers().drain();
    samples.frame();
    CHECK(dat("loop.wav") == services::interop::sp16::WavDat {});

    // The one set last is held; the other follows the length.
    REQUIRE(a.cmd("sampling.bars", 0, 500)); // half a bar in 1 s
    CHECK(playback.sourceBpm == Catch::Approx(120.0));
    CHECK(playback.start == 0);
    CHECK(playback.length == 88200);
    CHECK(sel().bpm == Catch::Approx(120.0));
    REQUIRE(a.cmd("sampling.bpm", 0, 10000)); // 100.00
    CHECK(sel().holdBpm);
    CHECK(sel().bars == Catch::Approx(100.0 / 240.0));
    REQUIRE(a.cmd("sampling.select", 0, 0, 88200));
    CHECK(sel().bpm == Catch::Approx(100.0));
    CHECK(sel().bars == Catch::Approx(200.0 / 240.0));
    CHECK_FALSE(a.cmd("sampling.bpm", 0, 0));
    CHECK_FALSE(a.cmd("sampling.bars", 5, 1000)); // no sample there

    // BAR held on all of it says 120 BPM. A short selection then shows more, but the whole file's tempo is still 120.
    REQUIRE(a.cmd("sampling.bars", 0, 1000));
    REQUIRE(a.cmd("sampling.select", 0, 66150, 88200));
    CHECK(sel().bpm == Catch::Approx(480.0));
    CHECK(playback.sourceBpm == Catch::Approx(120.0));
    REQUIRE(a.cmd("sampling.fadeOut", 0, 0));
    CHECK_FALSE(a.cmd("sampling.fadeIn", 0, 0)); // refused while that one loads: it would start from the audio before it
    samples.edits().drain();
    samples.workers().drain();
    samples.frame();
    const auto faded = a.bus.project().scenes[0].tracks[0].playback.sample;
    CHECK(dat("loop 2.wav").bpm == Catch::Approx(120.0));
    CHECK(sel().start == 66150); // the same stretch, for the next edit
    REQUIRE(a.bus.undo());
    CHECK(a.bus.project().scenes[0].tracks[0].playback.sample != faded);
    CHECK(sel().start == 66150);
    REQUIRE(a.cmd("sampling.bpm", 0, 10000));

    // Another sound of the same length is another sound: all of it, and its own tempo.
    load("other.wav");
    CHECK(sel().start == 0);
    CHECK(sel().end == 88200);
    CHECK_FALSE(sel().known);
    REQUIRE(a.cmd("sampling.bpm", 0, 10000));
    CHECK(sel().known);

    // SAVE & REPLACE keeps it beside the file, as the stock unit does, and the engine's host reads it back.
    REQUIRE(a.cmd("sampling.select", 0, 0, 44100));
    REQUIRE(a.cmd("sampling.saveSelection.cut", 0, 0, 1));
    samples.edits().drain();
    samples.workers().drain();
    samples.frame();
    CHECK(dat("cut.wav").bpm == Catch::Approx(100.0));
    CHECK(dat("cut.wav").bar == Catch::Approx(100.0 / 240.0));
    CHECK(dat("cut.wav").sampleNum == 44100);
    CHECK(samples.sourceBpm(base::SceneIndex {0}, base::TrackIndex {0}) == Catch::Approx(100.0f));
    CHECK(sel().end == 44100);
    CHECK(sel().holdBpm); // the file says so now

    // Every edit that writes a new file carries it on: TRIM to half keeps the tempo.
    REQUIRE(a.cmd("sampling.select", 0, 0, 22050));
    REQUIRE(a.cmd("sampling.trim", 0, 0));
    samples.edits().drain();
    for (int i = 0; i < 4; ++i)
    {
        samples.workers().drain();
        samples.frame();
    }
    CHECK(a.bus.project().scenes[0].tracks[0].playback.length == 22050);
    CHECK(dat("cut 2.wav").bpm == Catch::Approx(100.0));
    CHECK(dat("cut 2.wav").bar == Catch::Approx(50.0 / 240.0));

    // The screen opens on all of the sample, but for BACK from CHOP.
    REQUIRE(a.cmd("sampling.select", 0, 100, 200));
    a.cmd("sampling.screen", 0, 1);
    a.cmd("sampling.screen", 1);
    CHECK(sel().start == 100);
    a.cmd("sampling.screen", 0, 0);
    a.cmd("sampling.screen", 1);
    CHECK(sel().start == 0);
    CHECK(sel().end == samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0})->frames);
}

TEST_CASE("track area: SEQUENCE SHIFT sets DIRECTION, RESET, RATE and LENGTH", "[app][track][polymeter]")
{
    Area a;
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    const int pattern = 0;
    app::ModelParamSource values(a.bus, &pattern);
    values.setFallback(&a.router.values());
    gui::Shell shell({.screens = &screens, .bodies = &bodies, .values = &values,
                      .commands = [&](const gui::UiCommand& c) { return a.router.command(c); },
                      .views = [&](std::string_view key) { return a.router.view(key); }});
    REQUIRE(shell.open("track.sequence"));
    gui::DrawList draw;
    shell.frame(draw, 1000);

    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    const auto& loops = a.bus.project().scenes[0].patterns[0].loops;
    shell.dispatch({Press, Shift}, 1001);
    draw.clear();
    shell.frame(draw, 1002);
    CHECK(shell.strip().model().tab == "SEQUENCE SHIFT");
    CHECK(shell.strip().model().columns[0].spec->label == "DIRECTION");
    shell.dispatch({Turn, Knob1, 1}, 1002);
    CHECK(loops.direction[0] == model::TrackDirection::Reverse);
    shell.dispatch({Turn, Knob1, 1}, 1002); // a second turn before the frame
    CHECK(loops.direction[0] == model::TrackDirection::Pendulum);
    shell.dispatch({Turn, Knob1, 6}, 1002);
    CHECK(loops.direction[0] == model::TrackDirection::PingPong);
    CHECK(loops.direction[1] == model::TrackDirection::Forward);
    CHECK(shell.strip().model().columns[3].spec->label == "RESET");
    CHECK(shell.strip().model().columns[5].valueText == "16");
    shell.dispatch({Turn, Knob6, -4}, 1003); // LENGTH 16 → 12
    CHECK(loops.length[0] == 12);
    shell.dispatch({Turn, Knob5, 2}, 1004); // RATE 1/16 → 1/8
    CHECK(loops.rate[0] == model::TrackRate::Eighth);
    shell.dispatch({Turn, Knob4, 1}, 1005); // RESET FREE → PATTERN
    CHECK(loops.reset == model::PhaseReset::Pattern);
    draw.clear();
    shell.frame(draw, 1006);
    const auto* v = a.view<gui::screens::SequenceView>("sequence");
    REQUIRE(v != nullptr);
    CHECK(v->loopLength == 12);
    CHECK(v->direction == 3);
    CHECK(v->rate == 4);
    CHECK(v->reset == 1);
    shell.dispatch({Release, Shift}, 1007);
    draw.clear();
    shell.frame(draw, 1008);
    CHECK(shell.strip().model().tab == "SEQUENCE");
    CHECK(std::ranges::any_of(draw.commands(), [&](const auto& cmd) {
        return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == "BAR · PING-PONG";
    }));
    CHECK(loops.rate[1] == model::TrackRate::Sixteenth); // only the selected track
    shell.dispatch({Press, Step1}, 1009);
    shell.dispatch({Press, Shift}, 1010);
    draw.clear();
    shell.frame(draw, 1011);
    REQUIRE(values.spec("seq.offset") != nullptr);
    CHECK(shell.strip().model().columns[0].spec == values.spec("seq.offset"));
    shell.dispatch({Turn, Knob1, -1}, 1012);
    float offset = 0;
    REQUIRE(values.lockOf("seq.offset", shell.state().trackScope(), 1, offset));
    CHECK(offset == -1);
    CHECK(loops.direction[0] == model::TrackDirection::PingPong);
}

TEST_CASE("track area: the audible cursor follows direction while the master steps forward", "[app][polymeter]")
{
    engine::UiFeed feed {};
    feed.ppq = 1;
    feed.heardPpq = 0.875;
    feed.patternStartPpq = 1;
    model::TrackLoops loops;
    loops.direction[0] = model::TrackDirection::Reverse;
    loops.reset = model::PhaseReset::Pattern;
    float fraction = 0;
    CHECK(app::heardTrackStep(feed, 4, loops, 0, &fraction) == 0);
    CHECK(fraction == Catch::Approx(0.5).margin(0.00001));
    CHECK(app::heardTrackStep(feed, 4, loops, 1) == 3);
    feed.heardPpq = 1;
    CHECK(app::heardTrackStep(feed, 4, loops, 0) == 3);
    loops.direction[0] = model::TrackDirection::Pendulum;
    loops.reset = model::PhaseReset::Free;
    CHECK(app::heardTrackStep(feed, 4, loops, 0) == 2);
    feed.ppq = feed.heardPpq = 1.0625;
    CHECK(app::heardTrackStep(feed, 4, loops, 0, &fraction) == 2);
    CHECK(fraction == Catch::Approx(0.75).margin(0.00001));
}

TEST_CASE("track area: TRANCE GATE exposes two pages and factory patterns across the rack", "[app][fx][trancegate]")
{
    Area a;
    const auto* menu = a.view<gui::popups::FxSelectView>("fx.select");
    REQUIRE(menu != nullptr);
    const auto gate = [](const auto& entry) { return entry.label == "TRANCE GATE" && entry.icon == "trancegate"; };
    const auto item = std::find_if(menu->insert.begin(), menu->insert.end(), gate);
    REQUIRE(item != menu->insert.end());
    CHECK(item->stock < 0);
    CHECK(std::any_of(menu->send.begin(), menu->send.end(), gate));
    CHECK(std::any_of(menu->master.begin(), menu->master.end(), gate));
    REQUIRE(a.cmd("fx.select", 0, 0, static_cast<int>(item - menu->insert.begin())));
    const auto* slots = a.view<gui::screens::FxSlotsView>("fx.slots");
    REQUIRE(slots != nullptr);
    const auto& device = slots->slots[0];
    CHECK(device.visual == "gateGrid");
    CHECK(device.columns[0] == "fx1.trancegate.division");
    CHECK(device.shiftColumns[5] == "fx1.trancegate.rotate");
    for (const auto key : device.columns)
    {
        const auto* spec = a.router.values().spec(key);
        REQUIRE(spec != nullptr);
        CHECK(spec->lockable);
    }
    for (const auto key : device.shiftColumns)
    {
        const auto* spec = a.router.values().spec(key);
        REQUIRE(spec != nullptr);
        CHECK_FALSE(spec->lockable);
    }
    auto& values = a.router.values();
    for (const auto key : {device.columns[0], device.columns[1], device.shiftColumns[0], device.shiftColumns[5]})
        CHECK(values.spec(key)->fineStep == values.spec(key)->coarseStep);
    values.set(device.shiftColumns[0], 0, 1);
    values.set(device.options[0].key, 0, 4);
    values.set(device.options[1].key, 0, 5);
    const auto& slot = domain::fxSlotOf(a.bus.project(), 0, 0, 0);
    REQUIRE(slot.shiftParams);
    CHECK((*slot.shiftParams)[0] == 1);
    CHECK(slot.type1 == 4);
    CHECK(slot.type2 == 5);
    const auto saved = domain::fxPresetPayload(slot, 0);
    const auto presets = domain::fxFactoryPresets("trancegate");
    REQUIRE(presets.size() == 16);
    for (const auto& preset : presets)
    {
        INFO(preset.name);
        const auto fx = domain::withFxPreset(slot, preset.payload, 0, 0, true);
        REQUIRE(fx);
        CHECK(fx.value().shiftParams.has_value());
        const auto restored = domain::withFxPreset(fx.value(), saved, 0, 0, false);
        REQUIRE(restored);
        CHECK(domain::fxPresetPayload(restored.value(), 0) == saved);
    }
}

TEST_CASE("app: SET SCALE's MAP list opens on a PLUGIN track and offers FOUNDRY PADS on Foundry", "[app][plugin][foundry]")
{
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "foundry-drum-map";
    fs::remove_all(lib);
    fs::create_directories(lib);
    edit::CommandBus bus;
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    app::AppContext context;
    context.samples = &samples;
    app::GuiHost host {bus, nullptr, "", {}, context};
    auto& shell = host.shell();
    const bool foundry = GENERATE(true, false);
    CAPTURE(foundry);
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[0];
    track.type = model::TrackType::Plugin;
    track.plugin.id = foundry ? "com.hdslave.foundry" : "org.example.synth";
    track.midiScale.type = 6; // a scale of the player's
    bus.replaceProject(std::move(project));
    const auto& scale = bus.project().scenes[0].tracks[0].midiScale;
    const auto map = model::drums::foundryPadMap();

    // DRUM MAP starts from the instrument's drums, or General MIDI's.
    shell.values().set("midi.scale.type", shell.state().trackScope(), static_cast<float>(model::scales::kDrumMap));
    CHECK(scale.type == model::scales::kDrumMap);
    CHECK(scale.drumNotes == (foundry ? map.drumNotes : model::scales::kDefaultDrumNotes));
    CHECK(scale.drumNames[0] == (foundry ? "Bass Drum" : ""));

    REQUIRE(shell.open("track.setScaleMidi"));
    double now = 1000;
    const auto choose = [&](int row) {
        REQUIRE(shell.command({"midi.drumMap"}));
        samples.workers().drain();
        gui::DrawList draw;
        shell.frame(draw, now += 20);
        REQUIRE(dynamic_cast<gui::ListPopup*>(shell.topPopup()) != nullptr);
        int own = 0, general = 0;
        for (const auto& c : draw.commands())
            if (c.op == gui::DrawCmd::Op::Text)
            {
                own += draw.textOf(c) == "FOUNDRY PADS" ? 1 : 0;
                general += draw.textOf(c) == "GM (STANDARD)" ? 1 : 0;
            }
        CHECK(own == (foundry ? 1 : 0));
        CHECK(general == 1);
        if (row > 0)
            host.control({Turn, Selector, static_cast<std::int16_t>(row)}, now += 20);
        host.control({Press, SelectorPush}, now += 20);
        host.control({Release, SelectorPush}, now += 20);
        CHECK(shell.topPopup() == nullptr);
    };
    choose(foundry ? 1 : 0); // GM (STANDARD)
    CHECK(scale.drumNotes == model::scales::kDefaultDrumNotes);
    CHECK(scale.drumMapName.empty());
    if (! foundry)
        return;
    choose(0); // FOUNDRY PADS
    CHECK(scale.drumNotes == map.drumNotes);
    CHECK(scale.drumNames == map.drumNames);
    CHECK(scale.drumMapName == "Foundry");
    CHECK(scale.rootNote == 60); // the player's ROOT NOTE stays
    REQUIRE(bus.undo());
    CHECK(scale.drumNotes == model::scales::kDefaultDrumNotes);
}

TEST_CASE("BROWSE collections retain the selected filter and keep RECENT in load order", "[app][track][collections]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "browse-collections";
    fs::create_directories(lib / "Samples" / "Drums");
    fs::create_directories(lib / "Samples" / "Bass");
    writeWav(lib / "Samples" / "Drums" / "Snare_Am_120BPM.wav", 441);
    writeWav(lib / "Samples" / "Bass" / "Bass.wav", 882);
    app::SampleHost samples(base::threads::ThreadMap {}, lib, [] { return fs::path {}; });
    app::SettingsValues settings;
    Area a(&samples);
    a.ctx.settings = &settings;
    a.edit().settings.tempo = 120;
    a.edit().settings.masterKey = 15; // Am
    const auto view = [&] { return a.view<gui::screens::BrowseView>("browse"); };
    const auto filter = [&] { return a.router.values().get("browse.filterType", 0); };
    REQUIRE(a.cmd("browse.collection", 6));
    REQUIRE(view()->rows.size() == 1);
    CHECK(view()->title == "DRUMS");
    CHECK(filter() == 6);
    REQUIRE(a.cmd("browse.favorite", 0));
    CHECK(view()->rows[0].badge == "FAV");
    REQUIRE(a.cmd("browse.collection", 2));
    REQUIRE(view()->rows.size() == 1);
    CHECK(view()->title == "FAVORITES");
    CHECK(view()->rows[0].name == "Snare_Am_120BPM.wav");
    CHECK(filter() == 2);
    REQUIRE(a.cmd("browse.favorite", 0));
    CHECK(view()->rows[0].kind == gui::TreeRowModel::Kind::Message);
    CHECK(filter() == 2);
    REQUIRE(a.cmd("browse.collection", 5));
    REQUIRE(view()->rows.size() == 1);
    CHECK(view()->rows[0].name == "Snare_Am_120BPM.wav");
    CHECK(filter() == 5);
    a.edit().settings.tempo = 85;
    REQUIRE(a.cmd("browse.resume", 0));
    REQUIRE(view()->rows.size() == 1);
    CHECK(view()->rows[0].kind == gui::TreeRowModel::Kind::Message);
    a.edit().settings.tempo = 120;
    REQUIRE(a.cmd("browse.resume", 0));
    CHECK(view()->rows[0].name == "Snare_Am_120BPM.wav");
    a.edit().settings.masterKey = 0;
    REQUIRE(a.cmd("browse.resume", 0));
    CHECK(filter() == 0);
    settings.setList("browse.recent", {"$Lib/Samples/Drums/Snare_Am_120BPM.wav", "$Ext:Missing/Hit.wav",
                                       "$Lib/Samples/Bass/Bass.wav"});
    REQUIRE(a.cmd("browse.collection", 3));
    REQUIRE(view()->rows.size() == 2);
    CHECK(view()->rows[0].name == "Snare_Am_120BPM.wav");
    CHECK(view()->rows[1].name == "Bass.wav");
    CHECK(filter() == 3);
    CHECK(settings.list("browse.recent").size() == 3);
    REQUIRE(a.cmd("browse.search.@recent"));
    CHECK(filter() == 1);
    CHECK(view()->rows[0].kind == gui::TreeRowModel::Kind::Message);
    REQUIRE(a.cmd("browse.setting", 0, 0));
    CHECK(filter() == 0);
    CHECK(view()->title.empty());
}

TEST_CASE("BROWSE four sample groups and project tempo endpoints", "[app][track][collections]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "feature-groups";
    fs::create_directories(lib / "Samples");
    for (const char* name : {"Kick_C_117.wav", "Bass_C_123.wav", "Loop_G_124.wav", "Vox_C_116.wav"})
        writeWav(lib / "Samples" / name, 441);
    app::SampleHost samples(base::threads::ThreadMap{}, lib, [] { return fs::path{}; });
    app::SettingsValues settings;
    Area a(&samples);
    a.ctx.settings = &settings;
    const auto view = [&] { return a.view<gui::screens::BrowseView>("browse"); };
    int group = 6;
    for (const char* name : {"Kick_C_117.wav", "Bass_C_123.wav", "Loop_G_124.wav", "Vox_C_116.wav"})
    {
        INFO(name);
        REQUIRE(a.cmd("browse.collection", group));
        REQUIRE(view()->rows.size() == 1);
        CHECK(view()->rows[0].name == name);
        CHECK(a.router.values().get("browse.filterType", 0) == group);
        ++group;
    }
    a.edit().settings.tempo = 120;
    REQUIRE(a.cmd("browse.collection", 4));
    REQUIRE(view()->rows.size() == 2);
    CHECK(view()->rows[0].name == "Bass_C_123.wav");
    CHECK(view()->rows[1].name == "Kick_C_117.wav");
    a.edit().settings.tempo = 127;
    REQUIRE(a.cmd("browse.resume", 0));
    REQUIRE(view()->rows.size() == 1);
    CHECK(view()->rows[0].name == "Loop_G_124.wav");
}

TEST_CASE("BROWSE recent loads cap, deduplicate and keep latest first", "[app][track][collections]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "feature-recent";
    fs::create_directories(lib / "Samples");
    writeWav(lib / "Samples" / "Hit_A.wav", 441);
    writeWav(lib / "Samples" / "Hit_B.wav", 882);
    app::SampleHost samples(base::threads::ThreadMap{}, lib, [] { return fs::path{}; });
    app::SettingsValues settings;
    Area a(&samples);
    a.ctx.settings = &settings;
    std::vector<std::string> history;
    for (int i = 0; i < 64; ++i)
        history.push_back("$Ext:Missing/" + std::to_string(i) + ".wav");
    settings.setList("browse.recent", history);
    const auto view = [&] { return a.view<gui::screens::BrowseView>("browse"); };
    REQUIRE(a.cmd("browse.search.Hit_"));
    REQUIRE(view()->rows.size() == 2);
    for (int row : {1, 0, 1})
    {
        REQUIRE(a.cmd("browse.load", 0, row, 0));
        samples.workers().drain();
        samples.frame();
        const auto recent = settings.list("browse.recent");
        REQUIRE(recent.size() == 64);
        CHECK(recent[0] == (row == 1 ? "$Lib/Samples/Hit_B.wav" : "$Lib/Samples/Hit_A.wav"));
    }
    CHECK(settings.list("browse.recent").back() == "$Ext:Missing/61.wav");
    REQUIRE(a.cmd("browse.collection", 3));
    REQUIRE(view()->rows.size() == 2);
    REQUIRE(a.cmd("browse.setting", 1, 0));
    CHECK(view()->rows[0].name == "Hit_B.wav");
    CHECK(view()->rows[1].name == "Hit_A.wav");
    CHECK(settings.list("browse.recent").size() == 64);
}

TEST_CASE("BROWSE favorites use full paths and can be removed individually", "[app][track][collections]")
{
    const auto lib = fs::path(APP_ARTIFACT_DIR) / "app" / "feature-favorites";
    for (const char* name : {"Kit1", "Kit2"})
    {
        fs::create_directories(lib / "Samples" / name);
        writeWav(lib / "Samples" / name / "Hit.wav", 441);
    }
    app::SampleHost samples(base::threads::ThreadMap{}, lib, [] { return fs::path{}; });
    app::SettingsValues settings;
    Area a(&samples);
    a.ctx.settings = &settings;
    const auto view = [&] { return a.view<gui::screens::BrowseView>("browse"); };
    REQUIRE(a.cmd("browse.search.Hit"));
    REQUIRE(view()->rows.size() == 2);
    const std::string selected(view()->rows[1].value);
    REQUIRE(a.cmd("browse.favorite", 1));
    REQUIRE(view()->rows[0].badge.empty());
    REQUIRE(view()->rows[1].badge == "FAV");
    REQUIRE(a.cmd("browse.collection", 2));
    REQUIRE(view()->rows.size() == 1);
    REQUIRE(view()->rows[0].value == selected);
    REQUIRE(a.cmd("browse.favorite", 0));
    CHECK(settings.list("browse.favorites").empty());
    CHECK(view()->rows[0].kind == gui::TreeRowModel::Kind::Message);
}
