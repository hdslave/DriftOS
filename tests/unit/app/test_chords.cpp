#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SurfaceHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "domain/Chords.h"
#include "domain/NoteSteps.h"
#include "edit/CommandBus.h"
#include "engine/seq/GenHarmony.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/miditrack/ChordView.h"
#include "gui/widgets/ListPopup.h"
#include "model/Project.h"
#include "unit/services/LibraryTestAudio.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <fstream>
#include <sstream>

namespace ch = domain::chords;
using gui::screens::ChordAction;
using gui::screens::ChordView;

TEST_CASE("Chord builder derives the result afresh and never replaces played notes", "[chord-mode]")
{
    const ch::Shape played{{57, 60, 64}, -1, {}};
    CHECK(ch::symbol(played) == "Am");
    ch::Controls c;
    c.extend = 5;
    auto result = ch::build(played, c);
    REQUIRE(result.error.empty());
    CHECK(result.shape.keys == ch::Keys{57, 60, 64, 67, 71});
    CHECK(ch::symbol(result.shape) == "Am9");
    c.transpose = 2;
    CHECK(ch::symbol(ch::build(played, c).shape) == "Bm9");
    c.invert = 1;
    result = ch::build(played, c);
    CHECK(result.shape.keys == ch::Keys{62, 66, 69, 71, 73});
    CHECK(ch::symbol(result.shape) == "Bm9/D");
    CHECK(ch::build(played, {}).shape.keys == played.keys);
    for (int voices = 2; voices <= base::kMidiNotesPerStep; ++voices)
    {
        const auto r = ch::build(played, {.voices = voices});
        REQUIRE(r.error.empty());
        REQUIRE(static_cast<int>(r.shape.keys.size()) == voices);
        REQUIRE(std::adjacent_find(r.shape.keys.begin(), r.shape.keys.end()) == r.shape.keys.end());
        for (int key : r.shape.keys)
            CHECK((key % 12 == 9 || key % 12 == 0 || key % 12 == 4));
    }
    const ch::Shape full{{36, 40, 43, 47, 50, 52, 55, 59}, 0, "Cmaj9"};
    CHECK(ch::build(full, {.voices = 2}).shape.keys == ch::Keys{36, 59});
    CHECK(ch::build(full, {.voices = 8}).shape.keys == full.keys);
    CHECK_FALSE(ch::build(full, {.extend = 10, .voices = 2}).error.empty());
    CHECK_FALSE(ch::build(played, {.extend = 12}).error.empty());
    CHECK_FALSE(ch::build({{119}, -1, {}}, {.transpose = 9}).error.empty());
    CHECK_FALSE(ch::build(played, {.strum = 41}).error.empty());
    CHECK(ch::build({{60}, -1, {}}, {.extend = 13}).shape.keys == ch::Keys{60, 63, 67});
}

TEST_CASE("User banks accept complete named sets and reject malformed rows", "[chord-mode]")
{
    std::string text = "DriftOS Chords 1\n";
    for (int count : {8, 16, 7, 9})
    {
        text += "Test\tSynthetic";
        for (int i = 0; i < count; ++i)
            text += "\tDm/F|2|69,65,74";
        text += "\n";
    }
    const auto first = ch::library("").size();
    const auto sets = ch::library(text);
    REQUIRE(sets.size() == first + 2);
    CHECK(sets[first].pads.size() == 8);
    CHECK(sets[first + 1].pads.size() == base::kPads);
    CHECK(sets[first].pads.front().keys == ch::Keys{65, 69, 74});
    CHECK(ch::symbol(sets[first].pads.front()) == "Dm/F");
    CHECK(ch::library("invalid").size() == first);
    text.replace(0, text.find('\n'), "\xEF\xBB\xBF" "DriftOS Chords 1\r");
    CHECK(ch::library(text).size() == first + 2);
    const auto row = text.substr(text.find('\n') + 1);
    for (int i = 0; i < 256; ++i)
        text += row;
    CHECK(ch::library(text).size() == first + 512);
    const std::string midi = "DriftOS Chords 1\n" + row;
    const auto combined = ch::library(text, midi);
    REQUIRE(combined.size() == first + 2);
    CHECK(combined[first].pads.size() == 8);
    CHECK(combined[first + 1].pads.size() == 16);
}

