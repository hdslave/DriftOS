// The EffectPanel's visual zone (UID-834/835; v1 screens/effects/visuals): every visual kind an effect names draws in
// the zone (32, 336, 1216 × 152); "none" leaves it empty on the insert page; the live parts read view "fx.live".
#include "gui/core/Touch.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/effects/visuals/VisualModel.h"
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <limits>
#include <string_view>

namespace
{
constexpr gui::RectF kZone {32, 336, 1216, 152};

bool inZone(const gui::DrawCmd& c) noexcept
{
    return c.rect.x >= kZone.x - 1 && c.rect.x <= kZone.right() + 1 && c.rect.y >= kZone.y - 1 &&
           c.rect.y <= kZone.bottom() + 1;
}
int zoneCommands(const gui::DrawList& dl)
{
    int n = 0;
    for (const auto& c : dl.commands())
        n += inZone(c) ? 1 : 0;
    return n;
}
bool hasText(const gui::DrawList& dl, std::string_view text)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && inZone(c) && dl.textOf(c) == text)
            return true;
    return false;
}

struct Panel
{
    snapshot::ShellFixture fx;
    gui::screens::FxSlotsView slots;
    explicit Panel(std::string_view effect, std::string_view visual)
    {
        auto& s = slots.slots[0];
        s.effect = effect;
        s.name = effect;
        s.visual = visual;
        slots.changes = 1;
        fx.views["fx.slots"] = &slots;
    }
    const gui::DrawList& open()
    {
        REQUIRE(fx.shell->open("track.fx1"));
        return fx.settle();
    }
};
} // namespace

TEST_CASE("fx visuals: channel EQ draws a flat response for invalid control values", "[snapshot][fx]")
{
    namespace fxvis = gui::screens::fxvis;
    fxvis::VisualInputs in;
    in.knob01.fill(std::numeric_limits<float>::quiet_NaN());
    fxvis::VisualModel model;
    fxvis::visualAdapter("eqCurve", "channeleq")(in, model);
    REQUIRE(model.bandCount == 5);
    CHECK(model.outputGainDb == 0.0f);
    CHECK_FALSE(model.band[0].enabled);
    CHECK_FALSE(model.band[4].enabled);
    CHECK(model.band[4].freqNorm >= 1.0f);
    for (const auto& band : model.band)
    {
        CHECK(std::isfinite(band.freqHz));
        CHECK(std::isfinite(band.freqNorm));
        CHECK(std::isfinite(band.q));
        CHECK(band.gainDb == 0.0f);
    }
}

TEST_CASE("fx visuals: each visual kind draws in the effect panel's zone", "[snapshot][fx]")
{
    struct Case
    {
        std::string_view effect, visual, text; // text: a caption the kind draws ("" = none)
    };
    const Case cases[] = {{"chorus", "lfoCurve", "L"},        {"eq2", "eqCurve", "1K"},
                          {"filter", "filterCurve", "1K"},    {"delay", "delayTaps", "DRY"},
                          {"reverb", "decayCurve", "PRE DELAY"}, {"compressor", "meters", "TRANSFER"},
                          {"reversereverb", "reverseCurve", "DRY"},
                          {"ducker", "duckEnvelope", "SOURCE TRIGGER"}, {"vpitch", "pitchSplice", "READ DELAY"},
                          {"pingpong", "pingPongTaps", "DRY"},
                          // the SP-16 APP effects on their own adapters
                          {"tremolo", "lfoCurve", "L"},       {"autowah", "filterCurve", "1K"},
                          {"limiter", "meters", "TRANSFER"},  {"tapeecho", "delayTaps", "DRY"},
                          {"platereverb", "decayCurve", "PRE DELAY"}};
    for (const auto& c : cases)
    {
        INFO(c.visual);
        Panel p(c.effect, c.visual);
        const auto& dl = p.open();
        CHECK(zoneCommands(dl) >= 4); // the box, a baseline or curve, a caption (no knob keys here: all knobs at 0)
        CHECK(hasText(dl, c.text));
    }
}

