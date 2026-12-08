// MIDI SCALE on the fixture's MIDI track.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_setScaleMidi: matches the MIDI track reference", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::v1PlaybackDefaults(fx);
    snapshot::selectFixtureTrack(fx, "track.setScaleMidi");
    snapshot::checkScreen(fx, "track.setScaleMidi", "track_setScaleMidi");
}
