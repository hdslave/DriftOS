// UTILITY's list pages against v1's frames (tests/snapshot/v1/utility*.dl): the SettingsList body with v1's rows, the
// UTILITY settings' defaults (gui/screens/utility/SettingsColumns.h) and the device data v1's capture had (no
// providers: no audio device, no MIDI port, no library location — the UtilityView below is empty). The breadcrumb
// differs: a sub-page's parent is now its category (UTILITY › MIDI › MIDI PORTS). UTILITY itself is the category panel
// (SettingsHub.cpp), not v1's single list, so its v1 frame (utility.dl) is not compared; the behaviour cases below
// cover it.
#include "snapshot/Fixture.h"

#include "gui/screens/utility/SettingsColumns.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/screens/utility/UtilityView.h"
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/StatusRow.h"

#include <algorithm>
#include <array>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <catch_amalgamated.hpp>

namespace
{
bool drewText(const snapshot::ShellFixture& fx, std::string_view text)
{
    for (const auto& cmd : fx.dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && fx.dl.textOf(cmd) == text)
            return true;
    return false;
}

void checkPage(std::string_view id, std::string_view golden)
{
    static const gui::screens::utility::UtilityView view {}; // v1's capture: every provider empty
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    fx.views[std::string(gui::screens::utility::kUtilityView)] = &view;
    REQUIRE(fx.shell->open(id));
    fx.settle();
    REQUIRE(fx.shell->current().id == id);
    const auto d = fx.against(golden);
    INFO(golden << ": differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1
                << "]");
    CHECK(d.sameBelowStatusRow());
}
} // namespace

TEST_CASE("snapshot.utility: a full breadcrumb leaves room for Home and the ellipsis", "[snapshot][theme]")
{
    using gui::StatusRow;
    std::array<std::string_view, StatusRow::kMaxSegments> path;
    path.fill("DEVICE SETTINGS");
    std::array<int, StatusRow::kMaxSegments> parts {};
    const auto wide = [](gui::TextStyleId, std::string_view) { return 180.0f; };
    const int count = StatusRow::layout(path, wide, parts);
    REQUIRE(count == 3);
    CHECK(parts[0] == 0);
    CHECK(parts[1] == -1);
    CHECK(parts[2] == static_cast<int>(path.size()) - 1);
}

TEST_CASE("snapshot.utility: AUDIO DEVICE shows the actual period and no idle toggles", "[snapshot]")
{
    namespace u = gui::screens::utility;
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    u::UtilityView view;
    view.unitAudio = true;
    view.audioFormat = "44.1 kHz / 64 frames";
    fx.views[std::string(u::kUtilityView)] = &view;
    REQUIRE(fx.shell->open("utility.audioDevice"));
    fx.settle();
    CHECK(drewText(fx, "INTERNAL (NO EXTERNAL DEVICE)"));
    CHECK(drewText(fx, view.audioFormat));
    CHECK_FALSE(drewText(fx, "OUTPUT CHANNEL MAP"));
    CHECK_FALSE(drewText(fx, "HYBRID"));
    CHECK_FALSE(drewText(fx, "PARITY MODE"));
    CHECK_FALSE(drewText(fx, "BUFFER SIZE"));
}
TEST_CASE("snapshot.utility: CHANNEL MAPPING (MIDI IN) is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.channelMapIn", "utility_channelMapIn");
}
TEST_CASE("snapshot.utility: CHANNEL MAPPING (MIDI OUT) is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.channelMapOut", "utility_channelMapOut");
}
TEST_CASE("snapshot.utility: MIDI PORTS is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.midiPorts", "utility_midiPorts");
}
TEST_CASE("snapshot.utility: LIBRARY LOCATIONS is v1's frame below the breadcrumb", "[snapshot]")
{
    checkPage("utility.library", "utility_library");
}

// ---- behaviour (v1 tests/ui/UtilityTest.cpp's core cases): focus, sub-pages, editing through the ParamSource ----
namespace
{
using Kind = hal::ControlEvent::Kind;
void send(snapshot::ShellFixture& fx, Kind kind, hal::Control c, int value = 0)
{
    hal::ControlEvent e;
    e.kind = kind;
    e.control = c;
    e.value = static_cast<std::int16_t>(value);
    fx.shell->dispatch(e, fx.now);
    fx.settle();
}
void turn(snapshot::ShellFixture& fx, int detents)
{
    send(fx, Kind::Turn, hal::Control::Selector, detents);
}
void push(snapshot::ShellFixture& fx)
{
    send(fx, Kind::Press, hal::Control::SelectorPush);
    send(fx, Kind::Release, hal::Control::SelectorPush);
}
void back(snapshot::ShellFixture& fx)
{
    send(fx, Kind::Press, hal::Control::Back);
    send(fx, Kind::Release, hal::Control::Back);
}
} // namespace

void shiftTurn(snapshot::ShellFixture& fx, int detents)
{
    send(fx, Kind::Press, hal::Control::Shift);
    turn(fx, detents);
    send(fx, Kind::Release, hal::Control::Shift);
}
void tap(snapshot::ShellFixture& fx, float canvasX, float canvasY)
{
    hal::ControlEvent e;
    e.kind = Kind::Touch;
    e.control = hal::Control::Screen;
    e.x = static_cast<std::int16_t>(canvasX / gui::touch::kToCanvas);
    e.y = static_cast<std::int16_t>(canvasY / gui::touch::kToCanvas);
    e.value = gui::touch::kDown;
    fx.shell->dispatch(e, fx.now);
    e.value = gui::touch::kUp;
    fx.shell->dispatch(e, fx.now);
    fx.settle();
}

