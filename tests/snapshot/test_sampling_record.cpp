// While a take records, SAMPLING/EDIT's overview shows it growing with the write head, not an empty panel. LIVE
// SAMPLING is the stock unit's: pads record (an empty SAMPLE track's pad arms it, at once while stopped; the armed
// track's pad disarms it; a pad of a track with a sample only picks it), the tracks view's tiles (red frames and the
// REC LENGTH's bar on recordable tracks, RECORDABLE, RECORDING, unsaved names in red), the waveform view, SAVE and
// UNLOAD of the screen's track at once, REC LENGTH 1/4 BEAT … 32 BEATS, MANUAL and TRACK CYCLE (4 BEATS first),
// LOOP AFTER REC ON first and INPUT MONITOR OFF first.
#include "snapshot/Fixture.h"

#include "base/rt/CaptureHub.h"
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/WaveformEditor.h"

#include "gui/screens/sampling/SamplingParts.h"
#include "gui/screens/sampling/SamplingView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace
{
using gui::DrawCmd;
} // namespace

TEST_CASE("sampling record: while a take records, SAMPLING/EDIT's overview shows it growing, with the write head",
          "[snapshot][sampling]")
{
    using base::capture::RecState;
    base::capture::CaptureHub hub; // before the fixture: the screen's teardown still reads the view
    gui::screens::SamplingView sampling;
    snapshot::ShellFixture fx;
    REQUIRE(hub.ring.allocate(1 << 20));
    std::vector<float> x(4096);
    for (int b = 0; b < 4; ++b)
    {
        for (std::size_t i = 0; i < x.size(); ++i)
            x[i] = 0.5f * static_cast<float>(std::sin(0.01 * static_cast<double>(b * 4096 + static_cast<int>(i))));
        hub.ring.write(x.data(), x.data(), static_cast<int>(x.size()));
    }
    sampling.hub = &hub;
    fx.views["sampling"] = &sampling;
    REQUIRE(fx.shell->open("sampling.edit"));
    const auto& st = fx.shell->state();
    auto& s = hub.status;
    s.takeTrack = (st.selectedTrack - 1) & (base::kTracks - 1);
    s.takeScene = (st.scene - 1) & (base::kScenes - 1);
    s.takeBars = 1; // one bar at 120 BPM: 88,200 frames, of which 16,384 are written
    s.takeBpm = 120.0f;
    s.takeSeq = 1;
    s.state = static_cast<std::int32_t>(RecState::Standby);

    const gui::RectF overview {328, 480, 696, 60};
    const auto rec = gui::theme::palette(st.skin).rec;
    struct Seen
    {
        int fills = 0;
        float head = -1;
    };
    const auto inOverview = [&](const gui::DrawList& dl) {
        Seen seen;
        for (const auto& c : dl.commands())
            if (c.op == DrawCmd::Op::Fill && c.rect.x >= overview.x + 20 && c.rect.right() <= overview.right() - 20 &&
                c.rect.y >= overview.y && c.rect.bottom() <= overview.bottom())
            {
                ++seen.fills;
                if (c.argb == rec && c.rect.w == 2)
                    seen.head = c.rect.x + 1;
            }
        return seen;
    };
    const auto standby = inOverview(fx.settle());
    CHECK(standby.head < 0); // waiting: nothing recorded yet

    s.takeStart = 0;
    s.state = static_cast<std::int32_t>(RecState::Recording);
    const auto recording = inOverview(fx.settle());
    // The take's columns (16,384 of 88,200 frames: about 57 of 306) and the write head at that share of the strip.
    CHECK(recording.fills >= standby.fills + 40);
    const float ix = overview.x + 24, iw = overview.w - 48;
    CHECK(recording.head == Catch::Approx(ix + iw * 16384.0f / 88200.0f).margin(1.0));
}

namespace
{
// SAMPLING/EDIT open on the selected track while its take (REC LENGTH OFF) records.
struct RunningTake
{
    RunningTake()
    {
        REQUIRE(hub.ring.allocate(1 << 20));
        auto& s = hub.status;
        s.takeTrack = (fx.shell->state().selectedTrack - 1) & (base::kTracks - 1);
        s.takeScene = (fx.shell->state().scene - 1) & (base::kScenes - 1);
        s.takeSeq = 1;
        s.takeStart = 0;
        s.state = static_cast<std::int32_t>(base::capture::RecState::Recording);
        sampling.hub = &hub;
        fx.views["sampling"] = &sampling;
    }
    void record(float level, int seconds)
    {
        const std::vector<float> x(2205, level);
        for (int i = 0; i < 20 * seconds; ++i)
            hub.ring.write(x.data(), x.data(), 2205);
    }
    // One screen frame: the waveform's columns of at least that height in the editor (all 306 = its whole span).
    int columns(float height)
    {
        fx.settle(1);
        int n = 0;
        for (const auto& c : fx.dl.commands())
            n += c.op == DrawCmd::Op::Fill && c.rect.w < 3.5f && c.rect.h > height && c.rect.h < 200 && c.rect.y > 196 &&
                 c.rect.bottom() < 472;
        return n;
    }

