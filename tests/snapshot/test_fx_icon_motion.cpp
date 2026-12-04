// ANIMATED FX ICONS (UTILITY › DISPLAY, ON by default; gui/screens/trackmenu/FxIconMotion.h, gui/widgets/EffectIcon.h
// IconMotion): the still pose draws every icon exactly as before; a pose moves and lights the icon's own primitives;
// the rate and depth follow the effect's page; the TRACK MENU's FX cards move while the track plays or within half a
// second of it sounding (a pad press, or a step or note the engine's feed reports), at most 20 poses a second, and
// stay still with the setting OFF, a bypassed effect or an idle track.
#include "snapshot/Fixture.h"

#include "gui/screens/effects/FxView.h"
#include "gui/screens/trackmenu/FxIconMotion.h"
#include "gui/widgets/EffectIcon.h"
#include "gui/widgets/ModuleCard.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <vector>

#include <catch_amalgamated.hpp>

namespace
{
using gui::DrawCmd;
using gui::EffectIcon;
using gui::IconMotion;

constexpr std::uint32_t kInk = 0xFFC8CCD4u;

bool same(const DrawCmd& a, const DrawCmd& b)
{
    return a.op == b.op && a.rect.x == b.rect.x && a.rect.y == b.rect.y && a.rect.w == b.rect.w &&
           a.rect.h == b.rect.h && a.radius == b.radius && a.strokeWidth == b.strokeWidth && a.argb == b.argb;
}

std::vector<DrawCmd> icon(std::string_view id, const IconMotion* m = nullptr, float size = 48)
{
    gui::DrawList dl;
    if (m != nullptr)
        EffectIcon::draw(dl, id, 0, 0, size, kInk, *m);
    else
        EffectIcon::draw(dl, id, 0, 0, size, kInk);
    return {dl.commands().begin(), dl.commands().end()};
}

float alphaOf(const DrawCmd& c)
{
    return static_cast<float>(c.argb >> 24) / 255.0f;
}

// The TRACK MENU on track 1 (SAMPLE: PLAYBACK, AMP ENVELOPE, FX1 …) with `effect` in FX1, its first two knobs at
// their top (CHORUS: the fastest RATE, the widest WIDTH).
struct Menu
{
    snapshot::ShellFixture fx;
    gui::screens::FxSlotsView slots;
    explicit Menu(std::string_view effect = "chorus", std::string_view visual = "lfoCurve", bool bypass = false)
    {
        auto& s = slots.slots[static_cast<std::size_t>(base::FxSlot::Fx1)];
        s.effect = effect;
        s.name = effect;
        s.visual = visual;
        s.bypass = bypass;
        s.columns = {"fx1.p1", "fx1.p2", "fx1.p3", "fx1.p4", "fx1.p5", "fx1.p6"};
        slots.changes = 1;
        fx.views["fx.slots"] = &slots;
        const auto scope = fx.shell->state().trackScope(1);
        for (const auto* key : {"fx1.p1", "fx1.p2"})
            if (const auto* spec = fx.values.spec(key))
                fx.values.set(key, scope, spec->maxValue);
        fx.shell->state().selectedTrack = 1;
        REQUIRE(fx.shell->open("track.menu"));
        fx.settle();
    }
    // The frame at `nowMs`: the commands inside the FX1 card (its full or compact width).
    std::vector<DrawCmd> card(double nowMs)
    {
        fx.now = nowMs;
        fx.dl.clear();
        fx.shell->frame(fx.dl, nowMs);
        const auto wide = gui::ModuleCard::rect(2, false), compact = gui::ModuleCard::rect(2, true);
        const float x0 = std::min(wide.x, compact.x), x1 = std::max(wide.x + wide.w, compact.x + compact.w);
        std::vector<DrawCmd> out;
        for (const auto& c : fx.dl.commands())
            if (c.op != DrawCmd::Op::Text && c.rect.x >= x0 && c.rect.x < x1 && c.rect.y >= wide.y &&
                c.rect.y < wide.y + wide.h)
                out.push_back(c);
        return out;
    }
};

bool sameFrame(const std::vector<DrawCmd>& a, const std::vector<DrawCmd>& b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), same);
}
} // namespace

