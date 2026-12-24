// The empty editor includes the source chip and the input device in the strip.
#include "snapshot/Screens.h"

#include "base/rt/CaptureHub.h"
#include "gui/core/Feeds.h"
#include "gui/core/Touch.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/widgets/WaveNav.h"

#include <cmath>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

TEST_CASE("snapshot.sampling_edit: SAMPLING/EDIT matches the reference frame", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "sampling.edit", "sampling_edit");
}

namespace
{
constexpr std::int64_t kFrames = 92000; // 100 frames a lpx over the 920 lpx plot from x 336
using Kind = hal::ControlEvent::Kind;

// SAMPLING/EDIT with a sample on track 1 and the session's side of its commands.
struct Edit
{
    std::vector<float> wave = std::vector<float>(static_cast<std::size_t>(kFrames));
    const void* channels[1] = {}; // lint-ok: one channel
    gui::WaveOverview overview {.levels = {}, .frames = kFrames, .channels = 1};
    gui::screens::SampleViews samples;
    gui::screens::SamplingView session;
    std::unique_ptr<base::capture::CaptureHub> hub = std::make_unique<base::capture::CaptureHub>();
    std::vector<std::string> sent; // "id a b c"
    snapshot::ShellFixture fx;

    Edit()
    {
        for (std::size_t i = 0; i < wave.size(); ++i)
            wave[i] = i / 70 % 2 == 0 ? 0.5f : -0.5f; // a crossing at every multiple of 70
        channels[0] = wave.data();
        overview.data = channels;
        samples.tracks[0] = {&overview, kFrames};
        session.selection = {0, 0, kFrames, 1.0, 115.0, false};
        fx.views["samples"] = &samples;
        fx.views["sampling"] = &session;
        fx.values.zeroSnap = true;
        fx.onCommand = [this](const gui::UiCommand& c) {
            sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " + std::to_string(c.c));
            if (c.id == "sampling.select")
                session.selection = {c.a, c.b, c.c, 1.0, 115.0, false};
            return true;
        };
        REQUIRE(fx.shell->open("sampling.edit"));
        fx.settle();
        sent.clear();
    }
    void touch(std::int16_t phase, float x, float y = 330)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.value = phase;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        fx.shell->dispatch(e, fx.now += 10);
    }
    void tap(float x, float y)
    {
        fx.now += 1000;
        touch(gui::touch::kDown, x, y);
        touch(gui::touch::kUp, x, y);
    }
    void drag(float from, float to, float y = 330)
    {
        fx.now += 1000;
        touch(gui::touch::kDown, from, y);
        touch(gui::touch::kDrag, (from + to) / 2, y);
        touch(gui::touch::kDrag, to, y);
        touch(gui::touch::kUp, to, y);
    }
    // PLAY, LOOP | SLICE, TO PAD | TRIM, PAD PLAYS SELECTION
    void action(int i)
    {
        const auto r = gui::waveKeyCell({328, 548, 936, 84}, i, 6, 1u << 2 | 1u << 4);
        tap(r.x + r.w / 2, r.y + r.h / 2);
    }
    void key(hal::Control c, Kind k, int value = 100) { fx.shell->dispatch({k, c, static_cast<std::int16_t>(value)}, fx.now += 10); }
    void sounding(std::int64_t frame) // what the engine's feed says of the audition
    {
        gui::PlayheadSnapshot heads;
        heads.auditionFrame = frame;
        samples.auditionTrack = 1;
        fx.shell->feeds().supply(gui::MeterSnapshot {}, heads);
        fx.settle();
    }
    bool drew(std::string_view text) const
    {
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == text)
                return true;
        return false;
    }
    std::string_view column(int i) const { return fx.shell->strip().model().columns[static_cast<std::size_t>(i)].valueText; }
    float monitor() const { return fx.shell->strip().model().columns[5].value; }
    std::string_view label(int i) const
    {
        const auto* spec = fx.shell->strip().model().columns[static_cast<std::size_t>(i)].spec;
        return spec != nullptr ? spec->label : std::string_view {};
    }
};
} // namespace