    base::capture::CaptureHub hub; // before the fixture: the screen's teardown still reads the view
    gui::screens::SamplingView sampling;
    snapshot::ShellFixture fx;
};
} // namespace

TEST_CASE("sampling record: back in the middle of a long take, the waveform is caught up over some frames",
          "[snapshot][sampling]")
{
    RunningTake take;
    take.record(0.5f, 14); // the editor spans 16 s
    REQUIRE(take.fx.shell->open("sampling.edit"));
    constexpr int kAll = 306 * 14 / 16;
    const int first = take.columns(40);
    CHECK(first > 0);
    CHECK(first <= kAll / 8); // one frame does not read it all
    int last = first;
    for (int i = 0; i < 12; ++i)
        last = take.columns(40);
    CHECK(std::abs(last - kAll) <= 1);
    CHECK(take.fx.shell->dirty(take.fx.now)); // and a running take asks for its frames
}

TEST_CASE("sampling record: a take shown again after another track has its waveform in the right place",
          "[snapshot][sampling]")
{
    RunningTake take;
    auto& shell = *take.fx.shell;
    REQUIRE(shell.open("sampling.edit"));
    take.record(0.5f, 2);
    for (int i = 0; i < 4; ++i)
        take.columns(40);
    CHECK(std::abs(take.columns(40) - 306 * 2 / 4) <= 1); // the editor spans 4 s

    const int own = shell.state().selectedTrack;
    shell.selectTrack(own % base::kTracks + 1);
    CHECK(take.columns(4) == 0);
    take.record(0.05f, 12);
    shell.selectTrack(own);
    for (int i = 0; i < 12; ++i)
        take.columns(40);
    CHECK(std::abs(take.columns(40) - 306 * 2 / 16) <= 1); // now 16 s: the loud start is an eighth of it
    CHECK(std::abs(take.columns(4) - 306 * 14 / 16) <= 1);
}

namespace
{
// The shell with the commands it sends ("id a b c"), as the app's track area would get them.
struct LiveFixture
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<std::string> sent;
    std::vector<std::string> requests; // samples.channels: the waveform view's request for a track's channels
    gui::screens::SamplingView* echo = nullptr; // the session's echo of sampling.set into its view, as the app's
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;

    LiveFixture()
    {
        values.set("ui.theme", 0, 0);
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c) {
            (c.id == "samples.channels" ? requests : sent)
                .push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                           std::to_string(c.c));
            if (echo != nullptr && c.id == "sampling.set" && c.a >= 0 && c.a < gui::screens::kSamplingSettings)
                echo->settings[static_cast<std::size_t>(c.a)] = static_cast<float>(c.b);
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void* {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
        settle();
    }
    ~LiveFixture() { shell.reset(); }
    LiveFixture(const LiveFixture&) = delete;
    LiveFixture& operator= (const LiveFixture&) = delete;

