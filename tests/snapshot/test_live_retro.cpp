// LIVE SAMPLING's RETRO (live.retro, knob 5): the ring view draws the pending take as the REC LENGTH that ends at the
// engine's next boundary (CaptureStatus liveNextAt / liveNextLength: PATTERN QUANTIZE's, not simply the next bar),
// behind NOW, with a RETRO tag while it is on; off, the take starts there, ahead of NOW, and there is no tag. Its
// caption and the REC IN countdown follow the same window, 8 BARS included. A RETRO take whose window began before the
// ring (start < 0) still draws its region; armed while the transport is stopped at the top, the chip says the window
// ENDS WITH PLAY, paused or counting in it counts down, and the pending take stays put while the ring moves on;
// counting in, it never says WITH PLAY. Lengths are the engine's bars (BAR up to one, BARS above), a bar is the tempo
// the screen passes (the view's: a followed source's as the BPM readout shows it). The screen passes the status on to
// the view, in its strip under the track tiles. Knob 5's RETRO / OFF in the screen itself is in its reference frame
// (test_sampling_live.cpp); the SOURCE lock while the track's take is armed is in test_source_popup.cpp.
#include "snapshot/Fixture.h"

#include "gui/screens/sampling/SamplingView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/RingView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace
{
using gui::DrawCmd;

struct Drawn
{
    float x0 = 0, x1 = 0; // the pending take region
    int regions = 0;
    bool tag = false;
    std::vector<std::string> texts;
    bool drew(std::string_view t) const { return std::find(texts.begin(), texts.end(), t) != texts.end(); }
};

constexpr std::int64_t kHead = 120 * 2520; // the ring frames written (NOW)

// The ring view at 120 BPM (one bar = 88,200 frames = 105 lpx), NOW half a bar past a bar line. takeStart /
// takeLength: the take window the status reports (ring frames; the ring holds kHead frames); nextAhead / nextLength:
// the engine's next window (its boundary from NOW, and the REC LENGTH; by default the next bar and 1 BAR). nextBars /
// takeBars: the lengths in bars the engine publishes (liveNextBars, liveBars); by default the frames at 120 BPM.
Drawn draw(bool retro, base::capture::LiveState state, bool playing = true, std::int64_t takeStart = -1,
           std::int64_t takeLength = 0, std::int64_t nextAhead = 44100, std::int64_t nextLength = 88200,
           float nextBars = -1, float takeBars = -1, double bpm = 120, bool completed = false)
{
    base::capture::CaptureRing ring;
    REQUIRE(ring.allocate(1 << 19));
    const std::vector<float> x(2520, 0.1f);
    for (int c = 0; c < 120; ++c)
        ring.write(x.data(), x.data(), static_cast<int>(x.size()));
    gui::RingView view;
    gui::LiveSamplingFeed feed;
    feed.ring = &ring;
    feed.playing = playing;
    feed.bpm = bpm;
    feed.ppq = 2.0; // bar 1, beat 3
    feed.nextAt = kHead + nextAhead;
    feed.nextCompleted = completed;
    feed.nextLength = nextLength;
    feed.state = static_cast<int>(state);
    feed.retro = retro;
    feed.takeStart = takeStart;
    feed.takeLength = takeLength;
    feed.nextBars = nextBars >= 0 ? nextBars : static_cast<float>(nextLength) / 88200.0f;
    feed.takeBars = takeBars >= 0 ? takeBars : static_cast<float>(takeLength) / 88200.0f;
    view.setFeed(feed);
    view.update();
    REQUIRE(view.framesPerColumn() == Catch::Approx(2520.0 * 120.0 / bpm));
    gui::FocusState focus;
    const gui::TextMeasure measure = &snapshot::measure;
    const auto& p = gui::theme::palette(gui::theme::Skin::Dark);
    gui::UiContext ctx {p, measure, 0, focus};
    gui::DrawList dl;
    view.build(dl, ctx);
    Drawn d;
    const auto region = gui::theme::withOpacity(p.rec, 0.12f);
    for (const auto& c : dl.commands())
    {
        if (c.op == DrawCmd::Op::Fill && c.argb == region)
        {
            ++d.regions;
            d.x0 = c.rect.x;
            d.x1 = c.rect.x + c.rect.w;
        }
        if (c.op == DrawCmd::Op::Text)
            d.texts.emplace_back(dl.textOf(c));
        if (c.op == DrawCmd::Op::Text && dl.textOf(c) == "RETRO")
            d.tag = true;
    }
    return d;
}
} // namespace

