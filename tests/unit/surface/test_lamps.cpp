// surface::LampRules and the lamp model (InputRouter::lamps): the state ladder, flashes, blinks and the brightness
// preference; the pads, mode keys, transport keys and step keys of a lamp frame; staging on a hal::Panel.
// Covers UI-150…159, A p.83 (a muted pad is not lit as audible: off, or at MUTE LED BRIGHTNESS).
#include "surface/InputRouter.h"
#include "surface/LampRules.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/BarMode.h"
#include "model/Project.h"
#include "hal/Input.h"
#include "surface/ShellPort.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <map>
#include <set>

using hal::Control;
using namespace surface;

namespace
{
struct Shell final : ShellPort
{
    int selected = 0;
    void forward(const hal::ControlEvent&, double) override {}
    int selectedTrack() const override { return selected; }
    void selectTrack(int t) override { selected = t; }
    bool showing(Destination) const override { return false; }
    void open(Destination) override {}
    void back() override {}
};

struct Panel final : hal::Panel
{
    std::map<Control, std::pair<hal::Rgb, int>> lamps;
    int commits = 0;
    hal::PanelCaps caps() const noexcept override { return {}; }
    base::Result<void> start(hal::TriggerSink*) override { return {}; }
    void stop() override {}
    bool pop(hal::ControlEvent&) noexcept override { return false; }
    void setLamp(Control c, hal::Rgb rgb, std::uint8_t level) noexcept override { lamps[c] = {rgb, level}; }
    void commitLamps() noexcept override { ++commits; }
};

struct Rig
{
    edit::CommandBus bus;
    domain::Performer perf {bus, nullptr};
    Shell shell;
    InputRouter router {perf, shell};
    LampFrame frame() const
    {
        LampFrame f;
        router.lamps(f, LampFeed {}, 0.0);
        return f;
    }
    void tap(Control c)
    {
        hal::ControlEvent e;
        e.control = c;
        e.value = 100;
        router.handle(e, 0.0);
        e.kind = hal::ControlEvent::Kind::Release;
        router.handle(e, 0.0);
    }
};
} // namespace

TEST_CASE("resolve: steady levels, blinks, a flash easing back, the brightness preference")
{
    CHECK(resolve({LampMode::Off, 0xFF0000}, 0).level == 0);
    CHECK(resolve({LampMode::On, 0xFF0000}, 0).level == 255);
    CHECK(resolve({LampMode::Dim, 0xFF0000}, 0).level == kDimLevel);
    CHECK(resolve({LampMode::On, 0}, 0).level == 0); // no colour: dark
    const LampState blink {LampMode::BlinkSlow, 0xFFFFFF, 0};
    CHECK(resolve(blink, 100).level == 255);
    CHECK(resolve(blink, 300).level == 0);
    LampState flash {LampMode::Flash, 0x0000FF, 1000, 255, LampMode::Dim};
    const auto at = resolve(flash, 1000);
    CHECK(at.level == 255);
    CHECK(at.rgb == lampcolour::white);
    const auto later = resolve(flash, 1000 + kFlashMs);
    CHECK(later.level == kDimLevel);
    CHECK(later.rgb == 0x0000FF);
    CHECK(resolve({LampMode::On, 0xFF0000}, 0, LampBrightness::Dimmed1).level == 128);
    CHECK(resolve({LampMode::Faint, 0xFF0000}, 0, LampBrightness::Dimmed3).level >= 1); // faint never goes dark
}