TEST_CASE("snapshot.utility: the BACK arrow leaves UTILITY for the screen that opened it", "[snapshot][nav]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx(false);
    const bool onRelease = GENERATE(false, true);
    fx.values.set("ui.touchRelease", 0, onRelease ? 1 : 0);
    fx.settle();
    const auto hit = [&](gui::RectF r) { tap(fx, r.x + r.w / 2, r.y + r.h / 2); };
    const auto arrow = [&] {
        REQUIRE(fx.shell->contextBar().model().back);
        hit(gui::layout::slotA);
    };
    SECTION("HOME and an XY FX detour")
    {
        hit(gui::layout::menuButton(4));
        REQUIRE(fx.shell->current().id == "utility");
        arrow();
        REQUIRE(fx.shell->current().id == "home");
        hit(gui::layout::menuButton(4));
        hit(gui::layout::menuButton(2));
        REQUIRE(fx.shell->current().id == "xyfx");
        arrow();
        REQUIRE(fx.shell->current().id == "utility");
        arrow();
        CHECK(fx.shell->current().id == "home");
    }
    SECTION("PROJECT and a theme change")
    {
        hit(gui::layout::slotA);
        REQUIRE(fx.shell->current().id == "project");
        hit(gui::layout::menuButton(4));
        REQUIRE(fx.shell->current().id == "utility");
        tap(fx, 482, 508); // DISPLAY
        REQUIRE(fx.shell->current().id == "utility.display");
        push(fx);
        turn(fx, 1);
        push(fx);
        REQUIRE(fx.shell->state().skin == gui::theme::Skin::Noir);
        arrow();
        REQUIRE(fx.shell->current().id == "utility");
        arrow();
        REQUIRE(fx.shell->current().id == "project");
        arrow();
        CHECK(fx.shell->current().id == "home");
    }
}

TEST_CASE("snapshot.utility: UTILITY is a panel of categories; BACK returns to the category's tile", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility"));
    fx.settle();
    push(fx); // the first tile
    CHECK(fx.shell->current().id == "utility.playback");
    back(fx);
    REQUIRE(fx.shell->current().id == "utility");
    turn(fx, 3); // PLAYBACK → SYNC → MIDI → PADS & STRIP
    push(fx);
    CHECK(fx.shell->current().id == "utility.pads");
    back(fx);
    REQUIRE(fx.shell->current().id == "utility");
    push(fx); // the remembered tile
    CHECK(fx.shell->current().id == "utility.pads");
    back(fx);
    shiftTurn(fx, 1); // SHIFT + turn: the tile below (PADS & STRIP → INFORMATION)
    push(fx);
    CHECK(fx.shell->current().id == "utility.info");
    back(fx);
    turn(fx, 20); // clamps on the last tile
    push(fx);
    CHECK(fx.shell->current().id == "utility.info");
}

TEST_CASE("snapshot.utility: SHIFT turns stay in the same column, even beyond either edge", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility"));
    fx.settle();
    turn(fx, 1);
    shiftTurn(fx, -1);
    push(fx);
    REQUIRE(fx.shell->current().id == "utility.sync");
    back(fx);
    shiftTurn(fx, 3);
    push(fx);
    REQUIRE(fx.shell->current().id == "utility.display");
    back(fx);
    shiftTurn(fx, -2);
    push(fx);
    CHECK(fx.shell->current().id == "utility.sync");
}

TEST_CASE("snapshot.utility: Cloud Pop fits idle values and shows the full name on focus", "[snapshot][utility-marquee]")
{
    namespace u = gui::screens::utility;
    u::forgetUtilityFocus();
    u::UtilityView view;
    view.interfaces = {{"Studio USB", "usb:studio", "", true}};
    view.audioDevice = "Internal " + std::string(100, 'W');
    snapshot::ShellFixture fx;
    fx.views[std::string(u::kUtilityView)] = &view;
    fx.shell->state().skin = gui::theme::Skin::CloudPop;
    REQUIRE(fx.shell->open("utility.audioDevice"));
    fx.settle();
    const auto device = [&]() -> gui::DrawCmd {
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c).starts_with("Internal "))
                return c;
        FAIL("Missing audio device");
        return {};
    };
    const auto idle = device();
    CHECK(fx.dl.textOf(idle).ends_with("…"));
    CHECK(idle.textClip.right == 1240);
    tap(fx, 700, idle.rect.y);
    const auto active = device();
    CHECK(fx.dl.textOf(active) == view.audioDevice);
    CHECK(active.marquee);
    CHECK(active.textClip.right == idle.textClip.right);
}

TEST_CASE("snapshot.utility: only the focused overflowing value scrolls within its cell", "[snapshot][utility-marquee]")
{
    namespace u = gui::screens::utility;
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    u::UtilityView view;
    view.interfaces = {{"Studio USB", "usb:studio", "", true}};
    view.audioDevice = "Internal (MAIN, OUT 3-8, PHONES, LINE IN, FILTER LOOP)";
    view.audioFormat = std::string(110, 'X') + " END";
    fx.views[std::string(u::kUtilityView)] = &view;
    fx.values.set("ui.scrollNames", 0, 0);
    fx.shell->state().skin = gui::theme::Skin::Classic;
    REQUIRE(fx.shell->open("utility.audioDevice"));
    fx.settle();
    const auto find = [&](std::string_view text) -> gui::DrawCmd {
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == text)
                return c;
        FAIL("Missing Utility text " << text);
        return {};
    };
    const auto device = find(view.audioDevice);
    CHECK(device.textClip.left == 664);
    CHECK(device.textClip.right == 1232);
    tap(fx, 700, device.rect.y);
    REQUIRE(find(view.audioDevice).marquee);
    CHECK_FALSE(find(view.audioFormat).marquee);
    const int travel = find(view.audioDevice).scrollTravelPixels;
    REQUIRE(travel > 0);
    for (int i = 0; i < travel + 90 && find(view.audioDevice).scrollPixels != travel; ++i)
    {
        fx.now += 1000.0 / 30;
        fx.dl.clear();
        fx.shell->frame(fx.dl, fx.now);
    }
    CHECK(find(view.audioDevice).scrollPixels == travel);
    turn(fx, 1);
    CHECK_FALSE(find(view.audioDevice).marquee);
    CHECK(find(view.audioDevice).scrollPixels == 0);
    REQUIRE(find(view.audioFormat).marquee);
    CHECK(find(view.audioFormat).scrollPixels == 0);
    turn(fx, -1);
    CHECK(find(view.audioDevice).scrollPixels == 0);
    CHECK_FALSE(find(view.audioFormat).marquee);
}