    void settle()
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
    }
    void input(hal::Control control, hal::ControlEvent::Kind kind, int value = 0)
    {
        hal::ControlEvent e;
        e.control = control;
        e.kind = kind;
        e.value = static_cast<std::int16_t>(value);
        shell->dispatch(e, now);
        settle();
    }
    void pad(int n) { input(hal::pad(n), hal::ControlEvent::Kind::Press, 127); }
    void tap(float x, float y)
    {
        const auto lx = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        const auto ly = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        for (const auto v : {gui::touch::kDown, gui::touch::kUp})
        {
            hal::ControlEvent e;
            e.kind = hal::ControlEvent::Kind::Touch;
            e.control = hal::Control::Screen;
            e.value = v;
            e.x = lx;
            e.y = ly;
            now += 1;
            shell->dispatch(e, now);
        }
        settle();
    }
    void tapRail(int item)
    {
        const auto r = gui::layout::railItem(item, true);
        tap(r.x + r.w / 2, r.y + r.h / 2);
    }
    // The commands sent since the last call.
    std::vector<std::string> take()
    {
        auto out = std::move(sent);
        sent.clear();
        return out;
    }
    int count(std::string_view text) const
    {
        int n = 0;
        for (const auto& c : dl.commands())
            n += c.op == DrawCmd::Op::Text && dl.textOf(c) == text ? 1 : 0;
        return n;
    }
    bool drew(std::string_view text) const { return count(text) > 0; }
    // The ink of the first text `text` drawn (0 = none).
    std::uint32_t inkOf(std::string_view text) const
    {
        for (const auto& c : dl.commands())
            if (c.op == DrawCmd::Op::Text && dl.textOf(c) == text)
                return c.argb;
        return 0;
    }
    int strokes(std::uint32_t argb, float width) const
    {
        int n = 0;
        for (const auto& c : dl.commands())
            n += c.op == DrawCmd::Op::Stroke && c.argb == argb && c.strokeWidth == width ? 1 : 0;
        return n;
    }
    int fills(std::uint32_t argb, float w) const
    {
        int n = 0;
        for (const auto& c : dl.commands())
            n += c.op == DrawCmd::Op::Fill && c.argb == argb && std::abs(c.rect.w - w) < 0.01f ? 1 : 0;
        return n;
    }
    const gui::tokens::Palette& palette() const { return gui::theme::palette(shell->state().skin); }
};

// The tracks view's tile of track t (1–16): 4 × 4 in pad order over x 328 … 1184 from y 152, 208 × 68, 8 apart.
gui::RectF tileOf(int t)
{
    const int col = (t - 1) % 4, row = 3 - (t - 1) / 4;
    return {328.0f + 216.0f * static_cast<float>(col), 152.0f + 76.0f * static_cast<float>(row), 208, 68};
}
} // namespace

TEST_CASE("sampling live: a pad records as on the stock unit: an empty SAMPLE track's pad arms it, also while another "
          "is armed, the armed track's pad disarms it, any other pad picks the TRACK",
          "[snapshot][sampling][live]")
{
    using base::capture::LiveState;
    using V = std::vector<std::string>;
    base::capture::CaptureHub hub;
    REQUIRE(hub.ring.allocate(1 << 16));
    gui::screens::SamplingView sampling;
    sampling.hub = &hub;
    gui::WaveOverview overview;
    gui::screens::SampleViews samples;
    samples.tracks[2] = {&overview, 44100, 44100, "Hat_Closed_01"}; // track 3 has a sample
    LiveFixture fx;
    fx.views["sampling"] = &sampling;
    fx.views["samples"] = &samples;
    fx.echo = &sampling;
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    fx.take();

    const int selected = fx.shell->state().selectedTrack;
    fx.pad(4); // track 4: SAMPLE, empty; c = 1: a pad's take starts at once while stopped
    CHECK(fx.take() == V {"sampling.set 4 3 0", "live.arm 0 3 1"});
    CHECK(fx.shell->state().selectedTrack == selected); // the screen's own TRACK: the selection elsewhere stays

    hub.status.lane(3).liveState = static_cast<std::int32_t>(LiveState::Armed);
    fx.pad(7); // another empty track while one is armed: picked and armed too (they record at once)
    CHECK(fx.take() == V {"sampling.set 4 6 0", "live.arm 0 6 1"});
    fx.pad(4); // the armed track's pad
    CHECK(fx.take() == V {"live.disarm 0 3 0"});
    hub.status.lane(3).liveState = static_cast<std::int32_t>(LiveState::Recording);
    fx.pad(4); // … and while it records: the take ends there
    CHECK(fx.take() == V {"live.disarm 0 3 0"});

    hub.status.lane(3).liveState = static_cast<std::int32_t>(LiveState::Idle);
    fx.pad(3); // a track with a sample: picked, not recorded over
    CHECK(fx.take() == V {"sampling.set 4 2 0"});
    fx.pad(10); // a MIDI track: picked, nothing to record onto
    CHECK(fx.take() == V {"sampling.set 4 9 0"});
    fx.pad(4);
    fx.take();
    fx.input(hal::Control::Rec, hal::ControlEvent::Kind::Press); // REC: with PLAY while stopped (c = 0)
    CHECK(fx.take() == V {"live.arm 0 3 0"});
    CHECK(fx.shell->state().selectedTrack == selected);
}