TEST_CASE("fx visuals: EQ handles show per-effect tags across CHANNEL EQ, PARAMETRIC EQ and 2 BAND EQ",
          "[snapshot][fx]")
{
    Panel ch("channeleq", "eqCurve");
    const auto& dch = ch.open();
    CHECK(hasText(dch, "LC"));
    CHECK(hasText(dch, "L"));
    CHECK(hasText(dch, "M"));
    CHECK(hasText(dch, "H"));
    CHECK(hasText(dch, "HC"));
    CHECK_FALSE(hasText(dch, "1"));

    Panel peq("parameq", "eqCurve");
    const auto& dpeq = peq.open();
    CHECK(hasText(dpeq, "1"));
    CHECK(hasText(dpeq, "2"));
    CHECK(hasText(dpeq, "3"));
    CHECK(hasText(dpeq, "4"));
    CHECK_FALSE(hasText(dpeq, "5"));

    Panel q("eq2", "eqCurve");
    const auto& dq = q.open();
    CHECK(hasText(dq, "1"));
    CHECK(hasText(dq, "2"));
    CHECK_FALSE(hasText(dq, "3"));
}

TEST_CASE("fx visuals: LFO-modulated STOCK EQ handle grabs at its live position with zero jump",
          "[snapshot][fx][fx-live]")
{
    Panel p("eq2", "eqCurve");
    auto& s = p.slots.slots[0];
    s.stock = true;
    s.columns = {"fx1.p1", "fx1.p2", "fx1.p3", "fx1.p4", "fx1.p5", "fx1.p6"};
    p.slots.changes = 2;
    const auto scope = p.fx.shell->state().trackScope();
    // Base B1 at (0.30, 0 dB = 2/3), B2 at (0.80, 0 dB = 2/3); LFO pulls B1 freq to 0.55 and gain to 1.0 (+15 dB).
    p.fx.values.set("fx1.p2", scope, 0.30f);
    p.fx.values.set("fx1.p3", scope, 2.0f / 3.0f);
    p.fx.values.set("fx1.p5", scope, 0.80f);
    p.fx.values.set("fx1.p6", scope, 2.0f / 3.0f);
    p.fx.values.set("fx1.p1", scope, 0.25f);
    p.fx.values.live[{"fx1.p1", scope}] = 0.65f;
    p.fx.values.live[{"fx1.p2", scope}] = 0.55f;
    p.fx.values.live[{"fx1.p3", scope}] = 1.0f;
    ++p.fx.values.liveChanges;
    const auto& before = p.open();

    const auto qTick = [](const gui::DrawList& dl) {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Fill && c.argb == gui::tokens::dark.accent && c.rect.w == 4 &&
                c.rect.h == 12 && c.rect.y >= 724 && c.rect.y <= 748 && c.rect.x < 200)
                return c.rect.x + 2;
        return -1.0f;
    };
    const auto liveX = 120.0f + 115.2f * (0.65f - 0.5f); // first encoder track
    CHECK(qTick(before) == Catch::Approx(liveX).margin(1));

    // Locate the drawn "1" handle text (which sits at the live modulated position, not base 0.30).
    float lx = 0, ly = 0;
    bool found = false;
    for (const auto& c : before.commands())
        if (c.op == gui::DrawCmd::Op::Text && inZone(c) && before.textOf(c) == "1")
        {
            lx = c.rect.x;
            ly = c.rect.y;
            found = true;
        }
    REQUIRE(found);
    // Live 0.55 is to the right of midpoint (x0=56, x1=1224 -> mid=640).
    CHECK(lx > 640.0f);

    const auto toTouch = [](float canvas) {
        return static_cast<std::int16_t>(std::lround(canvas / gui::touch::kToCanvas));
    };
    const auto sendTouch = [&](std::int16_t phase, float cx, float cy) {
        p.fx.shell->dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, phase, 0, 0, toTouch(cx),
                              toTouch(cy)},
                             ++p.fx.now);
    };

    // Grab at live drawn position + zero-motion drag: base values must not jump to the LFO position!
    sendTouch(gui::touch::kDown, lx, ly);
    sendTouch(gui::touch::kDrag, lx, ly);
    CHECK(p.fx.values.get("fx1.p2", scope) == Catch::Approx(0.30f).margin(0.002f));
    CHECK(p.fx.values.get("fx1.p3", scope) == Catch::Approx(2.0f / 3.0f).margin(0.02f));

    // Moving frequency and gain leaves the independently modulated Q visible.
    const auto& during = p.fx.settle();
    CHECK(qTick(during) == Catch::Approx(liveX).margin(1));

    // Drag right by ~100 lpx from live grab point -> base moves right smoothly without snapping to 0.55.
    sendTouch(gui::touch::kDrag, lx + 100.0f, ly);
    const float movedF = p.fx.values.get("fx1.p2", scope);
    CHECK(movedF > 0.35f);
    CHECK(movedF < 0.45f);

    sendTouch(gui::touch::kUp, lx + 100.0f, ly);
    const auto& after = p.fx.settle();
    CHECK(qTick(after) == Catch::Approx(liveX).margin(1));

    p.fx.values.live[{"fx1.p1", scope}] = 0.85f;
    ++p.fx.values.liveChanges;
    CHECK(qTick(p.fx.settle()) > liveX + 20);
    p.fx.shell->state().stepHeld = 2;
    CHECK(qTick(p.fx.settle()) < 0);
}

