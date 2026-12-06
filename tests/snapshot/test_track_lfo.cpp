// LFO against its reference frame (tests/snapshot/v1/track_lfo.dl; v1's, with the waveform redrawn for the 1.60 SPEED
// law): track 1, the default LFO (SINE, SPEED 21, DEPTH 63, no destination): the 40 % waveform with NO DESTINATION,
// the rail and the LFO strip. SPEED 21 runs at 2.0 Hz (stock 1.60's law, model/LfoLaw.h): eight cycles in the 4 s.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_lfo: LFO is its reference frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.lfo", "track_lfo");
}
