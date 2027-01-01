// The physical UI in the application: GuiHost::control → app::SurfaceHost → surface::InputRouter, with the real GUI
// shell and its screens. The chords open the real screens (with their breadcrumb parent), the capture masks hand the
// screens their keys, and the status row follows REC and the MUTE key.
#include "app/GuiHost.h"
#include "app/EngineHost.h"
#include "app/SurfaceHost.h"
#include "app/UiSync.h"
#include "app/SettingsValues.h"
#include "app/UtilitySync.h"

#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/popups/PadPicker.h"
#include "gui/render/DrawList.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/Progress.h"
#include "gui/widgets/PianoKeyboard.h"
#include "gui/widgets/ScaleMap.h"
#include "model/BarMode.h"
#include "model/Project.h"
#include "model/RibbonLaw.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

using hal::Control;
using Kind = hal::ControlEvent::Kind;

namespace
{
struct Rig
{
    edit::CommandBus bus;
    app::GuiHost gui;
    explicit Rig(const app::AppContext& ctx = {}) : gui(bus, nullptr, "", {}, ctx) {}
    double now = 1000.0;
    void ev(Kind k, Control c, int v = 100)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(v);
        e.source = hal::kSourceKeyboard;
        gui.control(e, now);
        now += 10;
    }
    void tap(Control c)
    {
        ev(Kind::Press, c);
        ev(Kind::Release, c, 0);
    }
    void shiftTap(Control c)
    {
        ev(Kind::Press, Control::Shift);
        tap(c);
        ev(Kind::Release, Control::Shift, 0);
    }
    void screenTouch(float x, float y, int phase)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = Control::Screen;
        e.x = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
        e.y = static_cast<std::int16_t>(y / gui::touch::kToCanvas);
        e.value = static_cast<std::int16_t>(phase);
        gui.control(e, now);
    }
    void touch(float x, float y)
    {
        screenTouch(x, y, gui::touch::kDown);
        now += 10;
        screenTouch(x, y, gui::touch::kUp);
    }
    std::string_view screen() { return gui.shell().current().id; }
    bool frame() { return gui.surface().frame(now, nullptr); }
};
} // namespace

TEST_CASE("surface in the app: chords open the screens, BACK returns where the user came from while breadcrumbs keep structure")
{
    Rig r;
    r.frame();
    CHECK(r.screen() == "home");
    r.shiftTap(Control::Scene);
    CHECK(r.screen() == "sceneManager");
    r.shiftTap(Control::Scene);
    CHECK(r.screen() == "home");
    r.shiftTap(Control::PadModeTrack);
    CHECK(r.screen() == "sampling.live");
    REQUIRE(r.gui.shell().navigator().breadcrumb().size() == 3);
    CHECK(r.gui.shell().navigator().breadcrumb()[1] == "TRACK MENU");
    r.tap(Control::Back);
    CHECK(r.screen() == "home");
    REQUIRE(r.gui.shell().open("mixer"));
    r.tap(Control::PadModeScale);
    r.shiftTap(Control::PadModeScale);
    CHECK(r.screen() == "track.playback.setScale");
    REQUIRE(r.gui.shell().navigator().breadcrumb().size() == 4);
    CHECK(r.gui.shell().navigator().breadcrumb()[2] == "PLAYBACK");
    r.tap(Control::Back);
    CHECK(r.screen() == "mixer");
    r.shiftTap(Control::StripHold); // SHIFT + HOLD toggles GENERATE from any screen
    CHECK(r.screen() == "track.generate");
    r.shiftTap(Control::StripHold);
    CHECK(r.screen() == "mixer");
}

TEST_CASE("surface in the app: SCENE BPM ASK questions a scene chosen with the step keys", "[scene-bpm]")
{
    app::SettingsValues settings;
    settings.set("scene.bpmPolicy", 0, 1);
    app::AppContext ctx;
    ctx.settings = &settings;
    Rig r(ctx);
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    p->scenes[2].bpm = 90.0;
    r.bus.replaceProject(std::move(p));
    r.frame();
    const auto choose = [&] { // SCENE, scene 3, pattern 2
        r.tap(Control::Scene);
        r.tap(Control::Step3);
        r.tap(Control::Step2);
        r.tap(Control::Scene);
    };
    const auto& s = r.bus.project().settings;
    choose();
    REQUIRE(r.gui.shell().popupOpen());
    CHECK(s.currentScene == 0);
    r.tap(Control::Back);
    CHECK_FALSE(r.gui.shell().popupOpen());
    CHECK(s.currentScene == 0);
    choose();
    REQUIRE(r.gui.shell().popupOpen());
    r.tap(Control::SelectorPush); // USE 90.0, the default
    CHECK_FALSE(r.gui.shell().popupOpen());
    CHECK(r.bus.project().settings.currentScene == 2);
    CHECK(r.bus.project().settings.currentPattern == 1);
    CHECK(r.bus.project().settings.tempo == 90.0);
}

TEST_CASE("surface in the app: SHIFT + BACK leaves a clean project and confirms unsaved edits")
{
    int exits = 0;
    app::AppContext ctx;
    ctx.exitToBootmenu = [&] { ++exits; };
    Rig r(ctx);
    r.frame();
    const auto hold = [&](Control key) {
        r.ev(Kind::Press, Control::Shift);
        r.ev(Kind::Press, key);
        r.now += 2000;
        r.frame();
        r.ev(Kind::Release, key, 0);
        r.ev(Kind::Release, Control::Shift, 0);
    };
    r.gui.shell().setCaution("test", "Caution");
    r.touch((gui::layout::notifyX0 + gui::layout::notifyX1) / 2, gui::layout::statusH / 2);
    REQUIRE(r.gui.shell().popupOpen());
    r.tap(Control::Back);
    REQUIRE_FALSE(r.gui.shell().popupOpen());
    CHECK(exits == 0);
    r.bus.checkpoint();
    hold(Control::Back);
    CHECK(exits == 1);
    CHECK_FALSE(r.gui.shell().popupOpen());

    r.tap(Control::Step1);
    REQUIRE(r.bus.dirty());
    hold(Control::Back);
    REQUIRE(r.gui.shell().popupOpen());
    r.tap(Control::SelectorPush); // CANCEL has focus
    CHECK_FALSE(r.gui.shell().popupOpen());
    CHECK(exits == 1);
    hold(Control::UsbStop);
    REQUIRE(r.gui.shell().popupOpen());
    r.tap(Control::Back);
    CHECK_FALSE(r.gui.shell().popupOpen());
    CHECK(exits == 1);
    hold(Control::Back);
    REQUIRE(r.gui.shell().popupOpen());
    r.ev(Kind::Turn, Control::Selector, 1);
    r.tap(Control::SelectorPush);
    CHECK_FALSE(r.gui.shell().popupOpen());
    CHECK(exits == 2);
    CHECK(r.bus.dirty()); // the handoff owns autosave, no implicit SAVE

    REQUIRE(r.gui.shell().command({"system.exitBootmenu"}));
    REQUIRE(r.gui.shell().popupOpen());
    REQUIRE(r.gui.shell().command({"live.arm", 0, 3}));
    r.ev(Kind::Turn, Control::Selector, 1);
    r.tap(Control::SelectorPush);
    CHECK(exits == 2); // the live take started after the question opened
    r.bus.checkpoint();
    hold(Control::Back);
    CHECK_FALSE(r.gui.shell().popupOpen());
    CHECK(exits == 2); // a clean project can still have an armed take
}

TEST_CASE("surface in the app: SHIFT + BACK rechecks recording after the last input in the batch")
{
    bool requested = false;
    app::AppContext ctx;
    ctx.exitToBootmenu = [&] { requested = true; };
    Rig r(ctx);
    r.frame();
    r.bus.checkpoint();
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Press, Control::Back);
    r.now += 2000;
    r.frame();
    REQUIRE(requested);
    REQUIRE(r.gui.allowBootmenuExit());
    REQUIRE(r.gui.shell().command({"live.arm", 0, 3}));
    CHECK_FALSE(r.gui.allowBootmenuExit());
}

TEST_CASE("surface in the app: SHIFT + BACK without a launcher triggers undo instead of navigating")
{
    Rig r;
    r.frame();
    CHECK_FALSE(r.gui.allowBootmenuExit());
    r.tap(Control::Step1);
    REQUIRE(r.bus.project().scenes[0].patterns[0].cells[0][0].trig == model::Trig::Full);
    r.shiftTap(Control::Scene);
    CHECK(r.screen() == "sceneManager");
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Press, Control::Back);
    r.now += 2500;
    r.frame();
    r.ev(Kind::Release, Control::Back, 0);
    r.ev(Kind::Release, Control::Shift, 0);
    CHECK(r.screen() == "sceneManager");
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][0].trig == model::Trig::Off);
    CHECK_FALSE(r.gui.shell().popupOpen());
}

TEST_CASE("surface in the app: a PLAY pad keeps the selected track, TRACK mode's selects; pads mute, REC and the "
          "MUTE key reach the status row",
          "[play-keeps-track]")
{
    Rig r;
    r.tap(Control::Pad4);
    CHECK(r.gui.shell().state().selectedTrack == 1); // PLAY: the pad plays, the selection stays (as on the unit)
    r.tap(Control::PadModeTrack);
    r.tap(Control::Pad4);
    CHECK(r.gui.shell().state().selectedTrack == 4);
    r.tap(Control::PadModeTrack); // off: PLAY
    r.tap(Control::Pad6);
    CHECK(r.gui.shell().state().selectedTrack == 4);
    r.tap(Control::PadModeMute);
    r.tap(Control::Pad2);
    CHECK(r.bus.project().scenes[0].tracks[1].mute);
    CHECK(r.frame()); // input since the last frame: GuiHost draws
    CHECK_FALSE(r.frame());
    CHECK(r.gui.shell().state().padMuteView == gui::UiState::PadMuteView::Mute);
    r.tap(Control::Rec);
    r.frame();
    CHECK(r.gui.shell().state().recArmed);
}

TEST_CASE("surface in the app: SCENE MANAGER gets the pads but only TRACK mode's move the selection",
          "[play-keeps-track]")
{
    Rig r;
    REQUIRE(r.gui.shell().open("sceneManager"));
    r.frame();
    REQUIRE(r.screen() == "sceneManager");
    auto& st = r.gui.shell().state();
    const double before = st.tracks[5].lastHitMs;
    r.now += 10;
    r.tap(Control::Pad6);
    r.frame();
    CHECK(st.tracks[5].lastHitMs > before); // the screen had the pad (its SEQ. and TRACK tabs pick their track)
    CHECK(st.selectedTrack == 1);           // PLAY: the selection stays
    CHECK(r.screen() == "sceneManager");
    r.tap(Control::PadModeTrack);
    r.tap(Control::Pad6);
    r.frame();
    CHECK(st.selectedTrack == 6);
    CHECK(r.screen() == "sceneManager");
}

// No engine here: the silence and the missing hit flash are test_input_router's ([track-select]), over a real engine.
TEST_CASE("surface in the app: TRACK MODE SILENT: TRACK + pad selects and keeps the screen and the pad mode",
          "[track-select]")
{
    Rig r;
    const auto mode = [&r] { return r.gui.surface().router().pads().mode(); };
    CHECK_FALSE(r.gui.surface().router().options().silentTrack); // UTILITY › PADS › TRACK MODE: STANDARD
    r.ev(Kind::Press, Control::PadModeTrack);
    CHECK(mode() == domain::PadMode::Track); // the stock TRACK key: on its press
    r.ev(Kind::Release, Control::PadModeTrack, 0);
    r.tap(Control::PadModeTrack);
    REQUIRE(mode() == domain::PadMode::Play);
    auto& values = r.gui.shell().values();
    REQUIRE(values.spec("pads.trackMode") != nullptr);
    values.set("pads.trackMode", 0, 1); // SILENT
    r.now += 1000;                      // the settings are read every 250 ms
    r.frame();
    REQUIRE(r.gui.surface().router().options().silentTrack);
    REQUIRE(r.gui.shell().open("track.menu"));
    r.tap(Control::PadModeScale);
    REQUIRE(mode() == domain::PadMode::Scale);
    r.ev(Kind::Press, Control::PadModeTrack);
    r.tap(Control::Pad7);
    r.tap(Control::Pad9);
    r.ev(Kind::Release, Control::PadModeTrack, 0);
    r.frame();
    CHECK(r.screen() == "track.menu");
    CHECK(r.gui.shell().state().selectedTrack == 9);
    CHECK(mode() == domain::PadMode::Scale);
}

TEST_CASE("surface in the app: on SAMPLING/EDIT the pads never record or select, TRACK mode ends and only REC records",
          "[track-select][sampling]")
{
    const bool silent = GENERATE(false, true);
    CAPTURE(silent);
    Rig r;
    const auto mode = [&r] { return r.gui.surface().router().pads().mode(); };
    const auto sampling = [&r] {
        return static_cast<const gui::screens::SamplingView*>(r.gui.router().view("sampling"));
    };
    const auto recorded = [&] {
        const auto* v = sampling();
        return v != nullptr && v->hub != nullptr && v->hub->ring.capacity() > 0; // the first REC's ring
    };
    const auto selected = [&r] { return r.gui.shell().state().selectedTrack; };
    r.gui.shell().values().set("pads.trackMode", 0, silent ? 1 : 0);
    r.now += 1000; // the settings are read every 250 ms
    r.frame();
    r.tap(Control::PadModeTrack);
    r.tap(Control::Pad9);
    REQUIRE(mode() == domain::PadMode::Track);
    REQUIRE(selected() == 9);
    REQUIRE(r.gui.shell().open("track.menu"));
    r.frame();
    CHECK(mode() == domain::PadMode::Track); // TRACK MENU keeps it
    REQUIRE(r.gui.shell().open("sampling.edit"));
    r.frame();
    CHECK(mode() == domain::PadMode::Play);
    for (const auto key : {Control::Count, Control::PadModeTrack, Control::Shift, Control::PadModeMute,
                           Control::PadModeScale})
    {
        CAPTURE(static_cast<int>(key));
        if (key != Control::Count)
            r.ev(Kind::Press, key);
        r.tap(Control::Pad5);
        r.tap(Control::Pad9); // the screen's own track: it dropped a take once
        if (key != Control::Count)
            r.ev(Kind::Release, key, 0);
        r.frame();
        CHECK(r.screen() == "sampling.edit");
        CHECK(selected() == 9);
        CHECK_FALSE(recorded());
    }
    r.tap(Control::PadModeScale); // PLAY again
    REQUIRE(mode() == domain::PadMode::Play);

    // The EDIT list, and TO PAD, which takes the pads: TRACK does nothing behind them either.
    int picked = -1;
    for (const bool toPad : {false, true})
    {
        CAPTURE(toPad);
        if (toPad)
            REQUIRE(r.gui.shell().showPopup(gui::popups::padPicker(
                        {.title = "SELECTION TO PAD", .source = 9, .onPick = [&picked](int pad) { picked = pad; }})) !=
                    nullptr);
        else
            REQUIRE(r.gui.shell().open("sampling.editList"));
        r.tap(Control::PadModeTrack);
        CHECK(mode() == domain::PadMode::Play);
        r.tap(Control::Pad5);
        r.frame();
        CHECK(mode() == domain::PadMode::Play);
        CHECK(selected() == 9);
        CHECK_FALSE(recorded());
        if (r.gui.shell().popupOpen())
            r.tap(Control::Back);
        REQUIRE_FALSE(r.gui.shell().popupOpen());
        REQUIRE(r.screen() == "sampling.edit");
    }
    CHECK(picked == 4); // TO PAD took its pad

    r.tap(Control::Rec); // the control: the panel's REC is the screen's
    r.frame();
    CHECK(recorded());
    CHECK(selected() == 9);
    r.tap(Control::Pad5); // a take runs: the pads still only play
    r.tap(Control::Pad9);
    r.frame();
    REQUIRE(recorded());
    CHECK(selected() == 9);
}

TEST_CASE("surface in the app: panel pad pressure reaches the audio engine and clears on release", "[mod-routes]")
{
    edit::CommandBus bus;
    app::EngineHost engine(2, 0, 44100.0);
    app::GuiHost gui(bus, &engine, {});
    const auto pad = [&](Kind kind, std::int16_t value) {
        gui.control({.kind = kind, .control = Control::Pad1, .value = value, .source = hal::kSourcePanel}, 1000.0);
        engine.engine().processBlock();
    };
    pad(Kind::Press, 110);
    pad(Kind::Pressure, 83);
    CHECK(engine.engine().router().padPressure()[0] == 83);
    pad(Kind::Release, 0);
    CHECK(engine.engine().router().padPressure()[0] == 0);
}

TEST_CASE("surface in the app: a pad plays at its hit's velocity, on both pad paths; there is no machine-wide PAD VELOCITY")
{
    // As on the stock unit (OS 1.6), each track decides with its TRACK SETTING VELOCITY whether its sound follows the
    // hit; the pads always pass the hit's velocity on. A pads.velocity saved by an older DriftOS changes nothing.
    const bool direct = GENERATE(false, true);
    CAPTURE(direct);
    edit::CommandBus bus;
    app::EngineHost engine(2, 0, 44100.0);
    app::GuiHost gui(bus, &engine, {});
    double now = 1000.0;
    gui.surface().frame(now, nullptr); // reads the UTILITY settings
    gui.surface().router().setDirectPads(direct);
    const auto hit = [&](std::int16_t velocity) {
        if (direct)
            engine.triggers().padHit(base::PadIndex::fromNumber(1), velocity, 0);
        gui.control({.kind = Kind::Press, .control = Control::Pad1, .value = velocity, .source = hal::kSourcePanel},
                    now += 10.0);
        engine.engine().processBlock();
        int played = -1;
        for (const auto& e : engine.engine().router().blockEvents())
            if (e.kind == engine::notes::NoteKind::On && e.source == engine::notes::NoteSource::Pad && e.track == 0)
                played = e.velocity;
        if (direct)
            engine.triggers().padRelease(base::PadIndex::fromNumber(1), 0);
        gui.control({.kind = Kind::Release, .control = Control::Pad1, .value = 0, .source = hal::kSourcePanel},
                    now += 10.0);
        engine.engine().processBlock();
        return played;
    };

    auto& values = gui.shell().values();
    CHECK(values.spec("pads.velocity") == nullptr); // no UTILITY row
    CHECK(hit(40) == 40);
    CHECK(hit(120) == 120);

    values.set("pads.velocity", 0, 0); // what an older DriftOS saved for PAD VELOCITY OFF
    gui.surface().frame(now += 1000.0, nullptr);
    CHECK(hit(40) == 40);
}

TEST_CASE("surface in the app: UTILITY's MUTE LED BRIGHTNESS lights a muted pad at its level")
{
    Rig r;
    r.tap(Control::PadModeMute);
    r.tap(Control::Pad2); // mute track 2
    r.frame();
    const auto pad2 = [&r] {
        surface::LampFrame f;
        r.gui.surface().router().lamps(f, {}, r.now);
        return f[Control::Pad2];
    };
    CHECK(r.gui.surface().router().options().mutedPadLevel == 0); // OFF by default: the muted pad is dark
    CHECK(pad2().mode == surface::LampMode::Off);
    auto& values = r.gui.shell().values();
    REQUIRE(values.spec("lamps.mutedBrightness") != nullptr);
    values.set("lamps.mutedBrightness", 0, 3); // MEDIUM
    r.now += 1000;                             // the settings are read every 250 ms
    r.frame();
    CHECK(r.gui.surface().router().options().mutedPadLevel == surface::mutedPadLevel(3));
    CHECK(pad2().mode == surface::LampMode::Level);
    CHECK(pad2().level == surface::mutedPadLevel(3));
    values.set("lamps.mutedBrightness", 0, 0);
    r.now += 1000;
    r.frame();
    CHECK(pad2().mode == surface::LampMode::Off);
}

// SLICE PAD COLOR (UTILITY › PADS & STRIP): TRACK COLOR by default, as stock; PER SLICE reaches the surface on the next
// settings read and changes no project data.
TEST_CASE("surface in the app: UTILITY's SLICE PAD COLOR reaches the surface", "[slice][colour]")
{
    Rig r;
    auto& values = r.gui.shell().values();
    REQUIRE(values.spec("lamps.slicePadColour") != nullptr);
    CHECK(values.get("lamps.slicePadColour", 0) == 1); // TRACK COLOR
    r.frame();
    CHECK(r.gui.surface().router().options().sliceTrackColour);
    r.bus.checkpoint();
    values.set("lamps.slicePadColour", 0, 0); // PER SLICE
    r.now += 1000;                            // the settings are read every 250 ms
    r.frame();
    CHECK_FALSE(r.gui.surface().router().options().sliceTrackColour);
    CHECK_FALSE(r.bus.dirty());
    values.set("lamps.slicePadColour", 0, 1);
    r.now += 1000;
    r.frame();
    CHECK(r.gui.surface().router().options().sliceTrackColour);
}

