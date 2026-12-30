// The Track area's popups (gui/popups/TrackScreenPopups.cpp) in the real shell: each id opens; the lists show the
// app's views (GRID SLICE's count, the LFO destinations, ADD PARAMETER's free slots) and their choices become the
// UiCommands the app's Track area handles; the enum lists write their parameter.
#include "snapshot/Fixture.h"

#include "gui/popups/PluginSelectView.h"
#include "gui/widgets/ModuleCard.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/core/Touch.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/widgets/Dialog.h"
#include "gui/widgets/GridPopup.h"
#include "gui/widgets/ListPopup.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace
{
struct PopupFixture
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<std::string> sent; // "id a b c"
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;

    PopupFixture()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c) {
            sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                           std::to_string(c.c));
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void* {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
        settle();
    }
    ~PopupFixture() { shell.reset(); }
    PopupFixture(const PopupFixture&) = delete;
    PopupFixture& operator= (const PopupFixture&) = delete;

    void settle()
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
    }
    void selector(hal::ControlEvent::Kind kind, int value = 0)
    {
        hal::ControlEvent e;
        e.kind = kind;
        e.control = kind == hal::ControlEvent::Kind::Turn ? hal::Control::Selector : hal::Control::SelectorPush;
        e.value = static_cast<std::int16_t>(value);
        shell->dispatch(e, now);
        settle();
    }
    gui::ListPopup* list() { return dynamic_cast<gui::ListPopup*>(shell->topPopup()); }
};
} // namespace

TEST_CASE("track popups: every id the Track screens open is registered and opens", "[popups]")
{
    PopupFixture fx;
    for (const std::string_view id : {"scale.type", "midi.scale.type", "lfo.shape", "env.setting", "lfo.setting",
                                      "slice.grid", "lfo.destination", "motion.addParameter", "browse.filterType",
                                      "browse.setting", "sampling.discard", "sampling.editList",
                                      "sampling.saveSelection"})
    {
        INFO(id);
        REQUIRE(fx.shell->open(id));
        fx.settle();
        CHECK(fx.shell->popupDepth() == 1);
        fx.shell->back();
        fx.settle();
        CHECK(fx.shell->popupDepth() == 0);
    }
}

TEST_CASE("track popups: BROWSE's SETTING chooses PREVIEW MONITOR and VOLUME and writes both", "[popups][preview]")
{
    PopupFixture fx;
    using Kind = hal::ControlEvent::Kind;
    fx.values.set("browse.previewMonitor", 0, 0.0f);
    fx.values.set("browse.previewVolume", 0, 50.0f);
    REQUIRE(fx.shell->open("browse.setting"));
    fx.settle();
    fx.selector(Kind::Press); // PREVIEW MONITOR, the first row: edit
    fx.selector(Kind::Turn, 1);
    fx.selector(Kind::Press); // HEADPHONES
    CHECK(fx.values.get("browse.previewMonitor", 0) == 1.0f);
    fx.selector(Kind::Turn, 1); // PREVIEW VOLUME
    fx.selector(Kind::Press);
    fx.selector(Kind::Turn, 3);
    fx.selector(Kind::Press);
    CHECK(fx.values.get("browse.previewVolume", 0) == 53.0f);
    CHECK(fx.values.get("browse.previewMonitor", 0) == 1.0f);
    fx.shell->back();
    fx.settle();
    REQUIRE(fx.shell->open("browse.setting")); // opens on the saved choice
    fx.settle();
    fx.selector(Kind::Press);
    fx.selector(Kind::Turn, -1);
    fx.selector(Kind::Press); // back to MASTER + HEADPHONES
    CHECK(fx.values.get("browse.previewMonitor", 0) == 0.0f);
}

TEST_CASE("track popups: GRID SLICE asks before discarding edited points, then sends slice.setCount", "[popups]")
{
    PopupFixture fx;
    gui::screens::SliceView slices;
    const std::array<std::int64_t, 16> starts {};
    slices.starts = starts;
    fx.views["slices"] = &slices;
    REQUIRE(fx.shell->open("slice.grid"));
    fx.settle();
    fx.selector(hal::ControlEvent::Kind::Turn, 1); // from 16, the one it has
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "slice.setCount 0 32 0");

    slices.edited = 0b110; // two moved points: the question first
    REQUIRE(fx.shell->open("slice.grid"));
    fx.settle();
    fx.selector(hal::ControlEvent::Kind::Turn, -1);
    fx.selector(hal::ControlEvent::Kind::Press);
    CHECK(fx.sent.size() == 1);
    REQUIRE(fx.shell->popupDepth() == 1); // "Replace 2 moved cuts?"
    fx.selector(hal::ControlEvent::Kind::Turn, 1); // CANCEL → REPLACE
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 2);
    CHECK(fx.sent[1] == "slice.setCount 0 8 0");
}

