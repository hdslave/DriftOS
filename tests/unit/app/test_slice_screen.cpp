// SLICE (track.playback.setSlice) driven as a user does: touches at the panel's own coordinates, pads, knobs and the
// selector go through the whole app, and each function is checked by what it did to the project or by the note it caused.
#include "unit/app/SliceRig.h"

#include "app/UiSync.h"
#include "domain/SliceEdits.h"
#include "gui/core/Touch.h"
#include "gui/screens/setslice/SlicePages.h"
#include "gui/widgets/WaveTouch.h"
#include "services/library/Decoder.h"

#include <filesystem>
#include <future>
#include <utility>

namespace
{
using Kind = hal::ControlEvent::Kind;
using hal::Control;
namespace fs = std::filesystem;

struct At
{
    float x, y;
};

// The top row and the pages' keys, where a finger finds them.
constexpr At kSound {116, 188}, kCuts {316, 188}, kCopy {516, 188}, kPageKey {720, 188}, kPads {908, 188}, kPlay {1068, 188},
    kUndo {1204, 188};
constexpr At sliceKey(int i) { return {53 + 78.25f * static_cast<float>(i), 412}; }
constexpr At less(int column) { return {67 + 209.6f * static_cast<float>(column), 590}; }
constexpr At more(int column) { return {165 + 209.6f * static_cast<float>(column), 590}; }
constexpr At kReverse {326, 500}, kReset {954, 540}, kToAll {1164, 540};
constexpr At kZoomOut {1098, 500}, kZoomIn {1214, 500};
constexpr At tool(int i) { return {136 + 252.0f * static_cast<float>(i), 588}; }
enum { kCutHere, kTapToCut, kJoin, kGrid, kAuto };
constexpr At kOneSlice {538, 276}, kAndUp {686, 276}, kSaveOne {1028, 380}, kSaveAll {1028, 472}, kChop {1028, 576};
constexpr At pad(int track0) { return {121 + 183.0f * static_cast<float>(track0 % 4), 356 + 77.0f * static_cast<float>(3 - track0 / 4)}; }
constexpr float kMiddle = 350; // of CUTS' waveform, clear of both grips

struct Screen : slice_test::Rig
{
    explicit Screen(const char* name) : Rig(name)
    {
        REQUIRE(shell().open("track.playback.setSlice"));
        run(400);
        played.clear();
    }

    gui::Shell& shell() { return gui->shell(); }
    // `ms` of the app: the engine's blocks and a UI frame every 10 ms. Notes that start are kept in `played`.
    void run(double ms)
    {
        for (const double end = now + ms; now < end;)
        {
            for (int i = 0; i < 5; ++i)
            {
                block();
                for (const auto& e : engine.engine().router().blockEvents())
                    if (e.track == 0 && e.kind == engine::notes::NoteKind::On)
                        played.push_back(voice().playingSlice());
                    else if (e.track == 0 && e.kind == engine::notes::NoteKind::Off)
                        ++released;
            }
            frame();
        }
    }
    const gui::DrawList& frame()
    {
        const auto feed = engine.feed();
        app::fillUiState(shell().state(), bus.project(), &feed);
        gui->surface().frame(now, &feed);
        draw.clear();
        shell().frame(draw, now);
        return draw;
    }
    engine::sources::SampleInstrument& voice() { return engine.engine().sources().sample(0); }

    static std::int64_t framesOf(float width) { return std::lround(width * slice_test::kLength / 1232); } // not zoomed

    void touch(int phase, At at)
    {
        gui->control({.kind = Kind::Touch, .control = Control::Screen, .value = static_cast<std::int16_t>(phase),
                      .x = static_cast<std::int16_t>(std::lround(at.x / gui::touch::kToCanvas)),
                      .y = static_cast<std::int16_t>(std::lround(at.y / gui::touch::kToCanvas))}, now);
    }
    // A finger: down, `rest` ms still, to `to` in steps of 4 units, up.
    void swipe(At from, At to, double rest = 0)
    {
        touch(gui::touch::kDown, from);
        run(10 + rest);
        const int steps = static_cast<int>(std::max(std::fabs(to.x - from.x), std::fabs(to.y - from.y)) / 4);
        for (int i = 1; i <= steps; ++i)
        {
            const float part = static_cast<float>(i) / static_cast<float>(steps);
            touch(gui::touch::kDrag, {from.x + (to.x - from.x) * part, from.y + (to.y - from.y) * part});
            run(10);
        }
        touch(gui::touch::kUp, to);
        run(10);
    }
    void tap(At at, double hold = 40)
    {
        touch(gui::touch::kDown, at);
        run(hold);
        touch(gui::touch::kUp, at);
        run(10);
    }
    bool says(std::string_view text) // the whole of a line
    {
        return std::ranges::any_of(frame().commands(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && draw.textOf(c) == text;
        });
    }
    // A tap, and long enough after it for the next to be another one on purpose.
    void push(At at)
    {
        tap(at);
        run(300);
    }
    void turn(Control c, int detents)
    {
        gui->control({.kind = Kind::Turn, .control = c, .value = static_cast<std::int16_t>(detents)}, now);
        run(20);
    }
    void hold(Control c, bool down)
    {
        gui->control({.kind = down ? Kind::Press : Kind::Release, .control = c, .value = 100}, now);
        run(20);
    }
    void press(Control c)
    {
        hold(c, true);
        hold(c, false);
    }

    const model::SliceSettings& settings() { return track().slices; }
    domain::slice::SlicePoints points() { return domain::slice::slicePoints(settings(), slice_test::kLength); }
    std::vector<std::int64_t> starts() { return {slices().starts.begin(), slices().starts.end()}; }
    float xOf(std::int64_t frame) const { return 24 + static_cast<float>(frame) * 1232 / slice_test::kLength; } // not zoomed
    gui::SlicePlace& place(int t = 0) { return shell().state().slicePlaces[static_cast<std::size_t>(t)]; }
    model::SliceSound sound(int k) { return domain::slice::sliceSound(settings(), k); }
    bool shows(std::string_view text)
    {
        return std::ranges::any_of(frame().commands(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && draw.textOf(c).find(text) != std::string_view::npos;
        });
    }
    std::vector<int> take() { return std::exchange(played, {}); }
    std::string column(int c)
    {
        frame();
        return std::string(shell().strip().model().columns[static_cast<std::size_t>(c)].valueText);
    }

    std::vector<int> played; // the slices of the notes that started, −1 = the whole region
    int released = 0;
    gui::DrawList draw;
};

using Slices = std::vector<int>;
constexpr Control kKnobs[] {Control::Knob1, Control::Knob2, Control::Knob3, Control::Knob4, Control::Knob5, Control::Knob6};
} // namespace

TEST_CASE("SLICE sound page: a slice key or the waveform picks a slice and plays it, and edits nothing", "[slice-screen]")
{
    Screen s("slice-screen-pick");
    const auto before = s.track();
    s.touch(gui::touch::kDown, sliceKey(4));
    s.run(60);
    CHECK(s.place().slice == 4);
    CHECK(s.take() == Slices {4});
    CHECK(s.released == 0); // held, as a pad
    s.touch(gui::touch::kUp, sliceKey(4));
    s.run(20);
    CHECK(s.released == 1);
    s.tap({s.xOf(s.starts()[9]) + 20, 300});
    CHECK(s.place().slice == 9);
    CHECK(s.take() == Slices {9});

    SECTION("quick taps each play")
    {
        for (const int k : {0, 0, 1, 0})
        {
            s.tap(sliceKey(k), 20);
            s.run(20);
        }
        CHECK(s.take() == Slices {0, 0, 1, 0});
        for (int i = 0; i < 4; ++i)
        {
            s.tap({s.xOf(s.starts()[3]) + 30, 300}, 20);
            s.run(20);
        }
        CHECK(s.take() == Slices {3, 3, 3, 3});
    }
    SECTION("with LISTEN off they are silent; PLAY, a pad and the push still sound")
    {
        s.push(kPageKey);
        CHECK_FALSE(s.place().listen);
        s.push(sliceKey(2));
        s.push({s.xOf(s.starts()[6]) + 20, 300});
        CHECK(s.place().slice == 6);
        CHECK(s.take().empty());
        s.push(kPlay);
        CHECK(s.take() == Slices {6});
        s.press(Control::SelectorPush);
        CHECK(s.take() == Slices {6});
        s.press(Control::Pad3);
        CHECK(s.take() == Slices {2});
    }
    CHECK(s.track() == before);
}