// PAD PALETTE (UTILITY › PADS & STRIP): STOCK by default; another set reaches the pads on the next settings read and
// changes no project data.
TEST_CASE("surface in the app: UTILITY's PAD PALETTE reaches the pads", "[colour]")
{
    Rig r;
    auto& values = r.gui.shell().values();
    REQUIRE(values.spec("lamps.padPalette") != nullptr);
    CHECK(values.get("lamps.padPalette", 0) == 0); // STOCK
    const auto pad2 = [&r] {
        r.now += 1000; // the settings are read every 250 ms
        r.frame();
        surface::LampFrame f;
        r.gui.surface().router().lamps(f, {}, r.now);
        return f[Control::Pad2].rgb;
    };
    r.bus.checkpoint();
    CHECK(pad2() == surface::ledColour(1).rgb);
    for (const auto palette : {surface::PadPalette::Soft, surface::PadPalette::Amber, surface::PadPalette::Stock})
    {
        values.set("lamps.padPalette", 0, static_cast<float>(palette));
        CHECK(pad2() == surface::ledColour(1, palette).rgb);
    }
    // Every set has a name in UTILITY.
    CHECK(static_cast<int>(values.spec("lamps.padPalette")->maxValue) == surface::kPadPalettes - 1);
    CHECK_FALSE(r.bus.dirty());
}

// PAD TRIG FLASH follows the saved preference without editing the project.
TEST_CASE("surface in the app: UTILITY's PAD TRIG FLASH reaches the surface", "[trig-flash]")
{
    Rig r;
    auto& values = r.gui.shell().values();
    REQUIRE(values.spec("lamps.trigFlash") != nullptr);
    CHECK(values.get("lamps.trigFlash", 0) == 1);
    r.frame();
    CHECK(r.gui.surface().router().options().trigFlash);
    r.bus.checkpoint();
    for (bool on : {false, true})
    {
        values.set("lamps.trigFlash", 0, on ? 1.0f : 0.0f);
        r.now += 1000; // the settings are read every 250 ms
        r.frame();
        CHECK(r.gui.surface().router().options().trigFlash == on);
        CHECK_FALSE(r.bus.dirty());
    }
}

TEST_CASE("surface in the app: MOTION STEP LEDS only switches the dim white step markers", "[motion]")
{
    Rig r;
    auto& host = r.gui.surface();
    auto& values = r.gui.shell().values();
    const auto lamps = [&](int play = -1) {
        surface::LampFrame f;
        host.router().lamps(f, {.playing = play >= 0, .playStep = play}, r.now);
        return f;
    };
    using surface::LampMode;
    constexpr auto white = surface::lampcolour::white;
    REQUIRE(host.performer().setPatternLength(0, 0, 32));
    values.set("track.motionRec", 0, 1);
    REQUIRE(host.recorder().recordMotion(0, 0, 0, "track.pan", 0.875, 10));
    REQUIRE(host.recorder().recordMotion(0, 0, 0, "track.pan", 3, 20));
    REQUIRE(host.recorder().recordMotion(0, 0, 0, "track.pan", 31.5, 30));
    REQUIRE(host.recorder().recordMotion(0, 1, 0, "track.pan", 6, 40)); // another pattern
    r.frame();
    values.set("track.motionRec", 0, 0); // the recording remains
    const auto recorded = r.bus.project().scenes[0].tracks[0].motion;
    values.setLock("playback.pitch", 0, 2, -4);
    REQUIRE(host.performer().setStepTrigger(0, 0, 0, 2, true, 3)); // PARAM
    r.tap(Control::Step4); // recorded movement and a FULL trigger
    REQUIRE(host.performer().setStepTrigger(0, 0, 0, 4, true, 2)); // HALF
    r.tap(Control::Step6);
    values.setLock("playback.pitch", 0, 6, 2); // a locked trigger pulses
    r.bus.checkpoint();

    REQUIRE(values.spec("lamps.motionSteps") != nullptr);
    CHECK(values.get("lamps.motionSteps", 0) == 0);
    const auto off = lamps();
    for (auto key : {Control::Step1, Control::Step2, Control::Step3})
        CHECK(off[key].mode == LampMode::Off);
    CHECK(off[Control::Step4].mode == LampMode::On);
    CHECK(off[Control::Step4].rgb != white);
    CHECK(off[Control::Step5].mode == LampMode::Dim);
    CHECK(off[Control::Step6].mode == LampMode::Pulse);
    CHECK(lamps(0)[Control::Step1] == surface::LampState {LampMode::On, white});

    values.set("lamps.motionSteps", 0, 1);
    r.frame();
    const auto on = lamps();
    for (auto key : {Control::Step1, Control::Step2, Control::Step3})
        CHECK(on[key] == surface::LampState {LampMode::Dim, white});
    for (int k = 4; k <= 16; ++k)
        CHECK(on[hal::step(k)] == off[hal::step(k)]);
    CHECK(lamps(0)[Control::Step1] == surface::LampState {LampMode::On, white});
    CHECK_FALSE(r.bus.dirty());

    r.tap(Control::Bar2);
    CHECK(lamps()[Control::Step1].mode == LampMode::Off);
    CHECK(lamps()[Control::Step16].mode == LampMode::Dim);
    r.gui.shell().selectTrack(2); // the same bar on a track with no motion (a PLAY pad keeps the selection)
    CHECK(lamps()[Control::Step16].mode == LampMode::Off);
    r.gui.shell().selectTrack(1);
    REQUIRE(host.performer().setPatternLength(0, 0, 31));
    CHECK(lamps()[Control::Step16].mode == LampMode::Off);
    REQUIRE(r.bus.undo());
    CHECK(lamps()[Control::Step16].mode == LampMode::Dim);
    REQUIRE(r.gui.shell().command({"motion.lanes.toggle", 0, 0}));
    CHECK(lamps()[Control::Step16].mode == LampMode::Off);
    REQUIRE(r.bus.undo());
    CHECK(lamps()[Control::Step16].mode == LampMode::Dim);
    values.set("lamps.motionSteps", 0, 0);
    r.frame();
    CHECK(lamps()[Control::Step16].mode == LampMode::Off);
    CHECK(r.bus.project().scenes[0].tracks[0].motion == recorded);
}

TEST_CASE("surface in the app: REPEAT ZONES changes the lamps for the current strip position", "[ribbon]")
{
    Rig r;
    r.tap(Control::StripMode);
    r.ev(Kind::Touch, Control::Strip, 112);
    r.frame();
    const auto& performer = r.gui.surface().performer();
    CHECK(performer.stripLeds() == 0xc0);
    r.gui.shell().values().set("ribbon.repeatZones", 0, 2);
    r.frame();
    CHECK(performer.stripLeds() == 0x80);
}

TEST_CASE("surface in the app: the strip's PITCH on a frozen PLUGIN track says the print keeps its pitch",
          "[ribbon][pluginfreeze]")
{
    // A frozen track's print plays at its recorded pitch (the engine bends plug-ins only, and the print is a sample
    // track there), so the gesture would do nothing; the toast says so once per touch, not on a live plug-in.
    auto project = model::newProject();
    for (const int t : {0, 1})
        project->scenes[0].tracks[static_cast<std::size_t>(t)].type = model::TrackType::Plugin;
    project->scenes[0].tracks[0].plugin.id = "test.synth";
    project->scenes[0].tracks[0].plugin.frozen = model::FrozenLoop {};
    project->scenes[0].tracks[1].plugin.id = "test.synth";
    edit::CommandBus bus(std::move(project));
    app::GuiHost gui(bus, nullptr, "", {}, {});
    double now = 1000.0;
    const auto strip = [&](int position) {
        hal::ControlEvent e;
        e.kind = position >= 0 ? Kind::Touch : Kind::Release;
        e.control = Control::Strip;
        e.value = static_cast<std::int16_t>(position >= 0 ? position : 0);
        e.source = hal::kSourceKeyboard;
        gui.control(e, now += 10.0);
    };
    const auto toastShown = [&] {
        gui::DrawList dl;
        gui.shell().frame(dl, now);
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c).find("PITCH NOT APPLIED") != std::string_view::npos)
                return true;
        return false;
    };
    REQUIRE(gui.surface().performer().stripMode() == static_cast<int>(model::ribbon::Mode::Pitch));
    engine::UiFeed feed;
    feed.ribbonTargets = 1u << 1; // the live plug-in
    strip(100);
    gui.surface().frame(now, &feed);
    CHECK_FALSE(toastShown());

    feed.ribbonTargets = (1u << 1) | (1u << 0); // and the frozen one
    gui.surface().frame(now += 10.0, &feed);
    CHECK(toastShown());
}

TEST_CASE("surface in the app: SEQUENCE takes the step keys; HOME's step keys enter triggers")
{
    Rig r;
    r.tap(Control::Step3); // HOME: step entry on the selected track 1
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][2].trig == model::Trig::Full);
    r.gui.shell().open("track.sequence");
    CHECK(r.screen() == "track.sequence");
    r.tap(Control::Step3); // the screen's step editor, not the surface's
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][2].trig == model::Trig::Full);
}

TEST_CASE("surface in the app: only SHIFT copies a pitch lock to other steps", "[step-copy][step-fresh]")
{
    Rig r;
    r.frame();
    auto& shell = r.gui.shell();
    const auto& pat = r.bus.project().scenes[0].patterns[0];
    auto top = [&](std::string_view text) {
        r.frame();
        gui::DrawList dl;
        shell.frame(dl, r.now += 17);
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && c.rect.y < gui::layout::statusH && dl.textOf(c) == text)
                return true;
        return false;
    };
    r.ev(Kind::Press, Control::Step1);
    r.ev(Kind::Turn, Control::Knob3, 12);
    r.ev(Kind::Release, Control::Step1, 0);
    REQUIRE(pat.lock(0, 0, model::LockSlot::Pitch));
    CHECK(pat.lock(0, 0, model::LockSlot::Pitch)->value == 12);
    r.ev(Kind::Press, Control::Step2);
    r.frame();
    gui::DrawList dl;
    shell.frame(dl, r.now += 17);
    const auto& pitch = shell.strip().model().columns[2];
    CHECK_FALSE(pitch.locked);
    CHECK(pitch.value == 0);
    r.ev(Kind::Release, Control::Step2, 0);
    CHECK(pat.cells[0][1].trig == model::Trig::Full);
    CHECK(pat.locks.size() == 1);

    r.ev(Kind::Press, Control::Shift);
    r.tap(Control::Step1);
    CHECK(top("COPY STEP 01"));
    CHECK(top("TAP STEP TO PASTE"));
    r.tap(Control::Step3);
    CHECK(top("PASTE STEP 03"));
    r.tap(Control::Step4);
    CHECK(top("PASTE STEP 04"));
    r.ev(Kind::Release, Control::Shift, 0);
    CHECK_FALSE(top("COPY STEP 01"));
    CHECK_FALSE(top("PASTE STEP 04"));
    for (int step : {2, 3})
    {
        REQUIRE(pat.lock(step, 0, model::LockSlot::Pitch));
        CHECK(pat.lock(step, 0, model::LockSlot::Pitch)->value == 12);
    }
    r.tap(Control::Step3);
    CHECK(pat.cells[0][2].empty());
    CHECK_FALSE(pat.lock(2, 0, model::LockSlot::Pitch));
    r.tap(Control::Step3);
    CHECK(pat.cells[0][2].trig == model::Trig::Full);
    CHECK_FALSE(pat.lock(2, 0, model::LockSlot::Pitch));
}

TEST_CASE("surface in the app: SHIFT + step on SEQUENCE leaves targets and the Scene Manager copy alone", "[step-copy]")
{
    Rig r;
    auto& shell = r.gui.shell();
    r.tap(Control::Step1);
    REQUIRE(shell.command({"pattern.copy", 0, 0}));
    REQUIRE(shell.open("track.sequence"));
    r.tap(Control::Step4); // the only selected target
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Press, Control::Step1);
    CHECK(shell.state().heldPatternStep() == 0);
    r.tap(Control::Step2);
    r.ev(Kind::Release, Control::Step1, 0);
    r.ev(Kind::Release, Control::Shift, 0);
    const auto& patterns = r.bus.project().scenes[0].patterns;
    CHECK(patterns[0].cells[0][0].trig == model::Trig::Full);
    CHECK(patterns[0].cells[0][1].trig == model::Trig::Full);
    r.ev(Kind::Turn, Control::Knob2, 2);
    CHECK(patterns[0].lock(3, 0, model::LockSlot::RetriggerCount) != nullptr);
    CHECK(patterns[0].lock(0, 0, model::LockSlot::RetriggerCount) == nullptr);
    CHECK(patterns[0].lock(1, 0, model::LockSlot::RetriggerCount) == nullptr);
    REQUIRE(shell.command({"pattern.paste", 0, 1}));
    CHECK(patterns[1].cells[0][0].trig == model::Trig::Full);
    CHECK(patterns[1].cells[0][1].empty());
}

TEST_CASE("surface in the app: GENERATE and STEP accept consecutive panel edits between draws", "[generative]")
{
    Rig r;
    r.frame();
    r.shiftTap(Control::StripHold);
    REQUIRE(r.screen() == "track.generate");
    const auto& scene = r.bus.project().scenes[0];
    const auto& gen = scene.tracks[0].seq.gen;
    r.touch(100, 176); // GEN ON
    REQUIRE(gen.enabled);
    r.touch(1100, 319); // ECHO, then turn ROTATE without a redraw
    r.ev(Kind::Turn, Control::Knob4, 1);
    CHECK(gen.part == model::GenPart::Echo);
    CHECK(gen.rotate == 1);
    r.touch(392, 180); // MOTION, then turn WOGGLE and DRIFT without a redraw
    r.ev(Kind::Turn, Control::Knob5, 1);
    r.ev(Kind::Turn, Control::Knob4, 1);
    CHECK(gen.drift == 1);
    CHECK(gen.woggle > 0);
    r.tap(Control::Step3);
    const auto& pat = scene.patterns[0];
    REQUIRE(pat.cells[0][2].trig == model::Trig::Full);
    r.touch(1204, 176); // STEP
    REQUIRE(r.screen() == "track.sequence");
    r.ev(Kind::Press, Control::Step3);
    r.ev(Kind::Turn, Control::Knob2, 2);
    r.ev(Kind::Release, Control::Step3, 0);
    r.touch(1140, 330); // GENERATE
    REQUIRE(r.screen() == "track.generate");
    const auto* count = pat.lock(2, 0, model::LockSlot::RetriggerCount);
    REQUIRE(count);
    CHECK(count->value == 3);
    CHECK(pat.cells[0][2].trig == model::Trig::Full);
    CHECK(gen.part == model::GenPart::Echo);
}

TEST_CASE("surface in the app: eight-bar selection follows playback and shares step-lock targets with SEQUENCE")
{
    Rig r;
    r.shiftTap(Control::Pattern);
    r.shiftTap(Control::Bar4);
    r.tap(Control::Back);
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("track.sequence"));

    engine::UiFeed feed;
    feed.playing = true;
    feed.ppq = feed.heardPpq = 16.0;
    r.gui.surface().frame(r.now, &feed);
    CHECK(shell.state().bars.shown() == 4);
    r.ev(Kind::Press, Control::Step1);
    CHECK(shell.state().heldPatternStep() == 65);

    r.shiftTap(Control::Bar4); // pin bar 8
    feed.ppq = feed.heardPpq = 20.0;
    r.gui.surface().frame(r.now, &feed);
    CHECK(shell.state().bars.shown() == 7);
    r.ev(Kind::Press, Control::Step16);
    CHECK(shell.state().heldPatternStep() == 128);
    r.ev(Kind::Turn, Control::Knob1, 2);
    const auto& pattern = r.bus.project().scenes[0].patterns[0];
    REQUIRE(pattern.lock(64, 0, model::LockSlot::Offset) != nullptr);
    REQUIRE(pattern.lock(127, 0, model::LockSlot::Offset) != nullptr);
    CHECK(pattern.lock(0, 0, model::LockSlot::Offset) == nullptr);

    r.ev(Kind::Release, Control::Step16, 0);
    CHECK(shell.state().heldPatternStep() == 65);
    r.ev(Kind::Release, Control::Step1, 0);
    r.shiftTap(Control::Bar4); // return to the currently playing bar 6
    CHECK(shell.state().bars.shown() == 5);

    gui::DrawList draw;
    const auto paint = [&] {
        draw.clear();
        shell.frame(draw, r.now);
    };
    paint();
    r.touch(780, 550); // BAR 5 on the touch screen
    CHECK(shell.state().bars.shown() == 4);
    r.touch(780, 550);
    CHECK(shell.state().bars.shown() == 5);

    r.ev(Kind::Press, Control::Shift);
    r.touch(570, 550); // the last painted frame still shows BAR2 here
    CHECK(shell.state().bars.shown() == 1);
    paint();
    r.touch(570, 550); // the first on-screen button now selects BAR5
    CHECK(shell.state().bars.shown() == 4);
    r.touch(900, 550); // the fourth one selects BAR8
    CHECK(shell.state().bars.shown() == 7);
    r.touch(570, 550);
    REQUIRE(shell.state().bars.shown() == 4);
    paint();
    r.ev(Kind::Release, Control::Shift, 0);
    r.touch(900, 550); // BAR8 is still visible until the next frame
    CHECK(shell.state().bars.shown() == 7);
    paint();
    r.touch(530, 550);
    CHECK(shell.state().bars.shown() == 0);
}

TEST_CASE("surface in the app: Follow stays on the audible bar through wrap and redraws on external STOP")
{
    Rig r;
    REQUIRE(r.gui.surface().router().performer().setPatternLength(0, 0, 128));
    auto& state = r.gui.shell().state();
    r.frame();

    engine::UiFeed feed;
    feed.playing = true;
    feed.blocks = 100;
    feed.ppq = 32.04;
    feed.heardPpq = 31.96;
    feed.patternStartPpq = 32.0;
    r.gui.surface().frame(r.now, &feed);
    CHECK(state.bars.shown() == 7); // the render wrapped while the output was still in bar 8
    feed.heardPpq = 32.0;
    r.gui.surface().frame(r.now, &feed);
    CHECK(state.bars.shown() == 0);

    feed.heardPpq = 49.0;
    feed.ppq = 49.08;
    r.gui.surface().frame(r.now, &feed);
    CHECK(state.bars.shown() == 4);
    feed.playing = false;
    CHECK(r.gui.surface().frame(r.now, &feed)); // external STOP has no UI input to request a redraw
    CHECK(state.bars.shown() == 0);

    feed.playing = true;
    feed.ppq = 50.04;
    feed.heardPpq = 49.98;
    feed.patternStartPpq = 46.0;
    feed.runStartPpq = 50.0; // CONTINUE switched on bar 2 of the new pattern
    r.gui.surface().frame(r.now, &feed);
    CHECK(state.bars.shown() == 0);
    feed.heardPpq = 50.0;
    r.gui.surface().frame(r.now, &feed);
    CHECK(state.bars.shown() == 1);
}

TEST_CASE("surface in the app: Sequence Follow overrides either bar mode", "[sequence-follow][bar-mode]")
{
    const auto mode = GENERATE(model::BarMode::Four, model::BarMode::Eight);
    Rig r;
    auto& surface = r.gui.surface();
    auto& shell = r.gui.shell();
    auto& values = shell.values();
    auto& bars = shell.state().bars;
    REQUIRE(surface.performer().setPatternLength(0, 0, 128));
    values.set("seq.barMode", 0, static_cast<float>(mode));
    values.set(base::BarSelection::kFollowSetting, 0, static_cast<float>(base::SequenceFollow::Off));

    engine::UiFeed feed;
    feed.playing = true;
    const auto playBar = [&](int bar) {
        feed.ppq = feed.heardPpq = 4.0 * (bar - 1);
        return surface.frame(r.now, &feed);
    };
    const int lastBar = model::maxBars(mode);
    CAPTURE(lastBar);
    playBar(lastBar);
    CHECK(bars.shown() == 0);
    r.tap(Control::Bar2);
    r.tap(Control::Bar2);
    CHECK(bars.shown() == 1);
    CHECK_FALSE(bars.following());

    values.set(base::BarSelection::kFollowSetting, 0, static_cast<float>(base::SequenceFollow::On));
    CHECK(playBar(lastBar));
    CHECK(bars.shown() == lastBar - 1);
    CHECK(bars.following());
    r.tap(Control::Bar1);
    playBar(3);
    CHECK(bars.shown() == 0);
    CHECK_FALSE(bars.following());
    r.tap(Control::Bar1);
    CHECK(bars.shown() == 2);
    CHECK(bars.following());
    values.set(base::BarSelection::kFollowSetting, 0, static_cast<float>(base::SequenceFollow::Off));
    playBar(1);
    CHECK(bars.shown() == 2);
    CHECK(surface.performer().patternLength(0, 0) == lastBar * base::kStepsPerBar);
    CHECK(r.bus.project().scenes[0].patterns[0].length == 128);

    const auto other = mode == model::BarMode::Four ? model::BarMode::Eight : model::BarMode::Four;
    values.set("seq.barMode", 0, static_cast<float>(other));
    playBar(model::maxBars(other));
    CHECK_FALSE(bars.following());
    CHECK(bars.shown() == 2);
    values.set(base::BarSelection::kFollowSetting, 0, static_cast<float>(base::SequenceFollow::On));
    playBar(model::maxBars(other));
    CHECK(bars.following());
    CHECK(bars.shown() == model::maxBars(other) - 1);
}

