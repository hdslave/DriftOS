// LIVE SAMPLING against its reference frame (tests/snapshot/v1/sampling_live.dl, v2's own): no sampler (no ring: the
// empty ring strip), the tracks view of the HOME fixture's tracks (the nine empty SAMPLE tracks framed red with
// 4 BEATS' bar, track 1 framed white), UNLOAD enabled and SAVE disabled for track 1's saved sample, the compact rail
// with the SOURCE button (LINE IN) and the strip with the session defaults (TRACK 1 · LINE IN, 4 BEATS, ON, +0 ms,
// RETRO OFF, INPUT MONITOR OFF · LEVEL 100). The SOURCE button's picker is checked in test_source_popup.cpp.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.sampling_live: LIVE SAMPLING is its reference frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "sampling.live", "sampling_live");
}

TEST_CASE("snapshot.sampling_live: only the selected track scrolls its sample name", "[snapshot][live-names]")
{
    snapshot::ShellFixture fx;
    auto& tracks = fx.shell->state().tracks;
    tracks[0] = {.name = "First take with a sample name much longer than its tile", .hasContent = true};
    tracks[1] = {.name = "Second take with a sample name much longer than its tile", .hasContent = true};
    fx.shell->selectTrack(1);
    REQUIRE(fx.shell->open("sampling.live"));
    const auto check = [&](std::string_view expected) {
        const auto& dl = fx.settle();
        int count = 0;
        for (const auto& c : dl.commands())
            if (c.marquee)
            {
                ++count;
                CHECK(dl.textOf(c) == expected);
                CHECK(c.textClip.active());
            }
        CHECK(count == (expected.empty() ? 0 : 1));
    };
    check(tracks[0].name);
    fx.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 1}, fx.now + 10);
    check(tracks[1].name);
    CHECK(fx.shell->state().selectedTrack == 1);
    fx.values.set("ui.scrollNames", 0, 0);
    check({});
}