// PAD PALETTE: a colour with a dim light of its own (stock's) shows it on a dim pad, and every other level of the
// ladder stays in order around it.
TEST_CASE("resolve: a colour's own dim light", "[lamps][colour]")
{
    const auto red = ledColour(0);
    REQUIRE(red.dim != 0);
    const auto light = [&](LampMode mode, std::uint8_t level = 255, double ms = 0,
                           LampBrightness b = LampBrightness::Normal) {
        LampState s {mode, red.rgb, 0, level};
        s.dimRgb = red.dim;
        return resolve(s, ms, b);
    };
    const auto redLight = [](const LampOutput& o) { return static_cast<double>(o.rgb >> 16 & 0xFF) * o.level / 255.0; };
    CHECK(light(LampMode::On).rgb == red.rgb);
    CHECK(light(LampMode::On).level == 255);
    CHECK(light(LampMode::Dim).rgb == red.dim); // the dim light itself, not the full colour turned down
    CHECK(light(LampMode::Dim).level == 255);
    CHECK(light(LampMode::Off).level == 0);
    double last = 0;
    for (const auto o : {light(LampMode::Faint), light(LampMode::Level, 12), light(LampMode::Level, 24),
                         light(LampMode::Level, 48), light(LampMode::Dim), light(LampMode::Level, kPulseSelectedLevel),
                         light(LampMode::On)})
    {
        CHECK(redLight(o) > last);
        last = redLight(o);
    }
    // FAINT and MUTE LED BRIGHTNESS: within a panel step of a palette that only turns the full colour down.
    for (const int level : {int {kFaintLevel}, 12, 24, 48})
        CHECK(std::abs(redLight(light(LampMode::Level, static_cast<std::uint8_t>(level))) - level) < 255.0 / 74);
    // A soloed pad breathes from the dim light to the full colour.
    CHECK(light(LampMode::Pulse, kDimLevel, 0).rgb == red.dim);
    CHECK(light(LampMode::Pulse, kDimLevel, 0.5 * kPulseMs).rgb == red.rgb);
    // A hit: white, then back to the dim light.
    LampState hit {LampMode::Flash, red.rgb, 1000, 255, LampMode::Dim, red.dim};
    CHECK(resolve(hit, 1000).rgb == lampcolour::white);
    CHECK(resolve(hit, 1000).level == 255);
    CHECK(resolve(hit, 1000 + kFlashMs).rgb == red.dim);
    CHECK(resolve(hit, 1000 + kFlashMs).level == 255);
    // PAD/BUTTON BRIGHTNESS scales it like any lamp, and FAINT never goes dark.
    CHECK(light(LampMode::Dim, 255, 0, LampBrightness::Dimmed1).rgb == red.dim);
    CHECK(light(LampMode::Dim, 255, 0, LampBrightness::Dimmed1).level == 128);
    CHECK(light(LampMode::Faint, 255, 0, LampBrightness::Dimmed3).level >= 1);
}

TEST_CASE("PAD PALETTE: STOCK by default, SOFT dims by level, AMBER shows every colour alike", "[lamps][colour]")
{
    std::set<std::uint32_t> stock, dim, soft;
    for (int n = 0; n < base::kTrackColours; ++n)
    {
        CAPTURE(n);
        CHECK(ledColour(n).rgb == base::kStockLedColours[static_cast<std::size_t>(n)]);
        CHECK(ledColour(n).dim == base::kStockLedDimColours[static_cast<std::size_t>(n)]);
        CHECK(ledColour(n, PadPalette::Soft).rgb == base::kSoftLedColours[static_cast<std::size_t>(n)]);
        CHECK(ledColour(n, PadPalette::Soft).dim == 0);
        CHECK(ledColour(n, PadPalette::Amber).rgb == ledColour(3).rgb);
        CHECK(ledColour(n, PadPalette::Amber).dim == ledColour(3).dim);
        stock.insert(ledColour(n).rgb);
        dim.insert(ledColour(n).dim);
        soft.insert(ledColour(n, PadPalette::Soft).rgb);
    }
    CHECK(stock.size() == 16);
    CHECK(dim.size() == 16);
    CHECK(soft.size() == 16);

    Rig r;
    r.perf.toggleStep(0, 0, 0, 2);
    const auto same = [](const LampState& s, LedColour c) { return s.rgb == c.rgb && s.dimRgb == c.dim; };
    for (const auto palette : {PadPalette::Stock, PadPalette::Soft, PadPalette::Amber})
    {
        CAPTURE(static_cast<int>(palette));
        auto o = r.router.options();
        o.padPalette = palette;
        r.router.setOptions(o);
        const auto f = r.frame();
        CHECK(same(f[Control::Pad1], ledColour(0, palette))); // selected
        CHECK(same(f[Control::Pad2], ledColour(1, palette))); // dim
        CHECK(same(f[Control::Step3], ledColour(0, palette))); // the step keys follow the pads
        CHECK(f[Control::Stop].rgb == lampcolour::white);     // the signal colours stay
        CHECK(f[Control::Stop].dimRgb == 0);
    }
}