TEST_CASE("surface in the app: Sequence Follow waits for physical and touch steps to release", "[sequence-follow]")
{
    const auto mode = GENERATE(model::BarMode::Four, model::BarMode::Eight);
    Rig r;
    auto& surface = r.gui.surface();
    auto& shell = r.gui.shell();
    auto& state = shell.state();
    REQUIRE(surface.performer().setPatternLength(0, 0, 128));
    shell.values().set("seq.barMode", 0, static_cast<float>(mode));
    shell.values().set(base::BarSelection::kFollowSetting, 0, static_cast<float>(base::SequenceFollow::On));
    REQUIRE(shell.open("track.sequence"));

    engine::UiFeed feed;
    feed.playing = true;
    const auto playBar = [&](int bar) {
        feed.ppq = feed.heardPpq = 4.0 * (bar - 1);
        surface.frame(r.now, &feed);
    };
    playBar(2);
    REQUIRE(state.bars.shown() == 1);
    r.ev(Kind::Press, Control::Step1);
    playBar(3);
    CHECK(state.bars.shown() == 1);
    CHECK(state.heldPatternStep() == 17);
    surface::LampFrame lamps;
    surface.router().lamps(lamps, {.playing = true, .playStep = 32}, r.now);
    CHECK(lamps[Control::BarPosition3].mode == surface::LampMode::On);
    r.ev(Kind::Turn, Control::Knob1, 2);
    const auto& pattern = r.bus.project().scenes[0].patterns[0];
    CHECK(pattern.lock(16, 0, model::LockSlot::Offset) != nullptr);
    CHECK(pattern.lock(32, 0, model::LockSlot::Offset) == nullptr);

    r.screenTouch(100, 240, gui::touch::kDown); // step 17, before the long-press threshold
    REQUIRE(state.sequenceStepTouched);
    r.ev(Kind::Release, Control::Step1, 0);
    CHECK(state.heldPatternStep() == 0);
    playBar(4);
    CHECK(state.bars.shown() == 1);
    gui::DrawList draw;
    r.now += 550;
    shell.frame(draw, r.now);
    CHECK(state.heldPatternStep() == 17);
    r.screenTouch(100, 240, gui::touch::kUp);
    CHECK(state.heldPatternStep() == 0);
    playBar(4);
    CHECK(state.bars.shown() == 3);

    r.screenTouch(100, 240, gui::touch::kDown);
    playBar(1);
    CHECK(state.bars.shown() == 3);
    r.tap(Control::Home); // navigation cancels the pending touch
    playBar(1);
    CHECK(state.bars.shown() == 0);
}

TEST_CASE("surface in the app: switching tracks cancels a SEQUENCE touch and resumes following", "[sequence-follow]")
{
    const bool longPress = GENERATE(false, true);
    Rig r;
    auto& shell = r.gui.shell();
    auto& state = shell.state();
    auto& surface = r.gui.surface();
    REQUIRE(surface.performer().setPatternLength(0, 0, 64));
    REQUIRE(shell.open("track.sequence"));
    engine::UiFeed feed;
    feed.playing = true;
    surface.frame(r.now, &feed);
    r.screenTouch(100, 240, gui::touch::kDown);
    gui::DrawList draw;
    r.now += longPress ? 550 : 50;
    shell.frame(draw, r.now);
    REQUIRE(state.sequenceStepTouched);
    REQUIRE(state.heldPatternStep() == (longPress ? 1 : 0));

    shell.selectTrack(2);
    shell.frame(draw, r.now += 10);
    CHECK_FALSE(state.sequenceStepTouched);
    CHECK(state.heldPatternStep() == 0);
    feed.ppq = feed.heardPpq = 4.0;
    surface.frame(r.now, &feed);
    CHECK(state.bars.shown() == 1);
    r.screenTouch(100, 240, gui::touch::kUp);
    r.ev(Kind::Turn, Control::Knob1, 2);
    CHECK(r.bus.project().scenes[0].patterns[0].lock(0, 1, model::LockSlot::Offset) == nullptr);
}

TEST_CASE("surface in the app: an idle SEQUENCE touch reaches long-press and a popup cancels it", "[sequence-follow]")
{
    Rig r;
    auto& shell = r.gui.shell();
    auto& state = shell.state();
    REQUIRE(shell.open("track.sequence"));
    gui::DrawList draw;
    r.now += 1000;
    shell.frame(draw, r.now);

    r.screenTouch(100, 240, gui::touch::kDown);
    shell.frame(draw, r.now);
    REQUIRE(state.sequenceStepTouched);
    CHECK(state.heldPatternStep() == 0);
    CHECK_FALSE(shell.dirty(r.now + 450.0));
    r.now += 550;
    REQUIRE(shell.dirty(r.now));
    shell.frame(draw, r.now);
    CHECK(state.heldPatternStep() == 1);

    gui::MessageRequest message;
    message.title = "Confirm";
    shell.showMessage(std::move(message));
    REQUIRE(shell.topPopup() != nullptr);
    CHECK_FALSE(state.sequenceStepTouched);
    CHECK(state.heldPatternStep() == 0);
    r.screenTouch(100, 240, gui::touch::kUp);
    CHECK(state.heldPatternStep() == 0);

    r.tap(Control::Back);
    REQUIRE(shell.topPopup() == nullptr);
    r.screenTouch(100, 240, gui::touch::kDown);
    r.now += 550;
    r.screenTouch(100, 240, gui::touch::kUp); // lift after the deadline, before another paint
    r.ev(Kind::Turn, Control::Knob1, 2);
    CHECK(r.bus.project().scenes[0].patterns[0].lock(0, 0, model::LockSlot::Offset) == nullptr);
}

TEST_CASE("surface in the app: BAR still selects an edit page while PATTERN takes the step keys")
{
    Rig r;
    REQUIRE(r.gui.surface().router().performer().setPatternLength(0, 0, 128));
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("track.sequence"));
    r.tap(Control::Pattern);
    r.shiftTap(Control::Bar3);
    CHECK(shell.state().bars.shown() == 6);
    CHECK(r.gui.surface().router().steps().mode() == surface::KeyMode::Pattern);
    r.tap(Control::Pattern);
    CHECK(shell.state().bars.shown() == 6);
}

TEST_CASE("surface in the app: overlapping step taps enter each trigger")
{
    Rig r;
    const auto& steps = r.bus.project().scenes[0].patterns[0].cells[0];

    r.ev(Kind::Press, Control::Step1);
    r.ev(Kind::Press, Control::Step3);
    r.ev(Kind::Press, Control::Step5);
    CHECK(steps[0].trig == model::Trig::Full);
    CHECK(steps[2].trig == model::Trig::Full);
    CHECK(steps[4].trig == model::Trig::Full);
    r.ev(Kind::Release, Control::Step3, 0);
    r.ev(Kind::Release, Control::Step5, 0);
    r.ev(Kind::Release, Control::Step1, 0);
    CHECK(steps[0].trig == model::Trig::Full);
    CHECK(steps[2].trig == model::Trig::Full);
    CHECK(steps[4].trig == model::Trig::Full);
    CHECK(r.gui.shell().state().stepHeld == 0);
}

TEST_CASE("surface in the app: an encoder locks every held step at its original bar")
{
    Rig r;
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("track.playback"));
    REQUIRE(r.gui.surface().router().performer().setPatternLength(0, 0, 32));
    auto& values = shell.values();
    constexpr std::string_view pitch = "playback.pitch";
    r.tap(Control::Step3); // start with a programmed and locked step
    values.setLock(pitch, 0, 3, -4);
    float value = 0;

    r.ev(Kind::Press, Control::Step3);
    r.tap(Control::Bar2);
    r.ev(Kind::Press, Control::Step7);
    CHECK(shell.state().heldPatternStep() == 23);
    r.ev(Kind::Turn, Control::Knob1, 2);
    REQUIRE(values.lockOf(pitch, 0, 3, value));
    CHECK(value == -2);
    REQUIRE(values.lockOf(pitch, 0, 23, value));
    CHECK(value == 2);
    CHECK_FALSE(values.lockOf(pitch, 0, 19, value));

    r.ev(Kind::Release, Control::Step7, 0);
    CHECK(shell.state().heldPatternStep() == 3);
    r.ev(Kind::Turn, Control::Knob1, 1);
    REQUIRE(values.lockOf(pitch, 0, 3, value));
    CHECK(value == -1);
    REQUIRE(values.lockOf(pitch, 0, 23, value));
    CHECK(value == 2);

    r.tap(Control::Step8); // a new tap can still enter a trigger after a turn on the other held steps
    r.ev(Kind::Release, Control::Step3, 0);
    const auto& steps = r.bus.project().scenes[0].patterns[0].cells[0];
    CHECK(steps[2].trig == model::Trig::Full);
    CHECK(steps[22].trig == model::Trig::Full);
    CHECK(steps[23].trig == model::Trig::Full);
    CHECK(shell.state().stepHeld == 0);
}

TEST_CASE("surface in the app: SEQUENCE selects overlapping taps and holds steps for locks")
{
    Rig r;
    REQUIRE(r.gui.shell().open("track.sequence"));
    auto& values = r.gui.shell().values();
    constexpr std::string_view count = "seq.retriggerCount";
    float value = 0;

    r.ev(Kind::Press, Control::Step2);
    r.ev(Kind::Press, Control::Step4);
    r.ev(Kind::Release, Control::Step2, 0);
    r.ev(Kind::Release, Control::Step4, 0);
    r.ev(Kind::Turn, Control::Knob2, 2); // targets selected on release
    REQUIRE(values.lockOf(count, 0, 2, value));
    CHECK(value == 3);
    REQUIRE(values.lockOf(count, 0, 4, value));
    CHECK(value == 3);
    CHECK(values.get(count, 0) == 1);
    r.tap(Control::Step2); // deselect both targets
    r.tap(Control::Step4);

    r.ev(Kind::Press, Control::Step6);
    r.ev(Kind::Press, Control::Step8);
    r.ev(Kind::Turn, Control::Knob2, 3); // both steps are held
    r.ev(Kind::Release, Control::Step8, 0);
    r.ev(Kind::Release, Control::Step6, 0);
    REQUIRE(values.lockOf(count, 0, 6, value));
    CHECK(value == 4);
    REQUIRE(values.lockOf(count, 0, 8, value));
    CHECK(value == 4);
    r.ev(Kind::Turn, Control::Knob2, 1);
    CHECK(values.get(count, 0) == 2); // locking did not select either step as a target
}

TEST_CASE("surface in the app: SEQUENCE turns through stock retrigger intervals on tracks and steps", "[retrig]")
{
    Rig r;
    REQUIRE(r.gui.shell().open("track.sequence"));
    auto& values = r.gui.shell().values();
    constexpr std::string_view speed = "seq.retriggerSpeed";
    r.ev(Kind::Turn, Control::Knob3, -4); // 1/4 step to 1/16 step
    CHECK(values.get(speed, 0) == 6);
    r.tap(Control::Step2);
    r.ev(Kind::Turn, Control::Knob3, 1); // 1/12 step on the target
    float value = 0;
    REQUIRE(values.lockOf(speed, 0, 2, value));
    CHECK(value == 7);
    r.tap(Control::Step2);
    r.ev(Kind::Press, Control::Step2);
    r.ev(Kind::Turn, Control::Knob3, 6); // 2/3 step, from the held lock
    r.ev(Kind::Release, Control::Step2, 0);
    REQUIRE(values.lockOf(speed, 0, 2, value));
    CHECK(value == 8);
    CHECK(values.get(speed, 0) == 6);
}

TEST_CASE("surface in the app: SEQUENCE's SHIFT page turns PROBABILITY: the track's, a target's, a held step's",
          "[chance]")
{
    Rig r;
    REQUIRE(r.gui.shell().open("track.sequence"));
    auto& values = r.gui.shell().values();
    constexpr std::string_view prob = "seq.probability", speed = "seq.retriggerSpeed";
    float value = 0;
    CHECK(values.get(prob, 0) == 100);
    const float speed0 = values.get(speed, 0);

    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Turn, Control::Knob3, -3); // no target, no held step: the track's default
    CHECK(r.gui.shell().strip().model().tab == "SEQUENCE SHIFT");
    r.ev(Kind::Release, Control::Shift, 0);
    CHECK(values.get(prob, 0) == 97);
    CHECK(r.bus.project().scenes[0].tracks[0].seq.probability == 97);
    CHECK(values.get(speed, 0) == speed0);
    r.ev(Kind::Turn, Control::Knob3, 1); // without SHIFT: RETRIGGER SPD as before
    CHECK(values.get(prob, 0) == 97);
    CHECK(values.get(speed, 0) != speed0);

    r.tap(Control::Step2); // a target
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Turn, Control::Knob3, -10);
    r.ev(Kind::Release, Control::Shift, 0);
    REQUIRE(values.lockOf(prob, 0, 2, value));
    CHECK(value == 87); // from the target's value (the track's 97)
    CHECK(values.get(prob, 0) == 97);
    r.tap(Control::Step2); // deselected

    r.ev(Kind::Press, Control::Step6); // a held step
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Turn, Control::Knob3, -50);
    r.ev(Kind::Release, Control::Shift, 0);
    r.ev(Kind::Release, Control::Step6, 0);
    REQUIRE(values.lockOf(prob, 0, 6, value));
    CHECK(value == 47);
    const auto* lock = r.bus.project().scenes[0].patterns[0].lock(5, 0, model::LockSlot::Probability);
    REQUIRE(lock != nullptr);
    CHECK(lock->value == 47);
}

TEST_CASE("surface in the app: PATTERN and SCENE keys work from a MIDI sequence in SCALE")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[0].tracks[0].type = model::TrackType::Midi;
    r.bus.replaceProject(std::move(p));
    REQUIRE(r.gui.shell().open("track.sequence"));
    r.tap(Control::PadModeScale);
    r.tap(Control::Play);
    auto& perf = r.gui.surface().router().performer();

    r.ev(Kind::Press, Control::Step3);
    CHECK(r.gui.shell().state().stepHeld == 3);
    r.tap(Control::Pattern);
    r.ev(Kind::Release, Control::Step3, 0);
    CHECK(r.gui.shell().state().stepHeld == 0);
    r.tap(Control::Step4);
    CHECK(perf.pendingScene() == 0);
    CHECK(perf.pendingPattern() == 3);
    CHECK(r.gui.shell().state().stepHeld == 0);

    r.tap(Control::PadModeTrack);
    r.tap(Control::Scene);
    r.tap(Control::Step2);
    r.tap(Control::Step5);
    CHECK(perf.pendingScene() == 1);
    CHECK(perf.pendingPattern() == 4);
    CHECK(r.screen() == "track.sequence");
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][3].trig == model::Trig::Off);

    r.tap(Control::Scene);
    r.shiftTap(Control::Pattern);
    r.tap(Control::Bar3);
    CHECK(perf.patternLength(0, 0) == 48);
}

TEST_CASE("surface in the app: HOME shows note controls for MIDI and AS-1")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[0].tracks[1].type = model::TrackType::Midi;
    p->scenes[0].tracks[2].type = model::TrackType::As1;
    r.bus.replaceProject(std::move(p));
    gui::DrawList dl;
    auto& shell = r.gui.shell();
    const auto label = [&shell](int i) {
        const auto* spec = shell.strip().model().columns[static_cast<std::size_t>(i)].spec;
        return spec != nullptr ? spec->label : std::string_view {};
    };
    r.tap(Control::PadModeTrack);
    r.tap(Control::Pad2);
    shell.frame(dl, r.now);
    CHECK(label(0) == "NOTE 1");
    CHECK(label(1) == "VELOCITY");
    CHECK(label(2) == "LENGTH");
    CHECK(label(5) == "NOTE 4");

    r.tap(Control::Pad3);
    shell.frame(dl, r.now);
    CHECK(label(1) == "VELOCITY");
    CHECK(label(2) == "LENGTH");
    CHECK(label(3).empty());
    CHECK(label(5).empty());

    r.tap(Control::Pad1);
    shell.frame(dl, r.now);
    CHECK(label(0) == "VOLUME");
}

TEST_CASE("SET SCALE on the plug-in menu lowers its pad pitches and keeps the other tracks unchanged", "[scale-selector]")
{
    Rig r;
    auto p = model::newProject();
    for (int t : {0, 1})
        p->scenes[0].tracks[t].type = model::TrackType::Plugin;
    r.bus.replaceProject(std::move(p));
    auto& shell = r.gui.shell();
    gui::DrawList dl;
    REQUIRE(shell.open("track.menu"));
    shell.frame(dl, r.now);
    r.touch(1168, 204);
    REQUIRE(r.screen() == "track.setScaleMidi");
    shell.frame(dl, r.now);
    const auto& tracks = r.bus.project().scenes[0].tracks;
    REQUIRE(tracks[0].midiScale.rootNote == 60);
    r.ev(Kind::Turn, Control::Knob3, -12);
    shell.frame(dl, r.now);
    CHECK(tracks[0].midiScale.rootNote == 48);
    CHECK(tracks[1].midiScale.rootNote == 60);
    r.ev(Kind::Turn, Control::Knob1, -1);
    shell.frame(dl, r.now);
    CHECK(tracks[0].midiScale.degreeOffset == -4);
    CHECK(tracks[1].midiScale.degreeOffset == 0);
    CHECK(tracks[0].midi.notes[0] == 60);
}

TEST_CASE("surface in the app: MIDI SCALE AREA moves by four degrees and keeps the old page")
{
    Rig r;
    auto p = model::newProject();
    auto& track = p->scenes[0].tracks[0];
    track.type = model::TrackType::Midi;
    track.midiScale.position = -1;
    track.midiScale.rootNote = 63;
    r.bus.replaceProject(std::move(p));

    auto& shell = r.gui.shell();
    gui::DrawList dl;
    REQUIRE(shell.open("track.setScaleMidi"));
    shell.frame(dl, r.now);
    const auto& area = shell.strip().model().columns[0];
    CHECK(area.value == -16.0f);
    r.ev(Kind::Turn, Control::Knob1, 2);
    shell.frame(dl, r.now);

    CHECK(area.value == -8.0f);
    const auto& scale = r.bus.project().scenes[0].tracks[0].midiScale;
    CHECK(scale.position == -1);
    CHECK(scale.degreeOffset == 8);
    auto& performer = r.gui.surface().router().performer();
    CHECK_FALSE(performer.scaleRoot(0, 0, 0));
    CHECK(performer.scaleRoot(0, 0, 8));
    REQUIRE(r.bus.undo());
    CHECK(scale.degreeOffset == 0);
}