TEST_CASE("snapshot.utility: SP-16 audio switches edit machine preferences", "[snapshot]")
{
    namespace u = gui::screens::utility;
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    u::UtilityView view;
    view.unitAudio = true;
    view.audioOverrides.emplace("dither", "0");
    fx.views[std::string(u::kUtilityView)] = &view;
    REQUIRE(fx.shell->open("utility.audio"));
    fx.settle();
    turn(fx, 1); // MASTER LEVEL PER SCENE
    REQUIRE(fx.values.get("project.masterVolumePerScene", 0) == 0);
    push(fx);
    turn(fx, 1);
    CHECK(fx.values.get("project.masterVolumePerScene", 0) == 0);
    push(fx);
    CHECK(fx.values.get("project.masterVolumePerScene", 0) == 1);
    turn(fx, -1);
    turn(fx, 6);
    push(fx);
    REQUIRE(fx.shell->current().id == "utility.internalAudio");
    REQUIRE(fx.values.get("audio_buffer", 0) == 0); // 64 x 2
    push(fx);
    turn(fx, 3);
    push(fx);
    CHECK(fx.values.get("audio_buffer", 0) == 3); // 128 x 3
    turn(fx, 1);
    for (const auto key : {"audio_filter_return_headroom", "audio_aux_headroom", "dsp_threads", "dsp_adaptive"})
    {
        CAPTURE(key);
        REQUIRE(fx.values.get(key, 0) == 1);
        push(fx);
        turn(fx, -1);
        push(fx);
        CHECK(fx.values.get(key, 0) == 0);
        turn(fx, 1);
    }
    push(fx); // the CONFIG dither row is informational, so turning moves to diagnostics
    turn(fx, 1);
    push(fx);
    turn(fx, 1);
    push(fx);
    CHECK(fx.values.get("dither", 0) == 0);
    CHECK(fx.values.get("audio_diagnostics", 0) == 1);
}

TEST_CASE("snapshot.utility: a tap on a tile opens its category", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility"));
    fx.settle();
    tap(fx, 16 + 1 * 316 + 150, 216 + 184 + 16 + 92); // second row, second column: DISPLAY
    CHECK(fx.shell->current().id == "utility.display");
    back(fx);
    tap(fx, 16 + 2 * 316 + 150, 216 + 92); // MIDI
    CHECK(fx.shell->current().id == "utility.midi");
    back(fx);
    tap(fx, 640, 170); // the title band: nothing
    CHECK(fx.shell->current().id == "utility");
}

TEST_CASE("snapshot.utility: push on a › row opens its page, BACK returns through the category", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility"));
    REQUIRE(fx.shell->open("utility.pads"));
    fx.settle();
    shiftTurn(fx, 1); // TOUCH STRIP: USER1 SETTING
    turn(fx, 1);      // USER2 SETTING
    push(fx);
    CHECK(fx.shell->current().id == "utility.touchStrip.user2");
    back(fx);
    REQUIRE(fx.shell->current().id == "utility.pads");
    push(fx); // the remembered row (UID-879)
    CHECK(fx.shell->current().id == "utility.touchStrip.user2");
    back(fx);
    back(fx);
    CHECK(fx.shell->current().id == "utility");

    REQUIRE(fx.shell->open("utility.midi"));
    REQUIRE(fx.shell->open("utility.channelMapIn"));
    fx.settle();
    back(fx);
    CHECK(fx.shell->current().id == "utility.midi");
}