TEST_CASE("the pad ladder: muted off, solo-silenced faint, selected on, others dim, soloed breathes, a hit flashes")
{
    PadLamp p;
    p.rgb = 0xFF0000;
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::Dim); // an empty track lights like the others
    p.hasContent = true;
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::Dim);
    p.selected = true;
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::On);
    p.muted = true;
    CHECK(padLamp(LampPadMode::Mute, p).mode == LampMode::Off); // a muted pad is off, not faint (A p.83)
    CHECK(resolve(padLamp(LampPadMode::Mute, p), 0).level == 0);
    p.muted = false;
    p.anySolo = true;
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::Faint);
    p.soloed = true;
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::Pulse);
    p.lastHitMs = 5;
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::Flash);
    PadLamp slice;
    slice.rgb = 0xFF0000;
    slice.inSlices = false;
    CHECK(padLamp(LampPadMode::Slice, slice).mode == LampMode::Off);
    PadLamp scale;
    scale.rgb = 0xFF0000;
    scale.root = false;
    CHECK(padLamp(LampPadMode::Scale, scale).mode == LampMode::Dim); // SCALE shows the layout even when empty
}

// The same ladder in every mode that shows the tracks (PLAY, TRACK, MUTE, MUTE held): an empty track lit without the
// hit flash, a muted pad off (soloed, selected or hit alike), a pad silenced by another track's solo faint.
TEST_CASE("the pad ladder: an empty track lights without flashing; a muted pad is off in every track mode")
{
    for (const auto mode : {LampPadMode::Play, LampPadMode::Track, LampPadMode::Mute, LampPadMode::Solo})
    {
        CAPTURE(static_cast<int>(mode));
        PadLamp e {false, 0x30A0FF}; // an empty track
        CHECK(padLamp(mode, e).mode == LampMode::Dim);
        e.lastHitMs = 1000; // pressed: nothing plays, no flash
        CHECK(padLamp(mode, e).mode == LampMode::Dim);
        e.selected = true;
        CHECK(padLamp(mode, e).mode == LampMode::On);
        e.muted = true; // a muted empty track: off, so the mute shows
        CHECK(padLamp(mode, e).mode == LampMode::Off);

        PadLamp p {true, 0x30A0FF};
        p.lastHitMs = 1000;
        CHECK(padLamp(mode, p).mode == LampMode::Flash);
        p.muted = true; // a hit never lights a muted pad
        CHECK(padLamp(mode, p).mode == LampMode::Off);
        CHECK(resolve(padLamp(mode, p), 1000).level == 0);
        p.soloed = p.anySolo = true; // muted wins over soloed: off, no breath
        CHECK(padLamp(mode, p).mode == LampMode::Off);
        p.muted = p.soloed = false; // silenced by a solo elsewhere: the smallest light, at every brightness
        CHECK(padLamp(mode, p).mode == LampMode::Faint);
        CHECK(resolve(padLamp(mode, p), 1000).level == kFaintLevel);
        CHECK(resolve(padLamp(mode, p), 1000, LampBrightness::Dimmed3).level >= 1);
    }
    PadLamp n {true, 0x30A0FF}; // SCALE: the selected track muted, every note off
    n.muted = true;
    CHECK(padLamp(LampPadMode::Scale, n).mode == LampMode::Off);
    PadLamp s {false, 0x30A0FF}; // SLICE: a pad without a slice stays dark; a slice lights and flashes, empty or not
    s.inSlices = false;
    CHECK(padLamp(LampPadMode::Slice, s).mode == LampMode::Off);
    s.inSlices = true;
    s.lastHitMs = 0;
    CHECK(padLamp(LampPadMode::Slice, s).mode == LampMode::Flash);
}