TEST_CASE("surface in the app: SCALE pads give steps their pitch on HOME, on SEQUENCE and from the touch screen",
          "[step-scale]")
{
    edit::CommandBus bus;
    app::EngineHost host(2, 0, 44100.0);
    app::GuiHost gui(bus, &host, {});
    bus.setApplyHook([&](const edit::ChangeSet& changes, const model::Project& p) { host.sync().apply(changes, p); });
    auto project = model::newProject();
    project->scenes[0].tracks[0].type = model::TrackType::Midi;
    bus.replaceProject(std::move(project));
    host.sync().installProject(bus.project());
    auto& shell = gui.shell();
    double now = 1000.0;
    const auto ev = [&](Kind kind, Control c) {
        gui.control({.kind = kind, .control = c, .value = 100, .source = hal::kSourcePanel}, now += 10);
    };
    const auto tap = [&](Control c) {
        ev(Kind::Press, c);
        ev(Kind::Release, c);
    };
    const auto& pat = bus.project().scenes[0].patterns[0];
    const auto note = [&](int step) {
        const auto* lock = pat.lock(step, 0, model::LockSlot::MidiNote);
        return lock != nullptr ? lock->value : -1.0;
    };
    tap(Control::Step1);
    tap(Control::PadModeScale);
    tap(Control::Pad5);
    tap(Control::Step9);
    CHECK(note(0) == -1.0);
    CHECK(note(8) == 64.0);
    ev(Kind::Press, Control::Step1); // lit: a pad under the hold gives it the pitch, and it stays lit
    tap(Control::Pad3);
    ev(Kind::Release, Control::Step1);
    CHECK(note(0) == 62.0);
    CHECK(pat.cells[0][0].trig == model::Trig::Full);

    REQUIRE(shell.open("track.sequence"));
    gui::DrawList dl;
    shell.frame(dl, now);
    ev(Kind::Press, Control::Step5); // the screen's key: it selects the step, and the pad writes on it
    tap(Control::Pad8);
    ev(Kind::Release, Control::Step5);
    CHECK(note(4) == 67.0);
    CHECK(pat.cells[0][4].trig == model::Trig::Full);
    REQUIRE(shell.command({"seq.toggleStep", 0, 7})); // a tap on GENERATE's strip of steps
    CHECK(note(7) == 67.0);

    // Nothing is written on a pattern the hold did not begin on.
    ev(Kind::Press, Control::Step6);
    shell.state().pattern = 2;
    const auto before = bus.project().scenes[0];
    tap(Control::Pad1);
    ev(Kind::Release, Control::Step6);
    CHECK(bus.project().scenes[0] == before);
}

TEST_CASE("surface in the app: a DRUM MAP's SCALE pads have no root colour", "[foundry]")
{
    Rig r;
    auto p = model::newProject();
    auto& track = p->scenes[0].tracks[0];
    track.type = GENERATE(model::TrackType::Plugin, model::TrackType::Midi);
    track.midiScale.type = model::scales::kDrumMap;
    r.bus.replaceProject(std::move(p));
    const auto& performer = r.gui.surface().performer();
    for (int pad = 0; pad < base::kPads; ++pad)
        CHECK_FALSE(performer.scaleRoot(0, 0, pad));
    r.gui.shell().values().set("midi.scale.type", r.gui.shell().state().trackScope(), 0);
    CHECK(performer.scaleRoot(0, 0, 0));
    CHECK(performer.scaleRoot(0, 0, 12));
}

TEST_CASE("NOTE overview drags independently and the next Pot 1 edit follows its note", "[note-touch]")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[0].tracks[0].type = model::TrackType::Plugin;
    r.bus.replaceProject(std::move(p));
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("track.note"));
    gui::DrawList dl;
    shell.frame(dl, r.now);

    constexpr auto overview = gui::PianoKeyboard::kOverview;
    const float centre = overview.x + 5 * gui::PianoKeyboard::kOverviewOctave;
    const float left = centre - 3 * gui::PianoKeyboard::kOverviewOctave;
    r.screenTouch(centre, overview.y + 24, gui::touch::kDown);
    r.screenTouch(left, overview.y + 24, gui::touch::kDrag);
    shell.frame(dl, r.now);
    r.screenTouch(left, overview.y + 24, gui::touch::kUp);
    CHECK(r.bus.project().scenes[0].tracks[0].midi.notes[0] == 60);
    r.touch(gui::PianoKeyboard::whiteX(0) + 30, 440);
    CHECK(r.bus.project().scenes[0].tracks[0].midi.notes[0] == 12);

    r.tap(Control::SelectorPush); // the selector can browse without changing the stored note
    r.ev(Kind::Turn, Control::Selector, 4);
    shell.frame(dl, r.now);
    r.ev(Kind::Turn, Control::Knob1, 1);
    CHECK(r.bus.project().scenes[0].tracks[0].midi.notes[0] == 13);
    r.touch(gui::PianoKeyboard::whiteX(0) + 30, 440);
    CHECK(r.bus.project().scenes[0].tracks[0].midi.notes[0] == 0);
}

TEST_CASE("a NOTE key goes to the held steps, again and again, and leaves the track's note", "[note-touch][step-hold]")
{
    Rig r;
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[0];
    track.type = GENERATE(model::TrackType::Plugin, model::TrackType::Midi);
    r.bus.replaceProject(std::move(project));
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("track.note"));
    gui::DrawList dl;
    shell.frame(dl, r.now);
    const auto& scene = r.bus.project().scenes[0];
    const auto& pat = scene.patterns[0];
    const auto& own = scene.tracks[0].midi.notes;
    const auto before = own;
    const auto lock = [&](int step, model::LockSlot slot = model::LockSlot::MidiNote) {
        const auto* l = pat.lock(step, 0, slot);
        return l != nullptr ? l->value : -1.0;
    };
    const auto lit = [&](int step) { return pat.cells[0][static_cast<std::size_t>(step)].trig == model::Trig::Full; };
    const auto key = [&](int white) { // the window shows C4 to B5: white key 7 = C5
        r.touch(gui::PianoKeyboard::whiteX(white) + 30, 440);
        shell.frame(dl, r.now += 5);
    };
    const auto hold = [&](Control step, auto&& act) { // far shorter than a long hold
        r.ev(Kind::Press, step);
        shell.frame(dl, r.now);
        act();
        r.ev(Kind::Release, step, 0);
        shell.frame(dl, r.now);
    };
    r.tap(Control::Step5);
    REQUIRE(lit(4));

    hold(Control::Step5, [&] { key(10); });
    CHECK(lock(4) == 65); // F5
    CHECK(lit(4));
    hold(Control::Step5, [&] { key(11); key(8); }); // edited further: G5, then D5
    CHECK(lock(4) == 62);
    CHECK(lit(4));
    CHECK(own == before);

    hold(Control::Step5, [&] { // SHIFT: the step's own chord, up from its note
        r.ev(Kind::Press, Control::Shift);
        key(10);
        key(12);
        r.ev(Kind::Release, Control::Shift, 0);
    });
    CHECK(lock(4) == 62);
    CHECK(lock(4, model::LockSlot::Note2) == 3);
    CHECK(lock(4, model::LockSlot::Note3) == 7);
    CHECK(lit(4));
    CHECK(own == before);

    hold(Control::Step5, [&] { hold(Control::Step9, [&] { key(9); }); }); // two steps, one of them new
    CHECK(lock(4) == 64);
    CHECK(lock(8) == 64);
    CHECK(lit(4));
    CHECK(lit(8));
    CHECK(own == before);
    hold(Control::Step9, [&] { key(7); }); // C5 again
    hold(Control::Step5, [&] { // each takes a chord key as its own interval, on its own first free note
        hold(Control::Step9, [&] {
            r.ev(Kind::Press, Control::Shift);
            key(10);
            r.ev(Kind::Release, Control::Shift, 0);
        });
    });
    CHECK(lock(4, model::LockSlot::Note4) == 1);
    CHECK(lock(8, model::LockSlot::Note2) == 5);
    CHECK(own == before);

    key(11); // nothing held: the track's note, as ever
    CHECK(own[0] == 67);
    CHECK(lock(4) == 64);

    // Nothing is written on a pattern the hold did not begin on.
    r.ev(Kind::Press, Control::Step5);
    shell.state().pattern = 2;
    const auto was = scene;
    key(8);
    r.ev(Kind::Release, Control::Step5, 0);
    CHECK(scene == was);
}

TEST_CASE("a NOTE key writes on no step past LENGTH, nor on a track whose steps have no notes", "[note-touch][step-hold]")
{
    Rig r;
    auto project = model::newProject();
    auto& type = project->scenes[0].tracks[0].type;
    type = GENERATE(model::TrackType::Midi, model::TrackType::Sample, model::TrackType::Deck);
    const bool notes = type == model::TrackType::Midi;
    CAPTURE(notes);
    r.bus.replaceProject(std::move(project));
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("track.note"));
    gui::DrawList dl;
    const auto& scene = r.bus.project().scenes[0];
    const auto& pat = scene.patterns[0];
    const auto& note = scene.tracks[0].midi.notes[0];
    const auto before = note;
    const auto length = [&](int steps) {
        REQUIRE(r.gui.surface().router().performer().setPatternLength(0, 0, steps));
        r.frame();
        shell.frame(dl, r.now);
    };
    const auto keyUnder = [&](Control step) { // F5
        r.ev(Kind::Press, step);
        shell.frame(dl, r.now);
        r.touch(gui::PianoKeyboard::whiteX(10) + 30, 440);
        r.ev(Kind::Release, step, 0);
        shell.frame(dl, r.now);
    };
    length(12);
    keyUnder(Control::Step14);
    CHECK(pat.locks.empty());
    CHECK(note == (notes ? before : 65)); // without steps for its notes the page edits the track, as ever

    length(32);
    r.tap(Control::Bar2);
    shell.frame(dl, r.now);
    keyUnder(Control::Step3);
    const auto* lock = pat.lock(18, 0, model::LockSlot::MidiNote);
    REQUIRE((lock != nullptr) == notes);
    if (notes)
        CHECK(lock->value == 65);
    CHECK(note == (notes ? before : 65));
}

TEST_CASE("NOTE shows the held step's notes and stays on the keys used when it is let go", "[note-touch][step-hold]")
{
    Rig r;
    auto project = model::newProject();
    project->scenes[0].tracks[0].type = model::TrackType::Midi;
    r.bus.replaceProject(std::move(project));
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("track.note"));
    gui::DrawList dl;
    const auto draw = [&] { shell.frame(dl, r.now += 5); };
    const auto& pat = r.bus.project().scenes[0].patterns[0];
    const auto lock = [&](int step) {
        const auto* l = pat.lock(step, 0, model::LockSlot::MidiNote);
        return l != nullptr ? l->value : -1.0;
    };
    const auto key = [&] { // the first C on show
        r.touch(gui::PianoKeyboard::whiteX(0) + 30, 440);
        draw();
    };
    draw();
    r.tap(Control::Step1);
    r.tap(Control::Step2);
    r.ev(Kind::Turn, Control::Selector, -3); // C1 to B2
    draw();
    r.ev(Kind::Press, Control::Step1);
    draw();
    key();
    r.ev(Kind::Release, Control::Step1, 0);
    draw(); // the track's C5 is not on show, and the window stays for the next step
    r.ev(Kind::Press, Control::Step2);
    draw();
    key();
    r.ev(Kind::Release, Control::Step2, 0);
    draw();
    CHECK(lock(0) == 12);
    CHECK(lock(1) == 12);

    r.ev(Kind::Turn, Control::Selector, 7); // C8 to B9
    draw();
    r.ev(Kind::Press, Control::Step1); // its C1 comes into view: the first C on show is C0
    draw();
    key();
    r.ev(Kind::Release, Control::Step1, 0);
    CHECK(lock(0) == 0);
}

TEST_CASE("a touch on a page's picture keeps the step held under it", "[step-hold]")
{
    Rig r;
    auto& shell = r.gui.shell();
    const std::string screen = GENERATE("track.playback", "track.ampEnvelope", "track.lfo", "track.generate");
    CAPTURE(screen);
    r.tap(Control::Step5);
    REQUIRE(shell.open(screen));
    gui::DrawList dl;
    shell.frame(dl, r.now);
    const auto lit = [&] { return r.bus.project().scenes[0].patterns[0].cells[0][4].trig == model::Trig::Full; };
    for (int round = 0; round < 2; ++round)
    {
        r.ev(Kind::Press, Control::Step5);
        r.screenTouch(730, 360, gui::touch::kDown);
        r.now += 10;
        r.screenTouch(770, 330, gui::touch::kDrag);
        r.now += 10;
        r.screenTouch(770, 330, gui::touch::kUp);
        r.ev(Kind::Release, Control::Step5, 0);
        shell.frame(dl, r.now);
        CHECK(lit());
    }
    r.tap(Control::Step5); // a plain tap still takes it off
    CHECK_FALSE(lit());
}

TEST_CASE("SHIFT tapping a knob resets its value and a SHIFT drag still edits it", "[shift-tap]")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[0].tracks[0].type = model::TrackType::Midi;
    p->scenes[0].tracks[0].midi.notes[0] = 67;
    r.bus.replaceProject(std::move(p));
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("track.note"));
    const auto knob = gui::layout::column(0);
    const float x = knob.x + knob.w / 2, y = knob.y + 32;
    r.touch(x, y);
    const auto& note = r.bus.project().scenes[0].tracks[0].midi.notes[0];
    CHECK(note == 67);
    r.ev(Kind::Press, Control::Shift);
    r.touch(x, y);
    CHECK(note == 60);
    REQUIRE(r.bus.undo());
    CHECK(note == 67);
    r.screenTouch(x, y, gui::touch::kDown);
    r.screenTouch(x, y - 72, gui::touch::kDrag); // past what a wandering tap may move
    r.screenTouch(x, y - 72, gui::touch::kUp);
    r.ev(Kind::Release, Control::Shift, 0);
    CHECK(note > 67);
}

TEST_CASE("SET SCALE accepts touch selection and drags AREA as a single edit", "[scale-selector]")
{
    Rig r;
    const bool midi = GENERATE(false, true);
    auto p = model::newProject();
    if (midi)
        p->scenes[0].tracks[0].type = model::TrackType::Plugin;
    r.bus.replaceProject(std::move(p));
    auto& shell = r.gui.shell();
    REQUIRE(shell.open(midi ? "track.setScaleMidi" : "track.playback.setScale"));
    gui::DrawList dl;
    shell.frame(dl, r.now);
    const float x = gui::ScaleMap::kX + 20, y = gui::ScaleMap::kY + 350;
    const float step = midi ? gui::ScaleMap::kPitch : 4 * gui::ScaleMap::kPitch;
    r.screenTouch(x, y, gui::touch::kDown);
    r.screenTouch(x, y - step, gui::touch::kDrag);
    r.screenTouch(x, y - 2 * step, gui::touch::kDrag);
    r.screenTouch(x, y - 2 * step, gui::touch::kUp);
    const auto& track = r.bus.project().scenes[0].tracks[0];
    CHECK((midi ? track.midiScale.degreeOffset : track.padScale.windowOffset) == (midi ? 8 : 2));
    REQUIRE(r.bus.undo());
    CHECK((midi ? track.midiScale.degreeOffset : track.padScale.windowOffset) == 0);

    r.touch(96, gui::layout::contentTop + 45);
    REQUIRE(shell.topPopup() != nullptr);
    const auto list = shell.topPopup()->bounds();
    const float row = list.y + gui::layout::popupTitleH + 1.5f * gui::layout::rowH;
    r.touch(list.x + 100, row); // focus Ionian
    r.touch(list.x + 100, row); // confirm it
    CHECK((midi ? track.midiScale.type : track.padScale.type) == 1);
}

TEST_CASE("surface in the app: SET SCALE selector moves the note and confirms the SCALE list", "[scale-selector]")
{
    Rig r;
    const auto type = GENERATE(model::TrackType::Sample, model::TrackType::Midi, model::TrackType::As1);
    const bool midi = type != model::TrackType::Sample;
    auto p = model::newProject();
    p->scenes[0].tracks[0].type = type;
    r.bus.replaceProject(std::move(p));
    auto& shell = r.gui.shell();
    shell.state().skin = gui::theme::Skin::Classic;
    shell.state().reduceMotion = true;
    REQUIRE(shell.open(midi ? "track.setScaleMidi" : "track.playback.setScale"));
    gui::DrawList dl;
    const auto selected = gui::theme::palette(gui::theme::Skin::Classic).text1;
    const auto padSelected = [&](int pad) {
        dl.clear();
        shell.frame(dl, r.now);
        const auto cell = gui::PadMap::cell(pad);
        return std::ranges::any_of(dl.commands(), [&](const gui::DrawCmd& cmd) {
            return cmd.op == gui::DrawCmd::Op::Fill && cmd.argb == selected && cmd.rect.x == cell.x &&
                   cmd.rect.y == cell.y && cmd.rect.w == cell.w && cmd.rect.h == cell.h;
        });
    };

    CHECK(padSelected(0));
    r.ev(Kind::Turn, Control::Selector, 1);
    CHECK(padSelected(1));
    CHECK_FALSE(padSelected(0));
    r.ev(Kind::Turn, Control::Selector, -100);
    CHECK_FALSE(padSelected(0));
    const auto& map = gui::ScaleMap::kPanel;
    CHECK(std::ranges::count_if(dl.commands(), [&](const gui::DrawCmd& cmd) {
        return cmd.op == gui::DrawCmd::Op::Fill && cmd.argb == selected && cmd.rect.w == gui::ScaleMap::kCellW &&
               cmd.rect.h == gui::ScaleMap::kCellH && cmd.rect.x > map.x && cmd.rect.right() < map.right();
    }) == 1);
    r.ev(Kind::Turn, Control::Selector, 24);
    CHECK(padSelected(0));

    r.tap(Control::SelectorPush);
    CHECK_FALSE(shell.popupOpen());
    r.touch(96, gui::layout::contentTop + 45);
    REQUIRE(shell.popupOpen());
    r.ev(Kind::Turn, Control::Selector, 1);
    r.tap(Control::SelectorPush);
    const auto& track = r.bus.project().scenes[0].tracks[0];
    CHECK((midi ? track.midiScale.type : track.padScale.type) == 1);
    CHECK(padSelected(0));
    r.ev(Kind::Turn, Control::Selector, 1);
    CHECK(padSelected(1));
    if (! midi)
    {
        shell.values().set("playback.stretch", shell.state().trackScope(),
                           static_cast<float>(model::StretchMode::MasterTempo));
        r.ev(Kind::Turn, Control::Selector, 100);
        CHECK(padSelected(7)); // the octave above the root in Ionian
        shell.values().set("playback.stretch", shell.state().trackScope(),
                           static_cast<float>(model::StretchMode::Resample));
        r.ev(Kind::Turn, Control::Selector, 1);
        CHECK(padSelected(0));
    }
}

TEST_CASE("surface in the app: a held step edits the bar shown on the panel")
{
    Rig r;
    auto p = model::newProject();
    auto& pat = p->scenes[0].patterns[0];
    pat.length = 32;
    pat.cells[0][16] = {model::Trig::Full, 80, -2, 3};
    r.bus.replaceProject(std::move(p));
    r.tap(Control::Bar2);
    r.ev(Kind::Press, Control::Step1);
    r.ev(Kind::Turn, Control::Knob1, -1);
    r.ev(Kind::Release, Control::Step1, 0);
    const auto& result = r.bus.project().scenes[0].patterns[0];
    CHECK(result.lock(0, 0, model::LockSlot::Volume) == nullptr);
    REQUIRE(result.lock(16, 0, model::LockSlot::Volume) != nullptr);
    CHECK(result.cells[0][16] == model::StepCell {model::Trig::Full, 80, -2, 3});
    r.tap(Control::Step1);
    surface::LampFrame lamps;
    r.gui.surface().router().lamps(lamps, {}, r.now);
    CHECK(lamps[Control::Step1].mode == surface::LampMode::Off);
    CHECK_FALSE(result.lock(16, 0, model::LockSlot::Volume));
    CHECK(result.cells[0][16].empty());
    r.gui.shell().values().set("lamps.motionSteps", 0, 1);
    r.frame();
    r.gui.surface().router().lamps(lamps, {}, r.now);
    CHECK(lamps[Control::Step1].mode == surface::LampMode::Off);
    r.tap(Control::Step1);
    CHECK(result.cells[0][16] == model::StepCell {model::Trig::Full});
    CHECK_FALSE(result.lock(16, 0, model::LockSlot::Volume));
}

TEST_CASE("surface in the app: two TRACK SETTING taps move track data and steps")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[0].tracks[0].type = model::TrackType::Midi;
    p->scenes[0].patterns[0].cells[0][8].trig = model::Trig::Full;
    r.bus.replaceProject(std::move(p));
    auto& shell = r.gui.shell();
    using gui::theme::Skin;
    const auto skin = GENERATE(Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic);
    CAPTURE(static_cast<int>(skin));
    shell.state().skin = skin;
    REQUIRE(shell.open("trackSetting"));
    for (const int t : {1, 2})
    {
        const auto b = gui::layout::trackTile(t);
        // Near the lower edge of the pad, below both of the old Track Setting grids.
        r.touch(b.x + b.w / 2, b.bottom() - 2 * gui::touch::kToCanvas);
    }
    const auto& sc = r.bus.project().scenes[0];
    CHECK(sc.tracks[0].type == model::TrackType::Sample);
    CHECK(sc.tracks[1].type == model::TrackType::Midi);
    CHECK(sc.patterns[0].cells[0][8].trig == model::Trig::Off);
    CHECK(sc.patterns[0].cells[1][8].trig == model::Trig::Full);
}