TEST_CASE("fx icon motion: ANIMATED FX ICONS is a DISPLAY setting, ON by default", "[snapshot][fxicons]")
{
    const auto* s = gui::screens::utility::findSetting("ui.fxIconAnim");
    REQUIRE(s != nullptr);
    CHECK(s->column.label == "ANIMATED FX ICONS");
    CHECK(s->defaultValue == 1.0f);
    char text[8];
    s->column.formatValue(1, text, sizeof text);
    CHECK(std::string_view(text) == "ON");
}

TEST_CASE("fx icon motion: the still pose draws every icon exactly as before", "[snapshot][fxicons]")
{
    const IconMotion still;
    for (const auto& def : gui::effectIcons())
        for (const float size : {24.0f, 40.0f, 48.0f, 30.0f})
        {
            INFO(def.id << " at " << size);
            const auto a = icon(def.id, nullptr, size), b = icon(def.id, &still, size);
            REQUIRE(a.size() == b.size());
            CHECK(std::equal(a.begin(), a.end(), b.begin(), same));
        }
}

TEST_CASE("fx icon motion: a pose moves and lights the icon's own primitives", "[snapshot][fxicons]")
{
    // AUTO PAN: an offset of part 2 (the source disc) moves that primitive alone, 2 lpx per grid unit at 48.
    const auto still = icon("autopan");
    IconMotion pan;
    pan.partDx[2] = 3;
    const auto moved = icon("autopan", &pan);
    REQUIRE(moved.size() == still.size());
    int changed = 0;
    for (std::size_t i = 0; i < still.size(); ++i)
        if (! same(still[i], moved[i]))
        {
            ++changed;
            CHECK(moved[i].rect.x == Catch::Approx(still[i].rect.x + 6));
            CHECK(moved[i].rect.y == still[i].rect.y);
        }
    CHECK(changed == 1);

    // A light on TREMOLO's first bar (x 3 of 24): it stays lit, the last bar dims to the floor.
    IconMotion spot;
    spot.spot = 0.125f;
    const auto lit = icon("tremolo", &spot);
    const auto left = std::min_element(lit.begin(), lit.end(), [](auto& a, auto& b) { return a.rect.x < b.rect.x; });
    const auto right = std::max_element(lit.begin(), lit.end(), [](auto& a, auto& b) { return a.rect.x < b.rect.x; });
    CHECK(alphaOf(*left) > 0.99f);
    CHECK(alphaOf(*right) == Catch::Approx(0.4f).margin(0.01));

    // A squash halves the bars about the centre line; every primitive keeps its colour.
    IconMotion squash;
    squash.squash = 0.5f;
    const auto low = icon("tremolo", &squash), tall = icon("tremolo");
    REQUIRE(low.size() == tall.size());
    for (std::size_t i = 0; i < low.size(); ++i)
    {
        CHECK(low[i].rect.y + low[i].rect.h / 2 == Catch::Approx(24 + (tall[i].rect.y + tall[i].rect.h / 2 - 24) / 2));
        CHECK(low[i].rect.h <= tall[i].rect.h);
        CHECK(low[i].argb == tall[i].argb);
    }

    // RING MOD: an eighth of a turn of the multiplier (part 1) carries its dot at (7.5, 7.5) to (12, 5.64), where the
    // still × has none; the ring (part 0) stays.
    IconMotion turn;
    turn.partTurn[1] = 0.78539816f;
    const auto turned = icon("ringmod", &turn), rest = icon("ringmod");
    REQUIRE(turned.size() == rest.size());
    CHECK(same(turned[0], rest[0]));
    const auto near = [](const std::vector<DrawCmd>& cmds, float gx, float gy)
    {
        const auto at = [&](const DrawCmd& c)
        { return std::hypot(c.rect.x + c.rect.w / 2 - gx * 2, c.rect.y + c.rect.h / 2 - gy * 2) < 0.5f; };
        return std::any_of(cmds.begin(), cmds.end(), at);
    };
    CHECK(near(rest, 7.5f, 7.5f));
    CHECK_FALSE(near(rest, 12, 12 - 4.5f * 1.4142136f));
    CHECK(near(turned, 12, 12 - 4.5f * 1.4142136f));

    // REVERB: a ring at radius 6 lights the first arc and leaves the outer one near its floor.
    IconMotion ring;
    ring.ringX = 4.5f;
    ring.ringY = 12;
    ring.ring = 6;
    const auto rings = icon("reverb", &ring);
    float inner = 0, outer = 1;
    for (const auto& c : rings)
    {
        const float d = std::hypot(c.rect.x + c.rect.w / 2 - 9, c.rect.y + c.rect.h / 2 - 24) / 2;
        if (std::fabs(d - 6) < 0.3f)
            inner = std::max(inner, alphaOf(c));
        if (std::fabs(d - 16) < 0.3f)
            outer = std::min(outer, alphaOf(c));
    }
    CHECK(inner > 0.85f);
    CHECK(outer < 0.2f);

    // DISTORTION: jitter moves primitives vertically only, and a new seed is a new pattern.
    IconMotion a, b;
    a.jitter = b.jitter = 1;
    b.seed = 1;
    const auto ja = icon("distortion", &a), jb = icon("distortion", &b), j0 = icon("distortion");
    int moves = 0, differ = 0;
    for (std::size_t i = 0; i < j0.size(); ++i)
    {
        CHECK(ja[i].rect.x == j0[i].rect.x);
        moves += ja[i].rect.y != j0[i].rect.y ? 1 : 0;
        differ += ja[i].rect.y != jb[i].rect.y ? 1 : 0;
    }
    CHECK(moves > static_cast<int>(j0.size()) / 2);
    CHECK(differ > static_cast<int>(j0.size()) / 2);
}