// MUTE LED BRIGHTNESS (lamps.mutedBrightness): OFF keeps a muted pad dark; the other settings light it steadily in its
// track colour at one level, in every mode that shows the track, selected, hit or empty; under a solo it is dark, so a
// mute toggle there always changes the light; PAD/BUTTON BRIGHTNESS scales it like any lamp and never puts it out.
TEST_CASE("the pad ladder: MUTE LED BRIGHTNESS lights a muted pad at its own level")
{
    REQUIRE(kMutedPadLevels.size() == 5); // OFF, FAINT, LOW, MEDIUM, HIGH
    CHECK(mutedPadLevel(0) == 0);
    CHECK(mutedPadLevel(1) == kFaintLevel); // FAINT: the light a solo elsewhere leaves
    CHECK(mutedPadLevel(-1) == 0);          // out of range: OFF
    CHECK(mutedPadLevel(5) == 0);
    for (std::size_t i = 1; i < kMutedPadLevels.size(); ++i)
        CHECK(kMutedPadLevels[i] > kMutedPadLevels[i - 1]); // each step brighter
    CHECK(kMutedPadLevels.back() < kDimLevel);              // HIGH: still dimmer than an audible pad
    for (const auto mode : {LampPadMode::Play, LampPadMode::Track, LampPadMode::Mute, LampPadMode::Solo,
                            LampPadMode::Slice, LampPadMode::Scale})
        for (int setting = 1; setting <= 4; ++setting)
        {
            CAPTURE(static_cast<int>(mode), setting);
            const auto level = mutedPadLevel(setting);
            PadLamp p {true, 0x30A0FF};
            p.muted = true;
            p.mutedLevel = level;
            const auto lamp = padLamp(mode, p);
            CHECK(lamp.mode == (setting == 1 ? LampMode::Faint : LampMode::Level));
            CHECK(lamp.rgb == 0x30A0FF); // the track colour
            CHECK(resolve(lamp, 0).level == level);
            p.selected = true; // selected, hit, empty: the same steady light (no full or flash)
            p.lastHitMs = 0;
            CHECK(padLamp(mode, p).mode == lamp.mode);
            CHECK(resolve(padLamp(mode, p), 0).level == level);
            CHECK(resolve(padLamp(mode, p), 0.5 * kPulseMs).level == level);
            p.hasContent = false;
            CHECK(resolve(padLamp(mode, p), 0).level == level);
            const auto dimmest = resolve(lamp, 0, LampBrightness::Dimmed3).level; // PAD/BUTTON BRIGHTNESS
            CHECK(dimmest > 0);
            CHECK(dimmest <= level);
            p.anySolo = true; // a solo (elsewhere or its own): dark, unlike the faint pad the solo silences
            CHECK(padLamp(mode, p).mode == LampMode::Off);
            p.anySolo = false;
            p.mutedLevel = 0; // OFF: dark again
            CHECK(padLamp(mode, p).mode == LampMode::Off);
        }
    PadLamp s {true, 0x30A0FF}; // SLICE: a pad without a slice stays dark whatever the setting
    s.muted = true;
    s.mutedLevel = mutedPadLevel(4);
    s.inSlices = false;
    CHECK(padLamp(LampPadMode::Slice, s).mode == LampMode::Off);
    PadLamp u {true, 0x30A0FF}; // an unmuted pad ignores it
    u.mutedLevel = mutedPadLevel(4);
    CHECK(padLamp(LampPadMode::Track, u).mode == LampMode::Dim);
    u.anySolo = true; // silenced by a solo elsewhere: still faint, not the mute level
    CHECK(padLamp(LampPadMode::Track, u).mode == LampMode::Faint);
}