TEST_CASE("SCENE MANAGER PATTERN overwrite reaches the engine stopped, playing and queued", "[scene-manager]")
{
    enum class Phase { Stopped, Playing, Queued };
    const auto phase = GENERATE(Phase::Stopped, Phase::Playing, Phase::Queued);
    CAPTURE(static_cast<int>(phase));
    auto project = model::newProject();
    project->settings.tempo = 120;
    auto& patterns = project->scenes[0].patterns;
    patterns[0].cells[3][0].trig = model::Trig::Full;
    patterns[0].setLock({0, 3, model::LockSlot::Volume, 40.0});
    patterns[1].cells[1][0].trig = model::Trig::Full;
    patterns[1].setLock({0, 1, model::LockSlot::Volume, 50.0});
    const auto original = patterns[1];
    edit::CommandBus bus;
    bus.replaceProject(std::move(project));
    app::EngineHost engine(2, 0, 44100.0);
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    engine.sync().installProject(bus.project());
    app::GuiHost host(bus, &engine, {});
    auto& shell = host.shell();
    gui::DrawList dl;
    double now = 1000;
    const auto frame = [&](int blocks) {
        engine.engine().process({.frames = blocks * engine::kBlockFrames});
        engine.collect();
        bus.flush();
        const auto feed = engine.feed();
        app::fillUiState(shell.state(), bus.project(), &feed);
        now += blocks * 64000.0 / 44100.0;
        host.surface().frame(now, &feed);
        host.router().frame(now);
        dl.clear();
        shell.frame(dl, now);
    };
    const auto tap = [&](float x, float y) {
        for (auto edge : {gui::touch::kDown, gui::touch::kUp})
        {
            hal::ControlEvent e;
            e.kind = Kind::Touch;
            e.control = Control::Screen;
            e.x = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
            e.y = static_cast<std::int16_t>(y / gui::touch::kToCanvas);
            e.value = static_cast<std::int16_t>(edge);
            host.control(e, now);
            frame(12);
        }
    };
    const auto drew = [&](std::string_view text) {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
                return true;
        return false;
    };
    const auto play = [&] {
        REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
        frame(32);
    };
    frame(16);
    REQUIRE(shell.open("sceneManager"));
    frame(16);
    tap(100, 200); // PATTERN
    tap(264, 364); // pattern 1
    tap(320, 568); // COPY
    if (phase == Phase::Queued)
        play();
    tap(328, 364); // pattern 2
    if (phase == Phase::Playing)
        play();
    if (phase == Phase::Queued)
        REQUIRE(engine.feed().pendingPattern == 1);
    else
        REQUIRE(engine.feed().pattern == 1);
    tap(520, 568); // PASTE
    REQUIRE(shell.popupOpen());
    REQUIRE(patterns[1] == original);
    tap(864, 442); // OVERWRITE
    REQUIRE_FALSE(shell.popupOpen());
    CHECK(drew("Pattern 2 pasted to scene 1"));
    REQUIRE(patterns[1] == patterns[0]);
    const auto before = engine.feed().trackHits;
    if (phase == Phase::Stopped)
        play();
    for (int i = 0; i < 100; ++i)
        frame(16); // cross a full bar and check the actual note router
    REQUIRE(engine.feed().pattern == 1);
    CHECK(engine.feed().trackHits[3] > before[3]);
    CHECK(engine.feed().trackHits[1] == before[1]);
    tap(520, 568); // identical repeat
    REQUIRE(shell.popupOpen());
    tap(864, 442);
    CHECK(drew("Pattern unchanged"));
    REQUIRE(bus.undo());
    CHECK(patterns[1] == original);
    const auto restored = engine.feed().trackHits;
    for (int i = 0; i < 100; ++i)
        frame(16);
    CHECK(engine.feed().trackHits[1] > restored[1]);
    CHECK(engine.feed().trackHits[3] == restored[3]);
}

TEST_CASE("surface in the app: ARRANGER knobs append and edit the focused song row", "[arranger]")
{
    Rig r;
    REQUIRE(r.gui.shell().open("arranger"));
    gui::DrawList dl;
    r.gui.shell().frame(dl, r.now);

    r.ev(Kind::Turn, Control::Knob3, 1);
    const auto& rows = r.bus.project().arrangement.sections;
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].repeats == 2);

    r.touch(500, 267); // END OF ARRANGEMENT after the first row
    r.tap(Control::SelectorPush);
    REQUIRE(rows.size() == 2);
    r.touch(500, 267); // second row
    r.ev(Kind::Turn, Control::Knob1, 2);
    r.ev(Kind::Turn, Control::Knob2, 3);
    r.ev(Kind::Turn, Control::Knob4, 1);
    CHECK(rows[1].scene == 2);
    CHECK(rows[1].pattern == 3);
    CHECK(rows[1].bpm == 120.0);

    const auto rail = gui::layout::railItem(0);
    r.touch(rail.x + rail.w / 2, rail.y + rail.h / 2);
    CHECK(r.bus.project().settings.playArrangement);
}

TEST_CASE("surface in the app: SCENE MANAGER confirms occupied scenes and patterns and restores them with undo",
          "[scene-manager]")
{
    Rig r;
    auto p = model::newProject();
    auto& source = p->scenes[0];
    source.name = "Original";
    source.patterns[0].cells[3][4].trig = model::Trig::Full;
    source.patterns[0].length = 32;
    source.patterns[0].cells[1][2].trig = model::Trig::Half;
    source.patterns[0].setLock({4, 3, model::LockSlot::Volume, 40.0});
    source.patterns[4].length = 32;
    source.patterns[4].cells[1][1].trig = model::Trig::Half;
    source.patterns[4].setLock({1, 1, model::LockSlot::Volume, 50.0});
    source.patterns[1].cells[5][90].trig = model::Trig::Param; // hidden beyond the current length
    source.tracks[4].motion.push_back({.param = "pitch", .pattern = 2});
    p->scenes[1].bpm = 103.5; // no hits or sample on this scene
    p->scenes[3].patterns[5].cells[2][2].trig = model::Trig::Half;
    r.bus.replaceProject(std::move(p));
    r.frame();
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("sceneManager"));
    gui::DrawList dl;
    shell.frame(dl, r.now);
    r.touch(100, 200); // PATTERN tab regardless of the previous visit
    const auto& scenes = r.bus.project().scenes;
    const auto accept = [&] {
        REQUIRE(shell.popupOpen());
        r.ev(Kind::Turn, Control::Selector, 1);
        r.tap(Control::SelectorPush);
        REQUIRE_FALSE(shell.popupOpen());
    };

    SECTION("a scene with only BPM set, a populated scene, and an unused scene")
    {
        r.touch(320, 568); // COPY scene 1
        r.touch(328, 228); // scene 2
        r.touch(520, 568); // PASTE
        REQUIRE(shell.popupOpen());
        r.tap(Control::SelectorPush); // default CANCEL
        REQUIRE_FALSE(shell.popupOpen());
        CHECK(scenes[1].name.empty());
        CHECK(scenes[1].bpm == 103.5);
        CHECK_FALSE(r.bus.canUndo());
        r.touch(520, 568);
        accept();
        CHECK(scenes[1] == scenes[0]);
        REQUIRE(r.bus.undo());
        CHECK(scenes[1].name.empty());
        CHECK(scenes[1].bpm == 103.5);
        CHECK_FALSE(r.bus.canUndo());
        REQUIRE(r.bus.redo());
        CHECK(scenes[1] == scenes[0]);
        r.touch(456, 228); // scene 4
        r.tap(Control::ExtPaste);
        accept();
        CHECK(scenes[3] == scenes[0]);
        REQUIRE(r.bus.undo());
        CHECK(scenes[3].patterns[5].cells[2][2].trig == model::Trig::Half);
        r.touch(392, 228); // empty scene 3
        r.touch(520, 568);
        CHECK_FALSE(shell.popupOpen());
        CHECK(scenes[2] == scenes[0]);
    }
    SECTION("pattern overwrite, automation, empty slot, and cross-scene paste")
    {
        r.touch(264, 364); // pattern 1
        r.touch(320, 568);
        r.touch(328, 364); // pattern 2
        r.touch(520, 568);
        REQUIRE(shell.popupOpen());
        r.tap(Control::Back);
        REQUIRE_FALSE(shell.popupOpen());
        const auto& pat = scenes[0].patterns;
        CHECK(pat[1].cells[5][90].trig == model::Trig::Param);
        r.touch(520, 568);
        accept();
        CHECK(pat[1] == pat[0]);
        REQUIRE(r.bus.undo());
        CHECK(pat[1].cells[5][90].trig == model::Trig::Param);
        CHECK(pat[1].length == 16);
        REQUIRE(r.bus.redo());
        CHECK(pat[1] == pat[0]);
        r.touch(392, 364); // pattern 3 has motion only
        r.tap(Control::ExtPaste);
        accept();
        CHECK(scenes[0].tracks[4].motion.empty());
        REQUIRE(r.bus.undo());
        CHECK(scenes[0].tracks[4].motion.size() == 1);
        r.touch(456, 364); // empty pattern 4
        r.touch(520, 568);
        CHECK_FALSE(shell.popupOpen());
        CHECK(pat[3] == pat[0]);
        r.touch(456, 228); // scene 4
        r.touch(584, 364); // pattern 6
        r.touch(520, 568);
        accept();
        CHECK(scenes[3].patterns[5] == pat[0]);
        CHECK(scenes[3].name.empty());
        REQUIRE(r.bus.undo());
        CHECK(scenes[3].patterns[5].cells[2][2].trig == model::Trig::Half);
        CHECK(pat[0].cells[3][4].trig == model::Trig::Full);
    }
    SECTION("touch overwrite on two lit keys replaces the steps and locks even at the same length")
    {
        // Paste from pattern 1 to another visible, populated pattern of equal length.
        r.touch(264, 364);
        r.touch(320, 568);
        r.touch(520, 364); // pattern 5
        r.touch(520, 568);
        REQUIRE(shell.popupOpen());
        shell.frame(dl, ++r.now);
        r.touch(864, 442); // OVERWRITE
        REQUIRE_FALSE(shell.popupOpen());
        const auto& pat = scenes[0].patterns;
        CHECK(pat[4] == pat[0]);
        CHECK(pat[4].cells[1][1].trig == model::Trig::Off);
        CHECK(pat[4].cells[3][4].trig == model::Trig::Full);
        CHECK(pat[4].lock(4, 3, model::LockSlot::Volume) != nullptr);
        REQUIRE(r.bus.undo());
        CHECK(pat[4].cells[1][1].trig == model::Trig::Half);
        CHECK(pat[4].lock(1, 1, model::LockSlot::Volume) != nullptr);
        CHECK(pat[4].cells[3][4].trig == model::Trig::Off);
        CHECK_FALSE(r.bus.canUndo());
        r.touch(520, 568);
        REQUIRE(shell.popupOpen());
        REQUIRE(shell.command({"pattern.delete", 0, 4}));
        accept(); // a changed destination must not be replaced
        CHECK(pat[4] == model::Pattern {});
        REQUIRE(r.bus.undo());
        CHECK(pat[4].cells[1][1].trig == model::Trig::Half);
    }
    SECTION("SEQ. and TRACK retain their own paste and delete controls")
    {
        const auto tab = [&](int n) {
            const auto b = gui::layout::railItem(n);
            r.touch(b.x + b.w / 2, b.y + b.h / 2);
            shell.frame(dl, ++r.now);
        };
        const auto& cells = scenes[0].patterns[0].cells;
        tab(1); // SEQ.
        r.touch(320, 275); // bar 1, track 4
        r.touch(320, 568);
        r.touch(320, 239); // bar 1, track 2
        r.touch(520, 568);
        REQUIRE_FALSE(shell.popupOpen());
        CHECK(cells[1][4].trig == model::Trig::Full);
        CHECK(cells[1][2].trig == model::Trig::Off);
        r.touch(720, 568); // DELETE just the range
        CHECK(cells[1][4].trig == model::Trig::Off);
        CHECK(cells[3][4].trig == model::Trig::Full);
        REQUIRE(r.bus.undo());
        REQUIRE(r.bus.undo());
        CHECK(cells[1][2].trig == model::Trig::Half);
        tab(2); // TRACK
        r.touch(1192, 460); // track 4
        r.touch(320, 568);
        r.touch(936, 460); // track 2
        r.touch(520, 568);
        accept(); // REPLACE
        CHECK(scenes[0].tracks[1].colour == scenes[0].tracks[3].colour);
        REQUIRE(r.bus.undo());
        CHECK(scenes[0].tracks[1].colour == 1);
        tab(0);
    }
    SECTION("a stale question never applies another copy")
    {
        r.tap(Control::ExtCopy);
        r.ev(Kind::Turn, Control::Selector, 1);
        r.tap(Control::ExtPaste);
        REQUIRE(shell.popupOpen());
        REQUIRE(shell.command({"scene.copy", 3}));
        accept();
        CHECK(scenes[1].bpm == 103.5);
        CHECK_FALSE(r.bus.canUndo());
    }
    SECTION("SHIFT paste swaps instead of replacing the destination")
    {
        r.tap(Control::SelectorPush); // focus patterns
        r.tap(Control::ExtCopy);
        r.ev(Kind::Turn, Control::Selector, 1);
        r.shiftTap(Control::ExtPaste);
        CHECK_FALSE(shell.popupOpen());
        CHECK(scenes[0].patterns[0].cells[5][90].trig == model::Trig::Param);
        CHECK(scenes[0].patterns[1].cells[3][4].trig == model::Trig::Full);
        REQUIRE(r.bus.undo());
        CHECK(scenes[0].patterns[0].cells[3][4].trig == model::Trig::Full);
    }
}

TEST_CASE("surface in the app: ARRANGER paste asks before replacing a row and appends directly at END", "[arranger]")
{
    Rig r;
    auto p = model::newProject();
    p->arrangement.sections = {{2, 3, 5, 125.5, {}}, {1, 6, 2, {}, {}}};
    p->scenes[1].patterns[6].cells[0][1].trig = model::Trig::Full;
    r.bus.replaceProject(std::move(p));
    r.frame();
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("arranger"));
    gui::DrawList dl;
    shell.frame(dl, r.now);
    const auto rail = [&](int i) {
        const auto button = gui::layout::railItem(i);
        r.touch(button.x + button.w / 2, button.y + button.h / 2);
        shell.frame(dl, ++r.now);
    };
    const auto& rows = r.bus.project().arrangement.sections;
    const auto before = rows;
    r.touch(500, 223);
    rail(1); // COPY
    r.touch(500, 267);
    rail(2); // PASTE
    REQUIRE(shell.popupOpen());
    CHECK(rows == before);
    r.tap(Control::SelectorPush); // default CANCEL
    REQUIRE_FALSE(shell.popupOpen());
    CHECK_FALSE(r.bus.canUndo());
    CHECK(rows == before);
    r.tap(Control::ExtPaste);
    REQUIRE(shell.popupOpen());
    r.tap(Control::Back);
    REQUIRE_FALSE(shell.popupOpen());
    CHECK(rows == before);
    rail(2);
    REQUIRE(shell.popupOpen());
    SECTION("overwrite in place and restore the complete row")
    {
        r.touch(864, 450); // OVERWRITE
        REQUIRE_FALSE(shell.popupOpen());
        REQUIRE(rows.size() == 2);
        CHECK(rows[0] == before[0]);
        CHECK(rows[1] == before[0]);
        CHECK(r.bus.project().scenes[1].patterns[6].cells[0][1].trig == model::Trig::Full);
        REQUIRE(r.bus.undo());
        CHECK(rows == before);
        CHECK_FALSE(r.bus.canUndo());
        REQUIRE(r.bus.redo());
        CHECK(rows[1] == before[0]);
    }
    SECTION("insert before the selected row and append at END")
    {
        r.ev(Kind::Turn, Control::Selector, 1);
        r.tap(Control::SelectorPush);
        REQUIRE(rows.size() == 3);
        CHECK(rows[1] == before[0]);
        CHECK(rows[2] == before[1]);
        REQUIRE(r.bus.undo());
        CHECK(rows == before);
        r.touch(500, 311);
        rail(2);
        CHECK_FALSE(shell.popupOpen());
        REQUIRE(rows.size() == 3);
        CHECK(rows[1] == before[1]);
        CHECK(rows[2] == before[0]);
    }
    SECTION("the destination changes while the question is open")
    {
        REQUIRE(shell.command({"arranger.delete", 0}));
        r.ev(Kind::Turn, Control::Selector, 2);
        r.tap(Control::SelectorPush);
        REQUIRE(rows.size() == 1);
        CHECK(rows[0] == before[1]);
    }
    SECTION("a different row is copied while the question is open")
    {
        REQUIRE(shell.command({"arranger.copy", 1}));
        r.ev(Kind::Turn, Control::Selector, 1);
        r.tap(Control::SelectorPush);
        CHECK(rows == before);
    }
}

TEST_CASE("surface in the app: a full ARRANGER still offers confirmed overwrite", "[arranger]")
{
    Rig r;
    auto p = model::newProject();
    p->arrangement.sections.resize(base::kArrangerRows);
    p->arrangement.sections[0].pattern = 4;
    r.bus.replaceProject(std::move(p));
    r.frame();
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("arranger"));
    gui::DrawList dl;
    shell.frame(dl, r.now);
    r.touch(500, 223);
    r.tap(Control::ExtCopy);
    r.touch(500, 267);
    r.tap(Control::ExtPaste);
    REQUIRE(shell.popupOpen());
    r.ev(Kind::Turn, Control::Selector, 1); // CANCEL, OVERWRITE only
    r.tap(Control::SelectorPush);
    REQUIRE_FALSE(shell.popupOpen());
    const auto& rows = r.bus.project().arrangement.sections;
    REQUIRE(rows.size() == base::kArrangerRows);
    CHECK(rows[1].pattern == 4);
    REQUIRE(r.bus.undo());
    CHECK(rows[1].pattern == 0);
}

TEST_CASE("surface in the app: SHIFT + selector starts or queues the focused arranger row", "[arranger]")
{
    enum class StartState { Stopped, Paused, PauseQueued, Playing };
    const auto state = GENERATE(StartState::Stopped, StartState::Paused, StartState::PauseQueued, StartState::Playing);
    CAPTURE(static_cast<int>(state));
    auto project = model::newProject();
    project->settings.tempo = 130.0;
    project->settings.playArrangement = true;
    project->scenes[0].patterns[0].length = 4;
    project->arrangement.sections = {{0, 0, 3, {}}, {0, 1, 1, {}}, {1, 2, 2, 125.0}};
    edit::CommandBus bus;
    bus.replaceProject(std::move(project));
    app::EngineHost engine(2, 0, 44100.0);
    engine.sync().installProject(bus.project());
    app::GuiHost gui(bus, &engine, {});
    const auto run = [&](int blocks) {
        engine.engine().process({.frames = blocks * engine::kBlockFrames});
        engine.collect();
    };
    run(16);
    REQUIRE(gui.shell().open("arranger"));
    gui::DrawList dl;
    gui.shell().frame(dl, 1000.0);
    const auto send = [&](Kind kind, Control control, std::int16_t value = 0) {
        gui.control({.kind = kind, .control = control, .value = value, .source = hal::kSourcePanel}, 1010.0);
    };
    if (state != StartState::Stopped)
    {
        REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
        run(100);
        REQUIRE(engine.feed().arrangerRow == 0);
    }
    if (state == StartState::Paused || state == StartState::PauseQueued)
    {
        REQUIRE(engine.bridge().transport(engine::TransportCmd::Pause));
        if (state == StartState::Paused)
        {
            run(1);
            REQUIRE_FALSE(engine.feed().playing);
        }
    }
    send(Kind::Turn, Control::Selector, 3); // END OF ARRANGEMENT, even when a previous screen remembered a row.
    send(Kind::Turn, Control::Selector, -1);
    send(Kind::Press, Control::Shift);
    send(Kind::Press, Control::SelectorPush);
    send(Kind::Release, Control::SelectorPush);
    send(Kind::Release, Control::Shift);
    if (state == StartState::Playing)
    {
        run(260); // One completed pass into the three-repeat row.
        REQUIRE(engine.feed().arrangerRow == 0);
        CHECK(engine.feed().arrangerRemaining == 2);
        run(620);
    }
    else
    {
        run(1);
        CHECK(engine.feed().patternStep == 0);
    }
    CHECK(engine.feed().playing);
    CHECK(engine.feed().arrangerRow == 2);
    CHECK(engine.feed().arrangerRemaining == 2);
    CHECK(engine.feed().scene == 1);
    CHECK(engine.feed().pattern == 2);
    CHECK(engine.feed().bpm == 125.0f);
}

