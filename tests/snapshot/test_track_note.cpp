// MIDI NOTE on the fixture's MIDI track.
// v2's MIDI parameters are lockable (the firmware's MIDI lock table, catalogue lockSlot MidiNote…Cc2P6), so each
// column caption has the mod dot v1's frame lacked; the reference is v2's frame since the larger text styles.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_note: MIDI NOTE matches the MIDI track reference", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::selectFixtureTrack(fx, "track.note");
    snapshot::checkScreen(fx, "track.note", "track_note");
}