TEST_CASE("track popups: GRID SLICE names what it would replace, and only that", "[popups][slice-sound]")
{
    PopupFixture fx;
    gui::screens::SliceView slices;
    const std::array<std::int64_t, 16> starts {};
    slices.starts = starts;
    fx.views["slices"] = &slices;
    // Chooses the row `turn` away from the current count; the question asked, "" = none.
    const auto choose = [&](int turn) -> std::string {
        REQUIRE(fx.shell->open("slice.grid"));
        fx.settle();
        if (turn != 0)
            fx.selector(hal::ControlEvent::Kind::Turn, turn);
        fx.selector(hal::ControlEvent::Kind::Press);
        fx.settle();
        if (fx.shell->popupDepth() == 0)
            return {};
        gui::DrawList dl;
        fx.shell->frame(dl, fx.now += 1000);
        std::string question;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c).starts_with("Replace "))
                question = dl.textOf(c);
        fx.shell->back();
        fx.settle();
        REQUIRE(fx.shell->popupDepth() == 0);
        return question;
    };
    CHECK(choose(1).empty());
    CHECK(fx.sent.size() == 1);
    CHECK(choose(0).empty()); // the same grid
    CHECK(fx.sent.size() == 1);

    slices.colourOverrides = 0b1;
    CHECK(choose(1) == "Replace 1 pad color?");
    CHECK(choose(0).empty()); // the same grid keeps it
    slices.sounds = 0b1110;
    CHECK(choose(1) == "Replace 1 pad color and 3 slice sounds?");
    slices.edited = 0b110;
    CHECK(choose(0) == "Replace 2 moved cuts, 1 pad color and 3 slice sounds?");
    CHECK(fx.sent.size() == 1); // each was cancelled

    // Slice 1's start stays, so nothing is lost: the same count divides the sample again from there.
    slices.edited = 1;
    slices.colourOverrides = slices.sounds = 0;
    CHECK(choose(0).empty());
    REQUIRE(fx.sent.size() == 2);
    CHECK(fx.sent[1] == "slice.setCount 0 16 0");
}

TEST_CASE("track popups: DESTINATION and ADD PARAMETER choose through the app's commands", "[popups]")
{
    PopupFixture fx;
    const std::vector<gui::screens::LfoTarget> targets {{"NONE", -1}, {"PITCH", 7}, {"VOLUME", 3}};
    gui::screens::LfoTargetsView lfo;
    lfo.targets = targets;
    lfo.current = 1;
    lfo.none = false;
    fx.views["lfo.targets"] = &lfo;
    REQUIRE(fx.shell->open("lfo.destination"));
    fx.settle();
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.list()->focusedItem() == 1);
    fx.selector(hal::ControlEvent::Kind::Turn, 1);
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "lfo.setDestination 0 3 0");

    fx.views["lfo.targets2"] = &lfo;
    REQUIRE(fx.shell->open("lfo.destination2"));
    fx.settle();
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 2);
    CHECK(fx.sent[1] == "lfo.setDestination 0 7 1");

    const std::vector<gui::screens::MotionSlot> slots {{0, "track.volume", "MIXER"}, {4, "playback.pitch", "PLAYBACK"}};
    gui::screens::MotionView motion;
    motion.slots = slots;
    motion.lanes = 1; // VOLUME has a lane: only PITCH is offered
    fx.views["motion"] = &motion;
    REQUIRE(fx.shell->open("motion.addParameter"));
    fx.settle();
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 3);
    CHECK(fx.sent[2] == "motion.addLane 0 4 0");
}

TEST_CASE("track popups: SCALE writes its parameter, the leave question sends DISCARD", "[popups]")
{
    PopupFixture fx;
    REQUIRE(fx.shell->open("scale.type"));
    fx.settle();
    fx.selector(hal::ControlEvent::Kind::Turn, 2);
    fx.selector(hal::ControlEvent::Kind::Press);
    CHECK(fx.values.get("scale.type", fx.shell->state().trackScope()) == 2.0f);

    REQUIRE(fx.shell->open("sampling.discard"));
    fx.settle();
    fx.selector(hal::ControlEvent::Kind::Turn, 1); // CANCEL → DISCARD
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "sampling.discard 0 0 0");
}

TEST_CASE("The unsaved recording prompt counts both clicks with and without SHIFT", "[popups][selector-batch]")
{
    using Kind = hal::ControlEvent::Kind;
    using hal::Control;
    const bool shift = GENERATE(false, true);
    PopupFixture fx;
    const auto turn = [&](int detents)
    {
        if (shift)
            fx.shell->dispatch({Kind::Press, Control::Shift, 1}, ++fx.now);
        fx.selector(Kind::Turn, detents);
        if (shift)
            fx.shell->dispatch({Kind::Release, Control::Shift}, ++fx.now);
    };

    REQUIRE(fx.shell->open("sampling.discard"));
    fx.settle();
    turn(2);
    fx.selector(Kind::Press);
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent.front().starts_with("sampling.keep "));
    fx.sent.clear();

    REQUIRE(fx.shell->open("sampling.discard"));
    fx.settle();
    fx.selector(Kind::Turn, 2); // start on SAVE
    turn(-2);
    fx.selector(Kind::Press);
    CHECK(fx.sent.empty()); // CANCEL, with neither the save nor discard command sent
    CHECK(fx.shell->popupDepth() == 0);
}