TEST_CASE("fx icon motion: the rate and depth follow the effect's page", "[snapshot][fxicons]")
{
    using gui::screens::fxIconDrive;
    gui::screens::fxvis::VisualModel m;
    m.cycles = 8; // over the 4 s free window: 2 Hz
    m.depth = 0.3f;
    CHECK(fxIconDrive("lfoCurve", m, 120).hz == Catch::Approx(2));
    CHECK(fxIconDrive("lfoCurve", m, 120).depth == Catch::Approx(0.3f));
    m.sync = true; // over 4 bars: 8 s at 120 BPM, 4 s at 240
    CHECK(fxIconDrive("lfoCurve", m, 120).hz == Catch::Approx(1));
    CHECK(fxIconDrive("lfoCurve", m, 240).hz == Catch::Approx(2));
    m.sync = false;
    m.cycles = 48; // clamped to 4 Hz and 0.05 Hz
    CHECK(fxIconDrive("lfoCurve", m, 120).hz == Catch::Approx(4));
    m.cycles = 0.1f;
    CHECK(fxIconDrive("lfoCurve", m, 120).hz == Catch::Approx(0.05));

    gui::screens::fxvis::VisualModel d;
    d.tapFraction = 0.25f; // a quarter of the 2 s window: a repeat every 0.5 s
    d.feedback = 0.6f;
    CHECK(fxIconDrive("delayTaps", d, 120).hz == Catch::Approx(2));
    CHECK(fxIconDrive("delayTaps", d, 120).depth == Catch::Approx(0.6f));
    d.lengthFraction = 0.5f;
    CHECK(fxIconDrive("decayCurve", d, 120).hz == Catch::Approx(1 / 1.6));
    d.ratio = 4;
    d.threshold = 0.4f;
    CHECK(fxIconDrive("meters", d, 120).depth == Catch::Approx(0.75f));
    CHECK(fxIconDrive("meters", d, 120).threshold == Catch::Approx(0.4f));

    // A deeper LFO sweeps a wider light; the delay's repeats light in turn.
    gui::screens::FxIconDrive shallow, deep;
    shallow.depth = 0;
    deep.depth = 1;
    CHECK(gui::screens::fxIconMotion("chorus", deep, 0.25, 0).spotWidth >
          gui::screens::fxIconMotion("chorus", shallow, 0.25, 0).spotWidth);
    const auto first = gui::screens::fxIconMotion("delay", deep, 0.1, 0);
    const auto second = gui::screens::fxIconMotion("delay", deep, 1.1, 0);
    CHECK(first.partGain[0] > first.partGain[1]);
    CHECK(second.partGain[1] > second.partGain[0]);
    // An icon without a motion of its own keeps the still pose.
    const auto none = gui::screens::fxIconMotion("ext", deep, 0.3, 0);
    CHECK(none.spot < 0);
    CHECK(none.ring < 0);
    CHECK(none.gain == 1);
    CHECK(none.squash == 1);
}