TEST_CASE("Built-in chord pads cover scales and progressions without a user file", "[chord-mode]")
{
    const auto banks = ch::library("");
    REQUIRE(banks.size() == 12);
    CHECK(banks.front().title == "First light");
    CHECK(banks.front().pads.size() == 8);
    CHECK(banks.front().pads.front().keys == ch::Keys{48, 52, 55, 59});
    CHECK(banks.front().pads.back().keys == ch::Keys{60, 64, 67, 71});
    for (const auto& bank : banks)
    {
        CAPTURE(bank.title);
        CHECK((bank.pads.size() == 8 || bank.pads.size() == base::kPads));
        for (const auto& pad : bank.pads)
        {
            REQUIRE(ch::build(pad, {}).shape.keys == pad.keys);
            CHECK(ch::symbol(pad) != "Custom");
            CHECK(pad.keys.front() >= 36);
            CHECK(pad.keys.back() <= 84);
        }
    }
}

TEST_CASE("The bundled Reverie bank opens every set with its sixteen pad voicings", "[chord-mode]")
{
    std::ifstream file(APP_SOURCE_DIR "/resources/chords/Reverie.tsv", std::ios::binary);
    REQUIRE(file);
    std::ostringstream text;
    text << file.rdbuf();
    REQUIRE(text);
    const auto banks = ch::library({}, text.str());
    const auto original = ch::library({}).size();
    constexpr int originalSets = 46, factorySets = 208, moodSets = 18;
    REQUIRE(banks.size() == original + originalSets + factorySets + moodSets);
    CHECK(banks.front().title == "First light");
    CHECK(banks[original].category == "Reverie Original");
    CHECK(banks[original + originalSets].title == "Ringed Orbit");
    CHECK(banks[original + originalSets].category == "Reverie Factory");
    const auto& dawn = banks[original + originalSets + factorySets];
    REQUIRE(dawn.title == "Dawn");
    REQUIRE(dawn.pads.size() == base::kPads);
    CHECK(dawn.pads[0].keys == ch::Keys{57, 60, 64});
    CHECK(dawn.pads[8].keys == ch::Keys{53, 56, 60});
    CHECK(banks.back().title == "Forward");
    for (std::size_t i = original; i < banks.size(); ++i)
    {
        CAPTURE(banks[i].title);
        REQUIRE(banks[i].pads.size() == base::kPads);
        for (const auto& pad : banks[i].pads)
            REQUIRE(ch::build(pad, {}).shape.keys == pad.keys);
    }
}

