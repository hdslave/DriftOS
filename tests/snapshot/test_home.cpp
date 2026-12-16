// HOME against v1's frame (tests/snapshot/v1/home.dl): the v2 shell, the TrackTile grid, the MASTER meter and the
// HOME knob strip of track 1 with v1's demo tracks, pixel for pixel.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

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
