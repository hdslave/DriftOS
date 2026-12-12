// The empty editor includes the source chip and the input device in the strip.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.sampling_edit: SAMPLING/EDIT matches the reference frame", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "sampling.edit", "sampling_edit");
}
