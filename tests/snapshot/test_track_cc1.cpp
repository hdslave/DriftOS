// MIDI CC1 against v1's frame (tests/snapshot/v1/track_cc1.dl): opened on the fixture's MIDI track.
// v2's MIDI parameters are lockable (the firmware's MIDI lock table, catalogue lockSlot MidiNote…Cc2P6), so each
// column caption has the mod dot v1's frame lacked; the reference is v2's frame since the larger text styles.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_cc1: MIDI CC1 matches the MIDI track reference", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::selectFixtureTrack(fx, "track.cc1");
    snapshot::checkScreen(fx, "track.cc1", "track_cc1");
}