TEST_CASE("Chord set browser groups Reverie pads and scrolls by touch", "[app][chord-mode]")
{
    libtest::TempDir library("reverie-chord-browser");
    std::filesystem::create_directories(library / "Chords");
    {
        std::ifstream source(APP_SOURCE_DIR "/resources/chords/Reverie.tsv", std::ios::binary);
        REQUIRE(source);
        std::ofstream bank(library / "Chords/MIDI.tsv", std::ios::binary);
        bank << source.rdbuf();
        REQUIRE(bank);
    }
    app::Document document({.dataDir = library.dir(), .resume = false, .autosave = false});
    document.start(0);
    app::AppContext context;
    context.document = &document;
    app::GuiHost host(document.bus(), nullptr, "", {}, context);
    auto& shell = host.shell();
    double now = 1000;
    gui::DrawList draw;
    const auto frame = [&]
    {
        draw.clear();
        host.router().frame(now);
        shell.frame(draw, now);
        now += 300;
    };
    const auto drew = [&](std::string_view label)
    {
        return std::ranges::any_of(draw.commands(), [&](const auto& cmd)
        { return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == label; });
    };
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    const auto touch = [&](std::int16_t phase, float x, float y)
    {
        const auto px = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
        const auto py = static_cast<std::int16_t>(y / gui::touch::kToCanvas);
        host.control({Touch, Screen, phase, 0, 0, px, py}, now++);
    };

    REQUIRE(shell.open("track.chords"));
    frame();
    REQUIRE(host.router().command({"chords.edit", static_cast<int>(ChordAction::Mode), 2}));
    REQUIRE(host.router().command({"chords.edit", static_cast<int>(ChordAction::Bank)}));
    frame();
    auto* list = dynamic_cast<gui::ListPopup*>(shell.topPopup());
    REQUIRE(list);
    CHECK(list->rowCount() == 293); // 12 DriftOS sets, 272 Reverie sets, 9 section headers
    CHECK(drew("DriftOS"));
    host.control({Press, Shift}, now++);
    host.control({Turn, Selector, 6}, now++);
    frame();
    CHECK(list->focusedItem() == 12);
    CHECK(drew("Reverie Original"));
    host.control({Turn, Selector, 1}, now++);
    frame();
    CHECK(list->focusedItem() == 58);
    CHECK(drew("Reverie Factory"));
    host.control({Turn, Selector, 1}, now++); // past 208 sets
    frame();
    CHECK(list->focusedItem() == 266);
    CHECK(drew("Reverie Mood"));
    host.control({Release, Shift}, now++);

    const auto b = list->bounds();
    const float x = b.x + b.w / 2, y = b.bottom() - 4 * gui::layout::rowH;
    const int before = list->firstVisibleRow();
    touch(gui::touch::kDown, x, y);
    touch(gui::touch::kDrag, x, y + 2 * gui::layout::rowH);
    touch(gui::touch::kUp, x, y + 2 * gui::layout::rowH);
    REQUIRE(shell.topPopup() == list);
    CHECK(list->firstVisibleRow() == before - 2);

    touch(gui::touch::kDown, b.right() - 10, y);
    touch(gui::touch::kDrag, b.right() - 10, b.bottom() + 4);
    touch(gui::touch::kUp, b.right() - 10, b.bottom() + 4);
    REQUIRE(shell.topPopup() == list);
    CHECK(list->firstVisibleRow() == list->rowCount() - 7);

    host.control({Turn, Selector, 12}, now++);
    CHECK(list->focusedItem() == 283);
    touch(gui::touch::kDown, x, b.bottom() - 16);
    REQUIRE(shell.topPopup() == list);
    touch(gui::touch::kUp, x, b.bottom() - 16);
    CHECK(shell.topPopup() == nullptr);
    frame();
    const auto* view = shell.viewAs<ChordView>("chords");
    REQUIRE(view);
    CHECK(view->bank == "Set   Forward");
}

TEST_CASE("NOTE auditions, writes, advances, recalls and undoes on the selected instrument", "[chord-mode]")
{
    for (auto type :
         {model::TrackType::Midi, model::TrackType::Plugin, model::TrackType::As1, model::TrackType::Sample})
    {
        CAPTURE(type);
        auto project = model::newProject();
        auto& track = project->scenes[0].tracks[0];
        track.type = type;
        auto& pat = project->scenes[0].patterns[0];
        pat.setLock({0, 0, model::LockSlot::Pan, 11});
        pat.cells[0][0].offset = -7;
        const auto original = pat;
        edit::CommandBus bus(std::move(project));
        app::AppContext ctx;
        ctx.bus = &bus;
        app::UiRouter router;
        app::registerTrackArea(router, ctx);
        const auto* v = static_cast<const ChordView*>(router.view("chords"));
        REQUIRE(v);
        const auto act = [&](ChordAction a, int n = 0, int by = 0)
        { REQUIRE(router.command({"chords.edit", static_cast<int>(a), n, by})); };
        act(ChordAction::Key, 57);
        act(ChordAction::Mode, 1);
        act(ChordAction::Key, 60);
        act(ChordAction::Key, 64);
        act(ChordAction::Turn, 1, 5);
        act(ChordAction::Turn, 5, 1);
        CHECK(v->values[5] == "+5 ms");
        act(ChordAction::Turn, 5, 40);
        CHECK(v->values[5] == "+200 ms");
        act(ChordAction::Turn, 5, -81);
        CHECK(v->values[5] == "-200 ms");
        act(ChordAction::Played);
        act(ChordAction::Result);
        CHECK(pat == original);
        act(ChordAction::Write);
        REQUIRE(v->step == 1);
        CHECK(pat.cells[0][0].offset == -7);
        CHECK(pat.lock(0, 0, model::LockSlot::Pan)->value == 11);
        REQUIRE(pat.lock(0, 0, model::LockSlot::Strum));
        CHECK(pat.lock(0, 0, model::LockSlot::Strum)->value == (track.usesAs1() ? 0 : -40));
        std::array<domain::StepNote, base::kMidiNotesPerStep> sounding{};
        const int count = domain::stepNotes(pat, track.midi, type, 0, 0, sounding);
        CHECK(count == (track.usesAs1() ? 1 : 5));
        act(ChordAction::Step, 0);
        CHECK(v->input[57]);
        CHECK(v->occupied());
        act(ChordAction::Undo);
        CHECK(pat == original);
    }
}