TEST_CASE("surface in the app: ARRANGER shows which pass of a repeated row plays", "[arranger]")
{
    auto project = model::newProject();
    project->settings.tempo = 130.0;
    project->settings.playArrangement = true;
    project->scenes[0].patterns[0].length = 4;
    project->arrangement.sections = {{0, 0, 2, {}}, {0, 1, 1, {}}};
    edit::CommandBus bus;
    bus.replaceProject(std::move(project));
    app::EngineHost engine(2, 0, 44100.0);
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    engine.sync().installProject(bus.project());
    app::GuiHost gui(bus, &engine, {});
    const auto run = [&](int blocks) {
        engine.engine().process({.frames = blocks * engine::kBlockFrames});
        engine.collect();
    };
    run(16);
    REQUIRE(gui.shell().open("arranger"));
    gui::DrawList dl;
    double now = 1000.0;
    const auto pass = [&] {
        for (int i = 0; i < 2; ++i)
        {
            dl.clear();
            gui.shell().frame(dl, now += 1000.0);
        }
        std::string found;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c).find(" / ") != std::string_view::npos)
                found += dl.textOf(c);
        return found;
    };
    CHECK(pass().empty());
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
    run(100);
    REQUIRE(engine.feed().arrangerRow == 0);
    CHECK(pass() == "1 / 2");
    const auto turn = [&](Control control, std::int16_t detents) {
        gui.control({.kind = Kind::Turn, .control = control, .value = detents, .source = hal::kSourcePanel}, now);
        run(4);
    };
    turn(Control::Selector, 3); // END OF ARRANGEMENT, then the first row
    turn(Control::Selector, -2);
    turn(Control::Knob3, 2); // REPEAT turned while the row plays: the same pass plays on
    REQUIRE(bus.project().arrangement.sections[0].repeats == 4);
    CHECK(pass() == "1 / 4");
    run(260); // past the first of the row's passes
    REQUIRE(engine.feed().arrangerRow == 0);
    CHECK(pass() == "2 / 4");
    turn(Control::Knob3, -2);
    CHECK(pass() == "2 / 2");
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Pause));
    run(4);
    CHECK(pass() == "2 / 2");
}

TEST_CASE("surface in the app: ARRANGER's song goes on with its row when the list is edited", "[arranger]")
{
    auto project = model::newProject();
    project->settings.tempo = 130.0;
    project->settings.playArrangement = true;
    for (int p = 0; p < 3; ++p)
        project->scenes[0].patterns[static_cast<std::size_t>(p)].length = 4;
    project->arrangement.sections = {{0, 0, 1, {}}, {0, 1, 4, {}}, {0, 2, 2, {}}};
    edit::CommandBus bus;
    bus.replaceProject(std::move(project));
    app::EngineHost engine(2, 0, 44100.0);
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    engine.sync().installProject(bus.project());
    app::GuiHost gui(bus, &engine, {});
    const auto run = [&](int blocks) {
        engine.engine().process({.frames = blocks * engine::kBlockFrames});
        engine.collect();
    };
    constexpr int kPass = 318; // blocks: 4 steps at 130 BPM
    run(16);
    REQUIRE(gui.shell().open("arranger"));
    gui::DrawList dl;
    double now = 1000.0;
    // The row that plays (from 1; 0 = none), its pattern and the pass the screen shows.
    const auto song = [&] {
        for (int i = 0; i < 2; ++i)
        {
            dl.clear();
            gui.shell().frame(dl, now += 1000.0);
        }
        const auto feed = engine.feed();
        auto text = std::to_string(feed.arrangerRow + 1) + ": pattern " + std::to_string(feed.pattern + 1);
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c).find(" / ") != std::string_view::npos)
                text += ", " + std::string(dl.textOf(c));
        return text;
    };
    const auto send = [&](Kind kind, Control control, std::int16_t value = 0) {
        gui.control({.kind = kind, .control = control, .value = value, .source = hal::kSourcePanel}, now);
    };
    const auto press = [&](Control key) {
        send(Kind::Press, key);
        send(Kind::Release, key);
        run(4);
    };
    const auto focus = [&](int row) {
        send(Kind::Turn, Control::Selector, 9); // END OF ARRANGEMENT
        send(Kind::Turn, Control::Selector,
             static_cast<std::int16_t>(row - 1 - static_cast<int>(bus.project().arrangement.sections.size())));
    };
    const auto move = [&](int row, std::int16_t by) {
        focus(row);
        send(Kind::Press, Control::Shift);
        send(Kind::Turn, Control::Selector, by);
        send(Kind::Release, Control::Shift);
        run(4);
    };
    REQUIRE(engine.bridge().transport(engine::TransportCmd::Play));
    run(3 * kPass + 100);
    REQUIRE(song() == "2: pattern 2, 3 / 4");

    SECTION("DELETE on it: the row in its place plays from its first pass, UNDO takes it back")
    {
        focus(2);
        press(Control::ExtClear);
        REQUIRE(bus.project().arrangement.sections.size() == 2);
        CHECK(song() == "0: pattern 2");
        CHECK(gui.shell().state().sceneLocked); // the song still plays
        press(Control::ExtUndo);
        CHECK(song() == "2: pattern 2, 3 / 4");
        press(Control::ExtRedo);
        run(kPass);
        CHECK(song() == "2: pattern 3, 1 / 2");
        press(Control::ExtUndo); // too late for the deleted row
        CHECK(song() == "3: pattern 3, 1 / 2");
        run(kPass);
        CHECK(song() == "3: pattern 3, 2 / 2");
    }
    SECTION("SHIFT + push queues row 1: DELETE and UNDO, then a copy put above it, leave it queued")
    {
        focus(1);
        send(Kind::Press, Control::Shift);
        press(Control::SelectorPush);
        send(Kind::Release, Control::Shift);
        press(Control::ExtClear);
        REQUIRE(bus.project().arrangement.sections.size() == 2);
        press(Control::ExtUndo);
        focus(1);
        press(Control::ExtCopy);
        press(Control::ExtPaste);
        REQUIRE(gui.shell().popupOpen());
        send(Kind::Turn, Control::Selector, 1); // INSERT
        press(Control::SelectorPush);
        CHECK(song() == "3: pattern 2, 3 / 4");
        run(2 * kPass);
        CHECK(song() == "2: pattern 1, 1 / 1");
    }
    SECTION("overwrite the next row during playback without disturbing the current pass")
    {
        focus(1);
        press(Control::ExtCopy);
        focus(3);
        press(Control::ExtPaste);
        REQUIRE(gui.shell().popupOpen());
        CHECK(song() == "2: pattern 2, 3 / 4");
        send(Kind::Turn, Control::Selector, 2); // OVERWRITE
        press(Control::SelectorPush);
        REQUIRE(bus.project().arrangement.sections.size() == 3);
        CHECK(bus.project().arrangement.sections[2] == bus.project().arrangement.sections[0]);
        CHECK(song() == "2: pattern 2, 3 / 4");
        press(Control::ExtUndo);
        CHECK(bus.project().arrangement.sections[2].pattern == 2);
        press(Control::ExtRedo);
        run(2 * kPass);
        CHECK(song() == "3: pattern 1, 1 / 1");
    }
    SECTION("DELETE on the row above it")
    {
        focus(1);
        press(Control::ExtClear);
        CHECK(song() == "1: pattern 2, 3 / 4");
        run(2 * kPass);
        CHECK(song() == "2: pattern 3, 1 / 2");
    }
    SECTION("a copy of it is put before it")
    {
        focus(2);
        press(Control::ExtCopy);
        press(Control::ExtPaste);
        REQUIRE(gui.shell().popupOpen());
        send(Kind::Turn, Control::Selector, 1); // INSERT
        press(Control::SelectorPush);
        REQUIRE(bus.project().arrangement.sections.size() == 4);
        REQUIRE(bus.project().arrangement.sections[1] == bus.project().arrangement.sections[2]);
        CHECK(song() == "3: pattern 2, 3 / 4");
        run(2 * kPass);
        CHECK(song() == "4: pattern 3, 1 / 2");
    }
    SECTION("it is moved up")
    {
        move(2, -1);
        CHECK(song() == "1: pattern 2, 3 / 4");
        run(2 * kPass);
        CHECK(song() == "2: pattern 1, 1 / 1");
    }
    SECTION("it is moved to the end")
    {
        move(2, 1);
        CHECK(song() == "3: pattern 2, 3 / 4");
        run(2 * kPass);
        CHECK_FALSE(engine.feed().playing);
    }
}

TEST_CASE("surface in the app: four adjacent SAMPLE steps each play a fresh attack", "[step-fresh]")
{
    const bool oldLocks = GENERATE(false, true);
    CAPTURE(oldLocks);
    constexpr int frames = 12000; // longer than two steps, with a short attack followed by a quiet tail
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(dsp::allocateSampleBuffer(frames, 1, 44100.0));
    REQUIRE(sample);
    auto* data = dsp::writableChannel(sample.get(), 0);
    for (int i = 0; i < frames; ++i)
        data[i] = (i < 500 ? 0.7f : 0.01f) * std::sin(static_cast<float>(i) * 0.1f);

    auto project = model::newProject();
    project->settings.tempo = 120.0;
    if (oldLocks)
    {
        auto& pat = project->scenes[0].patterns[0];
        pat.setLock({1, 0, model::LockSlot::Velocity, 0.0});
        pat.setLock({2, 0, model::LockSlot::Velocity, 0.0});
        pat.setLock({3, 0, model::LockSlot::Pitch, -12.0});
    }
    edit::CommandBus bus(std::move(project));
    app::EngineHost host(2, 0, 44100.0);
    app::GuiHost gui(bus, &host, {});
    bus.setApplyHook([&](const edit::ChangeSet& changes, const model::Project& p) { host.sync().apply(changes, p); });
    host.sync().installProject(bus.project());
    REQUIRE(host.bridge().installSample(0, 0, sample.get()));
    std::array<float, engine::kBlockFrames> left {}, right {};
    float* out[] = {left.data(), right.data()};
    const auto block = [&] {
        host.process({.inputs = {}, .outputs = out, .frames = engine::kBlockFrames});
        host.collect();
    };
    for (int i = 0; i < 16; ++i)
        block();

    double now = 1000.0;
    for (const auto key : {Control::Step1, Control::Step2, Control::Step3, Control::Step4})
    {
        gui.control({.kind = Kind::Press, .control = key, .value = 100, .source = hal::kSourcePanel}, now += 10);
        gui.control({.kind = Kind::Release, .control = key, .source = hal::kSourcePanel}, now += 10);
    }
    bus.flush();
    CHECK(bus.project().scenes[0].patterns[0].locks.empty());
    REQUIRE(host.bridge().transport(engine::TransportCmd::Play));
    std::array<float, 4> peaks {};
    for (int first = 0; first < 22050; first += engine::kBlockFrames)
    {
        block();
        for (std::size_t n = 0; n < peaks.size(); ++n)
        {
            const int start = static_cast<int>(n) * 22050 / 4;
            if (first >= start && first < start + 400)
                for (float v : left)
                    peaks[n] = std::max(peaks[n], std::abs(v));
        }
    }
    for (float peak : peaks)
        CHECK(peak > 0.1f);
}

TEST_CASE("surface in the app: TRACK pads sound and repeat independently while the strip is held", "[track-repeat]")
{
    const bool playing = GENERATE(false, true);
    const bool direct = GENERATE(false, true);
    const auto firstMode = GENERATE(model::TriggerMode::OneShot, model::TriggerMode::Toggle);
    CAPTURE(playing, direct, static_cast<int>(firstMode));
    constexpr int clipFrames = 256;
    std::array<std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter>, 2> samples;
    for (std::size_t i = 0; i < samples.size(); ++i)
    {
        samples[i].reset(dsp::allocateSampleBuffer(clipFrames, 1, 44100.0));
        REQUIRE(samples[i]);
        std::fill_n(dsp::writableChannel(samples[i].get(), 0), clipFrames, i == 0 ? 0.5f : -0.4f);
    }
    auto project = model::newProject();
    project->scenes[0].tracks[0].triggerMode = firstMode;
    project->scenes[0].tracks[1].output = model::OutputAssign::Out34;
    edit::CommandBus bus(std::move(project));
    app::EngineHost host(4, 0, 44100.0);
    app::GuiHost gui(bus, &host, {});
    host.sync().installProject(bus.project());
    REQUIRE(host.bridge().installSample(0, 0, samples[0].get()));
    REQUIRE(host.bridge().installSample(0, 1, samples[1].get()));
    gui.surface().router().setDirectPads(direct);

    double now = 1000.0;
    const auto event = [&](Control c, Kind kind, std::int16_t value) {
        if (direct && hal::isPad(c))
        {
            const auto pad = base::PadIndex::fromNumber(hal::indexOf(c));
            if (kind == Kind::Press)
                host.triggers().padHit(pad, value, 0);
            else if (kind == Kind::Release)
                host.triggers().padRelease(pad, 0);
        }
        gui.control({.kind = kind, .control = c, .value = value, .source = hal::kSourcePanel}, now += 10.0);
    };
    const auto tap = [&](Control c) {
        event(c, Kind::Press, 100);
        event(c, Kind::Release, 0);
    };
    constexpr int channels = 4;
    std::array<std::array<float, engine::kBlockFrames>, channels> audio {};
    std::array<float*, channels> out {audio[0].data(), audio[1].data(), audio[2].data(), audio[3].data()};
    struct Heard
    {
        unsigned audio = 0;
        unsigned repeats = 0;
    };
    const auto run = [&](int blocks) {
        Heard heard;
        for (int i = 0; i < blocks; ++i)
        {
            host.process({.inputs = {}, .outputs = out, .frames = engine::kBlockFrames});
            host.collect();
            for (int side : {0, 2})
                if (std::any_of(audio[static_cast<std::size_t>(side)].begin(), audio[static_cast<std::size_t>(side)].end(),
                                [](float v) { return std::abs(v) > 0.001f; }))
                    heard.audio |= 1u << (side / 2);
            for (const auto& e : host.engine().router().blockEvents())
                if (e.source == engine::notes::NoteSource::Repeat)
                    heard.repeats |= 1u << e.track;
        }
        return heard;
    };

    run(16);
    tap(Control::PadModeTrack);
    event(Control::Pad1, Kind::Press, 110);
    REQUIRE(run(16).audio == 1u);
    REQUIRE(host.engine().router().padState().mode == engine::notes::PadMode::Track);
    if (playing)
        tap(Control::Play);
    tap(Control::StripMode);
    event(Control::Strip, Kind::Touch, 127);
    CHECK(run(100).repeats == 1u);

    event(Control::Pad2, Kind::Press, 115);
    CHECK(gui.shell().state().selectedTrack == 2);
    const auto both = run(100);
    CHECK(both.repeats == 3u);
    CHECK(both.audio == 3u);
    event(Control::Pad1, Kind::Release, 0);
    run(16);
    const auto second = run(100);
    CHECK(second.repeats == 2u);
    CHECK((second.audio & 2u) != 0u);

    event(Control::Pad2, Kind::Release, 0);
    run(16);
    CHECK(run(100).repeats == 0u);
    event(Control::Pad2, Kind::Press, 115);
    CHECK(run(100).repeats == 2u);
    event(Control::Strip, Kind::Release, 0);
    run(16);
    CHECK(run(100).repeats == 0u);
    event(Control::Pad2, Kind::Release, 0);
    CHECK(gui.shell().current().id == "home");
}

TEST_CASE("surface in the app: STOP BUTTON's FIRST PRESS CUTS ALL is OFF by default and reaches the STOP key",
          "[stop-tails]")
{
    Rig r;
    auto& values = r.gui.shell().values();
    CHECK(values.get("transport.stopCutsLoops", 0) == 2); // STOP ALL samples
    CHECK(values.get("transport.stopCutsAll", 0) == 0);   // FIRST PRESS CUTS ALL: OFF
    r.frame();
    CHECK_FALSE(r.gui.surface().router().options().stopCutsAll);
    CHECK_FALSE(r.gui.surface().router().performer().stopCutsAll());
    values.set("transport.stopCutsAll", 0, 1);
    r.now += 1000; // the settings are read every 250 ms
    r.frame();
    CHECK(r.gui.surface().router().options().stopCutsAll);
    CHECK(r.gui.surface().router().performer().stopCutsAll());
}

TEST_CASE("surface in the app: MIXER's numbers mute other tracks while SCALE plays the selected one", "[mutes][scale]")
{
    const bool direct = GENERATE(false, true);
    CAPTURE(direct);
    edit::CommandBus bus;
    app::EngineHost engine(2, 0, 44100.0);
    engine.sync().installProject(bus.project());
    app::GuiHost gui(bus, &engine, {});
    auto& shell = gui.shell();
    auto& audio = engine.engine();
    double now = 1000.0;
    const auto frame = [&]
    {
        audio.processBlock();
        engine.collect();
        const auto feed = engine.feed();
        gui.surface().frame(now += 20, &feed);
        gui.surface().router().setDirectPads(direct);
    };
    const auto send = [&](Kind kind, Control c, std::int16_t value = 0)
    { gui.control({.kind = kind, .control = c, .value = value, .source = hal::kSourcePanel}, now += 5); };
    const auto tap = [&](Control c)
    {
        send(Kind::Press, c, 100);
        send(Kind::Release, c);
    };
    // The notes the next block starts or ends on a track: pad on / off, by the engine's own events.
    struct Notes { int on = 0, off = 0, elsewhere = 0; };
    const auto block = [&]
    {
        audio.processBlock();
        Notes n;
        for (const auto& e : audio.router().blockEvents())
            if (e.track != 2)
                ++n.elsewhere;
            else
                (e.kind == engine::notes::NoteKind::On ? n.on : n.off) += 1;
        return n;
    };
    const auto pad = [&](int number, bool down)
    {
        const auto index = base::PadIndex::fromNumber(number);
        if (direct && down)
            engine.triggers().padHit(index, 110, 0);
        else if (direct)
            engine.triggers().padRelease(index, 0);
        send(down ? Kind::Press : Kind::Release, hal::pad(number), down ? 110 : 0);
        return block();
    };
    const auto number = [&](int t)
    {
        const auto r = gui::ChannelStrip::numberHit(t);
        hal::ControlEvent e {.kind = Kind::Touch, .control = Control::Screen, .value = gui::touch::kDown};
        e.x = static_cast<std::int16_t>((r.x + r.w / 2) / gui::touch::kToCanvas);
        e.y = static_cast<std::int16_t>((r.y + r.h / 2) / gui::touch::kToCanvas);
        gui.control(e, now += 5);
        const auto n = block();
        e.value = gui::touch::kUp;
        gui.control(e, now += 5);
        return n;
    };
    const auto muted = [&](int t) { return shell.values().get("track.mute", shell.state().trackScope(t)) >= 0.5f; };

    frame();
    shell.selectTrack(3);
    tap(Control::PadModeScale);
    REQUIRE(shell.open("mixer"));
    frame();
    REQUIRE(gui.surface().router().pads().mode() == domain::PadMode::Scale);

    CHECK(pad(6, true).on == 1); // held through the mutes below
    for (const int t : {5, 1, 16})
    {
        CAPTURE(t);
        const auto during = number(t);
        CHECK(muted(t));
        CHECK(during.off == 0); // the held SCALE note goes on
        frame();
        CHECK(shell.state().selectedTrack == 3);
        CHECK(gui.surface().router().pads().mode() == domain::PadMode::Scale);
    }
    CHECK_FALSE(muted(3));
    pad(6, false);
    const auto next = pad(9, true);
    CHECK(next.on == 1); // still track 3, at the pad's degree
    CHECK(next.elsewhere == 0);
    pad(9, false);
    number(5);
    CHECK_FALSE(muted(5));
    CHECK(muted(1));
    CHECK(shell.current().id == "mixer");
    CHECK(shell.state().selectedTrack == 3);
}

TEST_CASE("surface in the app: MUTE / SOLO MEMORY is PATTERN by default and SCENE from UTILITY", "[mutes]")
{
    Rig r;
    auto& values = r.gui.shell().values();
    const auto& sc = r.bus.project().scenes[0];
    CHECK(values.get("seq.muteMemory", 0) == 0); // PATTERN
    r.frame(); // the surface reads the settings
    r.tap(Control::PadModeMute);
    r.tap(Control::Pad2);
    CHECK(sc.patterns[0].trackMutes[1]);
    CHECK_FALSE(sc.tracks[1].mute);
    CHECK(values.get("track.mute", 1) == 1); // read as it plays: the MIXER's chip shows it
    CHECK(r.gui.surface().router().performer().track(0, 1).muted); // the pad lamps
    gui::UiState shown;
    app::fillUiState(shown, r.bus.project(), nullptr, nullptr); // the screens' track states
    CHECK(shown.tracks[1].muted);
    values.set("track.mute", 1, 0); // the MIXER's chip: back on in this pattern
    CHECK_FALSE(sc.patterns[0].trackMutes[1]);
    values.set("track.solo", 4, 1);
    CHECK(sc.patterns[0].trackSolos[4]);
    CHECK_FALSE(sc.tracks[4].solo);
    values.set("track.solo", 4, 0);

    values.set("seq.muteMemory", 0, 1); // SCENE: the tracks' own mutes, as before the setting
    r.now += 2000;
    r.frame();
    r.tap(Control::Pad3);
    CHECK(sc.tracks[2].mute);
    CHECK_FALSE(sc.patterns[0].trackMutes[2]);
    values.set("track.mute", 3, 1);
    CHECK(sc.tracks[3].mute);
}