TEST_CASE("sampling live: the NUDGE encoder sends one coalescible setting change", "[snapshot][sampling][live]")
{
    gui::screens::SamplingView sampling;
    LiveFixture fx;
    fx.views["sampling"] = &sampling;
    fx.echo = &sampling;
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    fx.take();

    fx.input(hal::Control::Knob4, hal::ControlEvent::Kind::Turn, 1);
    const auto setting = std::to_string(gui::screens::kLiveNudge);
    CHECK(fx.take() == std::vector<std::string> {"sampling.set " + setting + " 64 0"});
    CHECK(sampling.settings[gui::screens::kLiveNudge] == 64.0f);
}

TEST_CASE("sampling live: REC LENGTH reaches MANUAL and TRACK CYCLE, starts at 4 BEATS, and LOOP AFTER REC starts ON",
          "[snapshot][sampling][live]")
{
    LiveFixture fx;
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    CHECK(fx.drew("4 BEATS"));
    // LOOP AFTER REC is ON: turning it down sends OFF and draws one more OFF (RETRO's is the other).
    const int offs = fx.count("OFF");
    fx.take();
    fx.input(hal::Control::Knob3, hal::ControlEvent::Kind::Turn, -1);
    CHECK(fx.take() == std::vector<std::string> {"sampling.set 6 0 0"});
    CHECK(fx.count("OFF") == offs + 1);
    const char* down[] = {"2 BEATS", "1 BEAT", "1/2 BEAT", "1/4 BEAT", "1/4 BEAT"};
    for (int i = 0; i < 5; ++i)
    {
        fx.input(hal::Control::Knob2, hal::ControlEvent::Kind::Turn, -1);
        INFO(down[i]);
        CHECK(fx.drew(down[i]));
    }
    const char* up[] = {"1/2 BEAT", "1 BEAT", "2 BEATS", "4 BEATS", "8 BEATS", "16 BEATS", "32 BEATS", "MANUAL",
                        "TRACK CYCLE", "TRACK CYCLE"};
    for (const char* label : up)
    {
        fx.input(hal::Control::Knob2, hal::ControlEvent::Kind::Turn, 1);
        INFO(label);
        CHECK(fx.drew(label));
    }
    const auto sent = fx.take();
    REQUIRE_FALSE(sent.empty());
    CHECK(std::find(sent.begin(), sent.end(), "sampling.set 5 8 0") != sent.end()); // MANUAL
    CHECK(sent.back() == "sampling.set 5 9 0"); // TRACK CYCLE
}

TEST_CASE("sampling live: SHIFT with knob 2 edits REC START without changing REC LENGTH", "[snapshot][sampling][live]")
{
    gui::screens::SamplingView sampling;
    LiveFixture fx;
    fx.views["sampling"] = &sampling;
    fx.echo = &sampling;
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    CHECK(fx.drew("4 BEATS"));
    CHECK(fx.drew("START FOLLOW"));
    fx.take();

    fx.input(hal::Control::Shift, hal::ControlEvent::Kind::Press);
    CHECK(fx.drew("REC START"));
    fx.input(hal::Control::Knob2, hal::ControlEvent::Kind::Turn, 1);
    CHECK(fx.drew("FREE"));
    const auto setting = std::to_string(gui::screens::kLiveStart);
    CHECK(fx.take() == std::vector<std::string> {"sampling.set " + setting + " 1 0"});
    fx.input(hal::Control::Shift, hal::ControlEvent::Kind::Release);
    CHECK(fx.drew("4 BEATS"));
    CHECK(fx.drew("START FREE"));

    const auto column = gui::layout::column(1);
    fx.tap(column.x + column.w / 2, column.y + column.h / 2);
    CHECK(fx.drew("REC START"));
    CHECK(fx.drew("BAR 1"));
    for (int n = 0; n < 3; ++n)
        fx.input(hal::Control::Selector, hal::ControlEvent::Kind::Turn, 1);
    fx.input(hal::Control::SelectorPush, hal::ControlEvent::Kind::Press);
    CHECK(fx.take() == std::vector<std::string> {"sampling.set " + setting + " 4 0"});
    CHECK(fx.drew("4 BEATS"));
    CHECK(fx.drew("START BAR 1"));
}