TEST_CASE("CHORDS' UNDO takes back as many chords as the project can", "[chord-mode]")
{
    auto project = model::newProject();
    project->scenes[0].tracks[0].type = model::TrackType::Midi;
    const auto& pat = project->scenes[0].patterns[0];
    const auto original = pat;
    edit::CommandBus bus(std::move(project));
    bus.history().setAppLimits();
    app::AppContext ctx;
    ctx.bus = &bus;
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    const auto act = [&](ChordAction a, int n = 0)
    { REQUIRE(router.command({"chords.edit", static_cast<int>(a), n, 0})); };
    act(ChordAction::Key, 57);
    constexpr int kChords = static_cast<int>(edit::UndoStack::kAppMaxEntries);
    for (int i = 0; i < kChords; ++i)
        act(ChordAction::Write);
    REQUIRE(bus.history().undoDepth() == edit::UndoStack::kAppMaxEntries);
    for (int i = 0; i < kChords; ++i)
    {
        CAPTURE(i);
        act(ChordAction::Undo);
        REQUIRE(bus.history().redoDepth() == static_cast<std::size_t>(i + 1));
    }
    CHECK(pat == original);
}

TEST_CASE("Kept pads recall the result and timing without reapplying edits", "[chord-mode]")
{
    auto project = model::newProject();
    project->scenes[0].tracks[0].type = model::TrackType::Plugin;
    edit::CommandBus bus(std::move(project));
    app::AppContext ctx;
    ctx.bus = &bus;
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    const auto* v = static_cast<const ChordView*>(router.view("chords"));
    REQUIRE(v);
    const auto act = [&](ChordAction a, int n = 0, int by = 0)
    { REQUIRE(router.command({"chords.edit", static_cast<int>(a), n, by})); };
    act(ChordAction::Mode, 2);
    act(ChordAction::Pad, 0);
    act(ChordAction::Turn, 0, 2);
    act(ChordAction::Turn, 5, -40);
    const auto pitches = v->resultNotes;
    act(ChordAction::Keep);
    act(ChordAction::Pad, 8);
    act(ChordAction::Pad, 1);
    act(ChordAction::Turn, 5, 50);
    act(ChordAction::Pad, 8);
    CHECK(v->resultNotes == pitches);
    CHECK(v->values[5] == "-200 ms");
}

