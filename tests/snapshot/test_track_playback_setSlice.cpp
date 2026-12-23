// SLICE's pages as they are drawn: one golden each for SOUND, CUTS, COPY / SAVE and a track without a sample, the marks
// of 2000 MODE, and every legend whole on its key.
#include "snapshot/Screens.h"

#include "gui/screens/playback/SampleView.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/WaveformEditor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace
{
using Kind = hal::ControlEvent::Kind;

// Track 1 plays a two-second loop of eight hits in `count` slices.
struct SliceFixture : snapshot::ShellFixture
{
    static constexpr int kBins = 689;
    static constexpr std::int64_t kFrames = 88192, kBin = 128;

    explicit SliceFixture(int count = 16)
    {
        for (int i = 0; i < kBins; ++i)
        {
            const int beat = i % 86;
            high[static_cast<std::size_t>(i)] = 0.9f * std::exp(-0.06f * static_cast<float>(beat));
            low[static_cast<std::size_t>(i)] = -high[static_cast<std::size_t>(i)];
        }
        level = {.min = low.data(), .max = high.data(), .bins = kBins, .framesPerBin = kBin};
        overview = {.levels = {&level, 1}, .frames = kFrames};
        samples.tracks[0] = {&overview, kFrames, 44100, "Break 120"};
        for (std::size_t t = 1; t < pads.size(); ++t)
            pads[t].empty = true;
        pads[0].sample = "Break 120";
        pads[2] = {.sample = "Snare_01"};
        pads[4] = {.type = 2};
        slices.pads = pads;
        slice(count);
        views["samples"] = &samples;
        views["slices"] = &slices;
        onCommand = [this](const gui::UiCommand& c) {
            sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " + std::to_string(c.c));
            return true;
        };
    }
    void slice(int count)
    {
        starts.resize(static_cast<std::size_t>(count));
        for (int k = 0; k < count; ++k)
            starts[static_cast<std::size_t>(k)] = kFrames * k / count;
        slices.starts = starts;
        slices.gridCount = count;
        slices.canAdd = count < base::kSlices;
        slices.lastArea = (count - 1) / base::kPads;
    }
    gui::SlicePlace& place() { return shell->state().slicePlaces[0]; }
    void open(int page, int selected = 0)
    {
        place().page = page;
        place().slice = selected;
        slices.area = selected / base::kPads;
        REQUIRE(shell->open("track.playback.setSlice"));
        settle();
    }
    std::string sliceNo()
    {
        settle();
        const auto& c = shell->strip().model().columns[0];
        REQUIRE(c.spec != nullptr);
        REQUIRE(c.spec->label == "SLICE No.");
        return std::string(c.subReadout);
    }

    std::array<float, kBins> low {}, high {};
    gui::WaveOverview::Level level;
    gui::WaveOverview overview;
    gui::screens::SampleViews samples;
    std::array<gui::screens::SlicePad, base::kTracks> pads {};
    std::vector<std::int64_t> starts;
    gui::screens::SliceView slices;
    std::vector<std::string> sent;
};

void compare(SliceFixture& fx, std::string_view golden)
{
    const auto d = fx.against(golden);
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}
} // namespace

TEST_CASE("snapshot.track_playback_setSlice: a track without a sample says so", "[snapshot][slice]")
{
    snapshot::ShellFixture fx;
    snapshot::v1PlaybackDefaults(fx);
    snapshot::checkScreen(fx, "track.playback.setSlice", "track_playback_setSlice");
}

TEST_CASE("snapshot.track_playback_setSlice: SOUND, CUTS and COPY / SAVE", "[snapshot][slice]")
{
    SliceFixture fx;
    fx.slices.sounds = 0b1100110000;
    fx.slices.reversed = 0b1000010000;
    fx.slices.pitchCents[5] = 300;
    fx.slices.levelTenths[8] = -60;
    fx.slices.pitchCents[9] = -500;
    SECTION("SOUND")
    {
        fx.open(0, 4);
        compare(fx, "track_playback_setSlice_sound");
    }
    SECTION("CUTS")
    {
        fx.open(1, 4);
        compare(fx, "track_playback_setSlice_cuts");
    }
    SECTION("COPY / SAVE")
    {
        fx.open(2, 4);
        compare(fx, "track_playback_setSlice_copy");
        hal::ControlEvent touch;
        touch.kind = Kind::Touch;
        touch.control = hal::Control::Screen;
        touch.x = static_cast<std::int16_t>(1028 * 5 / 8);
        touch.y = static_cast<std::int16_t>(576 * 5 / 8);
        fx.sent.clear();
        touch.value = 1;
        fx.shell->dispatch(touch, fx.now += 10);
        touch.value = 0;
        fx.shell->dispatch(touch, fx.now += 10);
        CHECK(fx.sent == std::vector<std::string> {"slice.process 0 4 0"}); // OPEN IN CHOP
    }
}

