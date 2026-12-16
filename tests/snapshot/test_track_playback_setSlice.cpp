#include "snapshot/Screens.h"

#include "gui/widgets/WaveformEditor.h"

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

TEST_CASE("SET SLICE: a zoomed window keeps a frame in view only when it is off screen", "[snapshot][slice]")
{
    gui::WaveformModel m;
    m.frames = 100000;
    m.zoomX = 10; // a 10000-frame window
    m.zoomCentre = 0.5;
    CHECK(gui::WaveformEditor::keepInView(m, 47000) == 0.5); // on screen (45000 … 55000): the window stays
    CHECK(gui::WaveformEditor::keepInView(m, 55000) == 0.5);
    CHECK(gui::WaveformEditor::keepInView(m, 80000) == Catch::Approx(0.8)); // off screen: centred on it
    CHECK(gui::WaveformEditor::keepInView(m, 0) == 0.0);
    m.zoomX = 1; // the whole sample: always in view
    CHECK(gui::WaveformEditor::keepInView(m, 99999) == 0.5);
}