TEST_CASE("An explicit step overrides the whole default and survives a later assignment", "[chord-mode]")
{
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[0];
    track.type = model::TrackType::Plugin;
    const auto& pat = project->scenes[0].patterns[0];
    edit::CommandBus bus(std::move(project));
    constexpr domain::TrackPattern at{};
    const ch::Keys keys{48, 52, 55, 59, 62, 64, 67, 71};
    REQUIRE(ch::write(bus, at, 0, {60}, 0, 82, 2));
    REQUIRE(ch::assign(bus, at, keys, 40));
    std::array<domain::StepNote, base::kMidiNotesPerStep> out{};
    CHECK(domain::stepNotes(pat, track.midi, track.type, 0, 0, out) == 1);
    CHECK(out[0].pitch == 60);
    CHECK(track.midi.strum == 40);
    REQUIRE(ch::write(bus, at, 0, keys, -40, 99, 1.5));
    CHECK(domain::stepNotes(pat, track.midi, track.type, 0, 0, out) == base::kMidiNotesPerStep);
    for (std::size_t i = 0; i < keys.size(); ++i)
        CHECK(out[i].pitch == keys[i]);
    REQUIRE(bus.undo());
    CHECK(domain::stepNotes(pat, track.midi, track.type, 0, 0, out) == 1);
    CHECK_FALSE(ch::assign(bus, at, {}, 0));
    track.type = model::TrackType::Thru;
    CHECK_FALSE(ch::write(bus, at, 1, keys, 0, 90, 1));
}

TEST_CASE("NOTE and SET SCALE expose the same editor, step keys and encoder strip", "[app][chord-mode]")
{
    auto project = model::newProject();
    project->scenes[0].tracks[0].type = model::TrackType::Plugin;
    edit::CommandBus bus(std::move(project));
    app::GuiHost host{bus, nullptr, ""};
    auto& shell = host.shell();
    gui::DrawList draw;
    double now = 1000;
    const auto frame = [&]
    {
        draw.clear();
        shell.frame(draw, now);
        now += 300;
    };
    const auto tap = [&](int x, int y)
    {
        const auto px = static_cast<int>(static_cast<float>(x) / gui::touch::kToCanvas);
        const auto py = static_cast<int>(static_cast<float>(y) / gui::touch::kToCanvas);
        host.touch({hal::TouchEvent::Kind::Down, px, py}, now++);
        host.touch({hal::TouchEvent::Kind::Up, px, py}, now++);
        frame();
    };
    REQUIRE(shell.open("track.note"));
    frame();
    tap(174, 606);
    REQUIRE(shell.current().id == "track.chords");
    tap(350, 176);
    const auto* v = shell.viewAs<ChordView>("chords");
    REQUIRE(v);
    REQUIRE(v->mode == 1);
    tap(297, 432); // E5
    tap(449, 432); // G5
    CHECK(v->resultNotes == "C5 E5 G5");
    const auto& last = shell.strip().model().columns.back();
    REQUIRE(last.spec);
    CHECK(last.spec->label == "Strum");
    using enum hal::ControlEvent::Kind;
    host.control({Turn, hal::Control::Knob6, -1}, now++);
    frame();
    CHECK(last.valueText == "-5 ms");
    host.control({Press, hal::step(5)}, now++);
    host.control({Release, hal::step(5)}, now++);
    frame();
    REQUIRE(v->step == 4);
    CHECK_FALSE(v->occupied());
    tap(842, 590);
    const auto& pattern = bus.project().scenes[0].patterns[0];
    REQUIRE(pattern.lock(4, 0, model::LockSlot::Strum));
    CHECK(pattern.lock(4, 0, model::LockSlot::Strum)->value == -1);
    tap(590, 174);
    host.control({Press, hal::pad(1), 97}, now++);
    host.control({Release, hal::pad(1)}, now++);
    frame();
    CHECK(v->selectedPad == 0);
    shell.back();
    frame();
    CHECK(shell.current().id == "track.note");
    shell.selectTrack(2);
    REQUIRE(shell.open("track.playback.setScale"));
    frame();
    REQUIRE(shell.open("track.chords"));
    frame();
    CHECK(v->mode == 0);
    shell.back();
    frame();
    CHECK(shell.current().id == "track.playback.setScale");
    shell.selectTrack(1);
    REQUIRE(shell.open("track.chords"));
    frame();
    CHECK(v->mode == 2);
    CHECK(v->selectedPad == 0);
}