TEST_CASE("track popups: SAVE… delegates naming to the app and SAVE RECORDING proposes the take's name",
          "[popups][sampling]")
{
    PopupFixture fx;
    const int t = (fx.shell->state().selectedTrack - 1) & (base::kTracks - 1);
    const std::string recording = "REC S01 T01 001", selection = "RE000000";
    fx.views["sampling.recordingName"] = &recording;
    fx.views["sampling.saveName"] = &selection;

    REQUIRE(fx.shell->open("sampling.discard"));
    fx.settle();
    fx.selector(hal::ControlEvent::Kind::Turn, 1); // CANCEL → DISCARD
    fx.selector(hal::ControlEvent::Kind::Turn, 1); // → SAVE…
    fx.selector(hal::ControlEvent::Kind::Press);
    // The app handles sampling.keep and opens the naming prompt. This fixture only records commands.
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent.front() == "sampling.keep " + std::to_string(t) + " 0 0");
    fx.sent.clear();

    // SAVE CHANGES on the edit panel opens the recording dialog directly.
    REQUIRE(fx.shell->open("sampling.saveRecording"));
    fx.settle();
    auto* dialog = dynamic_cast<gui::Dialog*>(fx.shell->topPopup());
    REQUIRE(dialog != nullptr);
    CHECK(dialog->field().text() == "REC S01 T01 001");
    fx.selector(hal::ControlEvent::Kind::Press); // the primary: SAVE & REPLACE
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "sampling.saveRecording.REC S01 T01 001 " + std::to_string(t) + " 0 1");

    // The edit panel's SAVE SELECTION still proposes the stock selection name.
    REQUIRE(fx.shell->open("sampling.saveSelection"));
    fx.settle();
    dialog = dynamic_cast<gui::Dialog*>(fx.shell->topPopup());
    REQUIRE(dialog != nullptr);
    CHECK(dialog->field().text() == selection);
}

TEST_CASE("LFO SHIFT binds the second destination and depth while retaining fine speed", "[popups][lfo2]")
{
    PopupFixture fx;
    const std::vector<gui::screens::LfoTarget> targets {{"NONE", -1}, {"PITCH", 7}};
    gui::screens::LfoTargetsView lfo;
    lfo.targets = targets;
    fx.views["lfo.targets2"] = &lfo;
    REQUIRE(fx.shell->open("track.lfo"));
    fx.settle();
    const auto scope = fx.shell->state().trackScope();
    fx.values.set("lfo.speed", scope, 21.0f);
    fx.shell->dispatch({.kind = hal::ControlEvent::Kind::Press, .control = hal::Control::Shift}, fx.now);
    fx.shell->dispatch({.kind = hal::ControlEvent::Kind::Turn, .control = hal::Control::Knob4, .value = 1}, fx.now);
    fx.shell->dispatch({.kind = hal::ControlEvent::Kind::Turn, .control = hal::Control::Knob5, .value = -5}, fx.now);
    fx.shell->dispatch({.kind = hal::ControlEvent::Kind::Turn, .control = hal::Control::Knob1, .value = 1}, fx.now);
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "lfo.setDestination 0 7 1");
    CHECK(fx.values.get("lfo.depth2", scope) == -5.0f);
    CHECK(fx.values.get("lfo.speed", scope) == Catch::Approx(21.1f));
}

TEST_CASE("LFO SPEED with SYNC off: SYNC's longest values (128, 129) read and turn as the slow end, 127",
          "[popups][lfo]")
{
    for (const float stored : {128.0f, 129.0f})
    {
        INFO("stored " << stored);
        PopupFixture fx;
        REQUIRE(fx.shell->open("track.lfo"));
        fx.settle();
        const auto scope = fx.shell->state().trackScope();
        REQUIRE(fx.values.get("lfo.sync", scope) == 0.0f);
        fx.values.set("lfo.speed", scope, stored);
        fx.settle();
        CHECK(fx.shell->strip().model().columns[0].value == 127.0f); // as it plays: 1/16 Hz
        using Kind = hal::ControlEvent::Kind;
        fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob1, .value = -1}, fx.now);
        CHECK(fx.values.get("lfo.speed", scope) == 126.0f);
    }
}

