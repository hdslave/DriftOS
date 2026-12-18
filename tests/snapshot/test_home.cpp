// HOME against v1's frame (tests/snapshot/v1/home.dl): the v2 shell, the TrackTile grid, the MASTER meter and the
// HOME knob strip of track 1 with v1's demo tracks, pixel for pixel.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/screens/utility/SettingsColumns.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <vector>

TEST_CASE("snapshot.home: HOME is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->current().id == "home");
    const auto d = fx.against("home");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}

TEST_CASE("snapshot.home: MUTE shows a status badge without the default STOP SOUND label", "[snapshot]")
{
    snapshot::ShellFixture fx;
    auto& state = fx.shell->state();
    state.padMuteView = gui::UiState::PadMuteView::Mute;
    const auto hasStatusText = [&fx](std::string_view text) {
        return std::ranges::any_of(fx.dl.commands(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && c.rect.y < gui::layout::statusH && fx.dl.textOf(c) == text;
        });
    };

    fx.settle();
    CHECK(hasStatusText("MUTE"));
    CHECK_FALSE(hasStatusText("STOP SOUND"));

    fx.values.set("track.muteMode", state.trackScope(1), 1);
    fx.settle();
    CHECK(hasStatusText("SOUND 15 \xC2\xB7 STEPS 1"));
}

TEST_CASE("snapshot.home: a PLUGIN track binds VOLUME, PAN, TRANSPOSE and VELOCITY", "[snapshot][plugin]")
{
    snapshot::ShellFixture fx;
    auto& state = fx.shell->state();
    auto& lead = state.tracks[0];
    lead.hasContent = true;
    lead.typeBadge = "PLUG";
    lead.pluginName = "Slink";
    fx.values.set("track.type", state.trackScope(1), 4);
    fx.shell->selectTrack(1);
    fx.settle();
    const auto& columns = fx.shell->strip().model().columns;
    CHECK(columns[0].spec == fx.values.spec("track.volume"));
    CHECK(columns[1].spec == fx.values.spec("track.pan"));
    REQUIRE(columns[2].spec != nullptr);
    CHECK(columns[2].spec == fx.values.spec("seq.transpose"));
    CHECK(columns[2].spec->label == "TRANSPOSE");
    REQUIRE(columns[3].spec != nullptr);
    CHECK(columns[3].spec == fx.values.spec("env.velocitySensitive"));
    CHECK(columns[3].spec->label == "VELOCITY");
    CHECK(columns[4].spec == nullptr);
    CHECK(columns[5].spec == nullptr);

    fx.shell->selectTrack(2); // a sample track keeps PITCH and the playback columns
    fx.settle();
    const auto& sample = fx.shell->strip().model().columns;
    CHECK(sample[2].spec == fx.values.spec("playback.pitch"));
    CHECK(sample[3].spec == fx.values.spec("playback.stretch"));
    CHECK(sample[4].spec == fx.values.spec("playback.loop"));
    CHECK(sample[5].spec == fx.values.spec("track.triggerMode"));
}

TEST_CASE("snapshot.home: PLUGIN velocity follows selection before the next draw", "[snapshot][plugin][velocity]")
{
    snapshot::ShellFixture fx;
    auto& state = fx.shell->state();
    using gui::theme::Skin;
    state.skin = GENERATE(Skin::Classic, Skin::Dark, Skin::Light, Skin::DriftOS);
    CAPTURE(static_cast<int>(state.skin));
    const auto plugin = state.trackScope(4);
    fx.values.set("track.type", plugin, 4);
    const auto turn = [&](hal::Control knob, std::int16_t detents) {
        fx.shell->dispatch({.kind = hal::ControlEvent::Kind::Turn, .control = knob, .value = detents}, fx.now);
    };
    fx.shell->selectTrack(4);
    turn(hal::Control::Knob4, -1);
    CHECK(fx.values.get("env.velocitySensitive", plugin) == 0);
    fx.settle();
    REQUIRE(fx.shell->open("trackSetting"));
    turn(hal::Control::Knob1, 1);
    CHECK(fx.values.get("env.velocitySensitive", plugin) == 1);
    REQUIRE(fx.shell->open("track.note"));
    turn(hal::Control::Knob2, -1);
    CHECK(fx.values.get("env.velocitySensitive", plugin) == 0);
    CHECK(fx.values.get("midi.velocity", plugin) == 100);
    fx.shell->home();
    fx.settle();
    fx.shell->selectTrack(1);
    turn(hal::Control::Knob4, -1);
    CHECK(fx.values.get("env.velocitySensitive", state.trackScope(1)) == 1);
}