TEST_CASE("lamp frame: pads by track, mode keys one-hot, REC / PLAY, the step entry bar")
{
    Rig r;
    // Tracks without a sample are empty: give two of them a type that needs none (THRU).
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                   base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}), 1.0));
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                   base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {1}), 1.0));
    r.perf.toggleMute(0, 1);
    r.perf.toggleMute(0, 3); // an empty track muted
    auto f = r.frame();
    CHECK(f[Control::Pad1].mode == LampMode::On);  // selected
    CHECK(f[Control::Pad2].mode == LampMode::Off); // muted (A p.83): off
    CHECK(f[Control::Pad3].mode == LampMode::Dim); // empty: lit like the others
    CHECK(f[Control::Pad4].mode == LampMode::Off); // empty and muted: the mute shows
    CHECK(f[Control::Pad1].rgb == ledColour(0).rgb);
    // MUTE LED BRIGHTNESS (SurfaceOptions::mutedPadLevel): the muted pads at its level, the others as before.
    auto o = r.router.options();
    o.mutedPadLevel = mutedPadLevel(3); // MEDIUM
    r.router.setOptions(o);
    f = r.frame();
    CHECK(f[Control::Pad2].mode == LampMode::Level);
    CHECK(f[Control::Pad2].level == mutedPadLevel(3));
    CHECK(f[Control::Pad2].rgb == ledColour(1).rgb);
    CHECK(f[Control::Pad4].mode == LampMode::Level);
    CHECK(f[Control::Pad1].mode == LampMode::On);
    CHECK(f[Control::Pad3].mode == LampMode::Dim);
    o.mutedPadLevel = 0;
    r.router.setOptions(o);
    f = r.frame();
    CHECK(f[Control::Pad2].mode == LampMode::Off);
    CHECK(f[Control::PadModeMute].mode == LampMode::Off);
    r.tap(Control::PadModeMute);
    r.tap(Control::Rec);
    r.tap(Control::Play);
    f = r.frame();
    CHECK(f[Control::PadModeMute].mode == LampMode::On);
    CHECK(f[Control::PadModeTrack].mode == LampMode::Off);
    CHECK(f[Control::Rec].mode == LampMode::On);
    CHECK(f[Control::Rec].rgb == lampcolour::red);
    CHECK(f[Control::Play].mode == LampMode::On);
    r.perf.toggleStep(0, 0, 0, 2);
    f = r.frame();
    CHECK(f[Control::Step3].mode == LampMode::On);
    CHECK(f[Control::Step4].mode == LampMode::Off);
    CHECK(f[Control::BarPosition1].mode == LampMode::On); // the shown bar, inside the length
    CHECK(f[Control::Bar2].mode == LampMode::Off);
}

TEST_CASE("lamp frame: STOP lights white while stopped; PLAY blinks while paused")
{
    Rig r;
    Panel panel;
    std::uint64_t blocks = 1000; // engine blocks, past the settle time of every command
    const auto check = [&](bool stopLit, LampMode play)
    {
        const auto f = r.frame();
        CHECK(f[Control::Play].mode == play);
        CHECK(f[Control::Stop].mode == (stopLit ? LampMode::On : LampMode::Dim));
        apply(f, 0.0, LampBrightness::Normal, panel);
        REQUIRE(panel.lamps.count(Control::Stop) == 1);
        CHECK(panel.lamps[Control::Stop].second == (stopLit ? 255 : kDimLevel));
    };
    check(true, LampMode::Off); // stopped at start
    r.tap(Control::Play);
    check(false, LampMode::On);
    r.tap(Control::Play); // pause
    check(false, LampMode::BlinkSlow);
    r.tap(Control::Play); // continue
    check(false, LampMode::On);
    r.tap(Control::Stop);
    check(true, LampMode::Off);
    r.tap(Control::Stop); // hard stop
    check(true, LampMode::Off);

    // REC armed with a PRE-COUNT: the count-in is not stopped (REC blinks); the engine's start then runs PLAY.
    auto o = r.router.options();
    o.preCountBars = 1;
    r.router.setOptions(o);
    r.tap(Control::Rec);
    r.tap(Control::Play);
    REQUIRE(r.perf.transport() == domain::TransportState::PreCount);
    CHECK(r.frame()[Control::Rec].mode == LampMode::BlinkSlow);
    check(false, LampMode::Off);
    r.perf.observe(true, 0, 0, blocks += 100);
    check(false, LampMode::On);
    r.tap(Control::Stop);
    check(true, LampMode::Off);

    // Started and stopped by someone else (MIDI START / STOP): the lamp follows the adopted state.
    r.perf.observe(true, 0, 0, blocks += 100);
    check(false, LampMode::On);
    r.perf.observe(false, 0, 0, blocks += 100);
    check(true, LampMode::Off);
}

TEST_CASE("lamp frame: PATTERN mode shows the current, pending and recorded patterns")
{
    Rig r;
    r.perf.toggleStep(0, 5, 0, 0);
    r.tap(Control::Pattern);
    r.tap(Control::Step3); // request pattern 3
    auto f = r.frame();
    CHECK(f[Control::Pattern].mode == LampMode::On);
    CHECK(f[Control::Step1].mode == LampMode::On);       // current
    CHECK(f[Control::Step3].mode == LampMode::BlinkSlow); // pending (SCN-022)
    CHECK(f[Control::Step6].mode == LampMode::Dim);       // has triggers
    CHECK(f[Control::Step7].mode == LampMode::Off);
}