TEST_CASE("snapshot.utility: every setting is on one category page", "[snapshot]")
{
    namespace u = gui::screens::utility;
    snapshot::TableSource values;
    u::UtilityView view; // a unit with a keyboard: every platform row offered
    view.backlight = view.standby = view.temperature = view.unitAudio = true;
    using List = std::vector<std::string>;
    const std::pair<std::string_view, List> pages[] = {
        {"utility.playback",
         {"PATTERN QUANTIZE", "BAR MODE", "SEQUENCE FOLLOW", "NOTE TRACKS OPEN IN", "PAD STARTS SEQUENCE",
          "PATTERN SWITCH", "CHAIN ORDER", "SCENE BPM", "SONG END", "RESTART FX LFOS ON PLAY", "MUTE / SOLO MEMORY",
          "REC INTO OFF LANE", "MONITOR", "VOLUME", "SAMPLES ON FIRST PRESS", "FIRST PRESS CUTS REPEAT",
          "FIRST PRESS CUTS ALL"}},
        // PRO DJ LINK's and AUDIO IN OFFSET: only while it is the source; AUDIO IN SOURCE (AUDIO INPUT BPM too) always
        {"utility.sync", {"SYNC SOURCE SELECT", "AUDIO IN SOURCE", "LINK SETTING"}},
        {"utility.midi",
         {"CLOCK", "START/STOP/CONTINUE", "NOTE/CC", "CHANNEL MAPPING", "CHANNEL MAPPING RESET", "SONG POSITION",
          "CLOCK", "START/STOP/CONTINUE", "NOTE/CC", "CHANNEL MAPPING RESET", "SONG POSITION", "CHANNEL MAPPING",
          "PROGRAM CHANGE", "MIDI OUT MODE (DIN)", "MIDI OUT MODE (USB)", "MIDI PORTS", "CONTROLLERS",
          "MIDI IN TO MIDI TRACKS"}},
        {"utility.pads",
         {"CURVE", "THRESHOLD", "SENSITIVITY", "MODE SELECT RESPONSE", "TRACK MODE",
          "PAD/BUTTON BRIGHTNESS", "MUTE LED BRIGHTNESS", "MOTION STEP LEDS", "PAD PALETTE", "SLICE PAD COLOR",
          "PAD TRIG FLASH", "SHIFT LATCH", "AFTERTOUCH SETTING", "USER1 SETTING", "USER2 SETTING", "PITCH RANGE",
          "PITCH MODE",
          "STRIP ACTS ON", "REPEAT ZONES", "REPEAT PRIORITY",
          "REPEAT VELOCITY", "SCRATCH LAW", "USER2 XY FX", "AT SENSITIVITY", "AT CURVE", "AT THRESHOLD", "AT ATTACK", "AT RELEASE (PROJECT)"}},
        {"utility.audio",
         {"Sound Mode", "MASTER LEVEL PER SCENE", "INPUT LATENCY", "STRETCH ENGINE", "AUDIO DEVICE", "NETWORK AUDIO",
          "SP-16 AUDIO"}},
        {"utility.audioDevice", {"AUDIO INTERFACE", "MASTER DEVICE", "RATE / BUFFER", "INPUT CHANNELS", "FILTER"}},
        {"utility.networkAudio", {"CONNECTION", "DESTINATION", "PROTOCOL", "NETWORK MASTER"}},
        {"utility.internalAudio",
         {"BUFFER SIZE", "FILTER RETURN HEADROOM", "PHONES / SEND HEADROOM", "DSP HELPER", "ADAPTIVE DSP SPLIT", "PLAYBACK DITHER",
          "AUDIO DIAGNOSTICS"}},
        {"utility.display",
         {"LCD BRIGHTNESS", "SCREEN SAVER", "THEME", "AMP ENV AUTO ZOOM", "DSP USAGE", "RAM USAGE", "CPU TEMP",
          "WAVEFORM STYLE", "ANIMATED FX ICONS", "TRACK TRIG FLASH", "SCROLL NAMES", "TOUCH BUTTON RESPONSE"}},
        {"utility.system",
         {"AUTO STANDBY", "RESUME", "AUTOSAVE", "COPY SAMPLES INTO PROJECT", "DATE & TIME", "LIBRARY LOCATIONS", "SONG DATA",
          "KEYBOARD MAP", "DEBUG"}},
        {"utility.debug", {"EFFECTS REST BELOW"}},
        {"utility.info", {"Version No.", "DISK SPACE"}},
    };
    for (const auto& [page, labels] : pages)
    {
        INFO(page);
        CHECK(u::rowLabels(page, values, &view) == labels);
    }
    const auto autoAudio = u::rowLabels("utility.networkAudio", values, &view);
    values.set("driftnet.mode", 0, 1);
    const auto manual = u::rowLabels("utility.networkAudio", values, &view);
    CHECK(std::ranges::find(manual, "STEREO TRACKS") != manual.end());
    CHECK(std::ranges::find(manual, "STEREO BUSES") != manual.end());
    view.audioOverrides["driftnet.mode"] = "auto";
    CHECK(u::rowLabels("utility.networkAudio", values, &view) == autoAudio);
    view.audioOverrides.erase("driftnet.mode");
    values.set("driftnet.transport", 0, 1);
    const auto vban = u::rowLabels("utility.networkAudio", values, &view);
    CHECK(std::ranges::find(vban, "PROTOCOL") != vban.end());
    CHECK(std::ranges::find(vban, "STEREO TRACKS") == vban.end());
    CHECK(std::ranges::find(vban, "STEREO BUSES") == vban.end());
    CHECK(std::ranges::find(vban, "NETWORK MASTER") != vban.end());
    values.set("midi.syncSource", 0, 2); // PRO DJ LINK
    CHECK(u::rowLabels("utility.sync", values, &view) ==
          List {"SYNC SOURCE SELECT", "MASTER PLAYER", "PRO DJ LINK SYNC SETTING", "AUDIO IN SOURCE", "LINK SETTING"});
    values.set("midi.syncSource", 0, 3); // AUDIO IN
    CHECK(u::rowLabels("utility.sync", values, &view) ==
          List {"SYNC SOURCE SELECT", "AUDIO IN SOURCE", "AUDIO IN OFFSET", "LINK SETTING"});
    view.touchCalibration = true;
    const auto displayRows = u::rowLabels("utility.display", values, &view);
    REQUIRE_FALSE(displayRows.empty());
    CHECK(displayRows.back() == "TOUCH PANEL CALIBRATION");
    const u::UtilityView desktop {}; // no backlight, standby, touch panel or temperature sensor
    CHECK(u::rowLabels("utility.display", values, &desktop) ==
          List {"THEME", "AMP ENV AUTO ZOOM", "DSP USAGE", "RAM USAGE", "WAVEFORM STYLE", "ANIMATED FX ICONS",
                "TRACK TRIG FLASH", "SCROLL NAMES", "TOUCH BUTTON RESPONSE"});
}

namespace
{
// The status row's texts (y 0–40) as drawn, with their anchor x.
std::vector<std::pair<std::string, float>> statusTexts(const gui::DrawList& dl)
{
    std::vector<std::pair<std::string, float>> out;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && c.rect.y < 40)
            out.emplace_back(std::string(dl.textOf(c)), c.rect.x);
    return out;
}
int count(const std::vector<std::pair<std::string, float>>& texts, std::string_view text)
{
    return static_cast<int>(std::count_if(texts.begin(), texts.end(), [&](const auto& t) { return t.first == text; }));
}
float xOf(const std::vector<std::pair<std::string, float>>& texts, std::string_view text)
{
    for (const auto& t : texts)
        if (t.first == text)
            return t.second;
    return -1;
}
} // namespace

TEST_CASE("snapshot.utility: CPU TEMP is offered with a sensor and switches the status row's temperature", "[snapshot]")
{
    namespace u = gui::screens::utility;
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    u::UtilityView view; // a computer with a sensor: THEME, AMP ENV AUTO ZOOM, DSP USAGE, RAM USAGE, CPU TEMP
    view.temperature = true;
    fx.views[std::string(u::kUtilityView)] = &view;
    REQUIRE(fx.shell->open("utility.display"));
    fx.settle();
    CHECK(fx.values.get("ui.showCpuTemp", 0) == 0); // OFF by default
    turn(fx, 4);
    push(fx);
    turn(fx, 1);
    push(fx);
    CHECK(fx.values.get("ui.showCpuTemp", 0) == 1);

    // The app's readout (app/TemperatureReadout) fills UiState::cpuTemp; the status row shows it on every screen and
    // redraws when it changes.
    const std::string_view deg = "47\xC2\xB0" "C";
    CHECK(count(statusTexts(fx.settle()), "CPU") == 0);
    fx.shell->state().cpuTemp.set(deg);
    CHECK(fx.shell->dirty(fx.now));
    auto texts = statusTexts(fx.settle());
    CHECK(count(texts, "CPU") == 1);
    CHECK(count(texts, deg) == 1);
    CHECK(xOf(texts, "CPU") < xOf(texts, deg));
    REQUIRE(fx.shell->open("home"));
    texts = statusTexts(fx.settle());
    CHECK(count(texts, deg) == 1);
    fx.shell->state().cpuTemp.set("N/A");
    CHECK(count(statusTexts(fx.settle()), "N/A") == 1);
    fx.shell->state().cpuTemp.set({});
    texts = statusTexts(fx.settle());
    CHECK(count(texts, "CPU") == 0);
    CHECK(count(texts, "N/A") == 0);

    view.temperature = false; // no sensor: the row is not offered
    snapshot::TableSource values;
    CHECK(u::rowLabels("utility.display", values, &view) ==
          std::vector<std::string> {"THEME", "AMP ENV AUTO ZOOM", "DSP USAGE", "RAM USAGE", "WAVEFORM STYLE",
                                    "ANIMATED FX ICONS", "TRACK TRIG FLASH", "SCROLL NAMES",
                                    "TOUCH BUTTON RESPONSE"});
}

