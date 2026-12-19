// PLAYBACK against v1's frame (tests/snapshot/v1/track_playback.dl): track 1 (Kick_01) with no sample overview — the
// empty editor, the overview with the zoom keys and UNDO, the rail and the PLAYBACK strip with v1's defaults.
#include "snapshot/Screens.h"

#include "gui/screens/playback/SampleView.h"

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
        SECTION("Turning from the empty waveform focuses CHOP")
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