TEST_CASE("track popups: LFO settings opens ENV DEST and pad aftertouch controls", "[popups][mod-routes]")
{
    PopupFixture fx;
    using Kind = hal::ControlEvent::Kind;
    const std::vector<gui::screens::LfoTarget> targets {{"NONE", -1}, {"PAN", 2}};
    gui::screens::LfoTargetsView view;
    view.targets = targets;
    fx.views["lfo.envelopeTargets"] = &view;
    fx.views["lfo.aftertouchTargets"] = &view;
    REQUIRE(fx.shell->open("lfo.setting"));
    fx.settle();
    fx.selector(Kind::Turn, 3);
    fx.selector(Kind::Press); // ENV DEST
    REQUIRE(fx.shell->popupDepth() == 2);
    REQUIRE(fx.list() != nullptr);
    fx.selector(Kind::Turn, 1);
    fx.selector(Kind::Press);
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "lfo.setDestination 0 2 2");
    fx.selector(Kind::Turn, 3);
    fx.selector(Kind::Press); // AT DEST
    REQUIRE(fx.list() != nullptr);
    fx.selector(Kind::Turn, 1);
    fx.selector(Kind::Press);
    REQUIRE(fx.sent.size() == 2);
    CHECK(fx.sent[1] == "lfo.setDestination 0 2 3");
}

TEST_CASE("track popups: LFO settings shows each destination it opens, read when drawn", "[popups][mod-routes]")
{
    // ENV DEST and AT DEST open a list; their value cell was empty, so the current destination never showed.
    PopupFixture fx;
    const std::vector<gui::screens::LfoTarget> targets {{"NONE", -1}, {"PAN", 2}, {"PITCH", 3}};
    gui::screens::LfoTargetsView envelope, aftertouch;
    envelope.targets = aftertouch.targets = targets;
    aftertouch.current = 1;
    aftertouch.name = "PAN";
    aftertouch.none = false;
    fx.views["lfo.envelopeTargets"] = &envelope;
    fx.views["lfo.aftertouchTargets"] = &aftertouch;
    REQUIRE(fx.shell->open("lfo.setting"));
    fx.settle();
    const auto b = fx.shell->topPopup()->bounds();
    const auto valueBeside = [&](std::string_view label, std::string_view value)
    {
        const gui::DrawCmd* l = nullptr;
        const gui::DrawCmd* v = nullptr;
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == label)
                l = &c;
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == value && c.rect.x > b.x + b.w / 2 &&
                l != nullptr && std::abs(c.rect.y - l->rect.y) < 4)
                v = &c;
        return v != nullptr;
    };
    CHECK(valueBeside("ENV DEST", "NONE"));
    CHECK(valueBeside("AT DEST", "PAN"));
    envelope.current = 2; // a choice made in ENV DEST's list shows on return
    envelope.name = "PITCH";
    envelope.none = false;
    fx.settle();
    CHECK(valueBeside("ENV DEST", "PITCH"));
}

TEST_CASE("track popups: MIDI modulation settings offer live poly pressure", "[popups][mod-routes]")
{
    PopupFixture fx;
    using Kind = hal::ControlEvent::Kind;
    gui::screens::LfoTargetsView view;
    view.midi = true;
    fx.views["lfo.targets"] = &view;
    REQUIRE(fx.shell->open("lfo.setting"));
    fx.settle();
    fx.selector(Kind::Turn, 3); // AT MODE
    fx.selector(Kind::Press);
    fx.selector(Kind::Turn, 2);
    fx.selector(Kind::Press);
    CHECK(fx.values.get("midi.padAftertouchMode", fx.shell->state().trackScope()) == 2.0f);
}