TEST_CASE("SLICE sound page: each card changes its own value of the picked slice, and the slice is heard", "[slice-screen]")
{
    Screen s("slice-screen-cards");
    s.push(sliceKey(4));
    s.take();

    SECTION("SLICE")
    {
        s.push(more(0));
        CHECK(s.place().slice == 5);
        CHECK(s.take() == Slices {5});
        s.push(less(0));
        s.push(less(0));
        CHECK(s.place().slice == 3);
        s.push(sliceKey(0));
        s.push(less(0));
        CHECK(s.place().slice == 0);
        CHECK(s.toast("This is the first") == "This is the first slice");
        s.push(sliceKey(15));
        s.push(more(0));
        CHECK(s.place().slice == 15);
        CHECK(s.toast("This is the last") == "This is the last slice");
    }
    SECTION("REVERSE")
    {
        s.push(kReverse);
        CHECK(s.sound(4).reverse);
        CHECK(s.take() == Slices {4});
        CHECK(s.shows("plays backwards"));
        s.push(kReverse);
        CHECK_FALSE(s.sound(4).reverse);
        CHECK(s.shows("plays forwards"));
        s.track().playback.reverse = true; // the slice's turns the track's around
        CHECK(s.shows("plays backwards"));
    }
    SECTION("PITCH")
    {
        s.push(more(2));
        s.push(more(2));
        CHECK(s.sound(4).pitchCents == 200);
        CHECK(s.take() == Slices {4, 4});
        s.push(less(2));
        CHECK(s.sound(4).pitchCents == 100);
        CHECK(s.sound(3) == model::SliceSound {});
        s.tap(more(2), 6000); // held: up to the end, and quietly there
        CHECK(s.sound(4).pitchCents == base::kSlicePitchCents);
        CHECK(s.toast("PITCH goes").empty());
        s.push(more(2));
        CHECK(s.toast("PITCH goes") == "PITCH goes no higher");
    }
    SECTION("LEVEL")
    {
        s.push(less(3));
        s.push(less(3));
        CHECK(s.sound(4).levelTenths == -20);
        s.push(more(3));
        CHECK(s.sound(4).levelTenths == -10);
        CHECK(s.take() == Slices {4, 4, 4});
    }
    SECTION("RESET SLICE")
    {
        s.push(kReset);
        CHECK(s.toast("This slice plays") == "This slice plays like the track already");
        s.push(kReverse);
        s.push(more(2));
        s.push(less(3));
        s.push(kReset);
        CHECK(s.sound(4) == model::SliceSound {});
    }
    SECTION("USE FOR ALL asks when other slices have a sound of their own")
    {
        s.push(kToAll);
        CHECK(s.toast("Every slice") == "Every slice sounds like this one already");
        s.push(kReverse);
        s.push(kToAll);
        CHECK(s.slices().reversed == 0xffff);
        s.push(kUndo);
        CHECK(s.slices().reversed == 1u << 4);
        s.push(sliceKey(7));
        s.push(more(2));
        s.push(kToAll);
        REQUIRE(s.shell().popupOpen());
        CHECK(s.shows("1 other slice has a sound of its own"));
        s.shell().textKey(gui::TextKey::Return); // CANCEL comes first
        s.run(300);
        CHECK(s.slices().sounds == 0b10010000);
        s.push(kToAll);
        s.shell().textKey(gui::TextKey::Right);
        s.shell().textKey(gui::TextKey::Return);
        CHECK(s.slices().reversed == 0);
        CHECK(s.slices().sounds == 0xffff);
        CHECK(s.sound(0).pitchCents == 100);
    }
    SECTION("the knobs turn the same values, finer with SHIFT")
    {
        s.turn(kKnobs[0], 2);
        CHECK(s.place().slice == 6);
        s.turn(kKnobs[1], 1);
        CHECK(s.sound(6).reverse);
        s.turn(kKnobs[1], -1);
        CHECK_FALSE(s.sound(6).reverse);
        s.turn(kKnobs[2], -3);
        CHECK(s.sound(6).pitchCents == -300);
        CHECK(s.column(2) == "-3");
        s.turn(kKnobs[3], 2);
        CHECK(s.sound(6).levelTenths == 20);
        CHECK(s.column(3) == "+2.0 dB");
        s.hold(Control::Shift, true);
        s.turn(kKnobs[2], 25);
        s.turn(kKnobs[3], -1);
        s.hold(Control::Shift, false);
        CHECK(s.sound(6).pitchCents == -275);
        CHECK(s.column(2) == "-2.75");
        CHECK(s.sound(6).levelTenths == 19);
        s.run(400);
        const auto heard = s.take();
        REQUIRE_FALSE(heard.empty());
        CHECK(heard.back() == 6);
    }
    SECTION("nothing is added to a pattern that plays")
    {
        s.press(Control::Play);
        s.run(60);
        s.take();
        s.push(more(2));
        s.push(more(0));
        CHECK(s.sound(4).pitchCents == 100);
        CHECK(s.take().empty());
        s.press(Control::Play);
    }
}

TEST_CASE("SLICE sound page: a value TIME STRETCH has no use for says so", "[slice-screen]")
{
    Screen s("slice-screen-stretch");
    s.set(params::ParamId::PlaybackStretch, static_cast<int>(model::StretchMode::Resample));
    s.run(20);
    CHECK(s.shows("RESAMPLE"));
    s.push(more(2));
    CHECK(s.toast("PITCH does") == "PITCH does nothing while TIME STRETCH is RESAMPLE");
    s.push(kReverse);
    CHECK(s.sound(0) == model::SliceSound {.reverse = true});
    s.set(params::ParamId::PlaybackStretch, static_cast<int>(model::StretchMode::Wave));
    s.run(20);
    s.push(kReverse);
    CHECK(s.toast("REVERSE does") == "REVERSE does nothing while TIME STRETCH is WAVE");
    s.push(more(2));
    CHECK(s.sound(0) == model::SliceSound {.reverse = true, .pitchCents = 100});
}

TEST_CASE("SLICE cuts page: no tap moves a cut, however slow or drifting", "[slice-screen][drift]")
{
    Screen s("slice-screen-drift");
    s.push(kCuts);
    s.push({s.xOf(s.starts()[4]) + 30, kMiddle});
    s.take();
    const auto before = s.settings();
    const float line = s.xOf(s.starts()[8]);
    for (const float beside : {-20.0f, -10.0f, 0.0f, 10.0f, 20.0f})
        for (const double rest : {0.0, 200.0})
            for (const float drift : {0.0f, 16.0f, 24.0f, 40.0f})
                for (const float y : {250.0f, kMiddle, 450.0f}) // the heights the grips have, over a line that is no grip
                {
                    CAPTURE(beside, rest, drift, y);
                    s.swipe({line + beside, y}, {line + beside + drift, y}, rest);
                    s.run(20);
                    CHECK(s.settings() == before);
                    CHECK(s.take().size() <= 1);
                    s.push({s.xOf(s.starts()[4]) + 30, kMiddle}); // the grips are back at slice 5
                    s.take();
                }
    // Taps on the grips themselves.
    for (const float drift : {0.0f, 8.0f, 16.0f, 24.0f, 40.0f})
        for (const double rest : {0.0, 60.0, 250.0, 600.0})
            for (const bool end : {false, true})
            {
                CAPTURE(drift, rest, end);
                const At at {s.xOf(s.starts()[end ? 5 : 4]), end ? 430.0f : 266.0f};
                s.swipe(at, {at.x + drift, at.y}, rest);
                s.run(300);
                CHECK(s.settings() == before);
                CHECK(s.place().slice == 4);
            }
}