TEST_CASE("snapshot.sampling_edit: a drag across the waveform selects, on zero crossings, and edits nothing",
          "[snapshot][sampling][zero]")
{
    Edit e;
    const auto& sel = e.session.selection;
    e.drag(536, 936); // frames 20000 … 60000
    CHECK(std::abs(sel.start - 20000) <= 200);
    CHECK(std::abs(sel.end - 60000) <= 200);
    CHECK(sel.start % 70 == 0);
    CHECK(sel.end % 70 == 0);
    for (const auto& s : e.sent) // the screen's own state only: what the pad plays is PLAYBACK's
        CHECK(s.starts_with("sampling.select "));
    e.fx.settle();
    CHECK(e.column(3) == std::to_string(sel.start));
    CHECK(e.column(4) == std::to_string(sel.end));

    e.drag(736, 640); // backwards
    CHECK(std::abs(sel.start - 30400) <= 200);
    CHECK(std::abs(sel.end - 40000) <= 200);
    const auto kept = sel.start;
    e.sent.clear();
    e.fx.now += 1000; // a tap that drifts plays the selection
    e.touch(gui::touch::kDown, 900);
    e.touch(gui::touch::kDrag, 930);
    e.touch(gui::touch::kUp, 930);
    CHECK(sel.start == kept);
    CHECK(e.sent == std::vector<std::string> {"wave.audition 0 " + std::to_string(sel.start) + " " + std::to_string(sel.end)});

    // Another track under the finger, or a popup: the drag ends there.
    e.samples.tracks[4] = {&e.overview, kFrames};
    e.fx.now += 1000;
    e.touch(gui::touch::kDown, 536);
    e.touch(gui::touch::kDrag, 736);
    e.fx.shell->selectTrack(5);
    e.sent.clear();
    e.touch(gui::touch::kDrag, 800);
    e.touch(gui::touch::kUp, 800);
    CHECK(e.sent.empty());
    e.fx.shell->selectTrack(1);
    e.fx.now += 1000;
    e.touch(gui::touch::kDown, 536);
    e.touch(gui::touch::kDrag, 736);
    REQUIRE(e.fx.shell->open("sampling.editList"));
    e.fx.settle();
    e.sent.clear();
    e.key(hal::Control::Back, Kind::Press);
    e.fx.settle();
    e.touch(gui::touch::kUp, 736);
    CHECK(e.sent.empty());
}

TEST_CASE("snapshot.sampling_edit: the knobs and the rotary are the stock unit's", "[snapshot][sampling][stock]")
{
    Edit e;
    const auto& sel = e.session.selection;
    const std::string_view knobs[] = {"SOURCE", "REC THRESHOLD", "REC LENGTH", "SELECTION START", "SELECTION END", "MONITOR LEVEL"};
    for (int i = 0; i < 6; ++i)
        CHECK(e.label(i) == knobs[i]);
    CHECK(e.monitor() == 100);
    e.key(hal::Control::Knob6, Kind::Turn, -5);
    e.fx.settle();
    CHECK(e.monitor() == 95);
    e.key(hal::Control::Knob3, Kind::Turn, 20); // up to 8 bars
    e.fx.settle();
    CHECK(e.session.settings[gui::screens::kSmpLength] == 0); // the fixture's session keeps none
    CHECK(e.sent.back() == "sampling.set 2 8 0");

    e.key(hal::Control::Shift, Kind::Press); // SHIFT: REC QUANTIZE on knob 3, one frame a detent on the selection
    e.fx.settle();
    CHECK(e.label(2) == "REC QUANTIZE");
    CHECK(e.label(3) == "SELECTION START");
    e.key(hal::Control::Knob4, Kind::Turn, 3);
    CHECK(sel.start == 3);
    e.key(hal::Control::Shift, Kind::Release, 0);
    e.fx.settle();
    CHECK(e.label(2) == "REC LENGTH");

    // The turned flag is chosen: the rotary zooms on START, the window stops at the sample's start. x 4: 0 … 23000.
    e.key(hal::Control::Selector, Kind::Turn, 4);
    e.fx.settle();
    e.drag(336 + 920.0f * 8000 / 23000, 336 + 920.0f * 16000 / 23000);
    CHECK(std::abs(sel.start - 8000) <= 80);
    CHECK(std::abs(sel.end - 16000) <= 80);
    e.key(hal::Control::Selector, Kind::Turn, -8);
    e.fx.settle();

    // END was dragged last; a tap on its flag lets go, and the rotary keeps the middle: x 4 is 34500 … 57500.
    e.tap(336 + static_cast<float>(sel.end) / 100 - 20, 450);
    e.key(hal::Control::Selector, Kind::Turn, 4);
    e.fx.settle();
    e.drag(336 + 920.0f * (40000 - 34500) / 23000, 336 + 920.0f * (50000 - 34500) / 23000);
    CHECK(std::abs(sel.start - 40000) <= 80);
    CHECK(std::abs(sel.end - 50000) <= 80);

    // With no sample the rotary walks the rail, as it has nothing to zoom.
    e.samples.tracks[0] = {};
    e.fx.settle();
    e.sent.clear();
    e.key(hal::Control::Selector, Kind::Turn, 1);
    e.key(hal::Control::SelectorPush, Kind::Press);
    CHECK(e.sent == std::vector<std::string> {"sampling.record 0 0 0"});
}

