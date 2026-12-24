// PLAYBACK against v1's frame (tests/snapshot/v1/track_playback.dl): track 1 (Kick_01) with no sample overview — the
// empty editor, the overview with the zoom keys and UNDO, the rail and the PLAYBACK strip with v1's defaults.
#include "snapshot/Screens.h"

#include "gui/screens/playback/SampleView.h"
#include "gui/theme/Theme.h"

#include <string>

TEST_CASE("snapshot.track_playback: PLAYBACK is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::v1PlaybackDefaults(fx);
    snapshot::checkScreen(fx, "track.playback", "track_playback");
}

TEST_CASE("snapshot.track_playback: the selector takes waveform focus only on loaded pads", "[snapshot]")
{
    using enum hal::Control;
    using enum hal::ControlEvent::Kind;

    const gui::WaveOverview overview {.levels = {}, .frames = 44100};
    gui::screens::SampleViews samples;
    samples.tracks[0] = {&overview, overview.frames};
    snapshot::ShellFixture fx;
    fx.views["samples"] = &samples;
    auto& shell = *fx.shell;
    const auto turn = [&](std::int16_t detents) { shell.dispatch({Turn, Selector, detents}, ++fx.now); };
    const auto focusRail = [&] {
        shell.dispatch({Press, Shift}, ++fx.now);
        shell.dispatch({Press, SelectorPush}, ++fx.now);
        shell.dispatch({Release, Shift}, ++fx.now);
    };

    REQUIRE(shell.open("track.menu"));
    fx.settle(1);
    REQUIRE(shell.open("track.playback"));
    fx.settle(1);

    SECTION("An empty pad keeps the selector on the rail")
    {
        shell.dispatch({Press, Pad4, 100}, ++fx.now);
        REQUIRE(shell.state().selectedTrack == 4);
        SECTION("Turning from the empty waveform focuses SLICE")
        {
            turn(1);
            CHECK(shell.focus().focused == 0);
        }
        SECTION("Turning past ZERO SNAP keeps its focus")
        {
            focusRail();
            REQUIRE(shell.focus().focused == 0);
            for (int item = 1; item < 5; ++item)
            {
                turn(1);
                CHECK(shell.focus().focused == item);
            }
            turn(1);
            CHECK(shell.focus().focused == 4);
            turn(4);
            CHECK(shell.focus().focused == 4);
            turn(-1);
            CHECK(shell.focus().focused == 3);
        }
    }

    SECTION("A loaded pad still gives the selector to the waveform")
    {
        turn(2);
        CHECK(shell.focus().focused == -1);
        focusRail();
        REQUIRE(shell.focus().focused == 0);
        turn(4);
        REQUIRE(shell.focus().focused == 4);
        turn(1);
        CHECK(shell.focus().focused == -1);
    }
}

TEST_CASE("PLAYBACK in 2000 MODE says when the region is too short to sound", "[snapshot][mode2000]")
{
    // The 2000's 30 ms rule (docs/2000-mode.md): a region with 30 ms or less to play at the track's PITCH is silent. A
    // second of sample; LENGTH 1000 frames is 22 ms, 1400 is 31 ms (1 ms to play at unity, none at TUNE +120).
    const gui::WaveOverview overview {.levels = {}, .frames = 44100};
    gui::screens::SampleViews samples;
    samples.tracks[0] = {&overview, overview.frames};
    snapshot::ShellFixture fx;
    fx.views["samples"] = &samples;
    REQUIRE(fx.shell->open("track.playback"));
    const auto scope = fx.shell->state().trackScope();
    const auto& p = gui::theme::palette(fx.shell->state().skin);
    const auto says = [&]
    {
        bool text = false, chip = false;
        for (const auto& c : fx.settle().commands())
        {
            text |= c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == "TOO SHORT \xC2\xB7 SILENT IN 2000 MODE";
            chip |= c.op == gui::DrawCmd::Op::Fill && c.argb == p.warn && c.rect.h == 22;
        }
        CHECK(text == chip);
        return text;
    };
    fx.values.set("playback.length", scope, 1000);
    CHECK_FALSE(says()); // 2000 MODE OFF
    fx.values.set("project.mode2000", scope, 1);
    CHECK(says());
    fx.values.set("playback.length", scope, 1400);
    CHECK_FALSE(says());
    fx.values.set("playback.pitch", scope, 12);
    CHECK(says());
    fx.values.set("playback.loop", scope, 1); // a loop has no end
    CHECK_FALSE(says());
    fx.values.set("playback.loop", scope, 0);
    fx.values.set("playback.stretch", scope, 1); // nor has a stretched note
    CHECK_FALSE(says());
    fx.values.set("playback.stretch", scope, 0);
    fx.values.set("playback.length", scope, 0); // the whole sample
    CHECK_FALSE(says());
    fx.values.set("playback.length", scope, 1000);
    fx.values.set("track.type", scope, 2); // a MIDI track: no 2000 envelope
    CHECK_FALSE(says());
}

TEST_CASE("2000 SAMPLE: TUNE and VOICE follow the selected track on HOME and PLAYBACK", "[snapshot][mode2000]")
{
    snapshot::ShellFixture fx;
    const auto scope = fx.shell->state().trackScope();
    fx.values.set("project.mode2000", scope, 1);
    fx.values.set("playback.pitch", scope, 7.14f);
    const auto& columns = fx.shell->strip().model().columns;
    const auto read = [&](std::size_t i)
    {
        fx.settle();
        REQUIRE(columns[i].spec != nullptr);
        char buf[32];
        columns[i].spec->formatValue(columns[i].value, buf, sizeof buf);
        return std::string(buf);
    };
    CHECK(read(2) == "+71");
    CHECK(columns[2].spec->label == "TUNE");
    CHECK(read(5) == "MONO");
    REQUIRE(fx.shell->open("track.playback"));
    CHECK(read(0) == "+71");
    fx.shell->dispatch({.kind = hal::ControlEvent::Kind::Turn, .control = hal::Control::Knob1, .value = 1}, fx.now);
    CHECK(read(0) == "+72");
    CHECK(fx.values.get("playback.pitch", scope) == Catch::Approx(7.2));
    fx.values.set("track.triggerMode", scope, 1);
    CHECK(read(5) == "NOTE OFF");
    fx.values.set("playback.stretch", scope, 1);
    fx.settle();
    CHECK(columns[0].disabled);
    CHECK(columns[0].valueText == "AUTO");
    fx.shell->dispatch({.kind = hal::ControlEvent::Kind::Turn, .control = hal::Control::Knob1, .value = 1}, fx.now);
    CHECK(fx.values.get("playback.pitch", scope) == Catch::Approx(7.2));
    fx.values.set("playback.stretch", scope, 0);
    CHECK(read(0) == "+72");
    CHECK_FALSE(columns[0].disabled);
    fx.values.set("project.mode2000", scope, 0);
    fx.settle();
    CHECK(columns[0].spec->label == "PITCH");
    CHECK(read(5) == "GATE");
}
