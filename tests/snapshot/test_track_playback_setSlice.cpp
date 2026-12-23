#include "snapshot/Screens.h"

#include "gui/screens/playback/SampleView.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/WaveformEditor.h"

#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <vector>

TEST_CASE("snapshot.track_playback_setSlice: CHOP includes the disabled PAD COLOR readout", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::v1PlaybackDefaults(fx);
    snapshot::checkScreen(fx, "track.playback.setSlice", "track_playback_setSlice");
    const auto& knob = fx.shell->strip().model().columns.back();
    REQUIRE(knob.spec != nullptr);
    CHECK(knob.spec->label == "PAD COLOR");
    CHECK(knob.disabled);
}

TEST_CASE("CHOP: a zoomed window keeps a frame in view only when it is off screen", "[snapshot][slice]")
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

TEST_CASE("CHOP in 2000 MODE marks the slices too short to sound", "[snapshot][slice][mode2000]")
{
    // The 2000's 30 ms rule (docs/2000-mode.md), as the engine plays a SLICE note: a slice with 30 ms or less to play
    // at the track's PITCH is silent. Slices of 1000 frames (22 ms), 1400 (31 ms: 1 ms to play at unity, none at TUNE
    // +120), 41700, and the last 100. Their bottom boxes are drawn in the warning ink; SLICE No. reads TOO SHORT under
    // a silent slice.
    using Kind = hal::ControlEvent::Kind;
    const gui::WaveOverview overview {.levels = {}, .frames = 44200};
    gui::screens::SampleViews samples;
    samples.tracks[0] = {&overview, overview.frames};
    const std::array<std::int64_t, 4> starts {0, 1000, 2400, 44100};
    gui::screens::SliceView slices;
    slices.starts = starts;
    snapshot::ShellFixture fx;
    fx.views["samples"] = &samples;
    fx.views["slices"] = &slices;
    REQUIRE(fx.shell->open("track.playback.setSlice"));
    const auto scope = fx.shell->state().trackScope();
    const auto& p = gui::theme::palette(fx.shell->state().skin);
    const auto marked = [&]
    {
        std::vector<std::pair<float, bool>> boxes; // x, in the warning ink
        for (const auto& c : fx.settle().commands())
            if (c.op == gui::DrawCmd::Op::Fill && c.rect.w == 24 && c.rect.h == 20 && c.rect.y == 382)
                boxes.emplace_back(c.rect.x, c.argb == p.warn);
        std::ranges::sort(boxes);
        std::string out;
        for (const auto& b : boxes)
            out += b.second ? 'S' : '-';
        return out;
    };
    const auto sliceNo = [&]
    {
        fx.settle();
        const auto& c = fx.shell->strip().model().columns[0];
        REQUIRE(c.spec != nullptr);
        REQUIRE(c.spec->label == "SLICE No.");
        return std::string(c.subReadout);
    };
    CHECK(marked() == "----"); // 2000 MODE OFF
    CHECK(sliceNo().empty());
    fx.values.set("project.mode2000", scope, 1);
    CHECK(marked() == "S--S");
    CHECK(sliceNo() == "TOO SHORT"); // slice 1
    fx.values.set("playback.pitch", scope, 12);
    CHECK(marked() == "SS-S");
    hal::ControlEvent turn;
    turn.kind = Kind::Turn;
    turn.control = hal::Control::Knob1;
    turn.value = 2;
    fx.shell->dispatch(turn, fx.now); // SLICE No. 3
    CHECK(sliceNo().empty());
    slices.pitchCents = {0, -1200, 1200, 0}; // each slice's own PITCH adds to the track's +12
    CHECK(marked() == "S--S");
    fx.values.set("playback.pitch", scope, 0);
    slices.pitchCents = {0, 1200, 0, 0};
    CHECK(marked() == "SS-S");
    slices.pitchCents = {1200, 0, 0, 0}; // slice 1's own is not slice 2's
    CHECK(marked() == "S--S");
    fx.values.set("playback.pitch", scope, -12);
    slices.pitchCents = {0, 1200, 0, 0};
    CHECK(marked() == "S--S");
    slices.pitchCents = {};
    fx.values.set("playback.loop", scope, 1); // looped, a slice never ends
    CHECK(marked() == "----");
    fx.values.set("playback.loop", scope, 0);
    fx.values.set("project.mode2000", scope, 0);
    CHECK(marked() == "----");
}