TEST_CASE("SLICE cuts page: a tap picks and plays the slice and puts the green line there; quick taps each play", "[slice-screen]")
{
    Screen s("slice-screen-tap");
    s.push(kCuts);
    const auto at = s.starts()[6] + 700;
    s.push({s.xOf(at), kMiddle});
    CHECK(s.place().slice == 6);
    CHECK(std::llabs(s.place().line - at) < 60);
    CHECK(s.take() == Slices {6});
    for (int i = 0; i < 4; ++i)
    {
        s.tap({s.xOf(s.starts()[2 + i % 2]) + 30, kMiddle}, 20);
        s.run(20);
    }
    CHECK(s.take() == Slices {2, 3, 2, 3});
    s.place().listen = false;
    s.push({s.xOf(at), kMiddle});
    CHECK(s.place().slice == 6);
    CHECK(s.take().empty());
}

TEST_CASE("SLICE cuts page: the grips move the picked slice's start and end, one undo step a drag", "[slice-screen]")
{
    Screen s("slice-screen-grips");
    s.push(kCuts);
    s.push(kPageKey); // ZERO SNAP off
    REQUIRE(s.gui->router().values().get("wave.zeroSnap", 0) < 0.5f);
    s.push({s.xOf(s.starts()[4]) + 30, kMiddle});
    s.take();
    const auto before = s.starts();
    const At start {s.xOf(before[4]) - 20, 270}, end {s.xOf(before[5]) + 20, 430}; // off centre: the cut moves by the finger's way

    s.swipe(start, {start.x + 60, start.y});
    s.run(20);
    auto now = s.starts();
    CHECK(std::llabs(now[4] - before[4] - Screen::framesOf(60)) < 60);
    now[4] = before[4];
    CHECK(now == before);
    CHECK(s.take() == Slices {4});
    s.push(kUndo);
    CHECK(s.starts() == before);

    s.swipe(end, {end.x - 48, end.y}, 200); // rested on first; the cut is where the finger is
    CHECK(std::llabs(s.starts()[5] - before[5] + Screen::framesOf(48)) < 60);
    s.push(kUndo);
    CHECK(s.starts() == before);

    s.swipe(end, {end.x + 600, end.y}); // the next cut stops it
    CHECK(s.starts()[5] == before[6] - 1);
    CHECK(s.starts()[6] == before[6]);
    s.push(kUndo);

    s.hold(Control::Shift, true); // fine
    s.swipe(end, {end.x - 80, end.y});
    s.hold(Control::Shift, false);
    CHECK(s.starts()[5] < before[5]);
    CHECK(before[5] - s.starts()[5] < Screen::framesOf(20));
    s.push(kUndo);
    CHECK(s.starts() == before);

    SECTION("ZERO SNAP puts it on a crossing")
    {
        s.push(kPageKey);
        s.swipe(end, {end.x - 60, end.y});
        const auto at = s.starts()[5];
        CHECK(at != before[5]);
        const auto value = [](std::int64_t i) { return std::sin(0.03f * static_cast<float>(i)); };
        CHECK(value(at) * value(at - 1) <= 0);
    }
    SECTION("the last slice's END stays with the sample and says so")
    {
        s.push({s.xOf(before[15]) + 30, kMiddle});
        s.swipe({1200, 430}, {1100, 430});
        CHECK(s.starts() == before);
        CHECK(s.toast("The last slice") == "The last slice ends with the sample");
    }
    SECTION("an UNDO under the finger leaves the cuts alone")
    {
        s.swipe(end, {end.x - 60, end.y});
        s.touch(gui::touch::kDown, {end.x - 60, end.y});
        s.run(20);
        s.touch(gui::touch::kDrag, {end.x - 100, end.y});
        s.run(20);
        REQUIRE(s.bus.undo());
        s.touch(gui::touch::kUp, {end.x - 100, end.y});
        s.run(20);
        CHECK(s.starts() == before);
    }
    SECTION("a popup lets go of the grip")
    {
        s.touch(gui::touch::kDown, end);
        s.run(20);
        s.touch(gui::touch::kDrag, {end.x - 40, end.y});
        s.run(20);
        REQUIRE(s.shell().open("slice.grid"));
        s.touch(gui::touch::kUp, {end.x - 40, end.y});
        s.run(20);
        CHECK(s.starts() == before);
    }
}

TEST_CASE("SLICE cuts page: CUT HERE and TAP TO CUT", "[slice-screen]")
{
    Screen s("slice-screen-cut");
    s.push(kCuts);
    const auto before = s.starts();
    s.push(tool(kCutHere)); // the green line stands on the slice's own start
    CHECK(s.starts() == before);
    CHECK(s.toast("There is a cut") == "There is a cut here already. Tap where the new one should go");
    const auto at = before[4] + 1400;
    s.push({s.xOf(at), kMiddle});
    s.take();
    s.push(tool(kCutHere));
    REQUIRE(s.starts().size() == 17);
    CHECK(std::llabs(s.starts()[5] - at) < 120); // a panel pixel is 57 frames, a crossing at most 52 away
    CHECK(s.place().slice == 5);
    CHECK(s.take() == Slices {5});
    s.push(kUndo);
    CHECK(s.starts() == before);

    s.push(tool(kTapToCut));
    s.push({s.xOf(before[7]) + 40, kMiddle});
    CHECK(s.starts().size() == 17);
    CHECK(s.place().slice == 8);
    s.push({s.xOf(before[7]) + 3, kMiddle}); // within 10 ms of one
    CHECK(s.starts().size() == 17);

    SECTION("the glass bouncing makes no sliver")
    {
        const float x = s.xOf(before[10]) + 40;
        s.tap({x, kMiddle}, 30);
        s.run(50);
        s.tap({x + 16, kMiddle}, 20);
        CHECK(s.starts().size() == 18);
        s.run(300);
        s.tap({x + 16, kMiddle}, 20);
        CHECK(s.starts().size() == 19);
    }
    SECTION("a grip is no obstacle, and a slide cuts nothing")
    {
        s.push({s.xOf(before[7]) + 20, 260});
        CHECK(s.starts().size() == 18);
        s.swipe({400, kMiddle}, {500, kMiddle});
        CHECK(s.starts().size() == 18);
    }
    SECTION("a drifting tap cuts where the finger came down")
    {
        const auto cuts = s.starts();
        s.swipe({s.xOf(before[12]) + 30, kMiddle}, {s.xOf(before[12]) + 62, kMiddle}, 200);
        REQUIRE(s.starts().size() == cuts.size() + 1);
        CHECK(std::llabs(s.starts()[14] - before[12] - Screen::framesOf(30)) < 120);
    }
    SECTION("full at 64")
    {
        REQUIRE(s.cmd("slice.setCount", 0, 64));
        s.push({s.xOf(20000), kMiddle});
        CHECK(s.starts().size() == 64);
        CHECK(s.toast("A track has") == "A track has 64 slices at most. JOIN two first");
        s.push(tool(kTapToCut)); // it still turns off
        s.push(tool(kTapToCut));
        s.push(tool(kCutHere));
        CHECK(s.starts().size() == 64);
        CHECK(s.shows("OFF: a tap selects"));
    }
}