TEST_CASE("sampling live: the tracks view is the stock unit's: an empty SAMPLE track is framed red with the REC "
          "LENGTH's bar, RECORDABLE under a beat and at MANUAL; an unsaved take's name is red",
          "[snapshot][sampling][live]")
{
    gui::screens::SamplingView sampling;
    sampling.unsaved = 1u << 4; // track 5's sample is an unsaved take
    LiveFixture fx;
    fx.views["sampling"] = &sampling;
    fx.echo = &sampling;
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    const auto& p = fx.palette();
    const auto dim = gui::theme::withOpacity(p.rec, 0.6f);
    // homeTracks: 1, 2, 3, 5, 6 have samples, 10 is MIDI, 11 THRU; the other nine are empty SAMPLE tracks.
    constexpr int kEmpty = 9;
    CHECK(fx.strokes(p.rec, 2) == kEmpty);  // the red frames
    CHECK(fx.strokes(p.text1, 2) == 1);     // the screen's track (track 1 on entry)
    CHECK(fx.strokes(dim, 1.5f) == kEmpty); // 4 BEATS: a bar each …
    CHECK(fx.fills(dim, 1.5f) == 3 * kEmpty); // … with a tick a beat
    CHECK_FALSE(fx.drew("RECORDABLE"));
    CHECK(fx.inkOf("Beat_120bpm_2bar") == p.rec);
    CHECK(fx.inkOf("Kick_01") == p.text1);
    CHECK(fx.drew("M.TMP")); // a SAMPLE track's TIME STRETCH; another kind's type
    CHECK(fx.drew("MIDI"));
    fx.input(hal::Control::Knob2, hal::ControlEvent::Kind::Turn, 1); // 8 BEATS: a tick a bar
    CHECK(fx.strokes(dim, 1.5f) == kEmpty);
    CHECK(fx.fills(dim, 1.5f) == kEmpty);
    fx.input(hal::Control::Knob2, hal::ControlEvent::Kind::Turn, 1); // 16 BEATS
    CHECK(fx.fills(dim, 1.5f) == 3 * kEmpty);
    fx.input(hal::Control::Knob2, hal::ControlEvent::Kind::Turn, -3); // 2 BEATS
    CHECK(fx.fills(dim, 1.5f) == kEmpty);
    fx.input(hal::Control::Knob2, hal::ControlEvent::Kind::Turn, -1); // 1 BEAT: the bar alone
    CHECK(fx.strokes(dim, 1.5f) == kEmpty);
    CHECK(fx.fills(dim, 1.5f) == 0);
    fx.input(hal::Control::Knob2, hal::ControlEvent::Kind::Turn, -1); // 1/2 BEAT
    CHECK(fx.count("RECORDABLE") == kEmpty);
    CHECK(fx.strokes(dim, 1.5f) == 0);
    fx.input(hal::Control::Knob2, hal::ControlEvent::Kind::Turn, 10); // MANUAL
    CHECK(fx.count("RECORDABLE") == kEmpty);
    CHECK(fx.strokes(p.rec, 2) == kEmpty);
}