TEST_CASE("snapshot.sampling_edit: PLAY, LOOP and the ends that follow while it sounds", "[snapshot][sampling][audition]")
{
    Edit e;
    e.drag(536, 936);
    const auto& sel = e.session.selection;
    const auto range = [&] { return " 0 " + std::to_string(sel.start) + " " + std::to_string(sel.end); };
    e.fx.settle();
    CHECK(e.drew("PLAY"));
    e.sent.clear();
    e.action(0);
    CHECK(e.sent == std::vector<std::string> {"wave.audition" + range()});
    e.sounding(sel.start + 100);
    CHECK(e.drew("STOP"));
    e.sent.clear();
    e.action(1); // LOOP while it sounds: it goes round from here
    CHECK(e.sent == std::vector<std::string> {"wave.loop" + range()});
    e.sounding(sel.start + 100);

    e.sent.clear();
    e.key(hal::Control::Knob5, Kind::Turn, -2); // SELECTION END moves: the loop's end with it, without a new start
    e.key(hal::Control::Knob5, Kind::Turn, -2);
    e.fx.settle();
    REQUIRE(e.sent.size() == 3);
    CHECK(e.sent[2] == "wave.region" + range()); // once for both turns
    e.fx.settle();
    CHECK(e.sent.size() == 3);

    e.sent.clear();
    e.key(hal::Control::SelectorPush, Kind::Press); // the rotary's push stops it, and plays it
    CHECK(e.sent == std::vector<std::string> {"wave.stop 0 0 0"});
    e.sounding(-1);
    e.sent.clear();
    e.key(hal::Control::SelectorPush, Kind::Press);
    CHECK(e.sent == std::vector<std::string> {"wave.loop" + range()});
    e.sent.clear();
    e.key(hal::Control::Knob5, Kind::Turn, 1); // silent: nothing to move
    e.fx.settle();
    CHECK(e.sent.size() == 1);

    // An edit while the loop plays: it goes on with the new audio. UNDO to an empty track: silence.
    e.sounding(sel.start + 100);
    const auto other = e.wave;
    e.channels[0] = other.data();
    e.sent.clear();
    e.fx.settle();
    CHECK(e.sent == std::vector<std::string> {"wave.loop" + range()});
    e.samples.tracks[0] = {};
    e.sent.clear();
    e.fx.settle();
    CHECK(e.sent == std::vector<std::string> {"wave.stop 0 0 0"});
    e.samples.tracks[0] = {&e.overview, kFrames};
    e.channels[0] = e.wave.data();
    e.sounding(-1);
    e.sounding(sel.start + 100);
    e.samples.tracks[4] = {&e.overview, kFrames}; // another track comes on: silence too
    e.sent.clear();
    const auto third = e.wave;
    const void* channel[1] = {third.data()}; // lint-ok: one channel
    gui::WaveOverview elsewhere = e.overview;
    elsewhere.data = channel;
    e.samples.tracks[4] = {&elsewhere, kFrames};
    e.fx.shell->selectTrack(5);
    e.fx.settle();
    CHECK(e.sent == std::vector<std::string> {"wave.stop 0 0 0"});
}