TEST_CASE("live retro: RETRO draws the pending take behind NOW, ending at the next bar, with a RETRO tag",
          "[snapshot][live]")
{
    using base::capture::LiveState;
    constexpr float kNowX = 336 + 630, kBarPx = 105;
    const auto state = GENERATE(LiveState::Idle, LiveState::Armed);
    INFO("state " << static_cast<int>(state));
    const auto ahead = draw(false, state), behind = draw(true, state);
    REQUIRE(ahead.regions == 1);
    REQUIRE(behind.regions == 1);
    CHECK(ahead.x0 == Catch::Approx(kNowX + kBarPx / 2).margin(0.5)); // the next bar
    CHECK(ahead.x1 - ahead.x0 == Catch::Approx(kBarPx).margin(0.5));
    CHECK(behind.x1 == Catch::Approx(ahead.x0).margin(0.01)); // ends where a forward take would start
    CHECK(behind.x1 - behind.x0 == Catch::Approx(kBarPx).margin(0.5)); // the same REC LENGTH, already played
    CHECK(behind.x0 < kNowX);
    CHECK(behind.tag);
    CHECK_FALSE(ahead.tag);
}

TEST_CASE("live retro: the latest completed section stays available after a take and on pause", "[snapshot][live]")
{
    using base::capture::LiveState;
    const auto pending = draw(true, LiveState::Idle, true, -1, 0, -44100, 88200, 1.0f, -1, 120, true);
    const auto afterTake =
        draw(true, LiveState::Done, true, kHead - 3 * 88200, 88200, -44100, 88200, 1.0f, 1.0f, 120, true);
    const auto paused = draw(true, LiveState::Armed, false, -1, 0, -44100, 88200, 1.0f, -1, 120, true);
    REQUIRE(pending.regions == 1);
    CHECK(afterTake.regions == 1);
    CHECK(afterTake.x0 == pending.x0);
    CHECK(afterTake.x1 == pending.x1);
    CHECK(paused.regions == 1);
    CHECK(paused.x0 == pending.x0);
    CHECK(paused.x1 == pending.x1);
    CHECK_FALSE(paused.drew("ENDS WITH PLAY"));
    CHECK_FALSE(paused.drew("REC IN 0.0 BAR"));
}

TEST_CASE("live retro: a RETRO take that began before the ring still draws its region; stopped, RETRO ends with PLAY",
          "[snapshot][live]")
{
    using base::capture::LiveState;
    constexpr double kNowX = 336 + 630;
    constexpr double kLpxPerFrame = 3.0 / 2520.0;
    // Done: the bar that ended 2.65 bars ago began 20,000 frames before the ring's first frame.
    const std::int64_t head = kHead, start = -20000, length = 88200;
    const auto done = draw(true, LiveState::Done, true, start, length);
    REQUIRE(done.regions == 1);
    CHECK(done.x0 == Catch::Approx(kNowX + static_cast<double>(start - head) * kLpxPerFrame).margin(0.5));
    CHECK(done.x1 == Catch::Approx(kNowX + static_cast<double>(start + length - head) * kLpxPerFrame).margin(0.5));
    // Stopped at the top and armed: the boundary is PLAY's first frame (the head + LINE IN's latency). A forward take
    // starts with PLAY; a RETRO take is the REC LENGTH that ends there.
    CHECK(draw(false, LiveState::Armed, false, -1, 0, 64).drew("STARTS WITH PLAY"));
    CHECK(draw(false, LiveState::Idle, false, -1, 0, 64).drew("STARTS WITH PLAY"));
    const auto retro = draw(true, LiveState::Armed, false, -1, 0, 64);
    CHECK(retro.drew("ENDS WITH PLAY"));
    CHECK_FALSE(retro.drew("STARTS WITH PLAY"));
    // Paused half a bar before a bar line, or counting in: the boundary is ahead of the frozen NOW, and the chip
    // counts down to it as while playing.
    for (const bool r : {false, true})
    {
        CAPTURE(r);
        const auto paused = draw(r, LiveState::Armed, false);
        CHECK(paused.drew("REC IN 0.5 BAR"));
        CHECK_FALSE(paused.drew("STARTS WITH PLAY"));
        CHECK_FALSE(paused.drew("ENDS WITH PLAY"));
    }
}