TEST_CASE("track popups: EDIT shows BAR and BPM and runs each edit with one tap, every label whole", "[popups][sampling]")
{
    for (const auto skin : {gui::theme::Skin::Classic, gui::theme::Skin::DriftOS, gui::theme::Skin::Dark, gui::theme::Skin::Light})
    {
        CAPTURE(static_cast<int>(skin));
        PopupFixture fx;
        fx.shell->state().skin = skin;
        const gui::WaveOverview overview {.levels = {}, .frames = 44100};
        gui::screens::SampleViews samples; // a sample on the selected track, so the edits are live
        samples.tracks[static_cast<std::size_t>(fx.shell->state().selectedTrack - 1)] = {&overview, overview.frames};
        gui::screens::SamplingView session;
        session.selection = {0, 0, 44100, 2.18, 111.8, false, true};
        fx.views["samples"] = &samples;
        fx.views["sampling"] = &session;
        const auto drawn = [&](std::string_view text) {
            return std::count_if(fx.dl.commands().begin(), fx.dl.commands().end(), [&](const auto& c) {
                return c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == text;
            });
        };
        const auto open = [&] {
            REQUIRE(fx.shell->open("sampling.editList"));
            fx.settle();
            fx.sent.clear();
        };
        const auto tap = [&](float x, float y) {
            for (const auto phase : {gui::touch::kDown, gui::touch::kUp})
                fx.shell->dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, phase, 0, 0,
                                    static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas)),
                                    static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas))}, fx.now);
            fx.settle();
        };
        open();
        CHECK(drawn("2.18") == 1);
        CHECK(drawn("111.8") == 1);
        CHECK(drawn("BAR  FIXED") == 1); // the one set last
        for (const std::string_view label : {"TRIM TO", "AUTO TRIM", "WHOLE SAMPLE", "FADE IN", "FADE OUT", "SILENCE", "REVERSE",
                                             "SNAP ENDS", "TO ZERO", "PAUL STRETCH", "SLICE", "TO PAD", "SAVE"})
        {
            CAPTURE(label);
            CHECK(drawn(label) == 1);
        }

        // The rotary starts on BAR, as on the stock unit: push takes hold of it, a turn is a quarter, SHIFT a hundredth.
        fx.selector(hal::ControlEvent::Kind::Press);
        fx.selector(hal::ControlEvent::Kind::Turn, 1);
        fx.selector(hal::ControlEvent::Kind::Turn, -1);
        fx.shell->dispatch({hal::ControlEvent::Kind::Press, hal::Control::Shift}, fx.now);
        fx.selector(hal::ControlEvent::Kind::Turn, 2);
        fx.shell->dispatch({hal::ControlEvent::Kind::Release, hal::Control::Shift}, fx.now);
        fx.selector(hal::ControlEvent::Kind::Press);
        fx.selector(hal::ControlEvent::Kind::Turn, 1); // BPM
        fx.selector(hal::ControlEvent::Kind::Press);
        fx.selector(hal::ControlEvent::Kind::Turn, 3);
        CHECK(fx.sent == std::vector<std::string> {"sampling.bars 0 2250 0", "sampling.bars 0 2000 0", "sampling.bars 0 2200 0",
                                                   "sampling.bpm 0 11480 0"});
        fx.shell->dispatch({hal::ControlEvent::Kind::Press, hal::Control::Back}, fx.now); // lets go of BPM
        fx.settle();
        CHECK(fx.shell->popupOpen());
        fx.sent.clear();
        tap(172, 176);  // BAR ÷2
        tap(492, 176);  // BAR +
        tap(1108, 176); // BPM ×2
        CHECK(fx.sent == std::vector<std::string> {"sampling.bars 0 1090 0", "sampling.bars 0 2250 0", "sampling.bpm 0 22360 0"});

        session.selection = {0, 0, 44100, 0.2, 111.8, false, false}; // a guess is not called fixed; − makes nothing longer
        fx.sent.clear();
        fx.settle();
        CHECK(drawn("BAR  FIXED") == 0);
        CHECK(drawn("Set BAR or BPM to sync this track to project tempo") == 1);
        CHECK(drawn("AUTO BPM") == 1);
        tap(1000, 595); // reset is disabled without a manual tempo
        tap(252, 176); // BAR −
        CHECK(fx.sent.empty());

        session.selection = {0, 0, 44100, 0.5, 120.0, true, true, 120.0};
        fx.settle();
        CHECK(drawn("TRACK 01    SOURCE 120.0 BPM") == 1);
        tap(1000, 595);
        CHECK(fx.sent == std::vector<std::string> {"sampling.autoBpm 0 0 0"});

        // One tap, and the panel is out of the way of the result.
        const std::string_view edits[] = {"sampling.trim", "sampling.autoTrim", "sampling.normalize", "sampling.normalizeWhole",
                                          "sampling.fadeIn", "sampling.fadeOut", "sampling.silence", "sampling.reverse",
                                          "sampling.zeroSnap", "sampling.paulStretch"};
        for (int i = 0; i < static_cast<int>(std::size(edits)); ++i)
        {
            CAPTURE(i);
            if (! fx.shell->popupOpen())
                open();
            fx.sent.clear();
            if (i >= 8)
                tap(232 + 204 * static_cast<float>(i - 8), 510);
            else
                tap(258 + 255 * static_cast<float>(i % 4), 286 + 112 * static_cast<float>(i / 4));
            CHECK(fx.sent == std::vector<std::string> {std::string(edits[i]) + " 0 0 0"});
            CHECK_FALSE(fx.shell->popupOpen());
        }

        samples.tracks[0] = {}; // with no sample nothing runs
        open();
        tap(258, 286);
        tap(492, 176);
        fx.selector(hal::ControlEvent::Kind::Turn, 5);
        fx.selector(hal::ControlEvent::Kind::Press);
        CHECK(fx.sent.empty());
        CHECK(fx.shell->popupOpen());
    }
}

TEST_CASE("track popups: SAVE SELECTION proposes a name and sends it on the command id", "[popups]")
{
    PopupFixture fx;
    REQUIRE(fx.shell->open("sampling.saveSelection"));
    fx.settle();
    REQUIRE(fx.shell->popupDepth() == 1);
    fx.selector(hal::ControlEvent::Kind::Press); // the primary: SAVE & REPLACE
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "sampling.saveSelection.SELECTION 0 0 1");
}