TEST_CASE("snapshot.utility: RAM USAGE sits beside DSP USAGE and switches the status row's memory readout",
          "[snapshot]")
{
    namespace u = gui::screens::utility;
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility.display")); // THEME, AMP ENV AUTO ZOOM, DSP USAGE, RAM USAGE
    fx.settle();
    CHECK(fx.values.get("ui.showRam", 0) == 0); // OFF by default
    turn(fx, 3);
    push(fx);
    turn(fx, 1);
    push(fx);
    CHECK(fx.values.get("ui.showRam", 0) == 1);

    // The app's readout (app/RamReadout) fills UiState::ram; the row shows it on every screen and redraws on a change.
    CHECK(count(statusTexts(fx.settle()), "RAM") == 0);
    CHECK_FALSE(fx.shell->dirty(fx.now)); // still, until the number changes
    fx.shell->state().ram.set("63%");
    CHECK(fx.shell->dirty(fx.now));
    auto texts = statusTexts(fx.settle());
    CHECK(count(texts, "RAM") == 1);
    CHECK(count(texts, "63%") == 1);
    REQUIRE(fx.shell->open("home"));
    CHECK(count(statusTexts(fx.settle()), "63%") == 1);
    const auto ink = [&] {
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == fx.shell->state().ram.view())
                return c.argb;
        return std::uint32_t {0};
    };
    const auto calm = ink();
    fx.shell->state().ram.set("93%"); // little left: in the warning colour
    fx.shell->state().ramHigh = true;
    fx.settle();
    CHECK(calm != 0);
    CHECK(ink() != calm);
    fx.shell->state().ram.set({});
    CHECK(count(statusTexts(fx.settle()), "RAM") == 0);
}

TEST_CASE("snapshot.utility: DSP usage, RAM usage and CPU temperature are independent in the status row", "[snapshot]")
{
    gui::FocusState focus;
    const gui::TextMeasure measure = &snapshot::measure;
    const gui::UiContext ctx {gui::theme::palette(), measure, 0, focus};
    const std::string_view deg = "47\xC2\xB0" "C";
    const auto draw = [&](std::string_view load, std::string_view heat, std::string_view memory = {}) {
        gui::StatusRowModel m;
        m.dsp = load;
        m.cpuTemp = heat;
        m.ram = memory;
        gui::StatusRow row;
        row.set(m);
        gui::DrawList dl;
        row.build(dl, ctx);
        return statusTexts(dl);
    };
    const auto none = draw({}, {}), heat = draw({}, deg), load = draw("7%", {}), both = draw("7%", deg),
               wide = draw("100%", deg);
    CHECK(count(none, "CPU") == 0);
    CHECK(count(none, "DSP") == 0);
    CHECK(count(heat, "CPU") == 1);
    CHECK(count(heat, "DSP") == 0);
    CHECK(count(load, "CPU") == 0);
    CHECK(count(load, "DSP") == 1);
    CHECK(count(both, "DSP") == 1);
    CHECK(count(both, "CPU") == 1);
    CHECK(count(heat, deg) == 1);
    CHECK(xOf(both, deg) == Catch::Approx(xOf(heat, deg)));
    CHECK(xOf(wide, deg) == Catch::Approx(xOf(both, deg)));
    CHECK(xOf(wide, "100%") == Catch::Approx(xOf(both, "7%")));
    CHECK(xOf(both, "DSP") < xOf(both, "7%"));
    CHECK(xOf(both, "7%") < xOf(both, "CPU"));
    CHECK(xOf(both, "CPU") < xOf(both, deg));

    // DSP, RAM, CPU from left to right, and no number moves another when it changes.
    const auto memory = draw({}, {}, "29%"), all = draw("7%", deg, "29%"), full = draw("7%", deg, "100%");
    CHECK(count(none, "RAM") == 0);
    CHECK(count(both, "RAM") == 0);
    CHECK(count(memory, "RAM") == 1);
    CHECK(count(memory, "DSP") + count(memory, "CPU") == 0);
    CHECK(xOf(all, "7%") < xOf(all, "RAM"));
    CHECK(xOf(all, "RAM") < xOf(all, "29%"));
    CHECK(xOf(all, "29%") < xOf(all, "CPU"));
    CHECK(xOf(all, deg) == Catch::Approx(xOf(heat, deg)));
    CHECK(xOf(full, "7%") == Catch::Approx(xOf(all, "7%")));
}