TEST_CASE("live retro: the pending take is where the engine's next boundary puts it, 8 BARS included, not the next bar",
          "[snapshot][live]")
{
    using base::capture::LiveState;
    constexpr float kNowX = 336 + 630, kBarPx = 105, kLeft = 336, kRight = 336 + 840;
    // PATTERN QUANTIZE PATTERN: the boundary is the pass end, a bar and a half away, and the take 8 bars.
    const auto ahead = draw(false, LiveState::Armed, true, -1, 0, 132300, 8 * 88200);
    const auto behind = draw(true, LiveState::Armed, true, -1, 0, 132300, 8 * 88200);
    REQUIRE(ahead.regions == 1);
    REQUIRE(behind.regions == 1);
    CHECK(ahead.x0 == Catch::Approx(kNowX + 1.5f * kBarPx).margin(0.5));
    CHECK(ahead.x1 == Catch::Approx(kRight).margin(0.5)); // the rest is past the view's two bars ahead
    CHECK(behind.x1 == Catch::Approx(kNowX + 1.5f * kBarPx).margin(0.5));
    CHECK(behind.x0 == Catch::Approx(kLeft).margin(0.5)); // 8 bars reach back past the view's six
    for (const auto& d : {ahead, behind})
    {
        CHECK(d.drew("8 BARS"));
        CHECK(d.drew("REC IN 1.5 BARS"));
    }
    // One bar or less, as printed, is BAR: 1.04 prints 1.0.
    CHECK(draw(false, LiveState::Armed, true, -1, 0, 88200).drew("REC IN 1.0 BAR"));
    CHECK(draw(false, LiveState::Armed, true, -1, 0, 91728).drew("REC IN 1.0 BAR"));
    CHECK(draw(false, LiveState::Armed, true, -1, 0, 105840).drew("REC IN 1.2 BARS"));
    // Recording: the chip counts against the take's own length.
    CHECK(draw(false, LiveState::Recording, true, kHead - 44100, 8 * 88200).drew("\xE2\x97\x8F REC 0.5 / 8 BARS"));
    // A window the engine halved (8 BARS below 30 BPM) is captioned as what it records.
    CHECK(draw(false, LiveState::Idle, true, -1, 0, 44100, 4 * 88200).drew("4 BARS"));
    // No window yet (no block since the ring started) or MANUAL: no pending region.
    CHECK(draw(false, LiveState::Idle, true, -1, 0, 44100, 0).regions == 0);
    CHECK(draw(false, LiveState::Idle, true, -1, 0, -1 - kHead, 88200).regions == 0); // liveNextAt −1
}

