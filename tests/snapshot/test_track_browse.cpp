// BROWSE against the reference frame (tests/snapshot/v1/track_browse.dl): no library (no "browse" view: "Library not
// available"), the compact rail (BROWSE BY FOLDERS, PREVIEW on, ASSIGNED SAMPLE / UNLOAD disabled) and the BROWSE
// strip with v1's preference defaults.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_browse: BROWSE matches its reference frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.browse", "track_browse");
}