TEST_CASE("snapshot.sampling_edit: STOP and the playhead go when a one-shot ends, a zoom goes with its sample",
          "[snapshot][sampling][audition]")
{
    Edit e;
    e.sounding(5000);
    CHECK(e.drew("STOP"));
    gui::PlayheadSnapshot silent;
    e.fx.shell->feeds().supply(gui::MeterSnapshot {}, silent);
    CHECK(e.fx.shell->dirty(e.fx.now)); // the frame that clears them is asked for, with the transport stopped
    e.fx.settle();
    CHECK(e.drew("PLAY"));
    CHECK_FALSE(e.fx.shell->dirty(e.fx.now));

    e.key(hal::Control::Selector, Kind::Turn, 6); // × 8
    e.overview.frames = kFrames / 2;
    e.samples.tracks[0] = {&e.overview, kFrames / 2}; // TRIM: shown whole
    e.session.selection = {0, 0, kFrames / 2, 1.0, 115.0, false};
    e.fx.settle();
    e.drag(336 + 230, 336 + 690);
    CHECK(std::abs(e.session.selection.start - kFrames / 8) <= 160);
    CHECK(std::abs(e.session.selection.end - kFrames * 3 / 8) <= 160);
}

TEST_CASE("snapshot.sampling_edit: an end turned towards the other stops on the last crossing before it",
          "[snapshot][sampling][zero]")
{
    Edit e;
    e.session.selection = {0, 1000, 1300, 1.0, 115.0, false}; // crossings at 1050, 1120, 1190, 1260
    e.fx.settle();
    e.key(hal::Control::Knob4, Kind::Turn, 30);
    CHECK(e.session.selection.start == 1260);
    CHECK(e.session.selection.end == 1300);
    e.key(hal::Control::Knob4, Kind::Turn, 30); // none left: it stays
    CHECK(e.session.selection.start == 1260);
    e.key(hal::Control::Knob5, Kind::Turn, -30);
    CHECK(e.session.selection.end == 1300);
}

TEST_CASE("snapshot.sampling_edit: the actions, SLICE and back, even with a take not saved yet", "[snapshot][sampling]")
{
    Edit e;
    e.action(4); // TRIM: the selection is all of it
    CHECK(e.sent.empty());
    e.fx.values.set("playback.length", e.fx.shell->state().trackScope(1), static_cast<float>(kFrames));
    e.action(5); // PAD PLAYS SELECTION: it does already
    CHECK(e.sent.empty());
    const auto scope = e.fx.shell->state().trackScope(1);
    e.fx.values.set("playback.loop", scope, 1);
    e.fx.values.set("playback.loopStart", scope, 700);
    e.action(5); // same outer bounds but the loop starts late
    CHECK(e.sent == std::vector<std::string> {"sampling.usePlayback 0 0 0"});
    e.drag(536, 936);
    e.sent.clear();
    e.action(4);
    e.action(5);
    CHECK(e.sent == std::vector<std::string> {"sampling.trim 0 0 0", "sampling.usePlayback 0 0 0"});
    e.action(3); // TO PAD, then the pad
    REQUIRE(e.fx.shell->popupOpen());
    e.sent.clear();
    e.key(hal::Control::Pad7, Kind::Press);
    CHECK(e.sent == std::vector<std::string> {"sampling.toPad 0 0 6"});
    CHECK_FALSE(e.fx.shell->popupOpen());

    e.session.unsaved = 1;
    e.fx.settle();
    CHECK(e.drew("RECORDED TEMP."));
    e.action(2);
    e.fx.settle();
    CHECK(e.fx.shell->current().id == "track.playback.setSlice");
    e.key(hal::Control::Back, Kind::Press);
    e.fx.settle();
    CHECK(e.fx.shell->current().id == "sampling.edit");
    e.key(hal::Control::Back, Kind::Press); // leaving for good still asks
    e.fx.settle();
    CHECK(e.fx.shell->current().id == "sampling.edit");
    CHECK(e.fx.shell->popupOpen());
    e.session.unsaved = 0;
}