TEST_CASE("surface in the app: REC INTO OFF LANE is TURN ON by default and LEAVE OFF from UTILITY", "[motion]")
{
    Rig r;
    auto& values = r.gui.shell().values();
    CHECK(values.get("motion.recOffLane", 0) == 0); // TURN ON
    r.frame();
    CHECK(r.gui.surface().recorder().offLaneTurnsOn());
    values.set("motion.recOffLane", 0, 1); // LEAVE OFF
    r.now += 2000;
    r.frame();
    CHECK_FALSE(r.gui.surface().recorder().offLaneTurnsOn());
    values.set("motion.recOffLane", 0, 0);
    r.now += 2000;
    r.frame();
    CHECK(r.gui.surface().recorder().offLaneTurnsOn());
}

TEST_CASE("surface in the app: BAR MODE is 8 BARS by default and 4 BARS from UTILITY", "[bar-mode]")
{
    Rig r;
    auto& values = r.gui.shell().values();
    CHECK(values.get("seq.barMode", 0) == 1); // 8 BARS
    r.frame();
    auto& perf = r.gui.surface().performer();
    CHECK(perf.barMode() == model::BarMode::Eight);
    CHECK(r.gui.surface().recorder().maxPatternSteps() == base::kStepsPerPattern);
    REQUIRE(perf.setPatternLength(0, 0, base::kStepsPerPattern));

    values.set("seq.barMode", 0, 0); // 4 BARS
    r.now += 2000;
    r.frame();
    CHECK(perf.barMode() == model::BarMode::Four);
    CHECK(r.gui.surface().recorder().maxPatternSteps() == 64);
    CHECK(perf.patternLength(0, 0) == 64);
    r.shiftTap(Control::Bar2); // no SHIFT page in 4 BARS: bar 2
    CHECK(r.gui.shell().state().bars.shown() == 1);
    CHECK_FALSE(r.gui.shell().state().bars.following());

    values.set("seq.barMode", 0, 1);
    r.now += 2000;
    r.frame();
    CHECK(perf.barMode() == model::BarMode::Eight);
    CHECK(perf.patternLength(0, 0) == base::kStepsPerPattern);
    r.shiftTap(Control::Bar2); // bar 6
    CHECK(r.gui.shell().state().bars.shown() == 5);
}

TEST_CASE("surface in the app: the header's bar counter follows LENGTH, the audible bar and BAR MODE", "[bar-counter]")
{
    Rig r;
    auto& state = r.gui.shell().state();
    auto& perf = r.gui.surface().performer();
    r.frame();
    CHECK(state.patternSteps == base::kStepsPerBar);
    CHECK(state.maxBars == base::kBarsPerPattern);
    CHECK(state.playBar == -1);

    REQUIRE(perf.setPatternLength(0, 0, 88)); // five bars and a half
    CHECK(r.frame());                         // drawn at once, with nothing touched
    CHECK(state.patternSteps == 88);
    CHECK_FALSE(r.frame());

    engine::UiFeed feed;
    feed.playing = true;
    feed.ppq = 8.04;
    feed.heardPpq = 7.98; // bar 3 is rendered, bar 2 still heard
    CHECK(r.gui.surface().frame(r.now, &feed));
    CHECK(state.playBar == 1);
    feed.ppq = feed.heardPpq = 21.0; // into the half bar
    r.gui.surface().frame(r.now, &feed);
    CHECK(state.playBar == 5);
    r.tap(Control::Bar2); // the bar in view moves alone
    r.gui.surface().frame(r.now, &feed);
    CHECK(state.bars.shown() == 1);
    CHECK(state.playBar == 5);
    feed.playing = false;
    CHECK(r.gui.surface().frame(r.now, &feed));
    CHECK(state.playBar == -1);

    r.gui.shell().values().set("seq.barMode", 0, 0); // 4 BARS: four cells, all of them in the pattern
    r.now += 2000;
    r.frame();
    CHECK(state.maxBars == base::kStockBarsPerPattern);
    CHECK(state.patternSteps == 64);
}

TEST_CASE("surface in the app: the mute latch's MUTE + TRACK gesture shows MUTE LATCH in the status row")
{
    Rig r;
    using View = gui::UiState::PadMuteView;
    r.ev(Kind::Press, Control::PadModeMute);
    r.ev(Kind::Press, Control::PadModeTrack);
    r.frame();
    CHECK(r.gui.shell().state().padMuteView == View::Latch);
    r.tap(Control::Pad6);
    r.ev(Kind::Release, Control::PadModeTrack, 0);
    r.ev(Kind::Release, Control::PadModeMute, 0);
    r.frame();
    // No engine: at once, in the playing pattern (the frame read UTILITY's MUTE / SOLO MEMORY, PATTERN by default).
    CHECK(r.bus.project().scenes[0].patterns[0].trackMutes[5]);
    CHECK_FALSE(r.bus.project().scenes[0].tracks[5].mute);
    CHECK(r.gui.shell().state().padMuteView == View::None);
}


TEST_CASE("surface in the app: the selected HALF and PARAM trigger types enter on press")
{
    Rig r;
    auto& shell = r.gui.shell();
    const auto& steps = r.bus.project().scenes[0].patterns[0].cells[0];
    REQUIRE(shell.command({"seq.triggerType", 1}));
    r.ev(Kind::Press, Control::Step1);
    CHECK(steps[0].trig == model::Trig::Half);
    r.ev(Kind::Release, Control::Step1, 0);
    REQUIRE(shell.command({"seq.triggerType", 2}));
    r.ev(Kind::Press, Control::Step2);
    CHECK(steps[1].trig == model::Trig::Param);
    r.ev(Kind::Release, Control::Step2, 0);
    CHECK(steps[1].trig == model::Trig::Param);
}

TEST_CASE("surface in the app: saving blocks step edits and undo while transport still responds")
{
    Rig r;
    auto& shell = r.gui.shell();
    const auto& steps = r.bus.project().scenes[0].patterns[0].cells[0];
    r.tap(Control::Step1);
    REQUIRE(steps[0].trig == model::Trig::Full);
    gui::ProgressRequest saving;
    saving.title = "SAVING";
    auto* progress = shell.showProgress(std::move(saving));
    REQUIRE(progress != nullptr);
    r.shiftTap(Control::Scene);
    CHECK(r.screen() == "home");
    r.tap(Control::Step2);
    r.tap(Control::ExtUndo);
    CHECK(steps[0].trig == model::Trig::Full);
    CHECK(steps[1].trig == model::Trig::Off);
    r.tap(Control::Play);
    CHECK(r.gui.surface().performer().transport() == domain::TransportState::Playing);
    r.tap(Control::Stop);
    CHECK(r.gui.surface().performer().transport() == domain::TransportState::Stopped);
    progress->done();
    r.tap(Control::ExtUndo);
    CHECK(steps[0].trig == model::Trig::Off);
}

TEST_CASE("surface in the app: CHAIN ORDER is LEFT TO RIGHT by default and ORDER HELD from UTILITY", "[chain]")
{
    Rig r;
    auto& values = r.gui.shell().values();
    CHECK(values.get("seq.chainOrder", 0) == 0);
    r.frame();
    auto& perf = r.gui.surface().performer();
    const auto chain = [&] {
        r.ev(Kind::Press, Control::Step7);
        r.tap(Control::Step2);
        r.ev(Kind::Release, Control::Step7, 0);
        REQUIRE(perf.hasChain());
    };
    r.tap(Control::Pattern);
    chain();
    CHECK(perf.pendingPattern() == 1); // it starts on the left key
    values.set("seq.chainOrder", 0, 1);
    r.now += 2000;
    r.frame();
    chain();
    CHECK(perf.pendingPattern() == 6); // on the key held first
}

TEST_CASE("surface in the app: the feed's chain next pattern blinks its key until it plays", "[chain]")
{
    Rig r;
    r.frame();
    r.tap(Control::Pattern);
    r.ev(Kind::Press, Control::Step2);
    r.tap(Control::Step5); // chain 2, 5
    r.ev(Kind::Release, Control::Step2, 0);
    auto& perf = r.gui.surface().performer();
    REQUIRE(perf.hasChain());
    engine::UiFeed f {};
    f.blocks = 1000;
    f.pattern = 1;
    f.chainActive = true;
    f.chainNext = 3;
    r.gui.surface().frame(r.now, &f);
    CHECK(perf.chainNextIs(0, 3));
    f.blocks += 1000;
    f.pattern = 3;
    f.chainNext = -1;
    r.gui.surface().frame(r.now += 10, &f);
    CHECK_FALSE(perf.chainNextIs(0, 3));
    CHECK(perf.hasChain());
}

TEST_CASE("surface: SHIFT on SEQUENCE edits CONDITION separately from chance and retrigger count", "[condition]")
{
    Rig r;
    REQUIRE(r.gui.shell().open("track.sequence"));
    auto& values = r.gui.shell().values();
    const auto& track = r.bus.project().scenes[0].tracks[0];
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Turn, Control::Knob2, 1);
    r.ev(Kind::Release, Control::Shift, 0);
    CHECK(track.seq.condition == 1);
    CHECK(track.seq.retriggerCount == 1);
    r.tap(Control::Step2);
    r.tap(Control::Step3);
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Turn, Control::Knob2, 3);
    r.ev(Kind::Release, Control::Shift, 0);
    float v = 0;
    for (int i : {2, 3})
    {
        REQUIRE(values.lockOf("seq.condition", 0, i, v));
        CHECK(v == 4); // 2:2
    }
    r.ev(Kind::Press, Control::Step6);
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Turn, Control::Knob2, -1);
    r.ev(Kind::Turn, Control::Knob3, -40);
    r.ev(Kind::Release, Control::Shift, 0);
    r.ev(Kind::Release, Control::Step6, 0);
    REQUIRE(values.lockOf("seq.condition", 0, 6, v));
    CHECK(v == 0); // ALWAYS overrides the track
    REQUIRE(values.lockOf("seq.probability", 0, 6, v));
    CHECK(v == 60);
    CHECK(track.seq.condition == 1);
    CHECK(track.seq.probability == 100);
    CHECK(track.seq.retriggerCount == 1);
}

TEST_CASE("surface: AMP routes to filter cutoff and SHIFT edits a separate envelope", "[envmod]")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[0].tracks[0].insertFx[0].type = model::EffectType::MultiModeFilter;
    r.bus.replaceProject(std::move(p));
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("track.ampEnvelope"));
    const auto& track = r.bus.project().scenes[0].tracks[0];
    const auto amp = track.ampEnv;
    const auto* list = shell.viewAs<gui::screens::LfoTargetsView>("lfo.envelopeTargets");
    REQUIRE(list != nullptr);
    const auto cutoff = std::find_if(list->targets.begin(), list->targets.end(),
                                     [](const auto& row) { return row.name.ends_with("CUT OFF"); });
    REQUIRE(cutoff != list->targets.end());
    r.ev(Kind::Turn, Control::Knob6, static_cast<int>(cutoff - list->targets.begin()));
    CHECK(track.lfo.envelopeDestination == "fx1.p1");
    CHECK(track.lfo.destination.empty());
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Turn, Control::Knob1, 14);
    r.ev(Kind::Turn, Control::Knob2, 25);
    r.ev(Kind::Turn, Control::Knob5, -10);
    r.ev(Kind::Turn, Control::Knob6, -42);
    CHECK(shell.strip().model().tab == "MOD ENVELOPE");
    CHECK(track.lfo.envelopeAttack == 14);
    CHECK(track.lfo.envelopeHold == 25);
    CHECK(track.lfo.envelopeDecay == 54);
    CHECK(track.lfo.envelopeDepth == -42);
    CHECK(track.ampEnv == amp);
    const auto rail = gui::layout::railItem(0);
    r.touch(rail.x + rail.w / 2, rail.y + rail.h / 2);
    CHECK(shell.popupOpen());
    r.tap(Control::Back);
    r.ev(Kind::Release, Control::Shift, 0);
    r.ev(Kind::Turn, Control::Knob6, -100);
    CHECK(track.lfo.envelopeDestination.empty());
    CHECK(track.lfo.envelopeDepth == -42);
    CHECK(r.bus.undo());
    CHECK(track.lfo.envelopeDestination == "fx1.p1");
}

TEST_CASE("surface in the app: SCALE and pad notes stay live while editing the touch arp root", "[ribbon][scale]")
{
    namespace a = model::touch;
    const bool direct = GENERATE(false, true);
    CAPTURE(direct);
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[0];
    track.type = model::TrackType::Midi;
    track.midi.notes = {60, 0, 0, 0};
    track.midiScale.type = 6;
    project->ribbon.arp[0] = a::preset(0);
    project->ribbon.arp[0][a::Source] = 1;
    edit::CommandBus bus;
    bus.replaceProject(std::move(project));
    app::EngineHost engine(2, 0, 44100.0);
    engine.sync().installProject(bus.project());
    app::GuiHost gui(bus, &engine, {});
    app::SettingsValues settings;
    settings.attachProject(&bus);
    app::UtilitySync sync(engine.bridge(), settings, &bus);
    auto& audio = engine.engine();
    auto& shell = gui.shell();
    double now = 1000.0;
    gui::DrawList dl;
    const auto frame = [&]
    {
        sync.frame();
        audio.process({.frames = engine::kBlockFrames});
        engine.collect();
        const auto feed = engine.feed();
        gui.surface().frame(now += 20, &feed);
        // SurfaceHost follows the attached panel each frame. This fixture supplies the fast path.
        gui.surface().router().setDirectPads(direct);
        dl.clear();
        shell.frame(dl, now);
    };
    const auto send = [&](Kind kind, Control c, std::int16_t value = 0)
    {
        gui.control({.kind = kind, .control = c, .value = value, .source = hal::kSourcePanel}, now += 5);
    };
    const auto tap = [&](Control c)
    {
        send(Kind::Press, c, 100);
        send(Kind::Release, c);
    };
    frame();
    tap(Control::StripMode);
    tap(Control::StripMode);
    send(Kind::Press, Control::StripMode);
    now += 500;
    frame();
    REQUIRE(shell.current().id == "home"); // held: quick map is armed, the editor waits for the release
    send(Kind::Release, Control::StripMode);
    frame();
    REQUIRE(shell.current().id == "utility.touchStrip.live");
    tap(Control::PadModeScale);
    frame();
    REQUIRE(gui.surface().router().pads().mode() == domain::PadMode::Scale);
    REQUIRE(audio.touchArp().enabled());
    if (direct)
        engine.triggers().padHit(base::PadIndex::fromNumber(3), 110, 0);
    send(Kind::Press, Control::Pad3, 110);
    send(Kind::Touch, Control::Strip, 90);
    frame();
    REQUIRE(audio.touchArp().size() == 1);
    const int before = audio.touchArp().hit().key;
    CHECK(before == 63);
    tap(Control::SelectorPush);
    frame();
    send(Kind::Turn, Control::Knob5, 2);
    frame();
    REQUIRE(bus.project().ribbon.arpRoot[0] == 3);
    CHECK(audio.ribbon().arpRoot() == 3);
    for (int b = 0; b < 86; ++b)
        audio.processBlock();
    CHECK(audio.touchArp().hit().key == before + 2);
    CHECK(audio.touchArp().playhead() == 1);
    // Pad 3 is still E-flat. Change D minor to D major without releasing the pad or strip.
    send(Kind::Turn, Control::Knob6, -1);
    frame();
    REQUIRE(audio.ribbon().arp()[a::Scale] == a::Major);
    for (int b = 0; b < 86; ++b)
        audio.processBlock();
    CHECK(audio.touchArp().chord()[0] == 63);
    CHECK(audio.touchArp().hit().key == 66);
    CHECK(audio.touchArp().playhead() == 2);
    // Link the pad while it is still held and switch to D minor pentatonic. Pad 3 becomes G.
    gui.touch({hal::TouchEvent::Kind::Down, 732, 164}, now += 5);
    gui.touch({hal::TouchEvent::Kind::Up, 732, 164}, now += 5);
    frame();
    REQUIRE(bus.project().ribbon.arpLinkPads[0]);
    CHECK_FALSE(bus.project().ribbon.arpLinkPads[1]);
    send(Kind::Turn, Control::Knob6, 10);
    frame();
    REQUIRE(audio.ribbon().arp()[a::Scale] == a::MinorPenta);
    for (int b = 0; b < 86; ++b)
        audio.processBlock();
    CHECK(audio.touchArp().chord()[0] == 67);
    CHECK(audio.touchArp().hit().key == 67);
    CHECK(audio.touchArp().playhead() == 3);
    CHECK(audio.uiFeed().stripRootPads == 0x8421u); // degrees 1, 6, 11 and 16
    // A step entered now takes the note the linked pad plays, not SET SCALE's.
    tap(Control::Step1);
    REQUIRE(bus.project().scenes[0].patterns[0].lock(0, 0, model::LockSlot::MidiNote) != nullptr);
    CHECK(bus.project().scenes[0].patterns[0].lock(0, 0, model::LockSlot::MidiNote)->value == 67.0);
    CHECK(bus.project().scenes[0].tracks[0].midiScale.type == 6);
    CHECK(bus.project().scenes[0].tracks[0].midiScale.rootNote == 60);
    CHECK(shell.current().id == "utility.touchStrip.live");
    CHECK(shell.state().selectedTrack == 1);
    CHECK(gui.surface().router().pads().mode() == domain::PadMode::Scale);
    if (direct)
        engine.triggers().padRelease(base::PadIndex::fromNumber(3), 0);
    send(Kind::Release, Control::Pad3);
    frame();
    CHECK(audio.touchArp().size() == 0);
    CHECK(audio.touchArp().playhead() == -1);
    // Strike a new key with the grid still open and the strip still down.
    if (direct)
        engine.triggers().padHit(base::PadIndex::fromNumber(1), 110, 0);
    send(Kind::Press, Control::Pad1, 110);
    frame();
    REQUIRE(audio.touchArp().size() == 1);
    CHECK(audio.touchArp().hit().key == 62);
    if (direct)
        engine.triggers().padRelease(base::PadIndex::fromNumber(1), 0);
    send(Kind::Release, Control::Pad1);
    frame();
    CHECK(audio.touchArp().size() == 0);
    send(Kind::Release, Control::Strip);
    tap(Control::PadModeScale);
    frame();
    CHECK(gui.surface().router().pads().mode() == domain::PadMode::Play);
    CHECK(shell.current().id == "utility.touchStrip.live");
}