TEST_CASE("sampling live: the take's tile fills its bar while it records and blinks it while armed; MANUAL reads "
          "RECORDING",
          "[snapshot][sampling][live]")
{
    using base::capture::LiveState;
    base::capture::CaptureHub hub;
    REQUIRE(hub.ring.allocate(1 << 16));
    const std::vector<float> x(4000, 0.1f);
    for (int c = 0; c < 10; ++c)
        hub.ring.write(x.data(), x.data(), static_cast<int>(x.size()));
    gui::screens::SamplingView sampling;
    sampling.hub = &hub;
    LiveFixture fx;
    fx.views["sampling"] = &sampling;
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    const auto& p = fx.palette();
    const auto bar = tileOf(4);
    const float barW = bar.w - 20;
    hub.status.lane(3).liveScene = 0;
    hub.status.lane(3).liveState = static_cast<std::int32_t>(LiveState::Armed);
    fx.settle(); // now on a whole second: the blink's lit half
    CHECK(fx.strokes(p.rec, 1.5f) == 1); // the armed tile's bar, lit
    hub.status.lane(3).next.at = base::capture::LiveWindow::kMissingBar;
    fx.settle();
    CHECK(fx.drew("BAR NOT IN PATTERN"));
    fx.now += 500;
    fx.dl.clear();
    fx.shell->frame(fx.dl, fx.now);
    CHECK(fx.strokes(p.rec, 1.5f) == 0); // … and dark
    CHECK(fx.strokes(gui::theme::withOpacity(p.rec, 0.25f), 1.5f) == 1);
    // Recording 4 BEATS, half of it written: the bar is half red.
    hub.status.lane(3).liveStart = hub.ring.head() - 20000;
    hub.status.lane(3).liveLength = 40000;
    hub.status.lane(3).liveBars = 1.0f;
    hub.status.lane(3).liveState = static_cast<std::int32_t>(LiveState::Recording);
    fx.settle();
    CHECK(fx.fills(p.rec, barW * 0.5f) == 1);
    CHECK_FALSE(fx.drew("RECORDING"));
    CHECK(fx.drew("\xE2\x97\x8F REC 0.5 / 1 BAR"));
    // The transport is stopped (a pad's take starts at once): the ring strip runs while the take records.
    for (int c = 0; c < 3; ++c)
        hub.ring.write(x.data(), x.data(), static_cast<int>(x.size()));
    fx.settle();
    CHECK(fx.fills(p.rec, barW * 0.8f) == 1);
    CHECK(fx.drew("\xE2\x97\x8F REC 0.8 / 1 BAR"));
    // MANUAL (no length in bars yet): RECORDING in red.
    hub.status.lane(3).liveBars = 0.0f;
    fx.settle();
    CHECK(fx.inkOf("RECORDING") == p.rec);
    // Ended by hand, on its way to the PATTERN QUANTIZE boundary: STOPPING, blinking.
    hub.status.lane(3).liveStopping = 1;
    fx.now += 500; // the blink's lit half again
    fx.settle();
    CHECK_FALSE(fx.drew("RECORDING"));
    CHECK(fx.inkOf("STOPPING") == p.rec);
    fx.now += 500;
    fx.dl.clear();
    fx.shell->frame(fx.dl, fx.now);
    CHECK(fx.inkOf("STOPPING") == gui::theme::withOpacity(p.rec, 0.25f));
    hub.status.lane(3).liveStopping = 0;
    fx.settle();
    // Another scene's take is not this scene's tile.
    hub.status.lane(3).liveScene = 1;
    fx.settle();
    CHECK_FALSE(fx.drew("RECORDING"));
}

TEST_CASE("sampling live: takes on two tracks at once each fill their own tile's bar", "[snapshot][sampling][live]")
{
    using base::capture::LiveState;
    base::capture::CaptureHub hub;
    REQUIRE(hub.ring.allocate(1 << 16));
    const std::vector<float> x(4000, 0.1f);
    for (int c = 0; c < 10; ++c)
        hub.ring.write(x.data(), x.data(), static_cast<int>(x.size()));
    gui::screens::SamplingView sampling;
    sampling.hub = &hub;
    LiveFixture fx;
    fx.views["sampling"] = &sampling;
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    const auto& p = fx.palette();
    const float barW = tileOf(12).w - 20;
    for (const auto& [t, written] : {std::pair {11, 20000}, std::pair {12, 10000}}) // tracks 12 and 13
    {
        auto& l = hub.status.lane(t);
        l.liveScene = 0;
        l.liveStart = hub.ring.head() - written;
        l.liveLength = 40000;
        l.liveBars = 1.0f;
        l.liveState = static_cast<std::int32_t>(LiveState::Recording);
    }
    fx.settle();
    CHECK(fx.fills(p.rec, barW * 0.5f) == 1);  // track 12: half
    CHECK(fx.fills(p.rec, barW * 0.25f) == 1); // track 13: a quarter
    hub.status.lane(12).liveState = static_cast<std::int32_t>(LiveState::Idle); // track 13 stopped
    fx.settle();
    CHECK(fx.fills(p.rec, barW * 0.5f) == 1);
    CHECK(fx.fills(p.rec, barW * 0.25f) == 0);
}