TEST_CASE("SLICE cuts page: JOIN gives the slice to the one before it, once a tap", "[slice-screen]")
{
    Screen s("slice-screen-join");
    s.push(kCuts);
    s.push(tool(kJoin));
    CHECK(s.toast("Slice 1 has") == "Slice 1 has nothing before it");
    const auto before = s.starts();
    s.push({s.xOf(before[4]) + 30, kMiddle});
    s.take();
    CHECK(s.shows("5 into slice 4"));
    s.tap(tool(kJoin), 40);
    s.tap(tool(kJoin), 10); // the bounce
    CHECK(s.starts().size() == 15);
    CHECK(s.place().slice == 3);
    s.run(300);
    CHECK(s.take() == Slices {3});
    CHECK(s.starts()[4] == before[5]);
    s.push(kUndo);
    CHECK(s.starts() == before);
    s.touch(gui::touch::kDown, tool(kJoin)); // slid off it: nothing
    s.run(20);
    s.touch(gui::touch::kDrag, {tool(kJoin).x, 480});
    s.run(20);
    s.touch(gui::touch::kUp, {tool(kJoin).x, 480});
    s.run(300);
    CHECK(s.starts() == before);
    s.swipe({tool(kJoin).x, 550}, {tool(kJoin).x, 520}); // off its edge, but no further than a tap drifts
    CHECK(s.starts().size() == 15);
}

TEST_CASE("SLICE cuts page: GRID SLICE makes a grid with one tap and asks before anything is lost", "[slice-screen]")
{
    Screen s("slice-screen-grid");
    s.push(kCuts);
    const auto choose = [&](int cell) {
        s.push(tool(kGrid));
        REQUIRE(s.shell().popupOpen());
        s.push({48 + 24 + 104 + 232.0f * static_cast<float>(cell % 5), 48 + 80 + 76 + 176.0f * static_cast<float>(cell / 5)});
    };
    constexpr int kCounts[] {1, 2, 4, 8, 16, 32, 64};
    for (int i = 0; i < 7; ++i)
    {
        CAPTURE(kCounts[i]);
        choose(i);
        CHECK_FALSE(s.shell().popupOpen());
        CHECK(s.starts().size() == static_cast<std::size_t>(kCounts[i]));
    }
    CHECK(s.settings().gridCount == 64);
    choose(4);
    REQUIRE(s.cmd("slice.setReverse", 0, 3, 1));
    REQUIRE(s.cmd("slice.move", 0, 5, 14000));
    const auto before = s.settings();
    choose(4); // the same count makes the moved cut equal again
    REQUIRE(s.shell().popupOpen());
    CHECK(s.shows("Replace 1 moved cut and 1 slice sound?"));
    s.shell().textKey(gui::TextKey::Return);
    s.run(300);
    CHECK(s.settings() == before);
    choose(3);
    s.shell().textKey(gui::TextKey::Right);
    s.shell().textKey(gui::TextKey::Return);
    s.run(300);
    CHECK(s.starts().size() == 8);
    CHECK(s.slices().sounds == 0);
    const auto grid = s.starts();
    choose(7); // SNAP CUTS TO ZERO
    CHECK(s.starts().size() == 8);
    CHECK(s.starts() != grid);
    CHECK(s.toast("Every cut") == "Every cut is on a zero crossing");
    CHECK(s.bus.undoLabel() == "SNAP CUTS TO ZERO");
    s.push(kUndo);
    CHECK(s.starts() == grid);

    // One slice that starts late is no WHOLE SAMPLE yet.
    REQUIRE(s.cmd("slice.setCount", 0, 2));
    REQUIRE(s.cmd("slice.move", 0, 0, 5000));
    REQUIRE(s.cmd("slice.delete", 0, 1));
    s.run(20);
    REQUIRE(s.starts() == std::vector<std::int64_t> {5000});
    choose(0);
    CHECK(s.starts() == std::vector<std::int64_t> {0});
}

TEST_CASE("SLICE cuts page: AUTO SLICE shows its cuts before it makes them", "[slice-screen][auto-slice]")
{
    Screen s("slice-screen-auto");
    // Eight hits, each quieter than the one before: what SENSITIVITY is for.
    std::vector<float> hits(slice_test::kLength);
    for (int i = 0; i < slice_test::kLength; ++i)
        hits[static_cast<std::size_t>(i)] = std::sin(0.2f * static_cast<float>(i)) * std::exp(-0.002f * static_cast<float>(i % 5512)) *
                                            std::pow(0.6f, static_cast<float>(i / 5512));
    platform::shared::WavWriter wav;
    const auto file = s.samples.samplesDirectory() / "hits.wav";
    REQUIRE(wav.open(file.string(), 44100, 1, platform::shared::WavSampleFormat::Float32));
    REQUIRE(wav.write(std::span<const float>(hits)));
    REQUIRE(wav.close());
    auto project = std::make_unique<model::Project>(s.bus.project());
    project->samples.push_back({"hits", "$Lib/Samples/hits.wav", "Hits", {}});
    project->scenes[0].tracks[0].playback.sample = "hits";
    s.bus.replaceProject(std::move(project));
    const auto settle = [&] {
        for (int i = 0; i < 20; ++i)
        {
            s.samples.workers().drain();
            s.run(20);
        }
    };
    settle();
    s.push(kCuts);
    const auto before = s.settings();
    const auto shown = [&] { return *static_cast<const gui::screens::AutoSliceView*>(s.gui->router().view("slice.auto")); };
    const At low {tool(kAuto).x, 616}; // the part of the key that lies where APPLY comes up
    s.tap(low);
    REQUIRE(s.shell().popupOpen());
    s.run(80);
    for (int i = 0; i < 3 && shown().cuts.empty(); ++i)
    {
        s.samples.workers().drain();
        s.run(10);
    }
    REQUIRE_FALSE(shown().cuts.empty());
    s.tap(low, 20); // the glass bouncing
    CHECK(s.shell().popupOpen());
    settle();
    const auto first = shown();
    CHECK_FALSE(first.busy);
    REQUIRE(first.cuts.size() > 1);
    CHECK(s.shows(std::to_string(first.cuts.size()) + " slices"));
    CHECK(s.settings() == before);
    const At down {48 + 24 + 140, 48 + 392 + 56}, up {48 + 880 + 140, 48 + 392 + 56}, cancel {48 + 24 + 278, 48 + 544 + 52},
        apply {48 + 604 + 278, 48 + 544 + 52};

    SECTION("SENSITIVITY changes them at once, and APPLY makes the ones shown")
    {
        s.tap(up, 4000); // held
        settle();
        CHECK(shown().sensitivity == 100);
        s.push(up);
        CHECK(s.says("SENSITIVITY goes no higher"));
        const auto most = shown().cuts.size();
        s.tap(down, 6000);
        settle();
        CHECK(shown().sensitivity == 1);
        s.push(down);
        CHECK(s.says("SENSITIVITY goes no lower"));
        CHECK(shown().cuts.size() < most);
        s.turn(Control::Selector, 60);
        settle();
        CHECK(shown().sensitivity == 61);
        const std::vector<std::int64_t> cuts(shown().cuts.begin(), shown().cuts.end());
        s.push(apply);
        CHECK_FALSE(s.shell().popupOpen());
        CHECK(s.starts() == cuts);
        CHECK(s.says(std::to_string(cuts.size()) + " slices. UNDO brings the old cuts back"));
        s.push(kUndo);
        CHECK(s.settings() == before);
    }
    SECTION("a finger that slides off APPLY takes it back; one that drifts as a tap does not")
    {
        s.swipe({apply.x, apply.y}, {apply.x, apply.y + 100});
        CHECK(s.shell().popupOpen());
        CHECK(s.settings() == before);
        s.swipe({apply.x, apply.y + 44}, {apply.x, apply.y + 72});
        CHECK_FALSE(s.shell().popupOpen());
        CHECK_FALSE(s.settings() == before);
    }
    SECTION("CANCEL and BACK leave the cuts")
    {
        if (GENERATE(true, false))
            s.push(cancel);
        else
            s.press(Control::Back);
        CHECK_FALSE(s.shell().popupOpen());
        CHECK(s.settings() == before);
        CHECK(s.shell().current().id == "track.playback.setSlice");
    }
    SECTION("cuts that changed meanwhile are not replaced")
    {
        REQUIRE(s.cmd("slice.setCount", 0, 4));
        const auto changed = s.settings();
        s.push(apply);
        CHECK(s.settings() == changed);
        CHECK(s.toast("The slices") == "The slices have changed. Open AUTO SLICE again");
    }
}

