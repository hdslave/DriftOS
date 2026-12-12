#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_playback_setSlice: SET SLICE includes the disabled PAD COLOR readout", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::v1PlaybackDefaults(fx);
    snapshot::checkScreen(fx, "track.playback.setSlice", "track_playback_setSlice");
    const auto& knob = fx.shell->strip().model().columns.back();
    REQUIRE(knob.spec != nullptr);
    CHECK(knob.spec->label == "PAD COLOR");
    CHECK(knob.disabled);
}