TEST_CASE("track popups: SELECT PLUGIN lists NONE and the scanned instruments, then sends plugin.select", "[popups]")
{
    const std::string fonic = GENERATE("Minitonic", "Fonic"); // the plug-in's own name in old and new releases
    PopupFixture fx;
    const std::vector<gui::popups::PluginChoice> plugins {
        {"org.a.bass", "hdslave Bass", "hdslave"},
        {"org.b.pad", "Pad", ""},
        {"com.hdslave.fonic", fonic, "Minitonic"}};
    gui::popups::PluginSelectView view;
    view.plugins = plugins;
    view.current = 1;
    view.currentName = "Pad";
    fx.views["plugin.select"] = &view;
    REQUIRE(fx.shell->open("plugin.select"));
    REQUIRE(fx.sent == std::vector<std::string>{"plugin.scan 0 0 0"});
    fx.settle();
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.list()->focusedItem() == 2); // NONE, Bass, Pad, Fonic
    const auto displays = [&](std::string_view label) {
        return std::any_of(fx.dl.commands().begin(), fx.dl.commands().end(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && fx.dl.textOf(cmd) == label;
        });
    };
    CHECK(displays("Bass \xC2\xB7 hdslave"));
    CHECK(displays("Fonic \xC2\xB7 hdslave x nicokaniak"));
    fx.selector(hal::ControlEvent::Kind::Turn, -1);
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 2);
    CHECK(fx.sent[1] == "plugin.select 0 0 0");

    REQUIRE(fx.shell->open("plugin.select"));
    fx.settle();
    fx.selector(hal::ControlEvent::Kind::Turn, -5);
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 4);
    CHECK(fx.sent[3] == "plugin.select 0 0 -1"); // NONE

    // Nothing found (or still scanning): NONE and a row that cannot be chosen.
    view.plugins = {};
    view.current = -1;
    view.folder = "/data/Plugins";
    REQUIRE(fx.shell->open("plugin.select"));
    fx.settle();
    bool hint = false;
    for (const auto& c : fx.dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == "NO PLUG-INS IN /data/Plugins")
            hint = true;
    CHECK(hint);
    CHECK(fx.list()->focusedItem() == 0); // NONE: the hint row is not a choice
}