TEST_CASE("snapshot.home: plug-in tracks show their instruments and scroll long names", "[snapshot][plugin]")
{
    snapshot::ShellFixture fx;
    const auto skin = GENERATE(gui::theme::Skin::Classic, gui::theme::Skin::DriftOS);
    CAPTURE(static_cast<int>(skin));
    auto& state = fx.shell->state();
    state.skin = skin;
    auto& shortTrack = state.tracks[4];
    auto& longTrack = state.tracks[9];
    shortTrack = {.name = "Lead", .pluginName = "Slink", .typeBadge = "PLUG", .hasContent = true};
    longTrack = {.pluginName = "Wavetable Synthesizer Deluxe Performance Edition", .typeBadge = "PLUG", .hasContent = true};
    fx.shell->selectTrack(10);

    const auto frame = [&](double elapsed) {
        fx.dl.clear();
        fx.shell->frame(fx.dl, fx.now + elapsed);
    };
    const auto text = [&](std::string_view label) -> const gui::DrawCmd* {
        const auto commands = fx.dl.commands();
        const auto cmd = std::ranges::find_if(commands, [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == label;
        });
        return cmd == commands.end() ? nullptr : &*cmd;
    };

    frame(0);
    REQUIRE(text("PLUG") != nullptr);
    CHECK(text("Lead") == nullptr);
    REQUIRE(text(shortTrack.pluginName) != nullptr);
    CHECK_FALSE(text(shortTrack.pluginName)->marquee);
    REQUIRE(text(longTrack.pluginName) != nullptr);
    CHECK(text(longTrack.pluginName)->textClip.active());
    CHECK(text(longTrack.pluginName)->marquee);
    CHECK(text(longTrack.pluginName)->scrollPixels == 0);

    frame(1801);
    REQUIRE(text(shortTrack.pluginName) != nullptr);
    CHECK(text(shortTrack.pluginName)->scrollPixels == 0);
    REQUIRE(text(longTrack.pluginName) != nullptr);
    CHECK(text(longTrack.pluginName)->scrollPixels > 0);

    shortTrack.pluginName = {};
    fx.values.set("ui.scrollNames", 0, 0);
    frame(1900);
    CHECK(text("Lead") != nullptr);
    CHECK(text("Slink") == nullptr);
    CHECK(text(longTrack.pluginName) == nullptr);
    CHECK_FALSE(fx.dl.scrollingText());
}

TEST_CASE("snapshot.home: a PLUGIN track's first TRANSPOSE turn after selection lands before the next frame",
          "[snapshot][plugin]")
{
    snapshot::ShellFixture fx;
    auto& state = fx.shell->state();
    const auto plugin = state.trackScope(5);
    fx.values.set("track.type", plugin, 4);
    fx.shell->selectTrack(5);
    fx.shell->dispatch({.kind = hal::ControlEvent::Kind::Turn, .control = hal::Control::Knob3, .value = 1}, fx.now);
    CHECK(fx.values.get("seq.transpose", plugin) == 1); // knob 3 is TRANSPOSE on a PLUGIN track
    CHECK(fx.values.get("playback.pitch", plugin) == 0); // not the sample track's PITCH
}

namespace
{
// HOME's frame at nowMs, as a comparable copy of its draw commands.
std::vector<gui::DrawCmd> homeFrame(snapshot::ShellFixture& fx, double nowMs)
{
    fx.dl.clear();
    fx.shell->frame(fx.dl, nowMs);
    return {fx.dl.commands().begin(), fx.dl.commands().end()};
}

bool sameFrame(const std::vector<gui::DrawCmd>& a, const std::vector<gui::DrawCmd>& b)
{
    return std::ranges::equal(a, b, [](const gui::DrawCmd& x, const gui::DrawCmd& y) {
        return x.op == y.op && x.rect.x == y.rect.x && x.rect.y == y.rect.y && x.rect.w == y.rect.w &&
               x.rect.h == y.rect.h && x.radius == y.radius && x.strokeWidth == y.strokeWidth && x.argb == y.argb;
    });
}
} // namespace

// TRACK TRIG FLASH (UTILITY › DISPLAY, ON by default, as before the setting existed): a pad press, or a step or MIDI
// note the engine's meters report, flashes the track's tile; OFF keeps the tiles still and wakes no frame for it.
TEST_CASE("snapshot.home: TRACK TRIG FLASH OFF keeps the track tiles still on a trigger", "[snapshot][trig-flash]")
{
    const auto* s = gui::screens::utility::findSetting("ui.trackTrigFlash");
    REQUIRE(s != nullptr);
    CHECK(s->column.label == "TRACK TRIG FLASH");
    CHECK(s->defaultValue == 1.0f);

    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->current().id == "home");
    auto& state = fx.shell->state();
    const double t0 = fx.now + 1000;
    const auto still = homeFrame(fx, t0);
    CHECK_FALSE(fx.shell->dirty(t0 + 5));

    state.tracks[0].lastHitMs = t0 + 10; // ON: a pad press flashes the tile
    CHECK(fx.shell->dirty(t0 + 20));
    CHECK_FALSE(sameFrame(homeFrame(fx, t0 + 20), still));
    CHECK(sameFrame(homeFrame(fx, t0 + 2000), still)); // the flash is over

    fx.values.set("ui.trackTrigFlash", 0, 0); // OFF
    const double t1 = t0 + 3000;
    CHECK(sameFrame(homeFrame(fx, t1), still));
    state.tracks[0].lastHitMs = t1 + 10; // a pad press
    CHECK_FALSE(fx.shell->dirty(t1 + 20));
    CHECK(sameFrame(homeFrame(fx, t1 + 20), still));
}

TEST_CASE("snapshot.home: TRACK TRIG FLASH OFF also keeps still for a step or note the engine reports",
          "[snapshot][trig-flash]")
{
    snapshot::ShellFixture on, off;
    off.values.set("ui.trackTrigFlash", 0, 0);
    const double t0 = std::max(on.now, off.now) + 1000;
    CHECK(sameFrame(homeFrame(on, t0), homeFrame(off, t0)));
    gui::MeterSnapshot m;
    m.trackPeak[1] = {1.0f, 1.0f}; // track 2 sounds from a step, no pad pressed: its meter rises
    on.shell->feeds().supply(m, {});
    off.shell->feeds().supply(m, {});
    const auto flashing = homeFrame(on, t0 + 20);
    const auto still = homeFrame(off, t0 + 20);
    REQUIRE(on.shell->feeds().lastHitMs(2) > 0);
    REQUIRE(off.shell->feeds().lastHitMs(2) > 0);
    CHECK_FALSE(sameFrame(flashing, still)); // the same frame but the tile's flash
    CHECK(sameFrame(homeFrame(on, t0 + 3000), homeFrame(off, t0 + 3000)));
}