TEST_CASE("lamp frame: eight bar lamps show the edit page, playing bar and LENGTH")
{
    Rig r;
    REQUIRE(r.perf.setPatternLength(0, 0, 96));
    const auto frame = [&](int step, double phase) {
        r.router.setPlayStep(step);
        LampFrame f;
        r.router.lamps(f, {.playing = step >= 0, .playStep = step, .beatPhase = phase}, 0.0);
        return f;
    };

    r.tap(Control::Bar2); // pin bar 2 while the playhead crosses from bar 4 to bar 5
    r.tap(Control::Pattern);
    CHECK(frame(63, 0.25)[Control::BarPosition4].mode == LampMode::On);
    CHECK(frame(63, 0.75)[Control::BarPosition4].mode == LampMode::Off);
    CHECK(frame(64, 0.25)[Control::Bar1].mode == LampMode::On);
    CHECK(frame(64, 0.75)[Control::Bar1].mode == LampMode::Off);
    CHECK(frame(64, 0.75)[Control::BarPosition2].mode == LampMode::On);
    r.tap(Control::Scene);
    CHECK(frame(80, 0.25)[Control::Bar2].mode == LampMode::On);

    r.router.handle({.control = Control::Shift}, 0.0);
    r.tap(Control::Pattern);
    CHECK(r.router.steps().mode() == KeyMode::Length);
    const auto length = frame(-1, 0.0);
    for (const auto lamp : {Control::BarPosition1, Control::BarPosition2, Control::BarPosition3,
                            Control::BarPosition4, Control::Bar1, Control::Bar2})
        CHECK(length[lamp].mode == LampMode::On);
    CHECK(length[Control::Bar3].mode == LampMode::Off);
    CHECK(length[Control::Bar4].mode == LampMode::Off);
    CHECK(frame(80, 0.75)[Control::Bar2].mode == LampMode::Off);
}

TEST_CASE("lamp frame: BAR MODE 4 BARS lights the stock bar lamps", "[bar-mode]")
{
    Rig r;
    REQUIRE(r.perf.setPatternLength(0, 0, 128)); // made in 8 BARS: four bars are played
    r.perf.setBarMode(model::BarMode::Four);
    const auto frame = [&](int step, double phase) {
        r.router.setPlayStep(step);
        LampFrame f;
        r.router.lamps(f, {.playing = step >= 0, .playStep = step, .beatPhase = phase}, 0.0);
        return f;
    };

    r.tap(Control::Bar3);
    r.tap(Control::Pattern);
    const auto playing = frame(20, 0.25); // bar 2 plays, bar 3 is shown
    CHECK(playing[Control::BarPosition2].mode == LampMode::On);
    CHECK(playing[Control::BarPosition2].rgb == lampcolour::green);
    CHECK(playing[Control::BarPosition3].mode == LampMode::Off);
    CHECK(playing[Control::Bar3].mode == LampMode::On);
    CHECK(playing[Control::Bar3].rgb == lampcolour::white);
    for (const auto key : {Control::Bar1, Control::Bar2, Control::Bar4})
        CHECK(playing[key].mode == LampMode::Dim);
    CHECK(frame(20, 0.75)[Control::BarPosition2].mode == LampMode::Off);
    CHECK(frame(63, 0.25)[Control::BarPosition4].mode == LampMode::On); // never a blue bar 5-8 lamp

    REQUIRE(r.perf.setPatternLength(0, 0, 32));
    const auto two = frame(-1, 0.0); // the shown bar 3 is past the end: the last bar is shown
    CHECK(two[Control::Bar1].mode == LampMode::Dim);
    CHECK(two[Control::Bar2].mode == LampMode::On);
    CHECK(two[Control::Bar3].mode == LampMode::Off); // outside the length
    CHECK(two[Control::Bar4].mode == LampMode::Off);
    r.router.handle({.control = Control::Shift}, 0.0);
    r.tap(Control::Pattern);
    REQUIRE(r.router.steps().mode() == KeyMode::Length);
    const auto length = frame(-1, 0.0);
    CHECK(length[Control::Bar1].rgb == lampcolour::blue);
    CHECK(length[Control::Bar2].mode == LampMode::On);
    CHECK(length[Control::Bar3].mode == LampMode::Off);
}