TEST_CASE("track popups: SELECT PLUGIN opens on the plug-ins' categories; a card lists its own, BACK returns",
          "[popups][plugin-categories]")
{
    using Kind = hal::ControlEvent::Kind;
    using enum gui::PluginCategory;
    PopupFixture fx;
    const std::vector<gui::popups::PluginChoice> plugins {{"a", "Acid", "", "", "", Mono},
                                                          {"b", "Bongo", "", "", "", Drum},
                                                          {"c", "Choir", "", "", "", Poly},
                                                          {"d", "Drone", "", "", "", Mono},
                                                          {"e", "Else", "", "", "", Other}};
    gui::popups::PluginSelectView view;
    view.plugins = plugins;
    view.current = 3; // Drone
    view.currentName = "Drone";
    fx.views["plugin.select"] = &view;
    fx.shell->state().selectedTrack = 5;
    const auto grid = [&] { return dynamic_cast<gui::GridPopup*>(fx.shell->topPopup()); };
    const auto count = [&](std::string_view text) {
        return std::ranges::count_if(fx.dl.commands(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == text;
        });
    };
    const auto back = [&] {
        fx.shell->dispatch({Kind::Press, hal::Control::Back, 1}, fx.now);
        fx.settle();
    };
    constexpr int kMono = 0, kPoly = 1, kDrum = 2, kOther = 4, kAll = 5; // the cards; 3 = SYNTH + FX has none here

    REQUIRE(fx.shell->open("plugin.select"));
    fx.settle();
    REQUIRE(fx.sent == std::vector<std::string> {"plugin.scan 0 0 0"});
    REQUIRE(grid() != nullptr);
    CHECK(grid()->focusedItem() == kMono); // the category of the track's plug-in
    for (const auto* label : {"MONO SYNTH", "POLY SYNTH", "DRUM SYNTH", "OTHER", "ALL", "2 PLUG-INS", "5 PLUG-INS"})
    {
        INFO(label);
        CHECK(count(label) == 1);
    }
    CHECK(count("1 PLUG-IN") == 3);
    CHECK(count("SYNTH + FX") == 0); // nothing in it: hidden
    // The note stands clear of the title.
    const auto text = [&](std::string_view wanted) {
        const gui::DrawCmd* found = nullptr; // HOME behind the popup comes first
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == wanted)
                found = &c;
        REQUIRE(found != nullptr);
        return *found;
    };
    const auto title = text("SELECT PLUGIN"), note = text("TRACK 5");
    const float gap = note.rect.x - (title.rect.x + snapshot::measure(title.style, "SELECT PLUGIN"));
    CHECK(gap >= 12);
    CHECK(gap <= 20);

    // Its own category opens on the track's plug-in.
    fx.selector(Kind::Press);
    REQUIRE(fx.shell->popupDepth() == 1);
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.list()->rowCount() == 3); // NONE, Acid, Drone
    CHECK(fx.list()->focusedItem() == 2);
    CHECK(count("SELECT PLUGIN \xC2\xB7 MONO SYNTH") == 1);
    CHECK(count("Acid") == 1);
    CHECK(count("Choir") == 0);
    fx.selector(Kind::Turn, -1);
    fx.selector(Kind::Press);
    CHECK(fx.shell->popupDepth() == 0);
    REQUIRE(fx.sent.size() == 2);
    CHECK(fx.sent.back() == "plugin.select 0 4 0"); // its place in the whole list

    // Another category opens on its first plug-in; BACK returns to its card, and BACK there closes the picker.
    REQUIRE(fx.shell->open("plugin.select"));
    fx.settle();
    fx.selector(Kind::Turn, 2);
    REQUIRE(grid() != nullptr);
    CHECK(grid()->focusedItem() == kDrum);
    fx.selector(Kind::Press);
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.list()->rowCount() == 2);
    CHECK(fx.list()->focusedItem() == 1);
    back();
    REQUIRE(grid() != nullptr);
    CHECK(fx.shell->popupDepth() == 1);
    CHECK(grid()->focusedItem() == kDrum);
    fx.selector(Kind::Turn, 1);
    CHECK(grid()->focusedItem() == kOther);
    back();
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(fx.sent.back() == "plugin.scan 0 0 0"); // nothing chosen

    // ALL is the whole list; NONE is the first row of every list.
    REQUIRE(fx.shell->open("plugin.select"));
    fx.settle();
    fx.selector(Kind::Turn, -1);
    REQUIRE(grid() != nullptr);
    CHECK(grid()->focusedItem() == kAll);
    fx.selector(Kind::Press);
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.list()->rowCount() == 6);
    CHECK(fx.list()->focusedItem() == 4); // Drone
    fx.selector(Kind::Turn, -9);
    fx.selector(Kind::Press);
    CHECK(fx.sent.back() == "plugin.select 0 4 -1");

    // The choice stays with the track the picker was opened for.
    REQUIRE(fx.shell->open("plugin.select"));
    fx.settle();
    fx.shell->state().selectedTrack = 9;
    fx.selector(Kind::Turn, 1);
    REQUIRE(grid() != nullptr);
    CHECK(grid()->focusedItem() == kPoly);
    CHECK(count("TRACK 5") >= 1);
    fx.selector(Kind::Press);
    fx.selector(Kind::Press);
    CHECK(fx.sent.back() == "plugin.select 0 4 2");
    fx.shell->state().selectedTrack = 5;

    // No plug-in on the track: the first card, whose list opens on a plug-in with NONE marked.
    view.current = -1;
    view.currentName = {};
    REQUIRE(fx.shell->open("plugin.select"));
    fx.settle();
    REQUIRE(grid() != nullptr);
    CHECK(grid()->focusedItem() == kMono);
    fx.selector(Kind::Press);
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.list()->focusedItem() == 1);
    back();
    back();

    // One category has nothing to sort: the list alone, and BACK closes it.
    view.plugins = std::span(plugins).first(1);
    REQUIRE(fx.shell->open("plugin.select"));
    fx.settle();
    REQUIRE(fx.list() != nullptr);
    CHECK(count("SELECT PLUGIN") >= 1);
    back();
    CHECK(fx.shell->popupDepth() == 0);
}

TEST_CASE("track menu: a PLUGIN track shows its instrument and SELECT PLUGIN", "[popups][trackmenu]")
{
    PopupFixture fx;
    const std::vector<gui::popups::PluginChoice> plugins {{"org.b.pad", "Pad", ""}};
    gui::popups::PluginSelectView view;
    view.plugins = plugins;
    view.current = 0;
    view.currentName = "Pad";
    fx.views["plugin.select"] = &view;
    fx.values.set("track.type", fx.shell->state().trackScope(), 4);
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    CHECK(fx.sent.empty());
    std::vector<std::string> texts;
    for (const auto& c : fx.dl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            texts.emplace_back(fx.dl.textOf(c));
    const auto has = [&](std::string_view t) { return std::find(texts.begin(), texts.end(), t) != texts.end(); };
    CHECK(has("PLUGIN : Pad"));
    CHECK(has("SELECT PLUGIN"));
    CHECK(has("DEVICE CHAIN"));
    CHECK(has("ADD"));
    CHECK_FALSE(has("FX1 : NONE"));
    CHECK(has("PLUG"));
    // Opened with the focus on SELECT PLUGIN: a push opens the list.
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.list()->focusedItem() == 1);
}

