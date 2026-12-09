// LIVE SAMPLING's RETRO (live.retro, knob 5): the ring view draws the pending take as the REC LENGTH that ends at the
// engine's next boundary (CaptureStatus liveNextAt / liveNextLength: PATTERN QUANTIZE's, not simply the next bar),
// behind NOW, with a RETRO tag while it is on; off, the take starts there, ahead of NOW, and there is no tag. Its
// caption and the REC IN countdown follow the same window, 8 BARS included. A RETRO take whose window began before the
// ring (start < 0) still draws its region, and LAST TAKE shows it; armed while the transport is stopped, the chip says
// the window ENDS WITH PLAY, and the pending take stays put while the ring moves on. Lengths are the engine's bars.
// The screen passes the status on to the view. Knob 5's RETRO / OFF in the screen itself is in its reference
// frame (test_sampling_live.cpp); its SOURCE lock while a RETRO take is armed is in test_source_popup.cpp.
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
           float nextBars = -1, float takeBars = -1)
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
    feed.bpm = 120;
    feed.ppq = 2.0; // bar 1, beat 3
    feed.nextAt = kHead + nextAhead;
    feed.nextLength = nextLength;
    feed.state = static_cast<int>(state);
    feed.retro = retro;
    feed.takeStart = takeStart;
    feed.takeLength = takeLength;
    feed.nextBars = nextBars >= 0 ? nextBars : static_cast<float>(nextLength) / 88200.0f;
    feed.takeBars = takeBars >= 0 ? takeBars : static_cast<float>(takeLength) / 88200.0f;
    view.setFeed(feed);
    view.update();
    REQUIRE(view.framesPerColumn() == 2520.0);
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
    // Stopped and armed: a forward take starts with PLAY; a RETRO take is the REC LENGTH that ends there.
    CHECK(draw(false, LiveState::Armed, false).drew("STARTS WITH PLAY"));
    const auto retro = draw(true, LiveState::Armed, false);
    CHECK(retro.drew("ENDS WITH PLAY"));
    CHECK_FALSE(retro.drew("STARTS WITH PLAY"));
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
        CHECK(d.drew("REC IN 1.5 BAR"));
    }
    // Recording: the chip counts against the take's own length.
    CHECK(draw(false, LiveState::Recording, true, kHead - 44100, 8 * 88200).drew("\xE2\x97\x8F REC 0.5 / 8 BARS"));
    // A window the engine halved (8 BARS below 30 BPM) is captioned as what it records.
    CHECK(draw(false, LiveState::Idle, true, -1, 0, 44100, 4 * 88200).drew("4 BARS"));
    // No window yet (no block since the ring started) or MANUAL: no pending region.
    CHECK(draw(false, LiveState::Idle, true, -1, 0, 44100, 0).regions == 0);
    CHECK(draw(false, LiveState::Idle, true, -1, 0, -1 - kHead, 88200).regions == 0); // liveNextAt −1
}

TEST_CASE("live retro: lengths are captioned in the engine's bars, not the view's tempo", "[snapshot][live]")
{
    using base::capture::LiveState;
    // Following a 100 BPM MIDI clock with the project at 120: 1 BAR is 105,840 frames, 1.2 of the view's bars.
    const auto clock = draw(false, LiveState::Armed, true, -1, 0, 44100, 105840, 1.0f);
    CHECK(clock.drew("1 BAR"));
    CHECK_FALSE(clock.drew("1 BARS"));
    // A take recording under a +3 % nudge: 8 bars of the take's own, half of them done.
    const std::int64_t length = 8 * 85631; // 8 bars at 123.6 BPM
    CHECK(draw(false, LiveState::Recording, true, kHead - length / 2, length, 44100, 88200, 1.0f, 8.0f)
              .drew("\xE2\x97\x8F REC 4.0 / 8 BARS"));
}