TEST_CASE("SLICE cuts page: zoom by the keys, the selector and the overview; the view follows the slice", "[slice-screen]")
{
    Screen s("slice-screen-zoom");
    s.push(kCuts);
    const auto before = s.settings();
    s.push(kZoomOut);
    CHECK(s.toast("The whole") == "The whole sample is on the screen");
    s.push(kZoomIn);
    CHECK(s.place().zoom == Catch::Approx(2));
    s.turn(Control::Selector, 2);
    CHECK(s.place().zoom == Catch::Approx(4));
    s.hold(Control::Shift, true);
    s.turn(Control::Selector, 4);
    s.hold(Control::Shift, false);
    CHECK(s.place().zoom > 4);
    CHECK(s.place().zoom < 8.01);
    s.turn(kKnobs[0], 12);
    CHECK(s.place().slice == 12);
    CHECK(s.place().centre > 0.6); // it came to the slice
    const auto centre = s.place().centre;
    s.swipe({600, kMiddle}, {800, kMiddle}); // a slide across the wave pans it
    CHECK(s.place().centre < centre);
    CHECK(s.place().slice == 12);
    s.swipe({500, 500}, {200, 500}); // the overview
    CHECK(s.place().centre < 0.4);
    s.tap(kZoomIn, 6000); // held: to the end, and quietly there
    CHECK(s.toast("This is as").empty());
    s.push(kZoomIn);
    CHECK(s.toast("This is as") == "This is as near as it goes");
    s.tap(kZoomOut, 6000);
    CHECK(s.place().zoom == Catch::Approx(1));
    CHECK(s.settings() == before);
}

TEST_CASE("SLICE cuts page: the knobs", "[slice-screen]")
{
    Screen s("slice-screen-knobs");
    s.push(kCuts);
    s.push(kPageKey); // ZERO SNAP off
    s.push({s.xOf(s.starts()[4]) + 30, kMiddle});
    const auto before = s.starts();
    const auto step = slice_test::kLength / 128.0;
    s.turn(kKnobs[2], 1); // START
    CHECK(s.starts()[4] - before[4] == std::lround(step));
    s.hold(Control::Shift, true);
    s.turn(kKnobs[2], -2);
    s.hold(Control::Shift, false);
    CHECK(s.starts()[4] - before[4] == std::lround(step) - 2);
    s.turn(kKnobs[3], -1); // END
    CHECK(before[5] - s.starts()[5] == std::lround(step));
    s.run(3000); // the changed slices have been heard
    s.take();
    const auto line = s.starts()[4];
    s.turn(kKnobs[1], 3); // POSITION: the green line, silently
    CHECK(s.place().line == line + 3 * std::lround(step));
    s.run(400);
    CHECK(s.take().empty());
    s.turn(kKnobs[1], 20); // on into another slice
    CHECK(s.place().slice > 4);
    s.turn(kKnobs[5], 4); // PAD COLOR: AUTO, 0, 1 …
    CHECK(s.slices().colours[static_cast<std::size_t>(s.place().slice)] == 3);
    s.turn(kKnobs[5], -9);
    CHECK(s.slices().colourOverrides == 0);
    CHECK(s.column(5) == "AUTO");
    CHECK(s.column(4) == "1 \xE2\x80\x93 16");
    REQUIRE(s.cmd("slice.setCount", 0, 64));
    s.turn(kKnobs[4], 2); // PADS
    CHECK(s.column(4) == "33 \xE2\x80\x93 48");
    CHECK(s.place().slice == 32);
    s.turn(kKnobs[4], 9);
    CHECK(s.column(4) == "49 \xE2\x80\x93 64");
}

TEST_CASE("SLICE cuts page: START and END stop at the next cut, on a crossing, and at the sample's end", "[slice-screen]")
{
    Screen s("slice-screen-knob-ends");
    s.push(kCuts);
    s.push({s.xOf(s.starts()[4]) + 30, kMiddle});
    const auto before = s.starts();
    const auto* overview = static_cast<const gui::screens::SampleViews*>(s.gui->router().view("samples"))->tracks[0].overview;
    s.turn(kKnobs[2], 1);
    CHECK(s.starts()[4] > before[4]);
    CHECK(gui::onZero(overview, s.starts()[4]));
    s.turn(kKnobs[2], 100); // far past the next cut
    CHECK(s.starts()[4] < before[5]);
    CHECK(s.starts()[4] > before[5] - 120);
    CHECK(gui::onZero(overview, s.starts()[4]));
    s.turn(kKnobs[3], 100);
    CHECK(s.starts()[5] < before[6]);
    CHECK(gui::onZero(overview, s.starts()[5]));

    s.turn(kKnobs[0], 20);
    REQUIRE(s.place().slice == 15);
    s.frame();
    CHECK(s.shell().strip().model().columns[3].readOnly);
    const auto cuts = s.starts();
    s.turn(kKnobs[3], -2);
    CHECK(s.starts() == cuts);
}

TEST_CASE("SLICE cuts page: zoomed in, a grip at the plot's end brings more in only when it is carried on", "[slice-screen]")
{
    Screen s("slice-screen-edge");
    s.push(kCuts);
    s.push(kPageKey); // ZERO SNAP off
    s.push({s.xOf(s.starts()[4]) + 30, kMiddle});
    const auto before = s.starts();
    s.place().zoom = 8;
    const double shown = slice_test::kLength / 8.0;
    s.place().centre = (static_cast<double>(before[5]) - shown * 0.48) / slice_test::kLength; // END is at 98 % of the plot
    s.run(20);
    const auto centre = s.place().centre;
    const At end {1200, 430};
    s.touch(gui::touch::kDown, end);
    s.run(1000);
    s.touch(gui::touch::kUp, end);
    s.run(300);
    CHECK(s.starts() == before);
    CHECK(s.place().centre == centre);

    s.touch(gui::touch::kDown, end);
    s.run(200);
    for (int i = 1; i <= 10; ++i)
    {
        s.touch(gui::touch::kDrag, {end.x + 5 * static_cast<float>(i), end.y});
        s.run(10);
    }
    s.run(300);
    s.touch(gui::touch::kUp, {end.x + 50, end.y});
    s.run(20);
    CHECK(s.place().centre > centre);
    CHECK(s.starts()[5] > before[5] + static_cast<std::int64_t>(shown * 0.05)); // past where the view ended
}