TEST_CASE("Step selection recalls the notes without leaving Chord Pads unless Auto Build is on", "[chord-mode]")
{
    auto project = model::newProject();
    project->scenes[0].tracks[0].type = model::TrackType::Plugin;
    edit::CommandBus bus(std::move(project));
    REQUIRE(ch::write(bus, {}, 1, {57, 60, 64}, -3, 87, 1.5));
    REQUIRE(ch::write(bus, {}, 2, {62}, 0, 96, 1));
    const auto saved = bus.project().scenes[0].patterns[0];
    app::GuiHost host(bus, nullptr, {});
    auto& shell = host.shell();
    REQUIRE(shell.open("track.chords"));
    double now = 1000;
    gui::DrawList draw;
    const auto frame = [&] {
        draw.clear();
        shell.frame(draw, now += 100);
    };
    const auto tap = [&](int x, int y) {
        for (auto kind : {hal::TouchEvent::Kind::Down, hal::TouchEvent::Kind::Up})
            host.touch({kind, x * 5 / 8, y * 5 / 8}, ++now);
        frame();
    };
    frame();
    tap(590, 174);
    const auto* v = shell.viewAs<ChordView>("chords");
    REQUIRE(v);
    REQUIRE_FALSE(v->autoBuild);
    using enum hal::ControlEvent::Kind;
    host.control({Turn, hal::Control::Selector, 1}, ++now);
    frame();
    CHECK(v->step == 1);
    CHECK(v->mode == 2);
    CHECK(v->sourceNotes == "A4 C5 E5");
    tap(350, 176);
    CHECK(v->mode == 1);
    CHECK(v->resultNotes == "A4 C5 E5");
    CHECK(v->values[5] == "-15 ms");
    tap(590, 174);
    tap(208, 530);
    CHECK(v->mode == 2);
    CHECK(v->sourceNotes == "D5");
    tap(800, 175);
    tap(960, 450);
    REQUIRE(v->autoBuild);
    tap(800, 175);
    host.control({Press, hal::step(2)}, ++now);
    host.control({Release, hal::step(2)}, ++now);
    frame();
    CHECK(v->mode == 1);
    CHECK(v->resultNotes == "A4 C5 E5");
    tap(208, 530);
    CHECK(v->mode == 0);
    CHECK(bus.project().scenes[0].patterns[0] == saved);
}

TEST_CASE("Plug-in chord auditions follow the latest held control and stop on leaving", "[chord-mode]")
{
    auto project = model::newProject();
    project->scenes[0].tracks[0].type = model::TrackType::Plugin;
    edit::CommandBus bus(std::move(project));
    app::EngineHost engine(2, 0, 44100.0);
    engine.sync().installProject(bus.project());
    app::GuiHost host(bus, &engine, {});
    auto& shell = host.shell();
    REQUIRE(shell.open("track.chords"));
    double now = 1000;
    gui::DrawList draw;
    shell.frame(draw, now);
    REQUIRE(host.router().command({"chords.edit", static_cast<int>(ChordAction::Mode), 2}));
    using enum hal::ControlEvent::Kind;
    using TouchKind = hal::TouchEvent::Kind;
    int ons = 0, offs = 0;
    const auto run = [&](int blocks) {
        for (int i = 0; i < blocks; ++i)
        {
            engine.engine().process({.frames = engine::kBlockFrames});
            for (const auto& event : engine.engine().router().performanceEvents())
                if (event.source == engine::notes::NoteSource::Preview)
                {
                    ons += event.kind == engine::notes::NoteKind::On;
                    offs += event.kind == engine::notes::NoteKind::Off;
                }
        }
    };
    run(4);
    host.control({Press, hal::pad(1), 99}, ++now);
    run(210);
    REQUIRE(ons == 1);
    CHECK(offs == 0);
    host.control({Press, hal::pad(2), 99}, ++now);
    run(1);
    CHECK(ons == 2);
    CHECK(offs == 1);
    host.control({Release, hal::pad(1)}, ++now);
    run(1);
    CHECK(offs == 1);
    host.control({Release, hal::pad(2)}, ++now);
    run(1);
    CHECK(offs == 2);

    host.touch({TouchKind::Down, 72, 290}, ++now);
    run(210);
    CHECK(ons == 3);
    CHECK(offs == 2);
    host.touch({TouchKind::Up, 72, 290}, ++now);
    run(1);
    CHECK(offs == 3);
    // A quick touchscreen tap in a single audio block still gets a timed preview.
    host.touch({TouchKind::Down, 72, 290}, ++now);
    host.touch({TouchKind::Up, 72, 290}, ++now);
    run(1);
    CHECK(ons == 4);
    CHECK(offs == 3);
    run(210);
    CHECK(offs == 4);
    host.control({Press, hal::pad(1), 99}, ++now);
    run(1);
    CHECK(ons == 5);
    shell.back();
    host.router().frame(++now);
    run(1);
    CHECK(offs == 5);
}

