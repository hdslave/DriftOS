#include "app/GuiHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "domain/Chords.h"
#include "domain/NoteSteps.h"
#include "edit/CommandBus.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/miditrack/ChordView.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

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
    const auto sets = ch::library(text);
    REQUIRE(sets.size() == 3);
    CHECK(sets[1].pads.size() == 8);
    CHECK(sets[2].pads.size() == base::kPads);
    CHECK(sets[1].pads.front().keys == ch::Keys{65, 69, 74});
    CHECK(ch::symbol(sets[1].pads.front()) == "Dm/F");
    CHECK(ch::library("invalid").size() == 1);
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