TEST_CASE("SLICE copy page: one tap copies to an empty pad; a pad with a sample is asked about", "[slice-screen]")
{
    Screen s("slice-screen-copy");
    s.track(4).type = model::TrackType::Midi;
    s.track(5).playback.sample = "plain";
    s.track(9).type = model::TrackType::Deck;
    s.push(sliceKey(4));
    s.push(kReverse);
    s.push(kCopy);
    CHECK(s.shows("THIS TRACK"));
    CHECK(s.shows("DECK"));
    CHECK(s.shows("plain.wav"));
    s.push(pad(6));
    CHECK_FALSE(s.shell().popupOpen());
    CHECK(s.toast("A copy") == "A copy of slice 5 is on pad 7");
    CHECK(s.track(6).playback.sample == "tone");
    CHECK(s.track(6).playback.reverse);
    CHECK(s.track(6).playback.start == s.points().start(4));
    CHECK(s.place().slice == 4);

    s.push(pad(0));
    CHECK(s.toast("This pad plays the") == "This pad plays the slices already. Tap another one");
    s.push(pad(4));
    CHECK(s.toast("Slices go") == "Slices go to SAMPLE tracks. This pad plays another kind of track");
    CHECK(s.track(4).playback.sample.empty());

    s.push(pad(5));
    REQUIRE(s.shell().popupOpen());
    CHECK(s.shows("Replace plain.wav on pad 6?"));
    s.shell().textKey(gui::TextKey::Return);
    s.run(300);
    CHECK(s.track(5).playback.sample == "plain");
    s.push(pad(5));
    s.shell().textKey(gui::TextKey::Right);
    s.shell().textKey(gui::TextKey::Return);
    s.run(300);
    CHECK(s.track(5).playback.sample == "tone");
    s.push(kUndo);
    CHECK(s.track(5).playback.sample == "plain");

    s.push(kAndUp);
    s.push(pad(12)); // 5, 6, 7 and 8 on the last four pads
    CHECK(s.toast("Copies") == "Copies of 4 slices are on their pads");
    CHECK(s.track(15).playback.start == s.points().start(7));
    s.push(kOneSlice);
    s.push(pad(1));
    CHECK(s.track(1).playback.start == s.points().start(4));
    CHECK(s.track(2).playback.sample.empty());

    s.push(kChop); // no CHOP to take it here, as for a recording without a file
    CHECK(s.toast("CHOP opens") == "CHOP opens files. Save this recording first");
}

TEST_CASE("SLICE copy page: SAVE writes the slices as they sound", "[slice-screen][slice-save]")
{
    Screen s("slice-screen-save");
    s.push(sliceKey(4));
    s.push(kReverse);
    s.push(less(3)); // −1 dB
    s.push(sliceKey(6));
    for (int i = 0; i < 12; ++i)
        s.push(more(2)); // an octave up
    s.push(sliceKey(4));
    s.push(kCopy);
    const auto before = s.track();
    const auto dir = s.samples.samplesDirectory();
    const auto finish = [&] {
        s.samples.edits().drain();
        s.run(300);
        CHECK_FALSE(s.shell().popupOpen());
    };
    const auto read = [](const fs::path& p) {
        services::library::DecodeReport report;
        auto got = services::library::Decoder::decode(p, 44100, report);
        REQUIRE(got);
        return std::move(got.value().buffer);
    };
    const auto tone = [](std::int64_t i) { return 0.5f * std::sin(0.03f * static_cast<float>(i)); };
    s.push(kSaveOne);
    finish();
    CHECK(s.toast("Saved") == "Saved Tone slice 05.wav in Samples");
    const auto a = s.points().start(4), b = s.points().end(4);
    {
        const auto one = read(dir / "Tone slice 05.wav");
        REQUIRE(one->frames == b - a);
        const float gain = std::pow(10.0f, -0.05f);
        for (const std::int64_t i : {std::int64_t {0}, std::int64_t {100}, b - a - 1})
            CHECK(dsp::sampleAt(*one, 0, i) == Catch::Approx(tone(b - 1 - i) * gain).margin(1e-5));
    }
    s.push(kSaveOne); // never over a file that is there
    finish();
    CHECK(fs::exists(dir / "Tone slice 05 2.wav"));

    s.push(kSaveAll);
    finish();
    CHECK(s.toast("Saved Tone slices") == "Saved Tone slices in Samples");
    int files = 0;
    for (const auto& e : fs::directory_iterator(dir / "Tone slices"))
        files += e.path().extension() == ".wav" ? 1 : 0;
    CHECK(files == 16);
    const auto octave = read(dir / "Tone slices" / "Tone slice 07.wav");
    CHECK(std::llabs(octave->frames * 2 - (s.points().end(6) - s.points().start(6))) <= 1);
    CHECK(dsp::sampleAt(*octave, 0, 500) == Catch::Approx(tone(s.points().start(6) + 1000)).margin(1e-3));
    const auto plain = read(dir / "Tone slices" / "Tone slice 01.wav");
    CHECK(plain->frames == s.points().end(0));
    CHECK(dsp::sampleAt(*plain, 0, 700) == tone(700));
    CHECK(s.track() == before);

    // TIME STRETCH at the project's tempo, half the sample's.
    s.track().playback.stretch = GENERATE(model::StretchMode::Resample, model::StretchMode::MasterTempo, model::StretchMode::TwoBand);
    s.track().playback.sourceBpm = s.bus.project().settings.tempo * 2;
    s.push(kSaveOne);
    finish();
    const auto slow = read(dir / "Tone slice 05 3.wav");
    CHECK(std::llabs(slow->frames - 2 * (b - a)) <= 1);
    float peak = 0;
    for (std::int64_t i = slow->frames * 3 / 4; i < slow->frames; ++i)
        peak = std::max(peak, std::fabs(dsp::sampleAt(*slow, 0, i)));
    CHECK(peak > 0.3f); // to its end
}

TEST_CASE("SLICE top row: PADS, PLAY, UNDO and REDO, and a place for every track", "[slice-screen]")
{
    Screen s("slice-screen-top");
    s.push(kPads);
    CHECK(s.toast("The pads play") == "The pads play every slice already");
    REQUIRE(s.cmd("slice.setCount", 0, 64));
    s.run(20);
    for (const int bank : {16, 32, 48, 0, 16})
    {
        s.push(kPads);
        CHECK(s.slices().area * s.slices().areaStride == bank);
        CHECK(s.place().slice == bank);
    }
    s.push(kUndo); // PADS is no edit: UNDO takes the grid back
    CHECK(s.starts().size() == 16);
    REQUIRE(s.cmd("wave.redo"));
    s.run(20);
    CHECK(s.slices().area == 1);
    s.take();
    s.press(Control::Pad5);
    CHECK(s.take() == Slices {20});
    CHECK(s.place().slice == 20);
    s.push(sliceKey(15));
    CHECK(s.place().slice == 31);
    s.push(more(0)); // over the bank's end: the pads follow
    CHECK(s.place().slice == 32);
    CHECK(s.slices().area == 2);
    s.run(3000); // it has been heard
    s.take();
    s.released = 0;
    s.touch(gui::touch::kDown, kPlay);
    s.run(100);
    CHECK(s.take() == Slices {32});
    CHECK(s.released == 0);
    s.touch(gui::touch::kUp, kPlay);
    s.run(20);
    CHECK(s.released == 1);

    s.push(kReverse);
    s.push(kUndo);
    CHECK(s.slices().reversed == 0);
    s.hold(Control::Shift, true);
    CHECK(s.shows("REDO"));
    s.push(kUndo);
    s.hold(Control::Shift, false);
    CHECK(s.slices().reversed == std::uint64_t {1} << 32);

    s.push(kCuts);
    s.shell().selectTrack(2);
    s.run(20);
    CHECK(s.place(1).page == 0);
    s.shell().home();
    s.run(300);
    s.shell().selectTrack(1);
    REQUIRE(s.shell().open("track.playback.setSlice"));
    s.run(300);
    CHECK(s.shows("CUT HERE"));
    CHECK(s.place().slice == 32);
}

TEST_CASE("SLICE selector: a turn picks the next slice, a push holds it", "[slice-screen]")
{
    Screen s("slice-screen-selector");
    s.turn(Control::Selector, 3);
    CHECK(s.place().slice == 3);
    s.run(3000);
    CHECK(s.take() == Slices {3}); // once, and let go
    CHECK(s.released == 1);
    s.released = 0;
    s.hold(Control::SelectorPush, true);
    s.run(60);
    CHECK(s.take() == Slices {3});
    CHECK(s.released == 0);
    s.hold(Control::SelectorPush, false);
    CHECK(s.released == 1);
    s.push(kCopy);
    s.turn(Control::Selector, -9);
    CHECK(s.place().slice == 0);
}