TEST_CASE("NOTE focus locks the active bank to the selected track across plug-in pages", "[app][chord-mode]")
{
    auto project = model::newProject();
    for (int i : {0, 1})
        project->scenes[0].tracks[i].type = model::TrackType::Plugin;
    edit::CommandBus bus(std::move(project));
    app::EngineHost engine(2, 0, 44100.0);
    engine.sync().installProject(bus.project());
    app::GuiHost host(bus, &engine, {});
    auto& shell = host.shell();
    double now = 1000;
    gui::DrawList draw;
    using enum hal::ControlEvent::Kind;
    using enum hal::Control;
    const auto frame = [&] {
        draw.clear();
        host.router().frame(now);
        shell.frame(draw, now);
        now += 125;
    };
    const auto& cols = shell.strip().model().columns;
    const auto focus = [&] {
        REQUIRE(shell.open("track.menu"));
        frame();
        host.control({Turn, Selector, -24}, now++);
        frame();
        for (int i = 0; i < 15 && (! cols[0].spec || cols[0].spec->label != "Chord Lock"); ++i)
        {
            host.control({Turn, Selector, 1}, now++);
            frame();
        }
        REQUIRE(cols[0].spec);
        REQUIRE(cols[0].spec->label == "Chord Lock");
    };
    int ons = 0, offs = 0;
    const auto process = [&] {
        engine.engine().process({.frames = engine::kBlockFrames});
        for (const auto& e : engine.engine().router().performanceEvents())
        {
            CHECK(e.source != engine::notes::NoteSource::Pad);
            if (e.source == engine::notes::NoteSource::Preview)
            {
                CHECK(e.track == 0);
                ons += e.kind == engine::notes::NoteKind::On;
                offs += e.kind == engine::notes::NoteKind::Off;
            }
        }
    };
    // Apply the project installation before the first performance gesture.
    for (int i = 0; i < 4; ++i)
        process();
    focus();
    host.surface().router().setDirectPads(true);
    for (const auto& col : cols)
        REQUIRE(col.spec);
    REQUIRE(cols[0].valueText == "OFF");
    CHECK(cols[1].valueText == "First light");
    host.control({Turn, Knob1, 1}, now++);
    host.control({Turn, Knob2, 1}, now++);
    host.control({Turn, Knob3, 2}, now++);
    frame();
    REQUIRE(cols[0].valueText == "ON");
    REQUIRE(cols[1].valueText == "G major");
    CHECK(cols[2].valueText == "+2 st");
    REQUIRE(shell.view("chords.locked"));
    // Panel events reach the live queue before the next block applies its pad mode messages.
    REQUIRE(host.surface().router().performer().padsSilent());
    engine.triggers().padHit(base::PadIndex::fromNumber(2), 97, 0);
    CHECK(engine.triggers().hits() == 0);
    host.control({Press, hal::pad(2), 97}, now++);
    process();
    REQUIRE(ons == 1);
    REQUIRE(shell.open("track.plugin"));
    frame();
    process();
    CHECK(offs == 0);
    host.control({Release, hal::pad(2), 0, hal::kSourceMidi}, now++);
    process();
    CHECK(offs == 0); // a different controller cannot cut off the held panel pad
    engine.triggers().padRelease(base::PadIndex::fromNumber(2), 0);
    host.control({Release, hal::pad(2)}, now++);
    process();
    REQUIRE(offs == 1);
    host.control({Press, hal::pad(3), 93}, now++);
    frame();
    process();
    const auto* v = shell.viewAs<ChordView>("chords");
    REQUIRE(v);
    CHECK(v->selectedPad == 2);
    CHECK(v->output[49]); // B minor transposed up two semitones
    CHECK(shell.current().id == "track.plugin");
    CHECK(shell.state().selectedTrack == 1);
    CHECK(ons == 2);
    shell.selectTrack(2);
    frame();
    process();
    CHECK(offs == 2);
    CHECK_FALSE(shell.view("chords.locked"));
    host.control({Release, hal::pad(3)}, now++);
    shell.selectTrack(1);
    focus();
    REQUIRE(cols[0].valueText == "ON");
    host.control({Press, hal::pad(4), 101}, now++);
    process();
    CHECK(ons == 3);
    host.control({Turn, Knob1, -1}, now++);
    frame();
    process();
    CHECK(offs == 3);
    CHECK_FALSE(shell.view("chords.locked"));
    host.control({Release, hal::pad(4)}, now++);
    CHECK(shell.state().selectedTrack == 1);
}