TEST_CASE("snapshot.sampling_edit: track selection keeps an unsaved take on its track", "[snapshot][sampling]")
{
    Edit e;
    e.session.finishingTrack = 0;
    e.fx.shell->selectTrack(2);
    e.key(hal::Control::Back, Kind::Press);
    e.fx.settle();
    CHECK(e.fx.shell->state().selectedTrack == 1);
    CHECK(e.fx.shell->current().id == "sampling.edit");
    CHECK_FALSE(e.fx.shell->popupOpen());
    e.session.finishingTrack = -1;
    e.session.unsaved = 1;
    e.fx.shell->selectTrack(2);
    e.fx.settle();
    CHECK(e.fx.shell->state().selectedTrack == 1);
    REQUIRE(e.fx.shell->popupDepth() == 1);
    CHECK(e.drew("Unsaved recording"));

    e.fx.shell->selectTrack(3);
    e.key(hal::Control::Home, Kind::Press);
    e.fx.settle();
    CHECK(e.fx.shell->current().id == "sampling.edit");
    CHECK(e.fx.shell->popupDepth() == 1);
    e.key(hal::Control::Back, Kind::Press);
    e.fx.settle();
    CHECK(e.fx.shell->state().selectedTrack == 1);
    CHECK_FALSE(e.fx.shell->popupOpen());

    e.fx.shell->selectTrack(2);
    e.key(hal::Control::Selector, Kind::Turn, 1);
    e.key(hal::Control::SelectorPush, Kind::Press);
    REQUIRE(e.sent == std::vector<std::string> {"sampling.discard 0 0 0"});
    e.session.unsaved = 0; // DISCARD applied by the app
    e.fx.settle();
    e.fx.shell->selectTrack(2);
    CHECK(e.fx.shell->state().selectedTrack == 2);
}

TEST_CASE("snapshot.sampling_edit: while a take runs two keys keep it or drop it", "[snapshot][sampling]")
{
    Edit e;
    e.session.hub = e.hub.get();
    auto& st = e.hub->status;
    st.takeTrack = 0;
    st.takeScene = 0;
    st.takeStart = 0;
    st.state = static_cast<std::int32_t>(base::capture::RecState::Standby);
    e.fx.settle();
    e.sent.clear();
    CHECK(e.drew("CANCEL"));
    e.tap(500, 590);
    CHECK(e.sent == std::vector<std::string> {"sampling.stop 0 0 0"});
    st.state = static_cast<std::int32_t>(base::capture::RecState::Recording);
    e.fx.settle();
    CHECK(e.drew("STOP AND KEEP"));
    e.sent.clear();
    e.tap(500, 590);
    e.tap(1100, 590);
    CHECK(e.sent == std::vector<std::string> {"sampling.stop 0 0 0", "sampling.drop 0 0 0"});
    e.sent.clear();
    e.tap(1228, 510); // UNDO is grey
    e.tap(700, 330); // nothing else answers
    e.key(hal::Control::Selector, Kind::Turn, 1);
    e.key(hal::Control::Knob4, Kind::Turn, 1);
    CHECK(e.sent.empty());
    e.key(hal::Control::Knob6, Kind::Turn, 1); // but MONITOR LEVEL, as on the stock unit
    e.fx.settle();
    CHECK(e.monitor() == 101);
    st.state = static_cast<std::int32_t>(base::capture::RecState::Idle);
    e.session.hub = nullptr;
}