TEST_CASE("SLICE keeps the pads in SLICE mode while it is open", "[slice-screen][pads]")
{
    Screen s("slice-screen-pads");
    const auto mode = [&] { return s.gui->surface().performer().padMode(); };
    CHECK(mode() == domain::PadMode::Slice);
    s.press(Control::Pad7);
    CHECK(s.take() == Slices {6});
    CHECK(s.place().slice == 6);
    s.push(kCuts);
    s.press(Control::Pad2);
    CHECK(s.place().slice == 1);
    s.push(kCopy);
    s.press(Control::Pad3);
    CHECK(s.place().slice == 2);
    CHECK(s.shows("SAVE SLICE 3"));
    s.shell().home();
    s.run(300);
    CHECK(mode() == domain::PadMode::Play); // what it was before

    s.track(1).type = model::TrackType::Midi;
    REQUIRE(s.shell().open("track.playback.setSlice"));
    s.run(300);
    CHECK(mode() == domain::PadMode::Slice);
    s.press(Control::PadModeScale); // the user's choice stays, also over a track without slices
    s.run(20);
    CHECK(mode() == domain::PadMode::Scale);
    s.shell().selectTrack(2);
    s.run(50);
    s.shell().selectTrack(1);
    s.run(50);
    CHECK(mode() == domain::PadMode::Scale);
}

TEST_CASE("SLICE says what a track without slices is, and what to do", "[slice-screen]")
{
    Screen s("slice-screen-none");
    const auto on = [&](int track) {
        s.shell().selectTrack(track);
        s.run(300);
    };
    auto project = std::make_unique<model::Project>(s.bus.project());
    auto& tracks = project->scenes[0].tracks;
    tracks[2].type = model::TrackType::Midi;
    tracks[3].type = model::TrackType::Plugin;
    tracks[4].type = model::TrackType::Thru;
    tracks[5].type = model::TrackType::As1;
    tracks[6].playback.sample = "lost";
    project->samples.push_back({"lost", "$Lib/Samples/lost.wav", "Lost", {}}); // no such file
    s.bus.replaceProject(std::move(project));
    s.run(300);

    on(2);
    CHECK(s.shows("Track 2 has no sample yet."));
    for (const At key : {kSound, kCuts, kCopy, kPageKey, kPads, kPlay})
    {
        s.run(4000); // the toast before is gone
        s.push(key);
        CHECK(s.toast("Load or record a") == "Load or record a sample first");
    }
    CHECK(s.place(1).page == 0);
    CHECK(s.column(0) == "\xE2\x80\x93");
    for (const auto knob : kKnobs)
        s.turn(knob, 3); // nothing to turn
    s.press(Control::SelectorPush);
    SECTION("LOAD A SAMPLE")
    {
        s.push({432, 484});
        CHECK(s.shell().current().id == "track.browse");
    }
    SECTION("RECORD A SAMPLE")
    {
        s.push({848, 484});
        CHECK(s.shell().current().id == "sampling.edit");
    }
    SECTION("tracks of another kind")
    {
        on(3);
        CHECK(s.shows("Slices belong to SAMPLE tracks."));
        CHECK(s.shows("Track 3 is an EXTERNAL MIDI track."));
        s.push(kPlay);
        CHECK(s.says("Slices belong to SAMPLE tracks")); // the toast
        CHECK_FALSE(s.shows("LOAD A SAMPLE"));
        on(4);
        CHECK(s.shows("Track 4 is a PLUGIN track."));
        on(5);
        CHECK(s.shows("Track 5 is a THRU track."));
        on(6);
        CHECK(s.shows("Track 6 is an EXTERNAL MIDI track."));
    }
    SECTION("a sample that is missing")
    {
        on(7);
        CHECK(s.shows("The sample of track 7 is missing."));
        CHECK(s.shows("LOAD A SAMPLE"));
    }
    CHECK(s.take().empty());
}

TEST_CASE("SLICE says when the sample is still being read, and shows its slices then", "[slice-screen]")
{
    Screen s("slice-screen-loading");
    const auto files = s.samples.samplesDirectory();
    fs::copy_file(files / "tone.wav", files / "plain.wav");
    std::promise<void> read; // the workers are busy until then
    const auto until = read.get_future().share();
    for (int i = 0; i < s.samples.workers().threads(); ++i)
        s.samples.workers().run([until] { until.wait(); });
    auto project = std::make_unique<model::Project>(s.bus.project());
    project->scenes[0].tracks[1].playback.sample = "plain";
    s.bus.replaceProject(std::move(project));
    s.shell().selectTrack(2);
    s.run(40);
    const bool loading = s.shows("The sample of track 2 is loading."), offered = s.shows("LOAD A SAMPLE");
    s.push(kPlay);
    const bool answered = s.says("The sample is still loading");
    read.set_value();
    s.samples.workers().drain();
    s.run(40);
    CHECK(loading);
    CHECK_FALSE(offered);
    CHECK(answered);
    CHECK(s.shows("USE FOR ALL"));
}

TEST_CASE("SLICE with one slice, and with sixty-four", "[slice-screen]")
{
    Screen s("slice-screen-count");
    REQUIRE(s.cmd("slice.setCount", 0, 1));
    s.run(20);
    CHECK(s.shows("1 / 1"));
    s.push(sliceKey(3)); // an empty place
    CHECK(s.toast("There is no slice") == "There is no slice here. CUTS makes more of them");
    CHECK(s.place().slice == 0);
    s.take();
    s.push({900, 300}); // the waveform is all slice 1
    CHECK(s.take() == Slices {0});
    s.push(kCuts);
    s.push({900, kMiddle});
    s.push(tool(kCutHere));
    CHECK(s.starts().size() == 2);

    REQUIRE(s.cmd("slice.setCount", 0, 64));
    s.push(kSound);
    s.push({s.xOf(s.slices().starts[63]) + 8, 300}); // the pads follow it to the last bank
    CHECK(s.place().slice == 63);
    CHECK(s.shows("64 / 64"));
    CHECK(s.shows("49 \xE2\x80\x93 64"));
    s.take();
    s.push(sliceKey(0));
    CHECK(s.take() == Slices {48});
}

TEST_CASE("SLICE draws nothing while nothing moves", "[slice-screen]")
{
    Screen s("slice-screen-idle");
    for (const At page : {kSound, kCuts, kCopy})
    {
        s.push(page);
        s.run(6000); // toasts, LISTEN and the transitions have ended
        CHECK_FALSE(s.shell().dirty(s.now));
        CHECK_FALSE(s.shell().dirty(s.now + 500));
    }
    s.push(sliceKey(3));
    s.push(kSound);
    s.push(kPlay);
    CHECK(s.shell().dirty(s.now)); // the playhead
}

TEST_CASE("SLICE lets go of what sounds: a popup, another track, leaving", "[slice-screen]")
{
    Screen s("slice-screen-release");
    s.set(params::ParamId::TrackTriggerMode, static_cast<int>(model::TriggerMode::Gate));
    s.run(20);
    s.released = 0;
    s.touch(gui::touch::kDown, sliceKey(4));
    s.run(40);
    REQUIRE(s.take() == Slices {4});
    switch (GENERATE(0, 1, 2))
    {
        case 0: REQUIRE(s.shell().open("slice.grid")); break;
        case 1: s.shell().selectTrack(2); break;
        default: s.shell().home(); break;
    }
    s.run(40);
    CHECK(s.released == 1);
    CHECK_FALSE(s.voice().voice().mainActive());
    s.touch(gui::touch::kUp, sliceKey(4));
    s.run(40);
    CHECK(s.take().empty());
}