TEST_CASE("sampling live: a tap picks a tile; the framed tile's tap or the push opens its waveform, BACK or the push "
          "return; the waveform's arrows and the selector step the TRACK",
          "[snapshot][sampling][live]")
{
    using V = std::vector<std::string>;
    gui::WaveOverview overview;
    gui::screens::SampleViews samples;
    samples.tracks[3] = {&overview, 44100, 44100, "bpm120_4beat_0"};
    LiveFixture fx;
    fx.views["samples"] = &samples;
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    fx.take();
    const auto t4 = tileOf(4);
    fx.tap(t4.x + t4.w / 2, t4.y + t4.h / 2);
    CHECK(fx.take() == V {"sampling.set 4 3 0"});
    CHECK_FALSE(fx.drew("NORMALIZE"));
    fx.tap(t4.x + t4.w / 2, t4.y + t4.h / 2); // the framed tile: its waveform
    CHECK(fx.take().empty());
    CHECK(fx.drew("NORMALIZE"));
    CHECK(fx.drew("SAVE ALL LIVE TAKES"));
    CHECK(fx.drew("TRACK"));
    CHECK_FALSE(fx.drew("NO SAMPLE"));
    fx.tap(1120 + 32, 152 + 20); // >>
    CHECK(fx.take() == V {"sampling.set 4 4 0"});
    CHECK(fx.drew("NO SAMPLE")); // track 5 in the samples view: none
    fx.tap(968 + 32, 152 + 20); // <<
    CHECK(fx.take() == V {"sampling.set 4 3 0"});
    fx.input(hal::Control::Back, hal::ControlEvent::Kind::Press); // BACK: the tracks, still LIVE SAMPLING
    CHECK(fx.shell->focus().screen == "sampling.live");
    CHECK_FALSE(fx.drew("NORMALIZE"));
    fx.input(hal::Control::SelectorPush, hal::ControlEvent::Kind::Press);
    CHECK(fx.drew("NORMALIZE"));
    fx.input(hal::Control::SelectorPush, hal::ControlEvent::Kind::Press);
    CHECK_FALSE(fx.drew("NORMALIZE"));
    fx.input(hal::Control::Selector, hal::ControlEvent::Kind::Turn, -4); // 4 → 16, wrapping
    CHECK(fx.take() == V {"sampling.set 4 15 0"});
    fx.input(hal::Control::Back, hal::ControlEvent::Kind::Press); // BACK in the tracks view leaves the screen
    CHECK(fx.shell->focus().screen != "sampling.live");
}

namespace
{
// The waveform's columns (fills 1.8 wide, SP-16 CLASSIC's): each one's centre line and height.
struct Column
{
    float centre, height;
};
std::vector<Column> columnsOf(const gui::DrawList& dl)
{
    std::vector<Column> out;
    for (const auto& c : dl.commands())
        if (c.op == DrawCmd::Op::Fill && std::abs(c.rect.w - 1.8f) < 0.01f && c.rect.h > 2.0f)
            out.push_back({c.rect.y + c.rect.h / 2, c.rect.h});
    return out;
}
} // namespace

TEST_CASE("sampling live: the waveform view asks for its track's channels; a stereo sample's are drawn apart, L over "
          "R, each in half the band; a mono one in one lane",
          "[snapshot][sampling][live]")
{
    // One level of 64 bins each: the mixed overview and the two sides, L louder than R.
    std::vector<float> loudMin(64, -0.8f), loudMax(64, 0.8f), quietMin(64, -0.2f), quietMax(64, 0.2f);
    const std::array loud {gui::WaveOverview::Level {loudMin.data(), loudMax.data(), 64, 44100.0 / 64}};
    const std::array quiet {gui::WaveOverview::Level {quietMin.data(), quietMax.data(), 64, 44100.0 / 64}};
    const gui::WaveOverview mixed {.levels = loud, .frames = 44100, .channels = 1};
    const gui::WaveOverview left {.levels = loud, .frames = 44100, .channels = 1};
    const gui::WaveOverview right {.levels = quiet, .frames = 44100, .channels = 1};
    gui::screens::SampleViews samples;
    samples.tracks[3] = {&mixed, 44100, 44100, "bpm120_4beat_0", 1.0, {&left, &right}}; // stereo, its sides built
    samples.tracks[4] = {&mixed, 44100, 44100, "bpm120_4beat_1"};                  // mono
    LiveFixture fx;
    fx.views["samples"] = &samples;
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    CHECK(fx.requests.empty()); // the tracks view asks for nothing
    const auto t4 = tileOf(4);
    fx.tap(t4.x + t4.w / 2, t4.y + t4.h / 2);
    fx.tap(t4.x + t4.w / 2, t4.y + t4.h / 2); // the framed tile: its waveform
    CHECK(fx.requests == std::vector<std::string> {"samples.channels 4 0 0"});
    CHECK(fx.count("R") == 1);
    auto cols = columnsOf(fx.dl);
    REQUIRE(cols.size() > 100);
    const auto byCentre = [](const Column& a, const Column& b) { return a.centre < b.centre; };
    const float topCentre = std::min_element(cols.begin(), cols.end(), byCentre)->centre;
    const float bottomCentre = std::max_element(cols.begin(), cols.end(), byCentre)->centre;
    const float laneH = bottomCentre - topCentre; // the band is 296 tall: two lanes of 148
    CHECK(laneH == Catch::Approx(148.0f).margin(0.5f));
    int upper = 0, lower = 0;
    for (const auto& c : cols)
    {
        const bool isUpper = std::abs(c.centre - topCentre) < 0.5f;
        CHECK((isUpper || std::abs(c.centre - bottomCentre) < 0.5f)); // on one of the two centre lines
        // L (0.8) fills 0.8 of its lane's half height (× 0.92), R (0.2) a quarter of that.
        const float want = (isUpper ? 0.8f : 0.2f) * laneH * 0.92f + 1.8f;
        CHECK(c.height == Catch::Approx(want).margin(0.5f));
        (isUpper ? upper : lower) += 1;
    }
    CHECK(upper == lower);

    fx.tap(1120 + 32, 152 + 20); // >>: track 5's, mono
    CHECK(fx.requests.back() == "samples.channels 5 0 0");
    CHECK(fx.count("R") == 0);
    cols = columnsOf(fx.dl);
    REQUIRE(cols.size() > 100);
    for (const auto& c : cols) // one lane: the whole band
    {
        CHECK(c.centre == Catch::Approx(topCentre + laneH / 2).margin(0.5f));
        CHECK(c.height == Catch::Approx(0.8f * 2 * laneH * 0.92f + 1.8f).margin(0.5f));
    }
    fx.input(hal::Control::Back, hal::ControlEvent::Kind::Press); // the tracks
    fx.input(hal::Control::Back, hal::ControlEvent::Kind::Press); // leaves the screen: the request ends
    REQUIRE(fx.shell->focus().screen != "sampling.live");
    CHECK(fx.requests.back() == "samples.channels 0 0 0");
}