TEST_CASE("lamp frame: MIDI SCALE flashes the matching pads on the selected layout", "[scale-lamps]")
{
    Rig r;
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[0];
    track.type = model::TrackType::Midi;
    track.midiScale.position = 1;
    r.bus.replaceProject(std::move(project));
    r.tap(Control::PadModeScale);

    LampFeed feed;
    feed.scaleScene = 0;
    feed.scaleTrack = 0;
    feed.scaleHitMs[4] = 100.0;
    LampFrame f;
    r.router.lamps(f, feed, 100.0);
    CHECK(f[Control::Pad5].mode == LampMode::Flash);
    CHECK(resolve(f[Control::Pad5], 100.0).rgb == lampcolour::white);
    CHECK(f[Control::Pad9].mode == LampMode::On); // chromatic root in area +1
    CHECK(f[Control::Pad1].mode == LampMode::Dim);

    feed.scaleTrack = 1;
    r.router.lamps(f, feed, 100.0);
    CHECK(f[Control::Pad5].mode == LampMode::Dim);
    feed.scaleTrack = 0;
    feed.scaleScene = 1;
    r.router.lamps(f, feed, 100.0);
    CHECK(f[Control::Pad5].mode == LampMode::Dim);
}

// PAD TRIG FLASH (requested: "toggle to have pad led flash when triggered like on stock"): the engine's per-track hit
// counters become flash starts. Nothing flashes from the first reading or after a new engine starts counting; a moved
// counter (wrapping too) flashes from now for kFlashMs.
TEST_CASE("PAD TRIG FLASH: a moved hit counter starts a flash; the baseline and a restart do not", "[trig-flash]")
{
    TrigFlashes t;
    std::array<std::uint16_t, base::kTracks> hits {};
    hits[2] = 7;
    hits[5] = 0xFFFF;
    CHECK(t.trigMs(2, 0.0) < -1e11); // nothing observed yet
    t.observe(hits, 100, 1000.0);
    for (int k = 0; k < base::kTracks; ++k)
        CHECK(t.trigMs(k, 1000.0) < -1e11); // the first reading is the baseline
    hits[2] = 8;
    hits[5] = 0; // wrapped
    t.observe(hits, 200, 1100.0);
    CHECK(t.trigMs(2, 1100.0) == 1100.0);
    CHECK(t.trigMs(5, 1100.0) == 1100.0);
    CHECK(t.trigMs(3, 1100.0) < -1e11);
    t.observe(hits, 300, 1500.0); // unchanged: the flash runs on from its start
    CHECK(t.trigMs(2, 1500.0) == 1100.0);
    CHECK(t.trigMs(2, 1100.0 + kFlashMs) < -1e11); // over
    hits[2] = 40;
    t.observe(hits, 10, 3000.0); // the block count went back: a new engine
    CHECK(t.trigMs(2, 3000.0) < -1e11);
    hits[2] = 41;
    t.observe(hits, 20, 3050.0);
    CHECK(t.trigMs(2, 3050.0) == 3050.0);
}