TEST_CASE("SLICE: a popup that opens under the finger ends a held key and a held grip", "[slice-screen]")
{
    Screen s("slice-screen-popup");
    const bool grip = GENERATE(false, true);
    CAPTURE(grip);
    if (grip)
        s.push(kCuts);
    s.push({s.xOf(s.starts()[4]) + 30, kMiddle - (grip ? 0 : 50)});
    REQUIRE(s.place().slice == 4);
    const At at = grip ? At {s.xOf(s.starts()[4]), 266} : more(2);
    s.touch(gui::touch::kDown, at);
    s.run(20);
    if (grip)
        s.touch(gui::touch::kDrag, {at.x + 60, at.y});
    s.run(20);
    if (grip)
        CHECK(s.column(2) != "0:00.250");
    REQUIRE(s.shell().open("slice.grid"));
    s.run(20);
    const auto then = s.settings();
    s.run(1500);
    s.touch(gui::touch::kUp, at);
    s.press(Control::Back);
    REQUIRE_FALSE(s.shell().popupOpen());
    CHECK(s.settings() == then);
    if (grip)
        CHECK(s.column(2) == "0:00.250"); // the cut stands where it was
}

TEST_CASE("SLICE: a tap that bounces acts once, on every kind of key", "[slice-screen][bounce]")
{
    Screen s("slice-screen-bounce");
    const auto bounce = [&](At at) {
        s.tap(at, 40);
        s.run(40);
        s.tap(at, 30);
        s.run(400);
    };
    s.push(sliceKey(4));
    bounce(kReverse);
    CHECK(s.sound(4).reverse);
    bounce(more(2));
    CHECK(s.sound(4).pitchCents == 100);
    bounce(less(3));
    CHECK(s.sound(4).levelTenths == -10);
    bounce(kUndo); // one step
    CHECK(s.sound(4).levelTenths == 0);
    CHECK(s.sound(4).pitchCents == 100);
    s.push(kCuts);
    bounce(tool(kTapToCut));
    CHECK(s.shows("ON: every tap cuts"));

    s.push(kSound);
    for (int i = 0; i < 5; ++i) // as fast as a finger taps on purpose
    {
        s.tap(more(2), 50);
        s.run(70);
    }
    CHECK(s.sound(4).pitchCents == 600);
}

TEST_CASE("SLICE: a pad hit waits for the finger on a key or a grip", "[slice-screen][pads]")
{
    Screen s("slice-screen-pad-under-key");
    s.push(sliceKey(2));
    s.push(more(3));
    s.push(sliceKey(5));
    s.push(more(3));
    s.push(sliceKey(2));
    s.touch(gui::touch::kDown, kReset);
    s.run(60);
    s.press(Control::Pad6);
    CHECK(s.place().slice == 2);
    s.touch(gui::touch::kUp, kReset);
    s.run(60);
    CHECK(s.sound(2).levelTenths == 0);
    CHECK(s.sound(5).levelTenths == 10);
    CHECK(s.place().slice == 5); // now it is picked

    s.touch(gui::touch::kDown, more(2)); // a value that repeats stays with its slice
    s.run(700);
    s.press(Control::Pad8);
    s.run(700);
    s.touch(gui::touch::kUp, more(2));
    s.run(60);
    CHECK(s.sound(5).pitchCents >= 300);
    CHECK(s.sound(7).pitchCents == 0);
    CHECK(s.place().slice == 7);
}

TEST_CASE("SLICE: nothing held or asked in one scene lands in another", "[slice-screen][scene]")
{
    Screen s("slice-screen-scenes");
    auto project = std::make_unique<model::Project>(s.bus.project());
    project->scenes[0].tracks[3].playback.sample = "plain";
    project->scenes[1] = project->scenes[0];
    s.bus.replaceProject(std::move(project));
    for (int i = 0; i < 3000 && (s.samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0}) == nullptr ||
                                 s.samples.tracks().current(base::SceneIndex {1}, base::TrackIndex {0}) == nullptr); ++i)
    {
        s.samples.workers().drain();
        s.block();
    }
    s.run(400);
    const auto tracks = [&](int scene) { return s.bus.project().scenes[static_cast<std::size_t>(scene)].tracks; };
    const auto go = [&](int scene) {
        s.gui->surface().performer().requestPattern(scene, 0);
        s.run(60);
        REQUIRE(s.gui->surface().performer().currentScene() == scene);
    };
    s.push(sliceKey(4));
    s.push(kReverse);
    REQUIRE(s.sound(4).reverse);
    const auto one = tracks(0), two = tracks(1);
    const auto letGo = [&](At at) {
        go(1);
        s.touch(gui::touch::kUp, at);
        s.run(60);
    };
    const auto answer = [&] {
        REQUIRE(s.shell().popupOpen());
        go(1);
        s.shell().textKey(gui::TextKey::Right);
        s.shell().textKey(gui::TextKey::Return);
        s.run(300);
        CHECK(s.toast("Another scene") == "Another scene is on now. Nothing was replaced");
    };
    SECTION("a key")
    {
        s.push(kCuts);
        s.touch(gui::touch::kDown, tool(kJoin));
        s.run(40);
        letGo(tool(kJoin));
    }
    SECTION("a grip")
    {
        s.push(kCuts);
        const At at {s.xOf(s.starts()[4]), 266};
        s.touch(gui::touch::kDown, at);
        s.run(20);
        s.touch(gui::touch::kDrag, {at.x + 60, at.y});
        s.run(20);
        letGo({at.x + 60, at.y});
    }
    SECTION("USE FOR ALL")
    {
        REQUIRE(s.cmd("slice.setPitch", 0, 7, 300));
        s.push(kToAll);
        s.bus.undo();
        answer();
    }
    SECTION("GRID SLICE's question")
    {
        s.push(kCuts);
        s.push(tool(kGrid));
        s.push({48 + 24 + 104 + 232.0f * 3, 48 + 80 + 76});
        answer();
    }
    SECTION("GRID SLICE itself")
    {
        s.push(kCuts);
        s.push(tool(kGrid));
        REQUIRE(s.shell().popupOpen());
        go(1);
        s.push({48 + 24 + 104 + 232.0f * 3, 48 + 80 + 76});
        CHECK(s.toast("Another scene") == "Another scene is on now. Nothing was replaced");
    }
    SECTION("COPY TO PAD")
    {
        s.push(kCopy);
        s.push(pad(3));
        answer();
    }
    CHECK(tracks(0) == one);
    CHECK(tracks(1) == two);
}

TEST_CASE("SLICE: UNDO and REDO that move the pads' bank keep the picked slice on it", "[slice-screen]")
{
    Screen s("slice-screen-undo-bank");
    REQUIRE(s.cmd("slice.setCount", 0, 64));
    s.run(20);
    s.push(sliceKey(4));
    s.push(more(3));
    s.push(kPads);
    REQUIRE(s.place().slice == 16);
    const auto onPads = [&] {
        const int first = s.slices().area * s.slices().areaStride;
        CAPTURE(first, s.place().slice);
        CHECK(s.place().slice >= first);
        CHECK(s.place().slice < first + base::kPads);
    };
    s.push(kUndo);
    onPads();
    s.push(kPads);
    s.hold(Control::Shift, true);
    s.push(kUndo);
    s.hold(Control::Shift, false);
    onPads();
}

TEST_CASE("SLICE copy page: turning off ends SAVE ALL instead of waiting for it", "[slice-screen][slice-save]")
{
    Screen s("slice-screen-save-quit");
    const auto files = s.samples.samplesDirectory();
    std::promise<void> go; // the worker is busy until then
    s.samples.edits().run([until = go.get_future().share()] { until.wait(); });
    REQUIRE(s.cmd("slice.saveAll", 0));
    s.run(50);
    s.gui.reset();
    go.set_value();
    s.samples.edits().drain();
    for (const auto& e : fs::directory_iterator(files))
        CHECK(e.path().filename() == "tone.wav");
}