TEST_CASE("live retro: a bar is the tempo the screen passes (the engine's); lengths are captioned in the engine's bars",
          "[snapshot][live]")
{
    using base::capture::LiveState;
    constexpr float kNowX = 336 + 630, kBarPx = 105;
    // Following a 100 BPM MIDI clock with the project at 120: 1 BAR is 105,840 frames, one bar of the view at 100 BPM,
    // and the boundary 44,100 frames away is 0.42 of it.
    const auto clock = draw(false, LiveState::Armed, true, -1, 0, 44100, 105840, 1.0f, -1, 100.0);
    REQUIRE(clock.regions == 1);
    CHECK(clock.x0 == Catch::Approx(kNowX + 44100.0f / 105840.0f * kBarPx).margin(0.5));
    CHECK(clock.x1 - clock.x0 == Catch::Approx(kBarPx).margin(0.5));
    CHECK(clock.drew("1 BAR"));
    CHECK_FALSE(clock.drew("1 BARS"));
    CHECK(clock.drew("REC IN 0.4 BAR"));
    // A take recording under a +3 % nudge that has since ended (the view back at 120): 8 bars of the take's own, half
    // of them done.
    const std::int64_t length = 8 * 85631; // 8 bars at 123.6 BPM
    CHECK(draw(false, LiveState::Recording, true, kHead - length / 2, length, 44100, 88200, 1.0f, 8.0f)
              .drew("\xE2\x97\x8F REC 4.0 / 8 BARS"));
    // One bar (or less) is a BAR; MANUAL counts the bars so far, BAR up to 1.0 as printed.
    CHECK(draw(false, LiveState::Recording, true, kHead - 44100, 88200, 44100, 88200, 1.0f, 1.0f)
              .drew("\xE2\x97\x8F REC 0.5 / 1 BAR"));
    CHECK(draw(false, LiveState::Recording, true, kHead - 26460, 44100, 44100, 88200, 1.0f, 0.5f)
              .drew("\xE2\x97\x8F REC 0.3 / 0.5 BAR"));
    CHECK(draw(false, LiveState::Recording, true, kHead - 88200, 2822400, 44100, 88200, 1.0f, 0.0f)
              .drew("\xE2\x97\x8F REC 1.0 BAR"));
    CHECK(draw(false, LiveState::Recording, true, kHead - 91728, 2822400, 44100, 88200, 1.0f, 0.0f)
              .drew("\xE2\x97\x8F REC 1.0 BAR")); // 1.04 bars, printed 1.0
    CHECK(draw(false, LiveState::Recording, true, kHead - 132300, 2822400, 44100, 88200, 1.0f, 0.0f)
              .drew("\xE2\x97\x8F REC 1.5 BARS"));
}