TEST_CASE("snapshot.utility: the status row leaves something out only where it would stand over the page's name",
          "[snapshot]")
{
    using View = gui::UiState::PadMuteView;
    gui::FocusState focus;
    const gui::TextMeasure measure = &snapshot::measure;
    const gui::UiContext ctx {gui::theme::palette(), measure, 0, focus};
    const auto view = GENERATE(View::None, View::Mute, View::Armed);
    const int takers = GENERATE(0, 1, 2, 3); // of the touch strip
    const bool take = GENERATE(false, true);
    CAPTURE(static_cast<int>(view), takers, take);
    constexpr std::string_view strip[] = {"DECK", "XFADER", "XY FX"};

    struct Shown
    {
        bool dsp = false, ram = false, cpu = false;
        int takers = 0;
        bool detail = false; // MUTE's
        bool operator==(const Shown&) const = default;
    };
    struct Row
    {
        float nameEnd = 0, left = gui::layout::canvasW; // the name's last pixel, and the first one of what stands right
        Shown shown;
        bool label = false, first = false; // STRIP, and the one that has it
    };
    const auto draw = [&](std::string_view name, const Shown& on, int copy = 0) {
        const std::string_view crumbs[] = {name};
        gui::StatusRowModel m;
        m.breadcrumb = crumbs;
        m.dsp = on.dsp ? "7%" : "";
        m.ram = on.ram ? "29%" : "";
        m.cpuTemp = on.cpu ? "47 C" : "";
        m.padMute = view;
        m.muteMode = on.detail ? "STOP STEPS" : "";
        m.stripOwners = {strip, static_cast<std::size_t>(on.takers)};
        m.copySource = copy;
        if (take)
            m.take = {2, 16, false};
        gui::StatusRow row;
        row.set(m);
        gui::DrawList dl;
        row.build(dl, ctx);
        Row out;
        for (const auto& c : dl.commands())
        {
            if (c.op != gui::DrawCmd::Op::Text)
                continue;
            const auto text = dl.textOf(c);
            const float w = measure(c.style, text);
            const float x = c.rect.x - (c.align == gui::Align::Right ? w : c.align == gui::Align::Centre ? w / 2 + 16 : 0);
            if (text == name || (copy != 0 && (text.starts_with("COPY") || text.starts_with("TAP"))))
                out.nameEnd = std::max(out.nameEnd, x + w);
            else
                out.left = std::min(out.left, x);
            out.shown.dsp |= text == "DSP";
            out.shown.ram |= text == "RAM";
            out.shown.cpu |= text == "CPU";
            out.shown.detail |= text == "STOP STEPS";
            out.shown.takers += std::ranges::count(strip, text) != 0;
            out.label |= text == "STRIP";
            out.first |= text == strip[0];
        }
        return out;
    };
    // What may stay, best first: MUTE's detail goes first, then RAM, CPU and DSP, then the takers that wait, last the
    // one that has the strip. Drawn beside a short name, each shows where its leftmost thing stands.
    const auto check = [&](const Shown& on, const Row& drawn) {
        std::vector<Shown> choices {on, {on.dsp, on.ram, on.cpu, on.takers}, {on.dsp, false, on.cpu, on.takers},
                                    {on.dsp, false, false, on.takers}};
        for (int n = on.takers; n >= 0; --n)
            choices.push_back({false, false, false, n});
        for (std::size_t i = 0; i < choices.size(); ++i)
        {
            const auto alone = draw("A", choices[i]);
            REQUIRE(alone.shown == choices[i]); // room for all of it beside a short name
            if (alone.left < drawn.nameEnd + 8 && i + 1 < choices.size())
                continue;
            CHECK(drawn.shown == choices[i]);
            CHECK(drawn.left == Catch::Approx(alone.left));
            CHECK(drawn.label == (drawn.shown.takers > 0));
            CHECK(drawn.first == (drawn.shown.takers > 0));
            return i;
        }
        return choices.size();
    };
    std::set<std::size_t> steps;
    const bool detail = view == View::Mute;
    for (const Shown on : {Shown {true, true, true, takers, detail}, Shown {true, false, true, takers, detail},
                           Shown {false, true, true, takers, detail}, Shown {false, true, false, takers, detail},
                           Shown {true, false, false, takers, detail}, Shown {false, false, false, takers, detail}})
        for (std::size_t letters = 1; letters <= 60; ++letters)
        {
            CAPTURE(on.dsp, on.ram, on.cpu, letters);
            steps.insert(check(on, draw(std::string(letters, 'N'), on)));
        }
    CHECK(steps.size() >= 4); // with and without each
    // COPY STEP and where to paste stand in the name's place.
    const auto copying = draw("A", {true, true, true, takers, detail}, 3);
    CHECK(copying.nameEnd > 200);
    check({true, true, true, takers, detail}, copying);
}

TEST_CASE("snapshot.utility: AUDIO hides setup until opened, BACK returns to the child page's entry", "[snapshot]")
{
    namespace u = gui::screens::utility;
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    u::UtilityView view;
    view.unitAudio = true;
    view.interfaces = {{"Studio USB", "usb:studio", "", true}};
    view.interfaceKey = "usb:studio";
    view.interfaceState = "RUNNING";
    view.outputScope = 7;
    view.interfaceOutputs = 4;
    fx.views[std::string(u::kUtilityView)] = &view;
    REQUIRE(fx.shell->open("utility.audio"));
    fx.settle();
    CHECK(drewText(fx, "Studio USB"));
    CHECK_FALSE(drewText(fx, "ASSIGN 3/4"));
    CHECK_FALSE(drewText(fx, "DSP HELPER"));
    CHECK_FALSE(drewText(fx, "PROTOCOL"));
    turn(fx, 4);
    push(fx);
    REQUIRE(fx.shell->current().id == "utility.audioDevice");
    turn(fx, 2);
    push(fx);
    REQUIRE(fx.shell->current().id == "utility.outputMap");
    REQUIRE(drewText(fx, "MAIN"));
    CHECK_FALSE(drewText(fx, "AFS RETURN"));
    push(fx);
    turn(fx, 1);
    back(fx);
    CHECK(fx.shell->current().id == "utility.outputMap");
    CHECK(fx.values.get("audio.out.main", 7) == 1);
    push(fx);
    turn(fx, 7); // only two pairs on this interface
    push(fx);
    CHECK(fx.values.get("audio.out.main", 7) == 2);
    CHECK(fx.values.get("audio.out.assign34", 7) == 1);
    CHECK(fx.values.get("audio.out.main", 0) == 1);
    back(fx);
    REQUIRE(fx.shell->current().id == "utility.audioDevice");
    back(fx);
    REQUIRE(fx.shell->current().id == "utility.audio");
    turn(fx, 1);
    push(fx);
    REQUIRE(fx.shell->current().id == "utility.networkAudio");
    CHECK(drewText(fx, "FROM MAC"));
    push(fx); // CONNECTION comes first
    turn(fx, -2); // MAC IP shows its address fields on this page
    push(fx);
    REQUIRE(fx.values.get("driftnet.mode", 0) == 1);
    CHECK(drewText(fx, "MAC IP 1"));
    CHECK_FALSE(drewText(fx, "FROM MAC"));
    turn(fx, 2); // past DESTINATION
    push(fx);
    turn(fx, 10);
    CHECK(fx.values.get("driftnet.ip1", 0) == 0); // nothing changes before the push
    CHECK(fx.values.get("driftnet.mode", 0) == 1);
    back(fx);
    CHECK(fx.values.get("driftnet.ip1", 0) == 0);
    CHECK(fx.values.get("driftnet.mode", 0) == 1);
    push(fx);
    turn(fx, 10);
    push(fx);
    CHECK(fx.values.get("driftnet.ip1", 0) == 10);
    CHECK(fx.values.get("driftnet.mode", 0) == 0); // an incomplete address is never sent to
    fx.values.set("driftnet.mode", 0, 1);
    push(fx);
    push(fx);
    CHECK(fx.values.get("driftnet.mode", 0) == 1); // the same number again changes nothing
    turn(fx, -2);
    push(fx);
    turn(fx, 1);
    CHECK(fx.values.get("driftnet.mode", 0) == 1); // passing MULTICAST does not send to it
    turn(fx, 1);
    push(fx);
    CHECK(fx.values.get("driftnet.mode", 0) == 3);
    CHECK(drewText(fx, "FROM MAC"));
    CHECK_FALSE(drewText(fx, "MAC IP 1"));
}