TEST_CASE("surface in the app: BACK history, cycle collapse, peer tabs, HOME toggle, and Slot A", "[nav][back]")
{
    Rig r;
    auto& shell = r.gui.shell();
    const auto renderFrame = [&] {
        gui::DrawList dl;
        shell.frame(dl, r.now);
    };
    const auto tapSlotA = [&] {
        renderFrame();
        r.touch(gui::layout::slotA.x + 40, gui::layout::slotA.y + 30);
    };
    const auto tapMenu = [&](int i) {
        renderFrame();
        const auto m = gui::layout::menuButton(i);
        r.touch(m.x + m.w / 2, m.y + m.h / 2);
    };
    r.frame();
    renderFrame();
    CHECK(r.screen() == "home");

    // 1. Slot A on HOME opens PROJECT.
    tapSlotA();
    CHECK(r.screen() == "project");
    r.tap(Control::Back);
    CHECK(r.screen() == "home");

    // 2. Top-level hub entered from HOME keeps PROJECT on Slot A; lateral jump shows BACK on Slot A.
    tapMenu(1); // MIXER
    CHECK(r.screen() == "mixer");
    tapSlotA();
    CHECK(r.screen() == "project");
    r.tap(Control::Back);
    CHECK(r.screen() == "mixer");
    tapMenu(4); // UTILITY (lateral jump MIXER -> UTILITY)
    CHECK(r.screen() == "utility");
    r.frame();
    tapSlotA(); // Slot A shows BACK here and returns to MIXER
    CHECK(r.screen() == "mixer");
    r.tap(Control::Back);
    CHECK(r.screen() == "home");

    // 3. Cycle collapse: HOME -> MIXER -> XY FX -> MIXER -> BACK -> HOME.
    tapMenu(1);
    tapMenu(2);
    tapMenu(1);
    CHECK(r.screen() == "mixer");
    r.tap(Control::Back);
    CHECK(r.screen() == "home");

    // 4. Peer-tab replacement: MIXER -> mixer.meter -> mixer.image -> BACK -> MIXER.
    REQUIRE(shell.open("mixer"));
    REQUIRE(shell.open("mixer.meter"));
    REQUIRE(shell.open("mixer.image"));
    r.frame();
    tapSlotA(); // child page shows BACK on Slot A
    CHECK(r.screen() == "mixer");
    r.tap(Control::Back);
    CHECK(r.screen() == "home");

    // 5. Child page utility.audio shows BACK on Slot A.
    REQUIRE(shell.open("utility"));
    REQUIRE(shell.open("utility.audio"));
    r.frame();
    tapSlotA();
    CHECK(r.screen() == "utility");
    r.tap(Control::Back);
    CHECK(r.screen() == "home");

    // 6. HOME <-> BACK quick-return toggle, and mashing BACK dead-stops at HOME.
    REQUIRE(shell.open("track.menu"));
    REQUIRE(shell.open("track.sequence"));
    r.tap(Control::Home);
    CHECK(r.screen() == "home");
    r.tap(Control::Back);
    CHECK(r.screen() == "track.sequence");
    r.tap(Control::Back);
    CHECK(r.screen() == "home");
    r.tap(Control::Back); // dead-stop after arriving at HOME via BACK
    CHECK(r.screen() == "home");

    // Pressing HOME while already on HOME clears quick-return bookmark.
    REQUIRE(shell.open("mixer"));
    r.tap(Control::Home);
    r.tap(Control::Home);
    r.tap(Control::Back);
    CHECK(r.screen() == "home");

    // 7. track.menu -> mixer restores return track on BACK.
    r.gui.shell().selectTrack(4);
    REQUIRE(shell.open("track.menu"));
    REQUIRE(shell.open("mixer"));
    r.gui.shell().selectTrack(7);
    CHECK(shell.state().selectedTrack == 7);
    r.tap(Control::Back);
    CHECK(r.screen() == "track.menu");
    CHECK(shell.state().selectedTrack == 4);
}

TEST_CASE("surface in the app: BACK exits XY FX assigning and SceneManager pattern drill-down", "[nav][back]")
{
    Rig r;
    auto& shell = r.gui.shell();
    r.frame();

    // 1. XY FX track assignment overlay and inline editing exit on BACK without leaving XY FX.
    REQUIRE(shell.open("xyfx"));
    r.frame();
    r.touch(1020, 222); // kTracksRow
    r.tap(Control::Back);
    CHECK(r.screen() == "xyfx");
    r.ev(Kind::Turn, Control::Selector, 1); // RowKind::Mix
    r.tap(Control::SelectorPush);           // editing_ = true
    r.tap(Control::Back);
    CHECK(r.screen() == "xyfx");
    r.tap(Control::Back);
    CHECK(r.screen() == "home");

    // 2. SceneManager PATTERN tab level 1 steps back to level 0 on BACK, while SHIFT + SCENE closes directly.
    r.shiftTap(Control::Scene);
    REQUIRE(r.screen() == "sceneManager");
    r.tap(Control::SelectorPush); // level 0 -> level 1 (patterns of focused scene)
    r.tap(Control::Back);
    CHECK(r.screen() == "sceneManager");
    r.tap(Control::Back);
    CHECK(r.screen() == "home");

    r.shiftTap(Control::Scene);
    REQUIRE(r.screen() == "sceneManager");
    r.tap(Control::SelectorPush); // level 1 again
    r.shiftTap(Control::Scene);   // toggle closes SceneManager directly
    CHECK(r.screen() == "home");
}

TEST_CASE("surface in the app: SHIFT + the UTILITY key lists the undo steps and goes to one of them", "[undo][redo][history]")
{
    Rig r;
    auto& shell = r.gui.shell();
    const auto drew = [&](std::string_view text) {
        gui::DrawList dl;
        shell.frame(dl, r.now);
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
                return true;
        return false;
    };
    const auto cell = [&](int step) { return r.bus.project().scenes[0].patterns[0].cells[0][static_cast<std::size_t>(step)].trig; };
    const auto utility = [&] {
        const auto key = gui::layout::menuButton(4);
        r.ev(Kind::Press, Control::Shift);
        r.touch(key.x + key.w / 2, key.y + key.h / 2);
        r.ev(Kind::Release, Control::Shift, 0);
        r.frame();
    };
    r.frame();
    r.tap(Control::Step1);
    r.tap(Control::Step5);
    r.tap(Control::Step9);
    REQUIRE(r.bus.history().undoDepth() == 3);
    utility();
    REQUIRE(r.screen() == "history");
    CHECK(drew("SCENE 01 \xC2\xB7 PATTERN 01 \xC2\xB7 TRACK 1 \xC2\xB7 STEP 9"));
    CHECK(drew("OFF \xE2\x86\x92 ON"));
    CHECK(drew("UNDO 1 STEP"));

    r.ev(Kind::Turn, Control::Selector, 1);
    CHECK(drew("UNDO 2 STEPS"));
    r.tap(Control::SelectorPush);
    CHECK(cell(8) == model::Trig::Off);
    CHECK(cell(4) == model::Trig::Off);
    CHECK(cell(0) == model::Trig::Full);
    CHECK(drew("REDO 1 STEP")); // the picked step is the one that comes back next
    r.shiftTap(Control::Home); // … and the page follows a redo from the keys
    CHECK(cell(4) == model::Trig::Full);
    CHECK(drew("+1"));
    CHECK_FALSE(drew("+2"));

    // A step key still edits here: its step is new at the top, and the undone one is gone.
    r.tap(Control::Step13);
    CHECK(drew("SCENE 01 \xC2\xB7 PATTERN 01 \xC2\xB7 TRACK 1 \xC2\xB7 STEP 13"));
    CHECK_FALSE(drew("SCENE 01 \xC2\xB7 PATTERN 01 \xC2\xB7 TRACK 1 \xC2\xB7 STEP 9"));
    utility();
    CHECK(r.screen() == "home");
}

TEST_CASE("surface in the app: SHIFT + BACK/HOME undo and redo 16 steps across edits with toast feedback", "[undo][redo]")
{
    int exits = 0;
    app::AppContext ctx;
    ctx.exitToBootmenu = [&] { ++exits; };
    Rig r(ctx);
    auto& shell = r.gui.shell();
    const auto drewToast = [&](std::string_view text) {
        gui::DrawList dl;
        shell.frame(dl, r.now);
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
                return true;
        return false;
    };
    r.frame();

    // Make 17 project edits, one more than the history keeps, so edit 1 is evicted.
    // 1: Step 1 trigger (evicted)
    r.tap(Control::Step1);
    REQUIRE(r.bus.project().scenes[0].patterns[0].cells[0][0].trig == model::Trig::Full);
    // 2-13: twelve tracks' pan
    constexpr int kMore = 12;
    for (int t = 0; t < kMore; ++t)
        REQUIRE(r.bus.execute(std::make_unique<edit::SetParam>(
            params::ParamId::TrackPan, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {t + 4}), 11)));
    // 14: Track 1 volume turn
    const int volBefore = r.bus.project().scenes[0].tracks[0].volume;
    r.ev(Kind::Turn, Control::Knob1, -5);
    REQUIRE(r.bus.project().scenes[0].tracks[0].volume != volBefore);
    const int volAfter = r.bus.project().scenes[0].tracks[0].volume;
    // 15: Mute track 2 via MUTE mode + Pad 2 (PATTERN mute memory is default after frame())
    r.tap(Control::PadModeMute);
    r.tap(Control::Pad2);
    r.tap(Control::PadModeMute);
    REQUIRE(r.bus.project().scenes[0].patterns[0].trackMutes[1]);
    // 16: Toggle project MIDI OUT clock setting
    REQUIRE(shell.values().get("midi.out.clock", 0) == 1.0f);
    shell.values().set("midi.out.clock", 0, 0.0f);
    REQUIRE_FALSE(r.bus.project().midi.output.clock);
    // 17: Step 5 trigger
    r.tap(Control::Step5);
    REQUIRE(r.bus.project().scenes[0].patterns[0].cells[0][4].trig == model::Trig::Full);

    CHECK(r.bus.history().undoDepth() == 16);

    // Undo them with SHIFT + BACK (including while Length mode is active).
    r.shiftTap(Control::Pattern);
    r.shiftTap(Control::Back);
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][4].trig == model::Trig::Off);
    r.tap(Control::Back); // bare BACK exits Length mode cleanly
    r.shiftTap(Control::Back);
    CHECK(r.bus.project().midi.output.clock);
    r.shiftTap(Control::Back);
    CHECK_FALSE(r.bus.project().scenes[0].patterns[0].trackMutes[1]);
    r.shiftTap(Control::Back);
    CHECK(r.bus.project().scenes[0].tracks[0].volume == volBefore);

    for (int t = kMore; t-- > 0;)
    {
        const auto& track = r.bus.project().scenes[0].tracks[static_cast<std::size_t>(t + 4)];
        REQUIRE(track.pan == 11);
        r.shiftTap(Control::Back);
        CHECK(track.pan == 0);
    }

    // The 17th SHIFT + BACK cannot undo evicted edit 1 and shows NOTHING TO UNDO.
    r.shiftTap(Control::Back);
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][0].trig == model::Trig::Full);
    CHECK(drewToast("NOTHING TO UNDO"));

    // Redo them all with SHIFT + HOME.
    for (int t = 0; t < kMore; ++t)
        r.shiftTap(Control::Home);
    CHECK(r.bus.project().scenes[0].tracks[4 + kMore - 1].pan == 11);
    r.shiftTap(Control::Home);
    CHECK(r.bus.project().scenes[0].tracks[0].volume == volAfter);
    r.shiftTap(Control::Home);
    CHECK(r.bus.project().scenes[0].patterns[0].trackMutes[1]);
    r.shiftTap(Control::Home);
    CHECK_FALSE(r.bus.project().midi.output.clock);
    r.shiftTap(Control::Home);
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][4].trig == model::Trig::Full);
    r.shiftTap(Control::Home);
    CHECK(drewToast("NOTHING TO REDO"));

    // A step that may not run: whoever refuses it says why, and that stays on the screen.
    r.bus.setGuard([&](const edit::Command&) {
        shell.showToast("Save the take first");
        return true;
    });
    r.shiftTap(Control::Back);
    CHECK(drewToast("Save the take first"));
    CHECK(r.bus.history().undoDepth() == 16);
    r.bus.setGuard(nullptr);
    r.bus.beginGroup("RECORD");
    r.shiftTap(Control::Back);
    CHECK(drewToast("UNDO UNAVAILABLE"));
    r.bus.endGroup();

    // Open modal popup blocks SHIFT + BACK undo and SHIFT + HOME redo.
    REQUIRE(shell.open("track.type"));
    REQUIRE(shell.popupOpen());
    r.shiftTap(Control::Back);
    r.shiftTap(Control::Home);
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][4].trig == model::Trig::Full);
    r.tap(Control::Back);
    REQUIRE_FALSE(shell.popupOpen());

    // 2 s SHIFT + BACK hold still triggers exitToBootmenu without undoing.
    r.bus.checkpoint();
    r.ev(Kind::Press, Control::Shift);
    r.ev(Kind::Press, Control::Back);
    r.now += 2000;
    r.frame();
    r.ev(Kind::Release, Control::Back, 0);
    r.ev(Kind::Release, Control::Shift, 0);
    CHECK(exits == 1);
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][4].trig == model::Trig::Full);
}

TEST_CASE("surface in the app: multi-step lock turns coalesce into 1 undo step, ExtUndo/ExtRedo match, and inline edit cancels",
          "[undo][redo]")
{
    Rig r;
    auto& shell = r.gui.shell();
    const auto drewToast = [&](std::string_view text) {
        gui::DrawList dl;
        shell.frame(dl, r.now);
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
                return true;
        return false;
    };
    r.frame();

    // 1. Holding Step 1 + Step 5 (with existing triggers) while turning Knob 1 across multiple detents creates 1 undo step.
    r.tap(Control::Step1);
    r.tap(Control::Step5);
    const auto depthBeforeLocks = r.bus.history().undoDepth();
    REQUIRE(depthBeforeLocks == 2);
    r.ev(Kind::Press, Control::Step1);
    r.ev(Kind::Press, Control::Step5);
    r.ev(Kind::Turn, Control::Knob1, -3);
    r.ev(Kind::Turn, Control::Knob1, -2);
    r.ev(Kind::Release, Control::Step1, 0);
    r.ev(Kind::Release, Control::Step5, 0);
    const auto& pat = r.bus.project().scenes[0].patterns[0];
    REQUIRE(pat.lock(0, 0, model::LockSlot::Volume) != nullptr);
    REQUIRE(pat.lock(4, 0, model::LockSlot::Volume) != nullptr);
    CHECK(r.bus.history().undoDepth() == depthBeforeLocks + 1);
    r.shiftTap(Control::Back);
    CHECK(pat.lock(0, 0, model::LockSlot::Volume) == nullptr);
    CHECK(pat.lock(4, 0, model::LockSlot::Volume) == nullptr);

    // 2. ExtUndo / ExtRedo respect modal popups and show toast feedback when closed.
    r.tap(Control::Step2);
    REQUIRE(pat.cells[0][1].trig == model::Trig::Full);
    REQUIRE(shell.open("track.type"));
    REQUIRE(shell.popupOpen());
    r.tap(Control::ExtUndo);
    CHECK(pat.cells[0][1].trig == model::Trig::Full);
    r.tap(Control::Back);
    REQUIRE_FALSE(shell.popupOpen());
    r.tap(Control::ExtUndo);
    CHECK(pat.cells[0][1].trig == model::Trig::Off);
    r.tap(Control::ExtRedo);
    CHECK(pat.cells[0][1].trig == model::Trig::Full);
    CHECK(drewToast("REDO: STEP"));

    // 3. Inline edit in UTILITY cancels cleanly when SHIFT + BACK runs undo.
    REQUIRE(shell.open("utility.channelMapIn"));
    r.frame();
    r.tap(Control::SelectorPush);           // enter inline editing on TRACK 1
    r.ev(Kind::Turn, Control::Selector, 1); // preview CH 2 (not committed)
    r.shiftTap(Control::Back);
    CHECK(pat.cells[0][1].trig == model::Trig::Off);
    CHECK(r.bus.project().midi.input.channels[0] == 1);
    r.tap(Control::Back); // inline editing was already cancelled, so BACK leaves at once
    CHECK(r.screen() == "home");
}

TEST_CASE("surface in the app: with a step held, TRACK MENU's knob 6 is its chance on every card", "[chance]")
{
    Rig r;
    auto& shell = r.gui.shell();
    REQUIRE(shell.open("track.menu"));
    auto& values = shell.values();
    gui::DrawList dl;
    const auto knob = [&] { // knob 6's value as the strip shows it
        dl.clear();
        shell.frame(dl, r.now += 100);
        return std::string(shell.strip().model().columns[5].valueText);
    };
    const auto lock = [&](std::string_view key, int step) { // -1 = none
        float v = -1;
        return values.lockOf(key, 0, step, v) ? static_cast<int>(std::lround(v)) : -1;
    };
    constexpr std::string_view probability = "seq.probability", condition = "seq.condition";
    (void)knob();
    r.tap(Control::Step2);
    r.ev(Kind::Press, Control::Step2);
    CHECK(knob() == "100%");
    for (const auto& [text, saved] : {std::pair {"1ST", 1}, std::pair {"!1ST", 2}, std::pair {"1:2", 3}})
    {
        CAPTURE(text);
        r.ev(Kind::Turn, Control::Knob6, 1);
        CHECK(knob() == text);
        CHECK(lock(condition, 2) == saved);
        CHECK(lock(probability, 2) == 100);
    }
    r.ev(Kind::Turn, Control::Knob6, -4); // back through 100 % in one go
    CHECK(knob() == "99%");
    CHECK(lock(condition, 2) <= 0);
    CHECK(lock(probability, 2) == 99);
    r.ev(Kind::Release, Control::Step2, 0);
    CHECK(values.get(probability, 0) == 100); // the track's own stay
    CHECK(values.get(condition, 0) == 0);
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][1].trig == model::Trig::Full); // held, not tapped away
    REQUIRE(r.bus.undo()); // the whole hold is one step
    CHECK(lock(probability, 2) == -1);
    CHECK(lock(condition, 2) == -1);
    REQUIRE(r.bus.redo());

    (void)knob();
    const auto tab = std::string(shell.strip().model().tab);
    r.ev(Kind::Turn, Control::Selector, 3); // another card under the rotary
    (void)knob();
    CHECK(shell.strip().model().tab != tab);
    values.setLock(condition, 0, 2, 11);
    r.ev(Kind::Press, Control::Step2);
    CHECK(knob() == "99% 4:4"); // both, as SEQUENCE's own knobs can set them
    r.ev(Kind::Turn, Control::Knob6, -49);
    CHECK(knob() == "50% 4:4");
    r.tap(Control::Step4); // a second held step turns from its own value
    r.ev(Kind::Press, Control::Step4);
    r.ev(Kind::Turn, Control::Knob6, 1);
    CHECK(lock(probability, 2) == 51);
    CHECK(lock(condition, 2) == 11);
    CHECK(lock(probability, 4) == 100);
    CHECK(lock(condition, 4) == 1);
    r.ev(Kind::Release, Control::Step4, 0);
    r.ev(Kind::Press, Control::Shift); // SHIFT: the card's own knob
    r.ev(Kind::Turn, Control::Knob6, 5);
    r.ev(Kind::Release, Control::Shift, 0);
    CHECK(lock(probability, 2) == 51);
    CHECK(lock(condition, 2) == 11);
    r.ev(Kind::Turn, Control::Knob6, 1000);
    CHECK(lock(condition, 2) == 37); // the last one
    CHECK(knob() == "8:8");
    r.ev(Kind::Release, Control::Step2, 0);

    // A card without a SHIFT page of its own.
    r.ev(Kind::Turn, Control::Selector, -40);
    (void)knob();
    for (int i = 0; i < 40 && shell.strip().model().tab != "PLAYBACK"; ++i)
    {
        r.ev(Kind::Turn, Control::Selector, 1);
        (void)knob();
    }
    REQUIRE(shell.strip().model().tab == "PLAYBACK");
    r.ev(Kind::Press, Control::Step2);
    r.ev(Kind::Press, Control::Shift);
    (void)knob();
    r.ev(Kind::Turn, Control::Knob6, -5);
    r.ev(Kind::Release, Control::Shift, 0);
    (void)knob();
    CHECK(lock(condition, 2) == 37);
    r.ev(Kind::Turn, Control::Knob6, -5);
    CHECK(lock(condition, 2) == 32);
    r.ev(Kind::Release, Control::Step2, 0);
}

TEST_CASE("surface in the app: TRACK MENU's BANK SELECT and PROG CHANGE knobs lock on a held step",
          "[midi-program-scope]")
{
    Rig r;
    auto& shell = r.gui.shell();
    auto& values = shell.values();
    values.set("track.type", 0, static_cast<float>(model::TrackType::Midi));
    REQUIRE(shell.open("track.menu"));
    gui::DrawList dl;
    const auto focus = [&](std::string_view tab) {
        r.ev(Kind::Turn, Control::Selector, -40);
        for (int i = 0; i < 40; ++i)
        {
            dl.clear();
            shell.frame(dl, r.now += 100);
            if (shell.strip().model().tab == tab)
                return true;
            r.ev(Kind::Turn, Control::Selector, 1);
        }
        return false;
    };
    float v = -1;
    r.tap(Control::Step3);
    for (const auto& [tab, knob, key] : {std::tuple {"BANK SELECT", Control::Knob1, "midi.bankMsb"},
                                         std::tuple {"BANK SELECT", Control::Knob2, "midi.bankLsb"},
                                         std::tuple {"PROG CHANGE", Control::Knob1, "midi.program"}})
    {
        CAPTURE(tab, key);
        REQUIRE(focus(tab));
        const float own = values.get(key, 0);
        r.ev(Kind::Press, Control::Step3);
        r.ev(Kind::Turn, knob, 5);
        r.ev(Kind::Release, Control::Step3, 0);
        REQUIRE(values.lockOf(key, 0, 3, v));
        CHECK(v > own);
        CHECK(values.get(key, 0) == own); // the track's stays
        CHECK_FALSE(values.lockOf(key, 0, 4, v));
    }
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][2].trig == model::Trig::Full);
}