TEST_CASE("snapshot.sampling_edit: an armed or running take goes on when the screen or its track is left", "[snapshot][sampling]")
{
    using base::capture::RecState;
    const auto state = GENERATE(RecState::Standby, RecState::Recording);
    Edit e;
    e.session.hub = e.hub.get();
    auto& st = e.hub->status;
    st.takeTrack = 0;
    st.takeScene = 0;
    st.takeStart = state == RecState::Recording ? 0 : -1;
    st.state = static_cast<std::int32_t>(state);
    e.fx.settle();
    e.sent.clear();

    // Another track, whose sample can be worked on; the take's settings stay as they are.
    e.samples.tracks[1] = {&e.overview, kFrames};
    e.fx.shell->selectTrack(2);
    e.fx.settle();
    CHECK(e.fx.shell->state().selectedTrack == 2);
    CHECK_FALSE(e.drew("STOP AND KEEP"));
    CHECK_FALSE(e.drew("CANCEL"));
    const auto& columns = e.fx.shell->strip().model().columns;
    for (int i = 0; i < 6; ++i)
        CHECK(columns[static_cast<std::size_t>(i)].disabled == (i < 3)); // SOURCE, REC THRESHOLD, REC LENGTH
    e.sent.clear();
    for (const auto knob : {hal::Control::Knob1, hal::Control::Knob2, hal::Control::Knob3})
        e.key(knob, Kind::Turn, 3);
    CHECK(e.sent.empty());
    e.key(hal::Control::Knob4, Kind::Turn, 1); // but the selection moves
    CHECK(e.sent.size() == 1);
    e.sent.clear();
    e.tap(1200, 170); // the SOURCE chip
    e.fx.settle();
    CHECK_FALSE(e.fx.shell->popupOpen());
    CHECK(e.drew(state == RecState::Recording ? "Track 1 is recording. Stop it first" : "Track 1 is armed. Stop it first"));

    // The screen left, from the take's track and by the way the user came.
    e.fx.shell->selectTrack(1);
    e.fx.settle();
    e.sent.clear();
    e.key(GENERATE(hal::Control::Home, hal::Control::Back), Kind::Press);
    e.fx.settle();
    CHECK(e.fx.shell->current().id != "sampling.edit");
    CHECK_FALSE(e.fx.shell->popupOpen());
    CHECK(e.sent == std::vector<std::string> {"wave.stop 0 0 0", "sampling.screen 0 0 0"});
    e.session.hub = nullptr;
}

TEST_CASE("snapshot.sampling_edit: a take of another scene's track is stopped and dropped here", "[snapshot][sampling]")
{
    Edit e;
    e.session.hub = e.hub.get();
    auto& st = e.hub->status;
    st.takeTrack = 0;
    st.takeScene = 4;
    st.takeStart = 0;
    st.state = static_cast<std::int32_t>(base::capture::RecState::Recording);
    e.fx.settle();
    e.sent.clear();
    CHECK(e.drew("DROP THE TAKE"));
    e.key(hal::Control::Rec, Kind::Press);
    e.tap(1100, 590);
    CHECK(e.sent == std::vector<std::string> {"sampling.stop 0 0 0", "sampling.drop 0 4 0"}); // a drop names the take
    e.session.hub = nullptr;
}

namespace
{
constexpr gui::RectF kEditNavRow {328, 480, 936, 60}; // SAMPLING/EDIT's WaveNav row: overview, − / +, UNDO

// The overview's window as drawn (WaveformEditor::drawOverview): its 2-lpx frame inside the strip.
gui::RectF editWindow(snapshot::ShellFixture& fx, gui::RectF strip)
{
    fx.settle(1);
    for (const auto& c : fx.dl.commands())
        if (c.op == gui::DrawCmd::Op::Stroke && c.rect.y == strip.y + 2 && c.rect.h == strip.h - 4 &&
            c.rect.x >= strip.x && c.rect.right() <= strip.right() + 1)
            return c.rect;
    return {-1, 0, 0, 0};
}
void zoomInTwice(Edit& e) // x 4 about the middle: no flag chosen
{
    const auto plus = gui::WaveNav {kEditNavRow}.key(gui::WaveNav::Key::ZoomIn);
    for (int i = 0; i < 2; ++i)
        e.tap(plus.x + plus.w / 2, plus.y + plus.h / 2);
}
} // namespace

