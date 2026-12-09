// LIVE SAMPLING's RETRO (live.retro, knob 5): the ring view draws the pending take as the REC LENGTH that ends at the
// next bar, behind NOW, with a RETRO tag while it is on; off, the take starts at the next bar, ahead of NOW, and there
// is no tag. Knob 5's RETRO / OFF in the screen itself is in its reference frame (test_sampling_live.cpp).
#include "snapshot/Fixture.h"

#include "gui/theme/Theme.h"
#include "gui/widgets/RingView.h"

#include <catch_amalgamated.hpp>

#include <vector>

namespace
{
using gui::DrawCmd;

struct Drawn
{
    float x0 = 0, x1 = 0; // the pending take region
    int regions = 0;
    bool tag = false;
};

// The ring view at 120 BPM (one bar = 88,200 frames = 105 lpx), NOW half a bar past a bar line, REC LENGTH 1 BAR.
Drawn draw(bool retro, base::capture::LiveState state)
{
    base::capture::CaptureRing ring;
    REQUIRE(ring.allocate(1 << 19));
    const std::vector<float> x(2520, 0.1f);
    for (int c = 0; c < 120; ++c)
        ring.write(x.data(), x.data(), static_cast<int>(x.size()));
    gui::RingView view;
    gui::LiveSamplingFeed feed;
    feed.ring = &ring;
    feed.playing = true;
    feed.bpm = 120;
    feed.ppq = 2.0; // bar 1, beat 3
    feed.bars = 1;
    feed.state = static_cast<int>(state);
    feed.retro = retro;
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