TEST_CASE("track menu: a PLUGIN track's PLUGIN card shows an instrument and NOTE keeps the keyboard", "[popups][trackmenu]")
{
    const auto inside = [](const gui::DrawCmd& c, gui::RectF t) {
        return c.rect.x >= t.x && c.rect.y >= t.y && c.rect.right() <= t.right() && c.rect.bottom() <= t.bottom();
    };
    for (const bool loaded : {true, false})
    {
        CAPTURE(loaded);
        PopupFixture fx;
        const std::vector<gui::popups::PluginChoice> plugins {{"org.b.pad", "Pad", ""}};
        gui::popups::PluginSelectView view;
        view.plugins = plugins;
        if (loaded)
        {
            view.current = 0;
            view.currentName = "Pad";
        }
        fx.views["plugin.select"] = &view;
        fx.values.set("track.type", fx.shell->state().trackScope(), 4);
        REQUIRE(fx.shell->open("track.menu"));
        fx.settle();
        const auto& cmds = fx.dl.commands();
        const auto& p = gui::theme::palette(fx.shell->state().skin);
        // The first card (NOTE) and the second (PLUGIN): their thumbnails, 8 lpx inside, from 42 lpx under the top
        // to 10 lpx above the foot.
        const auto well = [](int slot) {
            const auto r = gui::ModuleCard::rect(slot, true);
            return gui::RectF {r.x + 8, r.y + 42, r.w - 16, r.h - 52};
        };
        const auto note = well(0), plugin = well(1);
        // A keyboard's seven white keys (as tall as the thumbnail less 28): on NOTE, not on PLUGIN.
        const auto keys = [&](gui::RectF t) {
            return std::count_if(cmds.begin(), cmds.end(), [&](const auto& c) {
                return c.op == gui::DrawCmd::Op::Fill && inside(c, t) && c.rect.h == t.h - 28;
            });
        };
        CHECK(keys(note) == 7);
        CHECK(keys(plugin) == 0);
        // PLUGIN's plug symbol, on a 92-unit grid scaled to its thumbnail (edges on whole pixels): its body (44 x 40
        // units) in the track's colour with a plug-in, text-3 without; nothing of it in the track's colour without.
        const float unit = plugin.h / 92;
        const auto near = [](float a, float b) { return std::abs(a - b) <= 1; };
        const auto grey = [&](std::uint32_t argb) { return argb == p.text1 || argb == p.text2 || argb == p.text3; };
        int bodies = 0, coloured = 0;
        for (const auto& c : cmds)
        {
            if (! inside(c, plugin) || (c.rect.x == plugin.x && c.rect.y == plugin.y)) // not the well itself
                continue;
            if (c.op == gui::DrawCmd::Op::Fill && near(c.rect.w, 44 * unit) && near(c.rect.h, 40 * unit) &&
                (loaded ? ! grey(c.argb) : c.argb == p.text3))
                ++bodies;
            if (c.op == gui::DrawCmd::Op::Fill && ! grey(c.argb))
                ++coloured;
        }
        CHECK(bodies == 1);
        if (loaded)
            CHECK(coloured >= 5);
        else
            CHECK(coloured == 0);
    }
}

TEST_CASE("track popups: AMP ENVELOPE's SETTING in 2000 MODE edits velocity depths instead of curves",
          "[popups][mode2000]")
{
    PopupFixture fx;
    using Kind = hal::ControlEvent::Kind;
    const auto scope = fx.shell->state().trackScope();
    REQUIRE(fx.shell->open("env.setting"));
    fx.settle();
    fx.selector(Kind::Press); // 2000 MODE OFF: the first row, ATTACK CURVE, edits
    fx.selector(Kind::Turn, 1);
    fx.selector(Kind::Press);
    CHECK(fx.values.get("env.attackCurve", scope) == 1.0f);
    fx.shell->back();
    fx.settle();

    fx.values.set("env.attackCurve", scope, 0);
    fx.values.set("project.mode2000", scope, 1);
    REQUIRE(fx.shell->open("env.setting"));
    fx.settle();
    const float retrigger = fx.values.get("env.retrigger", scope);
    fx.selector(Kind::Press); // VELO > ATTACK
    fx.selector(Kind::Turn, 12);
    fx.selector(Kind::Press);
    CHECK(fx.values.get("env.velocityToAttack", scope) == 12);
    fx.selector(Kind::Turn, 1);
    fx.selector(Kind::Press); // VELO > LEVEL
    fx.selector(Kind::Turn, -18);
    fx.selector(Kind::Press);
    CHECK(fx.values.get("env.velocityToLevel", scope) == 82);
    fx.selector(Kind::Turn, 1); // RETRIGGER
    fx.selector(Kind::Press);
    fx.selector(Kind::Turn, 1);
    fx.selector(Kind::Press);
    CHECK(fx.values.get("env.retrigger", scope) != retrigger);
    CHECK(fx.values.get("env.attackCurve", scope) == 0.0f);
    CHECK(fx.values.get("env.releaseCurve", scope) == 0.0f);
}