TEST_CASE("fx icon motion: TRACK MENU's FX icon moves while the track plays, at most 20 poses a second",
          "[snapshot][fxicons]")
{
    Menu menu;
    const auto still = menu.card(20000);
    menu.fx.shell->state().playing = true;
    const auto first = menu.card(20000.5), later = menu.card(20100.5), sameStep = menu.card(20120.5);
    CHECK_FALSE(sameFrame(first, still));
    CHECK_FALSE(sameFrame(later, first));
    CHECK(sameFrame(sameStep, later)); // one pose per 50 ms step
    int poses = 0;
    auto previous = sameStep;
    for (int f = 1; f <= 60; ++f) // one second at 60 frames a second
    {
        auto now = menu.card(20120.5 + f * 1000.0 / 60);
        poses += sameFrame(now, previous) ? 0 : 1;
        previous = std::move(now);
    }
    CHECK(poses >= 18);
    CHECK(poses <= 20);

    menu.fx.shell->state().playing = false; // stopped and silent: back to the still icon, exactly
    const auto rest = menu.card(22000);
    CHECK(sameFrame(rest, still));
    CHECK(sameFrame(menu.card(22500), still));
}

TEST_CASE("fx icon motion: a hit moves the icon for half a second; the panel wakes once a step", "[snapshot][fxicons]")
{
    Menu menu;
    const auto still = menu.card(30000);
    CHECK_FALSE(menu.fx.shell->dirty(30010));
    menu.fx.shell->state().tracks[0].lastHitMs = 30020; // the track sounded
    CHECK(menu.fx.shell->dirty(30020));
    const auto hit = menu.card(30020);
    CHECK_FALSE(sameFrame(hit, still));
    CHECK_FALSE(menu.fx.shell->dirty(30040)); // the same 50 ms step: nothing new to draw
    CHECK(menu.fx.shell->dirty(30050));
    CHECK_FALSE(sameFrame(menu.card(30300), hit));
    CHECK(menu.fx.shell->dirty(30600)); // half a second on: once more, to draw it still
    CHECK(sameFrame(menu.card(30600), still));
    CHECK_FALSE(menu.fx.shell->dirty(30700));
}

TEST_CASE("fx icon motion: a step or MIDI note the engine reports moves the icon as a pad press does",
          "[snapshot][fxicons]")
{
    Menu menu;
    const auto still = menu.card(30000);
    gui::MeterSnapshot m;
    m.trackPeak[0] = {1.0f, 1.0f}; // track 1 sounds with the transport stopped: no pad pressed
    menu.fx.shell->feeds().supply(m, {});
    menu.card(30020);
    const auto hit = menu.card(30060);
    CHECK_FALSE(sameFrame(hit, still));
    CHECK_FALSE(sameFrame(menu.card(30300), hit));
    menu.fx.shell->feeds().supply(gui::MeterSnapshot {}, {});
    CHECK(sameFrame(menu.card(30700), still)); // half a second on: still again
}

TEST_CASE("fx icon motion: still with the setting OFF, a bypassed effect or no effect", "[snapshot][fxicons]")
{
    {
        Menu off;
        off.fx.values.set("ui.fxIconAnim", 0, 0);
        const auto a = off.card(20000);
        off.fx.shell->state().playing = true;
        CHECK(sameFrame(off.card(20100), a));
        CHECK(sameFrame(off.card(20250), a));
    }
    {
        Menu bypassed("chorus", "lfoCurve", true);
        const auto a = bypassed.card(20000);
        bypassed.fx.shell->state().playing = true;
        CHECK(sameFrame(bypassed.card(20100), a));
        CHECK(sameFrame(bypassed.card(20250), a));
    }
    {
        Menu none("none", "meters");
        none.fx.shell->state().playing = true;
        const auto a = none.card(20000);
        CHECK(sameFrame(none.card(20100), a));
    }
}
