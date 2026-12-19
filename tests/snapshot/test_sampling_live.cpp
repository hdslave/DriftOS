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