TEST_CASE("live retro: stopped, the pending take stays where it is while the ring and the engine's boundary move on",
          "[snapshot][live]")
{
    using base::capture::LiveState;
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
    const auto regionX = [&] {
        gui::DrawList dl;
        view.build(dl, ctx);
        std::vector<float> xs;
        for (const auto& c : dl.commands())
            if (c.op == DrawCmd::Op::Fill && c.argb == gui::theme::withOpacity(p.rec, 0.12f))
                xs.push_back(c.rect.x);
        REQUIRE(xs.size() == 1);
        return xs.front();
    };
    // Playing, then STOP at the top: the engine's boundary is PLAY's first frame, the head (+ the input latency).
    feed.playing = true;
    feed.nextAt = kHead + 44100;
    view.setFeed(feed);
    view.update();
    feed.playing = false;
    feed.nextAt = kHead + 64;
    view.setFeed(feed);
    view.update();
    const float stopped = regionX();
    // Two bars later, still stopped: the ring and the boundary have both moved on two bars; the view has not.
    for (int c = 0; c < 70; ++c)
        ring.write(x.data(), x.data(), static_cast<int>(x.size()));
    feed.nextAt = kHead + 70 * 2520 + 64;
    view.setFeed(feed);
    view.update();
    CHECK(regionX() == Catch::Approx(stopped).margin(0.01));
    CHECK(view.nowFrame() == kHead);
}

TEST_CASE("live retro: LIVE SAMPLING draws the pending take from the capture status", "[snapshot][live]")
{
    base::capture::CaptureHub hub; // before the fixture: the screen's teardown still reads the view
    gui::screens::SamplingView sampling;
    snapshot::ShellFixture fx;
    REQUIRE(hub.ring.allocate(1 << 19));
    const std::vector<float> x(2520, 0.1f);
    for (int c = 0; c < 120; ++c)
        hub.ring.write(x.data(), x.data(), static_cast<int>(x.size()));
    sampling.hub = &hub;
    sampling.bpm = 120;
    sampling.ppq = 2.0;
    sampling.playing = true;
    fx.views["sampling"] = &sampling;
    hub.status.liveState.store(static_cast<std::int32_t>(base::capture::LiveState::Idle));
    hub.status.liveNextAt.store(kHead + 22050); // a beat away (PATTERN QUANTIZE BEAT), not the next bar
    hub.status.liveNextLength.store(88200);
    hub.status.liveNextBars.store(0.5f); // the engine's figure (following a clock at twice the tempo, say)
    REQUIRE(fx.shell->open("sampling.live"));
    const auto& dl = fx.settle();
    const auto drew = [&dl](std::string_view t) {
        return std::any_of(dl.commands().begin(), dl.commands().end(), [&](const DrawCmd& c) {
            return c.op == DrawCmd::Op::Text && dl.textOf(c) == t;
        });
    };
    CHECK(drew("0.5 BAR")); // the engine's bars (liveNextBars), not the frames at the view's tempo (1 BAR)
    const auto region = gui::theme::withOpacity(gui::theme::palette(fx.shell->state().skin).rec, 0.12f);
    int regions = 0;
    float x0 = 0, x1 = 0;
    for (const auto& c : dl.commands())
        if (c.op == DrawCmd::Op::Fill && c.argb == region)
        {
            ++regions;
            x0 = c.rect.x;
            x1 = c.rect.x + c.rect.w;
        }
    REQUIRE(regions == 1);
    CHECK(x0 == Catch::Approx(336 + 630 + 26.25f).margin(0.5));
    CHECK(x1 - x0 == Catch::Approx(105).margin(0.5));
    CHECK_FALSE(drew("NUDGE +0 ms")); // no take yet: LAST TAKE is empty
    // A RETRO take whose window began before the ring: LAST TAKE shows it, with its NUDGE caption.
    hub.status.liveStart.store(-20000);
    hub.status.liveLength.store(88200);
    hub.status.liveState.store(static_cast<std::int32_t>(base::capture::LiveState::Done));
    const auto& done = fx.settle();
    CHECK(std::any_of(done.commands().begin(), done.commands().end(), [&](const DrawCmd& c) {
        return c.op == DrawCmd::Op::Text && done.textOf(c) == "NUDGE +0 ms";
    }));
}