// PAD TRIG FLASH OFF: an engine trigger leaves the pads as they were, only a press flashes. ON: the track's
// pad flashes as for a press in PLAY, TRACK and MUTE modes; a muted or empty track's pad still never flashes, and SLICE
// and SCALE pads (one track's slices or notes, not tracks) keep their own lights and colours.
TEST_CASE("lamp frame: PAD TRIG FLASH flashes a triggered track's pad", "[trig-flash]")
{
    Rig r;
    for (int t : {0, 1, 2}) // tracks without a sample are empty: a type that needs none (THRU)
        r.bus.execute(std::make_unique<edit::SetParam>(
            params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {t}), 1.0));
    r.perf.toggleMute(0, 1);
    LampFeed feed;
    for (int t : {0, 1, 2, 3}) // 1 selected, 2 muted, 3 dim, 4 empty
        feed.trackTrigMs[static_cast<std::size_t>(t)] = 100.0;
    const auto lamps = [&](bool on) {
        auto o = r.router.options();
        o.trigFlash = on;
        r.router.setOptions(o);
        LampFrame f;
        r.router.lamps(f, feed, 100.0);
        return f;
    };
    CHECK(r.router.options().trigFlash);
    auto f = lamps(false);
    CHECK(f[Control::Pad1].mode == LampMode::On);
    CHECK(f[Control::Pad3].mode == LampMode::Dim);
    f = lamps(true);
    CHECK(f[Control::Pad1].mode == LampMode::Flash);
    CHECK(f[Control::Pad1].settle == LampMode::On);
    CHECK(f[Control::Pad3].mode == LampMode::Flash);
    CHECK(f[Control::Pad3].settle == LampMode::Dim);
    CHECK(resolve(f[Control::Pad3], 100.0).rgb == lampcolour::white);
    CHECK(resolve(f[Control::Pad3], 100.0 + kFlashMs).rgb == ledColour(2).dim); // back to its own dim light
    CHECK(f[Control::Pad2].mode == LampMode::Off); // muted
    CHECK(f[Control::Pad4].mode == LampMode::Dim); // empty: plays nothing, no flash
    CHECK(f[Control::Pad5].mode == LampMode::Dim); // not triggered

    r.tap(Control::PadModeMute);
    CHECK(lamps(true)[Control::Pad3].mode == LampMode::Flash);
    r.tap(Control::PadModeMute);
    r.tap(Control::PadModeTrack);
    CHECK(lamps(true)[Control::Pad3].mode == LampMode::Flash);
    CHECK(lamps(false)[Control::Pad3].mode != LampMode::Flash);
    r.tap(Control::PadModeTrack);

    r.tap(Control::PadModeSlice);
    feed.sliceColours[0] = 7;
    feed.sliceColours[2] = 3;
    feed.sliceColoursPicked = 0b101; // given a PAD COLOR
    f = lamps(true);
    CHECK(f[Control::Pad1].mode == LampMode::Dim);
    CHECK(f[Control::Pad1].rgb == ledColour(7).rgb);
    CHECK(f[Control::Pad3].mode == LampMode::Dim);
    CHECK(f[Control::Pad3].rgb == ledColour(3).rgb);
}

TEST_CASE("apply stages every lamp control on the panel and commits once")
{
    Rig r;
    Panel panel;
    LampFrame f;
    f[Control::Play] = {LampMode::On, lampcolour::green};
    CHECK_FALSE(apply(f, 0.0, LampBrightness::Normal, panel));
    CHECK(panel.commits == 1);
    REQUIRE(panel.lamps.count(Control::Play) == 1);
    CHECK(panel.lamps[Control::Play].first == hal::Rgb {0x28, 0xF0, 0x3C});
    CHECK(panel.lamps[Control::Play].second == 255);
    CHECK(panel.lamps.count(Control::Knob1) == 0); // no lamp
    CHECK(panel.lamps.count(Control::BarPosition2) == 1);
}

TEST_CASE("apply reports timed lamp work until a flash settles")
{
    Panel panel;
    LampFrame f;
    constexpr double start = 100;
    const auto active = [&](double ms) { return apply(f, ms, LampBrightness::Normal, panel); };

    f[Control::Play] = {LampMode::BlinkFast, lampcolour::green, start};
    CHECK(active(start + 100)); // the blink is in its off phase but still needs updates
    CHECK(panel.lamps[Control::Play].second == 0);

    f[Control::Play] = {LampMode::Flash, lampcolour::green, start};
    CHECK(active(start + kFlashMs - 1));
    CHECK_FALSE(active(start + kFlashMs));

    f[Control::Play].settle = LampMode::Pulse;
    f[Control::Play].level = kDimLevel;
    CHECK(active(start + kFlashMs));
}

TEST_CASE("REC and STOP never go dark: dim while off, and between REC's blinks in the count-in", "[lamps]")
{
    LampFrame frame {};
    ModeLamps state {};
    state.playing = true;
    modeLamps(state, frame);
    CHECK(resolve(frame[Control::Rec], 0).level == kDimLevel);
    CHECK(resolve(frame[Control::Stop], 0).level == kDimLevel);
    state.recArmed = true;
    modeLamps(state, frame);
    CHECK(resolve(frame[Control::Rec], 0).level == 255);
    state = {};
    state.recWaiting = true;
    modeLamps(state, frame);
    int full = 0, low = 0;
    for (int ms = 0; ms < 1000; ms += 50)
    {
        const int level = resolve(frame[Control::Rec], ms).level;
        full += level == 255 ? 1 : 0;
        low += level == kDimLevel ? 1 : 0;
        CHECK(resolve(frame[Control::Stop], ms).level == kDimLevel);
    }
    CHECK(full == 10);
    CHECK(low == 10);
}