TEST_CASE("fx visuals: a NEW effect without a visual leaves the zone empty", "[snapshot][fx]")
{
    Panel p("freqshift", "none");
    CHECK(zoneCommands(p.open()) == 0);
}

TEST_CASE("fx visuals: hidden LEVEL meters do not keep compressor TIMING repainting", "[snapshot][fx]")
{
    Panel p("compressor", "meters");
    p.slots.slots[0].stock = true;
    gui::screens::FxLiveView live;
    live.valid = true;
    live.in = {0.7f, 0.7f};
    p.fx.views["fx.live"] = &live;
    p.open();
    const auto switchTo = [&](std::int16_t x)
    {
        for (auto phase : {gui::touch::kDown, gui::touch::kUp})
            p.fx.shell->dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, phase, 0, 0, x, 118},
                                 ++p.fx.now);
        p.fx.settle();
    };
    REQUIRE(p.fx.shell->dirty(p.fx.now + 1));
    switchTo(170);
    CHECK_FALSE(p.fx.shell->dirty(p.fx.now + 1));
    switchTo(64);
    CHECK(p.fx.shell->dirty(p.fx.now + 1));
}

TEST_CASE("fx visuals: the compressor's IN / GR bars follow view fx.live", "[snapshot][fx]")
{
    Panel p("compressor", "meters");
    const auto count = [](const gui::DrawList& dl, std::uint32_t colour) {
        int n = 0;
        for (const auto& c : dl.commands())
            n += c.op == gui::DrawCmd::Op::Fill && inZone(c) && c.argb == colour ? 1 : 0;
        return n;
    };
    const auto& pal = gui::tokens::dark;
    const int idle = count(p.open(), pal.meterLow);
    CHECK(idle == 0); // no engine: the bars are empty

    gui::screens::FxLiveView live;
    live.valid = true;
    live.in = {0.7f, 0.7f};
    live.out = {0.4f, 0.4f};
    live.telemetry = {0.5f, 0.0f};
    p.fx.views["fx.live"] = &live;
    const auto& dl = p.fx.settle();
    CHECK(count(dl, pal.meterLow) == 4); // IN L/R and OUT L/R
    // Stereo levels grow from the left. Reduction measures back from the right edge of the same scale.
    const float end = kZone.right() - 24;
    const float start = kZone.x + 16 + kZone.w * 0.4f + 92;
    const auto bars = [&](std::uint32_t colour, float x, float fraction) {
        int n = 0;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Fill && inZone(c) && c.argb == colour &&
                c.rect.x == Catch::Approx(x) && c.rect.w == Catch::Approx((end - start) * fraction))
                ++n;
        return n;
    };
    const auto onScale = [](float linear) { return 1 + 20 * std::log10(linear) / 52; }; // −52 … 0 dBFS, as THRESHOLD
    CHECK(bars(pal.meterLow, start, onScale(0.7f)) == 2);
    CHECK(bars(pal.meterLow, start, onScale(0.4f)) == 2);
    CHECK(bars(pal.text2, (start + end) / 2, 0.5f) == 1);
}