TEST_CASE("SLICE: every legend is whole and large enough on every page, with the longest texts, in every theme", "[snapshot][slice]")
{
    const int theme = GENERATE(0, 1, 2, 3);
    SliceFixture fx(base::kSlices);
    fx.values.set("ui.theme", 0, static_cast<float>(theme));
    fx.shell->state().skin = gui::theme::skinFromPreference(static_cast<float>(theme));
    for (std::size_t k = 0; k < fx.starts.size(); ++k)
        (k % 2 == 0 ? fx.slices.pitchCents[k] = -base::kSlicePitchCents // REV -24
                    : fx.slices.levelTenths[k] = base::kSliceLevelMin); // -60 dB
    fx.slices.sounds = ~std::uint64_t {0};
    fx.slices.reversed = 0x5555555555555555u;
    for (int page = 0; page < 3; ++page)
        for (const int selected : {62, 63})
        {
            CAPTURE(theme, page, selected);
            fx.open(page, selected);
            const auto commands = fx.dl.commands();
            int legends = 0;
            for (std::size_t i = 0; i < commands.size(); ++i)
            {
                const auto& c = commands[i];
                if (c.op != gui::DrawCmd::Op::Text || c.rect.y < 140 || c.rect.y > 640) // the body
                    continue;
                ++legends;
                const auto text = fx.dl.textOf(c);
                CAPTURE(std::string(text));
                CHECK(c.style != gui::TextStyleId::Caption); // too small to read on the panel
                CHECK(text.find("\xE2\x80\xA6") == std::string_view::npos); // cut short
                const float w = snapshot::measure(c.style, text);
                const float x = c.align == gui::Align::Centre ? c.rect.x - w / 2 : c.align == gui::Align::Right ? c.rect.x - w : c.rect.x;
                gui::RectF home {0, 0, 1280, 768}; // the key or panel it stands on
                for (std::size_t k = 0; k < i; ++k)
                    if (const auto& r = commands[k].rect; commands[k].op == gui::DrawCmd::Op::Fill && r.h >= 24 && r.w >= 24 &&
                                                          r.w * r.h <= home.w * home.h && gui::contains(r, c.rect.x, c.rect.y))
                        home = r;
                CHECK(x >= home.x);
                CHECK(x + w <= home.right());
            }
            CHECK(legends > 20);
        }
}

TEST_CASE("SLICE: a zoomed window keeps a frame in view only when it is off screen", "[snapshot][slice]")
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

TEST_CASE("SLICE in 2000 MODE marks the slices too short to sound", "[snapshot][slice][mode2000]")
{
    // The 2000's 30 ms rule (docs/2000-mode.md), as the engine plays a SLICE note: a slice with 30 ms or less to play
    // at the track's PITCH is silent. Slices of 1000 frames (22 ms), 1400 (31 ms: 1 ms to play at unity, none at TUNE
    // +120), 41700, and the last 100. The number on a silent slice's key is in the warning ink; SLICE No. reads TOO
    // SHORT under one.
    SliceFixture fx;
    fx.overview.frames = fx.samples.tracks[0].frames = 44200;
    fx.starts = {0, 1000, 2400, 44100};
    fx.slices.starts = fx.starts;
    fx.open(0, 3);
    const auto scope = fx.shell->state().trackScope();
    const auto& p = gui::theme::palette(fx.shell->state().skin);
    const auto marked = [&]
    {
        std::string out = "????";
        for (const auto& c : fx.settle().commands())
            if (const auto text = c.op == gui::DrawCmd::Op::Text ? fx.dl.textOf(c) : std::string_view {};
                c.style == gui::TextStyleId::ValueS && c.rect.y > 380 && c.rect.y < 444 && text.size() == 1 && text[0] <= '4')
                out[static_cast<std::size_t>(text[0] - '1')] = c.argb == p.warn ? 'S' : '-';
        return out;
    };
    // Slice 4 is selected first: its key is lit, and only the strip says it.
    CHECK(marked() == "----"); // 2000 MODE OFF
    CHECK(fx.sliceNo().empty());
    fx.values.set("project.mode2000", scope, 1);
    CHECK(marked() == "S---");
    CHECK(fx.sliceNo() == "TOO SHORT");
    fx.values.set("playback.pitch", scope, 12);
    CHECK(marked() == "SS--");
    hal::ControlEvent turn;
    turn.kind = Kind::Turn;
    turn.control = hal::Control::Knob1;
    turn.value = -1;
    fx.shell->dispatch(turn, fx.now); // SLICE No. 3
    CHECK(marked() == "SS-S");
    CHECK(fx.sliceNo().empty());
    fx.slices.pitchCents = {0, -1200, 1200, 0}; // each slice's own PITCH adds to the track's +12
    CHECK(marked() == "S--S");
    fx.values.set("playback.pitch", scope, 0);
    fx.slices.pitchCents = {0, 1200, 0, 0};
    CHECK(marked() == "SS-S");
    fx.slices.pitchCents = {1200, 0, 0, 0}; // slice 1's own is not slice 2's
    CHECK(marked() == "S--S");
    fx.values.set("playback.pitch", scope, -12);
    fx.slices.pitchCents = {0, 1200, 0, 0};
    CHECK(marked() == "S--S");
    fx.slices.pitchCents = {};
    fx.values.set("playback.loop", scope, 1); // looped, a slice never ends
    CHECK(marked() == "----");
    fx.values.set("playback.loop", scope, 0);
    fx.values.set("project.mode2000", scope, 0);
    CHECK(marked() == "----");
}
