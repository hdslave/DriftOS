// The SET SLICE capture includes the AUTO SLICE rail action. PAD COLOR is the only expected remaining difference.
#include "snapshot/Screens.h"

#include "gui/core/Layout.h"

TEST_CASE("snapshot.track_playback_setSlice: PAD COLOR adds only the sixth knob readout", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::v1PlaybackDefaults(fx);
    REQUIRE(fx.shell->open("track.playback.setSlice"));
    const auto d = fx.against("track_playback_setSlice");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.differing > 0);
    CHECK(d.x0 >= static_cast<int>(gui::layout::columnX(base::kKnobs - 1)));
    CHECK(d.y0 >= static_cast<int>(gui::layout::stripY));
    const auto& knob = fx.shell->strip().model().columns.back();
    REQUIRE(knob.spec != nullptr);
    CHECK(knob.spec->label == "PAD COLOR");
    CHECK(knob.disabled);
}