TEST_CASE("snapshot.utility: a launch route locks CONNECTION and says what it is", "[snapshot]")
{
    namespace u = gui::screens::utility;
    for (const auto& [launch, shown] : {std::pair{"auto", "CONFIG AUTO"}, {"off", "CONFIG OFF"},
                                        {"192.168.1.20", "CONFIG 192.168.1.20"}})
    {
        CAPTURE(launch);
        u::forgetUtilityFocus();
        snapshot::ShellFixture fx;
        u::UtilityView view;
        view.unitAudio = true;
        view.audioOverrides["driftnet.mode"] = launch;
        fx.views[std::string(u::kUtilityView)] = &view;
        REQUIRE(fx.shell->open("utility.networkAudio"));
        fx.settle();
        CHECK(drewText(fx, "CONNECTION"));
        CHECK(drewText(fx, shown));
        CHECK_FALSE(drewText(fx, "MAC IP 1")); // the launch address, not these fields, is in use
        const auto mode = fx.values.get("driftnet.mode", 0);
        push(fx);
        turn(fx, -1);
        push(fx);
        CHECK(fx.values.get("driftnet.mode", 0) == mode);
    }
}

TEST_CASE("snapshot.utility: project values are written on commit only", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility.channelMapIn"));
    fx.settle();
    turn(fx, 2); // TRACK 3
    CHECK(fx.values.get("midi.in.channel", 2) == 3);
    push(fx);
    turn(fx, -3); // OFF, shown only
    CHECK(fx.values.get("midi.in.channel", 2) == 3);
    push(fx);
    CHECK(fx.values.get("midi.in.channel", 2) == 0);
}

TEST_CASE("snapshot.utility: MOTION STEP LEDS switches on and off in PADS & STRIP", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility.pads"));
    fx.settle();
    turn(fx, 7); // from PAD CURVE to MOTION STEP LEDS, after the two brightness settings
    CHECK(fx.values.get("lamps.motionSteps", 0) == 0);
    push(fx);
    turn(fx, 1);
    push(fx);
    CHECK(fx.values.get("lamps.motionSteps", 0) == 1);
    push(fx);
    turn(fx, -1);
    push(fx);
    CHECK(fx.values.get("lamps.motionSteps", 0) == 0);
}

TEST_CASE("snapshot.utility: PITCH RANGE steps the ribbon's symmetric range", "[snapshot]")
{
    gui::screens::utility::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("utility.pads"));
    fx.settle();
    shiftTurn(fx, 1); // TOUCH STRIP: USER1 SETTING
    turn(fx, 2);      // PITCH RANGE: its list popup opens on ±2
    push(fx);
    CHECK(fx.shell->popupDepth() == 1);
    turn(fx, 2); // ±2 → ±4
    push(fx);
    fx.settle();
    CHECK(fx.values.get("ribbon.pitchTop", 0) == 400);
    CHECK(fx.values.get("ribbon.pitchBottom", 0) == -400);
}

TEST_CASE("snapshot.utility: EXPERIMENTAL tags AUDIO IN sync and an external AUDIO INTERFACE", "[snapshot]")
{
    namespace u = gui::screens::utility;
    const auto tags = [](snapshot::ShellFixture& fx) {
        int n = 0;
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == "EXPERIMENTAL")
                ++n;
        return n;
    };
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    u::UtilityView view;
    view.interfaces = {{"Scarlett 8i6 USB", "usb:Scarlett 8i6 USB|1235:8213", "", true}};
    fx.views[std::string(u::kUtilityView)] = &view;
    REQUIRE(fx.shell->open("utility.audioDevice"));
    CHECK(tags(fx) == 0); // INTERNAL
    view.interfaceKey = view.interfaces[0].key;
    CHECK(tags(fx) == 1);
    view.interfaceKey.clear();
    CHECK(tags(fx) == 0);

    REQUIRE(fx.shell->open("utility.sync"));
    CHECK(tags(fx) == 0); // INTERNAL
    fx.values.set("midi.syncSource", 0, 3); // AUDIO IN
    CHECK(tags(fx) == 1);
    fx.values.set("midi.syncSource", 0, 2); // PRO DJ LINK
    CHECK(tags(fx) == 0);
}

TEST_CASE("snapshot.utility: CHANNEL MAPPING (MIDI IN) names the MIDI / AS-1 track that sends on a row's channel",
          "[snapshot]")
{
    namespace u = gui::screens::utility;
    const auto warnings = [](snapshot::ShellFixture& fx) {
        std::vector<std::string> v;
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c).ends_with("SENDS HERE"))
                v.emplace_back(dl.textOf(c));
        return v;
    };
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    u::UtilityView view;
    view.noteTracks = 1u; // track 1 is a MIDI track: it sends on CH1 (the default map, track n ↔ CHn)
    fx.views[std::string(u::kUtilityView)] = &view;
    REQUIRE(fx.shell->open("utility.channelMapIn"));
    CHECK(warnings(fx).empty()); // its own IN channel is not a warning (the feedback guard's case)
    fx.values.set("midi.in.channel", 1, 1); // track 2 listens where track 1 sends
    const auto one = warnings(fx);
    REQUIRE(one.size() == 1);
    CHECK(one[0] == "TRACK 1 SENDS HERE");
    fx.values.set("midi.out.channel", 0, 0); // track 1's MIDI OUT off
    CHECK(warnings(fx).empty());
    fx.values.set("midi.out.channel", 0, 1);
    view.noteTracks = 0; // track 1 a SAMPLE track: no notes go out
    CHECK(warnings(fx).empty());
    view.noteTracks = 1u;
    CHECK(warnings(fx).size() == 1);
    fx.values.set("midi.in.channel", 1, 0); // OFF listens nowhere
    CHECK(warnings(fx).empty());
}