TEST_CASE("live retro: stopped, the pending take stays where it is while the ring and the engine's boundary move on; "
          "counting in, it slides to NOW", "[snapshot][live]")
{
    using base::capture::LiveState;
    constexpr double kNowX = 336 + 630, kLpxPerFrame = 3.0 / 2520.0, kBarPx = 105;
    const bool retro = GENERATE(false, true);
    CAPTURE(retro);
    base::capture::CaptureRing ring;
    REQUIRE(ring.allocate(1 << 20));
    const std::vector<float> x(2520, 0.1f);
    for (int c = 0; c < 120; ++c)
        ring.write(x.data(), x.data(), static_cast<int>(x.size()));
    gui::RingView view;
    gui::LiveSamplingFeed feed;
    feed.ring = &ring;
    feed.bpm = 120;
    feed.ppq = 2.0;
    feed.state = static_cast<int>(LiveState::Armed);
    feed.retro = retro;
    feed.nextLength = 88200;
    feed.nextBars = 1;
    gui::FocusState focus;
    const gui::TextMeasure measure = &snapshot::measure;
    const auto& p = gui::theme::palette(gui::theme::Skin::Dark);
    gui::UiContext ctx {p, measure, 0, focus};
    struct Seen
    {
        float x = 0; // the pending region's left edge
        std::vector<std::string> texts;
        bool drew(std::string_view t) const { return std::find(texts.begin(), texts.end(), t) != texts.end(); }
    };
    const auto seen = [&] {
        gui::DrawList dl;
        view.build(dl, ctx);
        Seen s;
        int regions = 0;
        for (const auto& c : dl.commands())
        {
            if (c.op == DrawCmd::Op::Fill && c.argb == gui::theme::withOpacity(p.rec, 0.12f))
            {
                ++regions;
                s.x = c.rect.x;
            }
            if (c.op == DrawCmd::Op::Text)
                s.texts.emplace_back(dl.textOf(c));
        }
        REQUIRE(regions == 1);
        return s;
    };
    // The region's left edge for a boundary `ahead` frames past the frozen NOW (RETRO: the bar that ends there).
    const auto edge = [&](double ahead) { return kNowX + ahead * kLpxPerFrame - (retro ? kBarPx : 0.0); };
    // Playing, then STOP at the top: the engine's boundary is PLAY's first frame, the head (+ the input latency).
    feed.playing = true;
    feed.nextAt = kHead + 44100;
    view.setFeed(feed);
    view.update();
    CHECK(seen().x == Catch::Approx(edge(44100)).margin(0.01));
    feed.playing = false;
    feed.nextAt = kHead + 64;
    view.setFeed(feed);
    view.update();
    const auto stopped = seen();
    CHECK(stopped.x == Catch::Approx(edge(64)).margin(0.01));
    CHECK(stopped.drew(retro ? "ENDS WITH PLAY" : "STARTS WITH PLAY"));
    // Two bars later, still stopped: the ring and the boundary have both moved on two bars; the view has not.
    for (int c = 0; c < 70; ++c)
        ring.write(x.data(), x.data(), static_cast<int>(x.size()));
    feed.nextAt = kHead + 70 * 2520 + 64;
    view.setFeed(feed);
    view.update();
    CHECK(seen().x == Catch::Approx(stopped.x).margin(0.01));
    CHECK(view.nowFrame() == kHead);
    // PLAY with a one-bar count-in: PPQ 0 is a bar past the head; half a bar into the count-in, half a bar. The view is
    // still frozen (not playing), and the pending take slides towards its NOW, the chip counting down.
    feed.ppq = -4.0;
    feed.nextAt = ring.head() + 88200 + 64;
    view.setFeed(feed);
    view.update();
    const auto counting = seen();
    CHECK(counting.x == Catch::Approx(edge(88200 + 64)).margin(0.01));
    CHECK(counting.drew("REC IN 1.0 BAR"));
    for (int c = 0; c < 35; ++c)
        ring.write(x.data(), x.data(), 1260);
    view.update();
    const auto half = seen();
    CHECK(half.x == Catch::Approx(edge(44100 + 64)).margin(0.01));
    CHECK(half.drew("REC IN 0.5 BAR"));
    CHECK(view.nowFrame() == kHead);
    // The count-in's last 64th of a bar: still counting down (0.0), not WITH PLAY, which is for a transport stopped at
    // the top.
    for (int c = 0; c < 34; ++c)
        ring.write(x.data(), x.data(), 1260);
    ring.write(x.data(), x.data(), 1260 - 64);
    feed.ppq = -0.01;
    view.setFeed(feed);
    view.update();
    const auto last = seen();
    CHECK(last.x == Catch::Approx(edge(64 + 64)).margin(0.01));
    CHECK(last.drew("REC IN 0.0 BAR"));
    CHECK_FALSE(last.drew(retro ? "ENDS WITH PLAY" : "STARTS WITH PLAY"));
}