TEST_CASE("ROLL edits the eighth pitch of a step chord independently", "[app][chord-mode][roll]")
{
    auto project = model::newProject();
    project->scenes[0].tracks[0].type = model::TrackType::Plugin;
    edit::CommandBus bus(std::move(project));
    REQUIRE(ch::write(bus, {}, 1, {48, 52, 55, 59, 62, 65, 69, 72}, 0, 90, 1));
    app::GuiHost host(bus, nullptr, {});
    auto& shell = host.shell();
    REQUIRE(shell.open("track.sequence"));
    double now = 1000;
    gui::DrawList draw;
    const auto frame = [&] {
        draw.clear();
        shell.frame(draw, now);
        now += 300;
    };
    frame();
    host.touch({hal::TouchEvent::Kind::Down, 680, 207}, now++);
    host.touch({hal::TouchEvent::Kind::Up, 680, 207}, now++);
    frame();
    using enum hal::ControlEvent::Kind;
    for (int i = 0; i < 1 + base::kMidiNotesPerStep; ++i) // the chord, then each note
    {
        host.control({Press, hal::step(2)}, now++);
        host.control({Release, hal::step(2)}, now++);
        frame();
    }
    REQUIRE(shell.strip().model().columns[5].valueText == "C6");
    host.control({Turn, hal::Control::Knob6, 1}, now++);
    frame();
    const auto& pattern = bus.project().scenes[0].patterns[0];
    REQUIRE(pattern.lock(1, 0, model::kNoteSlots[7]));
    CHECK(pattern.lock(1, 0, model::kNoteSlots[7])->value == 25); // a semitone per detent
    CHECK(pattern.lock(1, 0, model::kNoteSlots[6])->value == 21);
    CHECK(pattern.lock(1, 0, model::kNoteSlots[0])->value == 48);
}

TEST_CASE("Every chord GENERATE plays by itself has a name", "[chord-mode][generative]")
{
    namespace harmony = engine::seq::harmony;
    CHECK(ch::symbol({{7, 11, 14, 17, 20}, 7, {}}) == "G7b9");
    CHECK(ch::symbol({{7, 11, 14, 17, 22}, 7, {}}) == "G7#9");
    CHECK(ch::symbol({{0, 3, 7, 10}, 0, {}}) == "Cm7");
    for (const auto& song : harmony::kSongs)
        for (const auto& beat : song)
            for (const auto& bar : beat.bars)
                for (std::size_t tones = 2; tones <= 4; ++tones) // triad, seventh, ninth
                {
                    CAPTURE(static_cast<int>(bar.quality), tones);
                    ch::Shape shape{{bar.root}, bar.root, {}};
                    for (std::size_t i = 0; i < tones; ++i)
                        shape.keys.push_back(bar.root + harmony::kQualities[bar.quality][i]);
                    const auto name = ch::symbol(shape);
                    CHECK(name != "Custom");
                    CHECK(name.size() < 12); // as much as NOTES holds
                }
}