TEST_CASE("snapshot.utility: SYSTEM offers TRASH AUTO-EMPTY under FILES, OFF by default", "[snapshot]")
{
    namespace u = gui::screens::utility;
    snapshot::TableSource values;
    u::UtilityView view;
    view.backlight = view.standby = view.temperature = true;
    view.files = true;
    CHECK(u::rowLabels("utility.system", values, &view) ==
          std::vector<std::string> {"AUTO STANDBY", "RESUME", "AUTOSAVE", "COPY SAMPLES INTO PROJECT", "DATE & TIME",
                                    "LIBRARY LOCATIONS", "SONG DATA", "FILES", "TRASH AUTO-EMPTY", "KEYBOARD MAP", "DEBUG"});
    const auto* s = u::findSetting("files.trashAutoEmpty");
    REQUIRE(s != nullptr);
    CHECK(s->defaultValue == 0.0f);
    char text[16];
    for (const auto& [v, label] : {std::pair {0.0f, "OFF"}, {1.0f, "7 DAYS"}, {2.0f, "30 DAYS"}})
    {
        s->column.format(s->column.ctx, v, text, sizeof text);
        CHECK(std::string(text) == label);
    }
}

TEST_CASE("snapshot.utility: SYSTEM offers SAVE TO where there are two places, USB STICK by default",
          "[snapshot][save-to]")
{
    namespace u = gui::screens::utility;
    snapshot::TableSource values;
    u::UtilityView view;
    const auto offered = [&] {
        const auto rows = u::rowLabels("utility.system", values, &view);
        return std::find(rows.begin(), rows.end(), "SAVE TO") != rows.end();
    };
    CHECK_FALSE(offered());
    view.savePlace = true;
    CHECK(offered());
    const auto* s = u::findSetting("storage.saveTo");
    REQUIRE(s != nullptr);
    CHECK(s->defaultValue == 0.0f);
    char text[16];
    for (const auto& [v, label] : {std::pair {0.0f, "USB STICK"}, {1.0f, "INTERNAL"}})
    {
        s->column.format(s->column.ctx, v, text, sizeof text);
        CHECK(std::string(text) == label);
    }
}

TEST_CASE("snapshot.utility: the clock sits to the right of the activity and meter readouts", "[snapshot][wall-clock]")
{
    namespace u = gui::screens::utility;
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    u::UtilityView view;
    view.settableClock = true;
    fx.views[std::string(u::kUtilityView)] = &view;
    REQUIRE(fx.shell->open("utility.dateTime"));
    CHECK(u::rowLabels("utility.dateTime", fx.values, &view) ==
          std::vector<std::string> {"CLOCK DISPLAY", "CLOCK STATUS", "UTC OFFSET",
                                    "NETWORK TIME", "SYNC NOW", "SET DATE & TIME"});
    view.settableClock = false;
    CHECK(u::rowLabels("utility.dateTime", fx.values, &view).size() == 2);

    CHECK(fx.values.get("clock.format", -1) == 0);
    CHECK(fx.values.get("clock.network", -1) == 0);
    CHECK(count(statusTexts(fx.settle()), "00:00") == 0);
    push(fx);
    turn(fx, 1);
    push(fx);
    CHECK(fx.values.get("clock.format", 0) == 1);
    push(fx);
    turn(fx, 1);
    push(fx);
    CHECK(fx.values.get("clock.format", 0) == 2);

    fx.shell->state().cpuTemp.set("47 C");
    fx.shell->state().wallClock.set("12:00 AM");
    REQUIRE(fx.shell->dirty(fx.now));
    const auto texts = statusTexts(fx.settle());
    REQUIRE(count(texts, "12:00 AM") == 1);
    const auto x = xOf(texts, "12:00 AM");
    CHECK(x > 1200);
    CHECK(std::all_of(texts.begin(), texts.end(), [x](const auto& t) { return t.second <= x; }));
    fx.shell->state().wallClock.set({});
    CHECK(count(statusTexts(fx.settle()), "12:00 AM") == 0);
    CHECK(fx.shell->current().parent == "utility.system");
}

TEST_CASE("snapshot.utility: pending USB edits cannot follow a changed device list or output layout", "[snapshot]")
{
    namespace u = gui::screens::utility;
    u::forgetUtilityFocus();
    snapshot::ShellFixture fx;
    u::UtilityView view;
    view.unitAudio = true;
    view.interfaces = {{"Studio", "usb:studio", "", true}, {"Portable", "usb:portable", "", true}};
    fx.views[std::string(u::kUtilityView)] = &view;
    SECTION("another interface takes the highlighted slot")
    {
        int selected = -1;
        fx.onCommand = [&](const gui::UiCommand& c) {
            if (c.id == "audio.selectInterface")
                selected = c.a;
            return true;
        };
        REQUIRE(fx.shell->open("utility.audioDevice"));
        push(fx);
        turn(fx, 1);
        std::swap(view.interfaces[0], view.interfaces[1]);
        push(fx);
        CHECK(selected == -1);
        push(fx);
        turn(fx, 2);
        push(fx);
        CHECK(selected == 2);
    }
    SECTION("a stereo pair disappears before the edit is committed")
    {
        view.interfaceKey = "usb:studio";
        view.interfaceState = "RUNNING";
        view.outputScope = 7;
        view.interfaceOutputs = 4;
        REQUIRE(fx.shell->open("utility.outputMap"));
        push(fx);
        turn(fx, 1);
        SECTION("unplug")
        {
            view.interfaceOutputs = 0;
            view.interfaceState = "NOT CONNECTED";
        }
        SECTION("fewer outputs") { view.interfaceOutputs = 2; }
        SECTION("no device view") { fx.views.erase(std::string(u::kUtilityView)); }
        push(fx);
        CHECK(fx.values.get("audio.out.main", 7) == 1);
        CHECK(fx.values.get("audio.out.assign34", 7) == 2);
    }
}

TEST_CASE("utility: what DEBUG offers is OFF until it is chosen")
{
    namespace u = gui::screens::utility;
    const auto* s = u::findSetting("dsp.fxRest");
    REQUIRE(s != nullptr);
    CHECK(s->defaultValue == 0.0f);
    char text[16];
    s->column.format(s->column.ctx, 0.0f, text, sizeof text);
    CHECK(std::string(text) == "OFF");
}