TEST_CASE("live retro: LIVE SAMPLING draws the pending take from the capture status, at the view's tempo",
          "[snapshot][live]")
{
    base::capture::CaptureHub hub; // before the fixture: the screen's teardown still reads the view
    gui::screens::SamplingView sampling;
    snapshot::ShellFixture fx;
    REQUIRE(hub.ring.allocate(1 << 20));
    const std::vector<float> x(2520, 0.1f);
    for (int c = 0; c < 120; ++c)
        hub.ring.write(x.data(), x.data(), static_cast<int>(x.size()));
    sampling.hub = &hub;
    sampling.bpm = 100; // the view's tempo: one bar is 105,840 frames
    sampling.ppq = 2.0;
    sampling.playing = true;
    fx.views["sampling"] = &sampling;
    constexpr float kNowX = 336 + 630, kBarPx = 105;
    const auto region = gui::theme::withOpacity(gui::theme::palette(fx.shell->state().skin).rec, 0.12f);
    struct Seen
    {
        int regions = 0;
        float x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        std::vector<std::string> texts;
        bool drew(std::string_view t) const { return std::find(texts.begin(), texts.end(), t) != texts.end(); }
    };
    const auto seen = [&] {
        const auto& dl = fx.settle();
        Seen s;
        for (const auto& c : dl.commands())
        {
            if (c.op == DrawCmd::Op::Fill && c.argb == region)
            {
                ++s.regions;
                s.x0 = c.rect.x;
                s.x1 = c.rect.x + c.rect.w;
                s.y0 = c.rect.y;
                s.y1 = c.rect.y + c.rect.h;
            }
            if (c.op == DrawCmd::Op::Text)
                s.texts.emplace_back(dl.textOf(c));
        }
        return s;
    };
    hub.status.lane(0).liveState.store(static_cast<std::int32_t>(base::capture::LiveState::Idle));
    hub.status.liveNextAt.store(kHead + 26460); // a beat away at 100 (PATTERN QUANTIZE BEAT), not the next bar
    hub.status.liveNextLength.store(105840);
    hub.status.liveNextBars.store(0.5f); // the engine's figure, whatever the frames come to
    REQUIRE(fx.shell->open("sampling.live"));
    // The view's tempo sizes the bar (not the ring view's own 120).
    const auto first = seen();
    CHECK(first.drew("2 BEATS")); // the engine's 0.5 bar (liveNextBars), not the frames at the view's tempo (1 BAR)
    REQUIRE(first.regions == 1);
    CHECK(first.x0 == Catch::Approx(kNowX + kBarPx / 4).margin(0.5));
    CHECK(first.x1 - first.x0 == Catch::Approx(kBarPx).margin(0.5));
    // The ring is the strip under the track tiles (y 456 … 632): the region inside it, below the top row's tiles.
    CHECK(first.y0 >= 456);
    CHECK(first.y1 <= 632);
    // Following a 60 BPM clock (the view's tempo, as the BPM readout shows it): a bar is 176,400 frames. The region,
    // its distance and the countdown are in those bars (100's would put it 5/3 as far, 5/3 as long).
    sampling.bpm = 60;
    // An armed lane supplies its own pending take. Leave the idle preview above at a different length.
    auto& next = hub.status.lane(0).next;
    next.at.store(kHead + 52920);
    next.length.store(176400);
    next.bars.store(1.0f);
    hub.status.lane(0).liveState.store(static_cast<std::int32_t>(base::capture::LiveState::Armed));
    const auto clock = seen();
    REQUIRE(clock.regions == 1);
    CHECK(clock.x0 == Catch::Approx(kNowX + 0.3f * kBarPx).margin(0.5));
    CHECK(clock.x1 - clock.x0 == Catch::Approx(kBarPx).margin(0.5));
    CHECK(clock.drew("REC IN 0.3 BAR"));
    CHECK(clock.drew("1 BAR"));
    // Recording under a nudge that has since ended: the chip counts the take's own bars (liveBars), half of them done.
    const std::int64_t length = 8 * 171262; // 8 bars at 61.8 BPM
    hub.status.lane(0).liveStart.store(kHead - length / 2);
    hub.status.lane(0).liveLength.store(length);
    hub.status.lane(0).liveBars.store(8.0f);
    hub.status.lane(0).liveState.store(static_cast<std::int32_t>(base::capture::LiveState::Recording));
    CHECK(seen().drew("\xE2\x97\x8F REC 4.0 / 8 BARS"));
}

TEST_CASE("live retro: a source change clears the old waveform even while stopped", "[gui][sampling]")
{
    base::capture::CaptureRing ring;
    REQUIRE(ring.allocate(16384));
    std::array<float, 4096> input {};
    input.fill(0.75f);
    ring.write(input.data(), nullptr, 4096);
    gui::LiveSamplingFeed f;
    f.ring = &ring;
    gui::RingView view;
    view.setFeed(f);
    view.update();
    REQUIRE(view.peakAt(0) == 0.75f);
    f.sourceStart = ring.head();
    input.fill(0.25f);
    ring.write(input.data(), nullptr, 4096);
    view.setFeed(f);
    view.update();
    CHECK(view.peakAt(0) < 0.0f);
    CHECK(view.peakAt(f.sourceStart) == 0.25f);
}