TEST_CASE("snapshot.sampling_edit: the overview brings the window to the finger and drags it, inside the sample",
          "[snapshot][sampling][wave-touch]")
{
    Edit e;
    const auto strip = gui::WaveNav {kEditNavRow}.overview();
    const float ix = strip.x + 24, iw = strip.w - 48, y = strip.y + strip.h / 2;
    const auto window = [&] { return editWindow(e.fx, strip); };
    REQUIRE(window().w == Catch::Approx(iw).margin(1.0));
    zoomInTwice(e);
    auto w = window();
    REQUIRE(w.w == Catch::Approx(iw / 4).margin(1.0));
    CHECK(w.x + w.w / 2 == Catch::Approx(ix + iw / 2).margin(1.0));

    const float at = ix + iw * 0.8f;
    e.fx.now += 1000;
    e.touch(gui::touch::kDown, at, y); // off the window: it comes to the finger at once
    w = window();
    CHECK(w.x + w.w / 2 == Catch::Approx(at).margin(2.0));
    e.touch(gui::touch::kDrag, at - 60, y);
    CHECK(window().x + window().w / 2 == Catch::Approx(at - 60).margin(2.0));
    e.touch(gui::touch::kDrag, strip.right() + 200, y);
    CHECK(window().right() == Catch::Approx(ix + iw).margin(2.0));
    e.touch(gui::touch::kDrag, at - 60, y);
    CHECK(window().x + window().w / 2 == Catch::Approx(at - 60).margin(2.0));
    e.touch(gui::touch::kUp, at - 60, y);

    const auto before = window(); // inside the window: held where it is, no jump
    e.fx.now += 1000;
    e.touch(gui::touch::kDown, before.x + before.w / 2 + 20, y);
    CHECK(window().x == Catch::Approx(before.x).margin(0.5));
    e.touch(gui::touch::kUp, before.x + before.w / 2 + 20, y);
    CHECK(window().x == Catch::Approx(before.x).margin(0.5));
}

TEST_CASE("snapshot.sampling_edit: a drag across the zoomed waveform marks a selection and leaves the view still",
          "[snapshot][sampling][wave-touch]")
{
    Edit e; // the plot: 920 lpx from x 336; zoomed x 4 about the middle it shows 34500 … 57500, 25 frames a lpx
    const auto strip = gui::WaveNav {kEditNavRow}.overview();
    const auto window = [&] { return editWindow(e.fx, strip); };
    zoomInTwice(e);
    const float x0 = window().x;
    const auto frameAt = [](float x) { return 34500 + static_cast<std::int64_t>(std::lround((x - 336) * 25)); };

    e.fx.now += 1000;
    e.touch(gui::touch::kDown, 700);
    e.touch(gui::touch::kDrag, 730); // within a tap's drift: nothing yet
    CHECK(e.session.selection.start == 0);
    CHECK(e.session.selection.end == kFrames);
    e.touch(gui::touch::kDrag, 760); // past it: a selection from the touch point to the finger (ZERO SNAP: 70s)
    CHECK(std::llabs(e.session.selection.start - frameAt(700)) <= 35);
    CHECK(std::llabs(e.session.selection.end - frameAt(760)) <= 35);
    e.touch(gui::touch::kDrag, 860);
    CHECK(std::llabs(e.session.selection.end - frameAt(860)) <= 35);
    CHECK(window().x == Catch::Approx(x0).margin(0.5)); // the waveform never moved under the finger
    e.touch(gui::touch::kUp, 860);

    // Leftwards the finger makes the start and the touch point the end.
    e.fx.now += 1000;
    e.touch(gui::touch::kDown, 800);
    e.touch(gui::touch::kDrag, 760);
    e.touch(gui::touch::kDrag, 600);
    e.touch(gui::touch::kUp, 600);
    CHECK(std::llabs(e.session.selection.start - frameAt(600)) <= 35);
    CHECK(std::llabs(e.session.selection.end - frameAt(800)) <= 35);
    CHECK(window().x == Catch::Approx(x0).margin(0.5));
}