TEST_CASE("sampling live: SAVE and UNLOAD are the screen's track's, at once, as on the stock unit",
          "[snapshot][sampling][live]")
{
    using V = std::vector<std::string>;
    gui::screens::SamplingView sampling;
    sampling.unsaved = 1u << 2; // track 3 plays an unsaved take
    gui::WaveOverview overview;
    gui::screens::SampleViews samples;
    samples.tracks[2] = {&overview, 44100, 44100, "bpm120_4beat_0"};
    LiveFixture fx;
    fx.views["sampling"] = &sampling;
    fx.echo = &sampling;
    fx.views["samples"] = &samples;
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    fx.pad(3);
    fx.take();
    fx.tapRail(4); // SAVE: no name asked, no list
    CHECK(fx.take() == V {"live.saveTrack 0 2 0"});
    CHECK(fx.shell->popupDepth() == 0);
    fx.tapRail(3); // UNLOAD
    CHECK(fx.take() == V {"live.unloadTrack 0 2 0"});
    fx.pad(2); // a saved sample: UNLOAD, not SAVE
    fx.take();
    fx.tapRail(4);
    CHECK(fx.take().empty());
    fx.tapRail(3);
    CHECK(fx.take() == V {"live.unloadTrack 0 1 0"});
    fx.input(hal::Control::Knob1, hal::ControlEvent::Kind::Turn, 2); // track 4: empty, nothing to save or unload
    fx.take();
    fx.tapRail(4);
    fx.tapRail(3);
    CHECK(fx.take().empty());
    fx.input(hal::Control::Knob1, hal::ControlEvent::Kind::Turn, 6); // track 10: MIDI
    fx.take();
    fx.tapRail(3);
    CHECK(fx.take().empty());
}

TEST_CASE("sampling live: INPUT MONITOR starts OFF and knob 6 turns it; SHIFT + knob 6 is MONITOR LEVEL",
          "[snapshot][sampling][live]")
{
    using V = std::vector<std::string>;
    LiveFixture fx;
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    CHECK(fx.drew("INPUT MONITOR"));
    fx.take();
    const int off = fx.count("OFF"), on = fx.count("ON"); // INPUT MONITOR's readout among the others
    fx.input(hal::Control::Knob6, hal::ControlEvent::Kind::Turn, 1);
    CHECK(fx.take() == V {"sampling.set 9 1 0"});
    CHECK(fx.count("OFF") < off); // it read OFF, and now ON
    CHECK(fx.count("ON") > on);
    const float level = fx.values.get("project.monitorVolume", 0);
    fx.input(hal::Control::Shift, hal::ControlEvent::Kind::Press);
    fx.input(hal::Control::Knob6, hal::ControlEvent::Kind::Turn, -3);
    fx.input(hal::Control::Shift, hal::ControlEvent::Kind::Release);
    CHECK(fx.take().empty()); // INPUT MONITOR stays
    CHECK(fx.values.get("project.monitorVolume", 0) < level);
}
