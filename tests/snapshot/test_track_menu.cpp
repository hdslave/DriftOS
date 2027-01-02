// TRACK MENU against v1's frame (tests/snapshot/v1/track_menu.dl): opened from HOME on track 1 (SAMPLE, Kick_01),
// default data — the SAMPLE track with its inline device chain, no sample overview, no motion, BROWSE focused. The AMP ENVELOPE
// card's thumbnail against the strip's ATTACK / HOLD / RELEASE detents, INFINITY and SYNC. A long FX name on its card.
#include "snapshot/Screens.h"

#include "gui/core/Touch.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/widgets/Meter.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ModuleCard.h"
#include "gui/screens/effects/FxView.h"
#include "params/Display.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

TEST_CASE("snapshot.track_menu: TRACK MENU matches its reference frame", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.menu"));
    const auto d = fx.against("track_menu");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}


TEST_CASE("snapshot.track_menu: the device chain spans the old three inserts with MIXER and LFO on its right", "[snapshot][device-rack]")
{
    for (const int mode : {0, 1, 4}) // track.type values for SAMPLE, THRU and PLUGIN
    {
        CAPTURE(mode);
        snapshot::ShellFixture fx;
        fx.values.set("track.type", fx.shell->state().trackScope(), static_cast<float>(mode));
        REQUIRE(fx.shell->open("track.menu"));
        const auto& dl = fx.settle();
        const auto start = gui::ModuleCard::rect(2, true);
        const auto end = gui::ModuleCard::rect(4, true);
        const auto cmds = dl.commands();
        CHECK(std::any_of(cmds.begin(), cmds.end(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Fill && c.rect.x == start.x && c.rect.right() == end.right() &&
                   c.rect.y == start.y && c.rect.h == start.h;
        }));
        const auto hasLabel = [&](std::string_view label, gui::RectF card) {
            return std::any_of(cmds.begin(), cmds.end(), [&](const auto& c) {
                return c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == label && c.rect.x >= card.x &&
                       c.rect.x < card.right() && c.rect.y >= card.y && c.rect.y < card.bottom();
            });
        };
        CHECK(hasLabel("DEVICE CHAIN", start));
        CHECK(hasLabel("MIXER", gui::ModuleCard::rect(5, true)));
        CHECK(hasLabel("LFO", gui::ModuleCard::rect(6, true)));
    }
}

TEST_CASE("snapshot.track_menu: empty places and BYPASS mode are solid outlines, never dashed", "[snapshot][device-rack]")
{
    // dashedRect draws runs 6 lpx long and 1 lpx thick every 12 lpx; TRACK MENU draws no such pair now (a lone 6 × 1
    // fill is a step of a focused item's corner triangle).
    const auto dashes = [](const gui::DrawList& dl) {
        const auto& cmds = dl.commands();
        const auto run = [](const auto& c, bool across) {
            return c.op == gui::DrawCmd::Op::Fill && (across ? c.rect.w == 6 && c.rect.h == 1 : c.rect.w == 1 && c.rect.h == 6);
        };
        return std::count_if(cmds.begin(), cmds.end(), [&](const auto& a) {
            return std::any_of(cmds.begin(), cmds.end(), [&](const auto& b) {
                return (run(a, true) && run(b, true) && b.rect.y == a.rect.y && b.rect.x == a.rect.x + 12) ||
                       (run(a, false) && run(b, false) && b.rect.x == a.rect.x && b.rect.y == a.rect.y + 12);
            });
        });
    };
    // A solid outline 1.5 lpx just inside `r` in `ink`, and nothing filled over the whole of `r`.
    const auto outlined = [](const gui::DrawList& dl, gui::RectF r, std::uint32_t ink) {
        const auto& cmds = dl.commands();
        return std::any_of(cmds.begin(), cmds.end(), [&](const auto& c) {
                   return c.op == gui::DrawCmd::Op::Stroke && c.argb == ink && c.rect.x == r.x + 0.75f &&
                          c.rect.y == r.y + 0.75f && c.rect.w == r.w - 1.5f && c.rect.h == r.h - 1.5f;
               }) &&
               std::none_of(cmds.begin(), cmds.end(), [&](const auto& c) {
                   return c.op == gui::DrawCmd::Op::Fill && c.rect.x == r.x && c.rect.y == r.y && c.rect.w == r.w &&
                          c.rect.h == r.h;
               });
    };
    SECTION("THRU: the two empty cards and the absent SEQUENCE and AUTOMATION")
    {
        snapshot::ShellFixture fx;
        fx.values.set("track.type", fx.shell->state().trackScope(), 1.0f); // THRU
        REQUIRE(fx.shell->open("track.menu"));
        const auto& dl = fx.settle();
        const auto& p = gui::theme::palette(fx.shell->state().skin);
        CHECK(dashes(dl) == 0);
        CHECK(outlined(dl, gui::ModuleCard::rect(0, true), p.border));
        CHECK(outlined(dl, gui::ModuleCard::rect(1, true), p.border));
        CHECK(outlined(dl, {32, 448, 1216, 88}, p.border));
        CHECK(outlined(dl, {32, 544, 1216, 64}, p.border));
    }
    SECTION("BYPASS mode: a warn outline 4 lpx outside each card it can bypass")
    {
        snapshot::ShellFixture fx;
        REQUIRE(fx.shell->open("track.menu"));
        fx.settle(); // past the opening transition: the screen change ends BYPASS mode (UI-221)
        fx.shell->state().bypassMode = true;
        const auto& dl = fx.settle();
        const auto& p = gui::theme::palette(fx.shell->state().skin);
        CHECK(dashes(dl) == 0);
        int ringed = 0;
        for (int s = 0; s < 7; ++s)
        {
            const auto r = gui::ModuleCard::rect(s, true);
            ringed += outlined(dl, {r.x - 4, r.y - 4, r.w + 8, r.h + 8}, p.warn) ? 1 : 0;
        }
        CHECK(ringed > 0);
    }
}

TEST_CASE("snapshot.track_menu: the cards' thumbnails and the device chain's devices fill the cards on one line", "[snapshot][device-rack]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.menu"));
    const auto& dl = fx.settle();
    const auto& cmds = dl.commands();
    const auto filled = [&](gui::RectF r) {
        return std::any_of(cmds.begin(), cmds.end(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Fill && c.rect.x == r.x && c.rect.y == r.y && c.rect.w == r.w &&
                   c.rect.h == r.h;
        });
    };
    // PLAYBACK, AMP ENVELOPE, MIXER and LFO: the thumbnail's well 8 lpx inside the card's sides, from 42 lpx under its
    // top to 10 lpx above its foot. MIXER is 112 wide (its meters stand upright); LFO takes the 48 lpx it gave up.
    for (const int slot : {0, 1, 5, 6})
    {
        CAPTURE(slot);
        auto card = gui::ModuleCard::rect(slot, true);
        if (slot == 5)
            card.w = 112;
        if (slot == 6)
        {
            card.x -= 48;
            card.w += 48;
        }
        const gui::RectF well {card.x + 8, card.y + 42, card.w - 16, card.h - 52};
        CHECK(filled(well));
    }
    // The device chain (cards 2-4): the place to add a device, 8 lpx inside the card, on the thumbnails' line.
    const auto chain = gui::ModuleCard::rect(2, true);
    const gui::RectF add {chain.x + 8, chain.y + 42, 118, chain.h - 52};
    CHECK(std::any_of(cmds.begin(), cmds.end(), [&](const auto& c) {
        return c.op == gui::DrawCmd::Op::Stroke && c.rect.x == add.x + 0.75f && c.rect.y == add.y + 0.75f &&
               c.rect.w == add.w - 1.5f && c.rect.h == add.h - 1.5f;
    }));
}

TEST_CASE("snapshot.track_menu: track meters show green, orange and red as the signal rises", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.menu"));
    const auto& palette = gui::theme::palette(fx.shell->state().skin);
    const auto card = gui::ModuleCard::rect(5, true);
    const auto checkLevel = [&](float signal, bool orange, bool red)
    {
        gui::MeterSnapshot meters;
        meters.trackPeak[0] = {signal, signal};
        fx.shell->feeds().supply(meters, {});
        const auto& dl = fx.settle();
        const auto has = [&](float db)
        {
            const auto ink = gui::Meter::trackLevelColour(palette, db);
            return std::any_of(dl.commands().begin(), dl.commands().end(), [&](const auto& c) {
                return c.op == gui::DrawCmd::Op::Fill && c.argb == ink && c.rect.x >= card.x &&
                       c.rect.right() <= card.right() && c.rect.y >= card.y && c.rect.bottom() <= card.bottom();
            });
        };
        CHECK(has(-12.0f));
        CHECK(has(-3.0f) == orange);
        CHECK(has(0.0f) == red);
    };
    checkLevel(0.25f, false, false);
    checkLevel(0.75f, true, false);
    checkLevel(1.0f, true, true);
}

namespace
{
// The AMP ENVELOPE card's thumbnail as drawn: its opaque stroke inside the thumbnail box (ModuleCard::thumb; the 12 %
// fill under it is translucent). `xa` / `xPeak` are the left and right ends of the stroke on
// the peak row (the attack corner; the end of HOLD, or the right end when RELEASE is INFINITY), `xr` its right end.
struct EnvThumb
{
    float xa = 1e9f, xPeak = -1e9f, xr = -1e9f, x0 = 0, w = 0;
};
EnvThumb envThumb(const gui::DrawList& dl)
{
    const auto r = gui::ModuleCard::rect(1, true);
    const auto t = gui::ModuleCard::thumb(r);
    EnvThumb e;
    e.x0 = t.x + 14;
    e.w = t.w - 28;
    const float peakRow = t.y + 12 - 1; // the 2 lpx stroke's top at the peak
    for (const auto& c : dl.commands())
    {
        const auto& q = c.rect;
        if (c.op != gui::DrawCmd::Op::Fill || (c.argb >> 24) != 0xFF || q.w >= t.w || q.x < t.x || q.y < t.y ||
            q.x + q.w > t.right() || q.y + q.h > t.bottom())
            continue;
        e.xr = std::max(e.xr, q.x + q.w - 1);
        if (std::abs(q.y - peakRow) < 0.01f)
        {
            e.xa = std::min(e.xa, q.x + 1);
            e.xPeak = std::max(e.xPeak, q.x + q.w - 1);
        }
    }
    return e;
}

// TRACK MENU on track 1 with the AMP ENVELOPE card focused by a tap (strip: VELOCITY, ATTACK, HOLD, RELEASE, TRIGGER
// MODE).
struct AmpCard
{
    snapshot::ShellFixture fx;
    AmpCard()
    {
        REQUIRE(fx.shell->open("track.menu"));
        fx.settle();
        const auto r = gui::ModuleCard::rect(1, true);
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>((r.x + r.w / 2) / gui::touch::kToCanvas);
        e.y = static_cast<std::int16_t>((r.y + r.h / 2) / gui::touch::kToCanvas);
        e.value = gui::touch::kDown;
        fx.shell->dispatch(e, fx.now);
        e.value = gui::touch::kUp;
        fx.shell->dispatch(e, fx.now);
        fx.settle();
        REQUIRE(fx.shell->current().id == "track.menu"); // the first tap focuses, it does not open
        REQUIRE(fx.shell->strip().model().tab == "AMP ENVELOPE");
    }
    void set(std::string_view key, float v) { fx.values.set(key, fx.shell->state().trackScope(1), v); }
    EnvThumb frame() { return envThumb(fx.settle()); }
    EnvThumb knob(int n, int detents) // knob n (1–6) turned `detents`
    {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Turn;
        e.control = static_cast<hal::Control>(static_cast<int>(hal::Control::Knob1) + n - 1);
        e.value = static_cast<std::int16_t>(detents);
        fx.shell->dispatch(e, fx.now);
        return frame();
    }
};
} // namespace

TEST_CASE("snapshot.track_menu: the AMP ENVELOPE thumbnail follows ATTACK one detent at a time", "[snapshot]")
{
    for (const int hold : {128, 64}) // HOLD INFINITY (the default), and a finite HOLD with a RELEASE
    {
        CAPTURE(hold);
        AmpCard f;
        f.set("env.attack", 0);
        f.set("env.hold", static_cast<float>(hold));
        f.set("env.release", hold == 128 ? 0.0f : 64.0f);
        auto prev = f.frame();
        REQUIRE(prev.xa == Catch::Approx(prev.x0).margin(0.01));
        const auto first = prev;
        for (int i = 1; i <= 127; ++i)
        {
            CAPTURE(i);
            const auto e = f.knob(2, 1);
            CHECK(e.xa > prev.xa + 0.2f);         // every detent moves the attack corner, in the turn's direction
            CHECK(e.xPeak >= prev.xPeak - 1e-3f); // and never pulls the end of HOLD back
            CHECK(e.xr >= prev.xr - 1e-3f);
            prev = e;
        }
        CHECK(prev.xa - first.xa == Catch::Approx(0.5f * prev.w).margin(0.5)); // 0 … 32 s across half the thumbnail
        for (int i = 0; i < 127; ++i)                                          // and back: the same places
            prev = f.knob(2, -1);
        CHECK(prev.xa == Catch::Approx(first.xa).margin(0.01));
        CHECK(prev.xPeak == Catch::Approx(first.xPeak).margin(0.01));
    }
}

TEST_CASE("snapshot.track_menu: the AMP ENVELOPE thumbnail follows HOLD and RELEASE, each moving only its corner",
          "[snapshot]")
{
    AmpCard f;
    f.set("env.attack", 0);
    f.set("env.hold", 0);
    f.set("env.release", 64);
    auto prev = f.frame();
    for (int i = 1; i <= 128; ++i) // HOLD 1 ms … 10 s, then INFINITY
    {
        CAPTURE(i);
        const auto e = f.knob(3, 1);
        CHECK(e.xPeak > prev.xPeak + 0.2f);
        CHECK(e.xa == Catch::Approx(prev.xa).margin(1e-3));                        // ATTACK's corner stays
        CHECK(e.xr - e.xPeak == Catch::Approx(prev.xr - prev.xPeak).margin(1e-3)); // the release keeps its length
        prev = e;
    }
    CHECK(prev.xPeak == Catch::Approx(prev.x0 + 0.55f * prev.w).margin(0.5)); // HOLD INFINITY at 55 %
    f.set("env.hold", 64);
    f.set("env.release", 0);
    prev = f.frame();
    const auto first = prev;
    for (int i = 1; i <= 127; ++i) // RELEASE 1 ms … 20 s
    {
        CAPTURE(i);
        const auto e = f.knob(4, 1);
        CHECK(e.xr > prev.xr + 0.2f);
        CHECK(e.xPeak == Catch::Approx(prev.xPeak).margin(1e-3)); // the end of HOLD stays
        prev = e;
    }
    CHECK(prev.xr - first.xr == Catch::Approx(0.45f * prev.w).margin(0.5));
}

TEST_CASE("snapshot.track_menu: the AMP ENVELOPE thumbnail keeps the peak at RELEASE INFINITY and follows SYNC",
          "[snapshot]")
{
    AmpCard f;
    for (const int hold : {128, 64})
    {
        CAPTURE(hold);
        f.set("env.hold", static_cast<float>(hold));
        f.set("env.release", 128); // INFINITY: the level stays where the release starts (no fall drawn)
        const auto e = f.frame();
        CHECK(e.xPeak == Catch::Approx(e.x0 + e.w).margin(0.01));
        CHECK(e.xr == Catch::Approx(e.x0 + e.w).margin(0.01));
    }
    // SYNC: the times are the AMP ENVELOPE page's note values at the tempo (ENV-003).
    namespace env = params::display::ampenv;
    f.set("env.hold", 128);
    f.set("env.release", 0);
    f.set("env.attack", 64);
    const float plain = f.frame().xa;
    f.set("env.sync", 1);
    const auto e = f.frame();
    const double bpm = std::max(20.0, std::strtod(f.fx.shell->state().bpm.text, nullptr));
    const double s = env::envSecondsExact(env::EnvStage::Attack, 64, true, bpm);
    const auto range = env::stageRange(env::EnvStage::Attack);
    CHECK(e.xa ==
          Catch::Approx(static_cast<double>(e.x0) + 0.5 * static_cast<double>(e.w) * std::log(s / range.minSeconds) /
                                                        std::log(range.maxSeconds / range.minSeconds))
              .margin(0.05));
    CHECK(std::abs(e.xa - plain) > 2.0f);
}

#include "gui/core/Touch.h"
#include "gui/screens/trackmenu/TrackNameView.h"
#include "gui/widgets/Dialog.h"

#include <cmath>
#include <string>

namespace
{
void tapAt(snapshot::ShellFixture& fx, float x, float y)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
    e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
    e.value = gui::touch::kDown;
    fx.shell->dispatch(e, fx.now);
    e.value = gui::touch::kUp;
    fx.shell->dispatch(e, fx.now);
    fx.settle();
}
} // namespace

TEST_CASE("snapshot.track_menu: CC pages are reached from a MIDI track's module cards", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.menu"));
    const auto hasLabel = [&](std::string_view label) {
        const auto& frame = fx.settle();
        return std::any_of(frame.commands().begin(), frame.commands().end(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && frame.textOf(cmd) == label;
        });
    };
    REQUIRE(hasLabel("PLAYBACK"));
    CHECK_FALSE(hasLabel("CC2"));

    snapshot::selectFixtureTrack(fx, "track.cc2");
    REQUIRE(hasLabel("CC2"));
    const gui::RectF card {355, 268, 139, 80}; // the 2 × 2 tiles' top right
    tapAt(fx, card.x + card.w / 2, card.y + card.h / 2);
    tapAt(fx, card.x + card.w / 2, card.y + card.h / 2);
    CHECK(fx.shell->current().id == "track.cc2");
    CHECK(hasLabel("MIDI CH.10"));
    CHECK(fx.shell->state().tracks[0].typeBadge == "SMPL");
}

TEST_CASE("snapshot.track_menu: a tap on the name row opens TRACK NAME; OK renames the track (freesp16)", "[snapshot]")
{
    snapshot::ShellFixture fx;
    int renamedScene = -1, renamedTrack = -1;
    std::string renamed = "-";
    gui::screens::TrackNameView view;
    view.setName = [&](int s, int t, std::string_view n) {
        renamedScene = s;
        renamedTrack = t;
        renamed = std::string(n);
    };
    fx.views[std::string(gui::screens::kTrackNameView)] = &view;
    fx.shell->selectTrack(3);
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    tapAt(fx, 200, 224); // the name row: the dialog on the first tap
    auto* d = dynamic_cast<gui::Dialog*>(fx.shell->topPopup());
    REQUIRE(d != nullptr);
    CHECK(d->valid()); // an empty field may be confirmed: the sample's name again
    d->text("HIHAT");
    d->finish(1);
    CHECK(renamedScene == 0);
    CHECK(renamedTrack == 2);
    CHECK(renamed == "HIHAT");
}

TEST_CASE("snapshot.track_menu: an own name with its sample's name after it, and the pencil (freesp16)", "[snapshot]")
{
    snapshot::ShellFixture fx;
    auto& t = fx.shell->state().tracks[0];
    t.ownName = "KICK";
    t.sampleName = t.name;
    t.name = "KICK";
    REQUIRE(fx.shell->open("track.menu"));
    const auto& dl = fx.settle();
    bool own = false, sample = false;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
        {
            own |= dl.textOf(c) == "KICK";
            sample |= dl.textOf(c) == "Kick_01";
        }
    CHECK(own);
    CHECK(sample);
}

TEST_CASE("snapshot.track_menu: a long FX name keeps FX1 in place and stays inside its card", "[snapshot]")
{
    const gui::TextMeasure measure = &snapshot::measure;
    gui::FocusState focus;
    gui::ModuleCardModel m;
    m.slot = 1;
    m.compact = true;
    m.thumb = gui::ModuleCardModel::Thumb::Effect;
    const std::string_view title = "FX1 : hdslave Cortex Filter Deluxe";
    m.title = title;
    m.nameAt = 6;
    const auto card = gui::ModuleCard::rect(m.slot, m.compact);
    struct Drawn
    {
        std::string text;
        gui::DrawCmd cmd;
    };
    const auto texts = [](const gui::DrawList& dl)
    {
        std::vector<Drawn> out;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text)
                out.push_back({std::string(dl.textOf(c)), c});
        return out;
    };

    SECTION("SCROLL NAMES OFF: the name is shortened in the room after FX1")
    {
        gui::UiContext ctx{gui::theme::palette(gui::theme::Skin::Classic), measure, 0, focus};
        gui::DrawList dl;
        gui::ModuleCard::draw(dl, ctx, m);
        const auto t = texts(dl);
        REQUIRE(t.size() == 2);
        CHECK(t[0].text == "FX1 : ");
        CHECK(t[0].cmd.align == gui::Align::Left);
        CHECK(t[0].cmd.rect.x > card.x);
        CHECK(t[1].text != "hdslave Cortex Filter Deluxe");
        CHECK(t[1].text.find("\xE2\x80\xA6") != std::string::npos); // shortened in the middle
        CHECK(t[1].cmd.rect.x == t[0].cmd.rect.x + measure(t[0].cmd.style, "FX1 : "));
        CHECK(t[1].cmd.rect.x + measure(t[1].cmd.style, t[1].text) <= card.right());
    }
    SECTION("SCROLL NAMES ON: the name scrolls inside the card in DRIFTOS; FX1 stays put")
    {
        std::uint64_t wake = ~std::uint64_t {0};
        gui::UiContext ctx{gui::theme::palette(gui::theme::Skin::DriftOS), measure, 0, focus, 0, 36, 0.625f, &wake};
        ctx.scrollNames = true;
        gui::DrawList dl;
        gui::ModuleCard::draw(dl, ctx, m);
        auto t = texts(dl);
        REQUIRE(t.size() == 2);
        CHECK(t[0].text == "FX1 : ");
        CHECK_FALSE(t[0].cmd.marquee);
        CHECK(t[1].text == "hdslave Cortex Filter Deluxe");
        CHECK(t[1].cmd.marquee);
        CHECK(t[1].cmd.textClip.left == t[1].cmd.rect.x);
        CHECK(t[1].cmd.textClip.right <= card.right());
        CHECK(t[1].cmd.scrollPixels == 0); // still at the start through the hold
        ctx.trackTextStep = 36 + 20;
        dl.clear();
        gui::ModuleCard::draw(dl, ctx, m);
        t = texts(dl);
        REQUIRE(t.size() == 2);
        CHECK(t[0].cmd.rect.x == card.x + gui::tokens::space[2]);
        CHECK(t[1].cmd.scrollPixels == 20);
    }
    SECTION("a name that shows whole in the card stays one still, centred title")
    {
        // TAPE ECHO is 131.25 lpx: inside the card's 139, though past a 12 lpx edge's 131.
        for (const std::string_view fits : {"FX1 : DELAY", "FX1 : TAPE ECHO"})
        {
            CAPTURE(fits);
            m.title = fits;
            std::uint64_t wake = ~std::uint64_t {0};
            gui::UiContext ctx{gui::theme::palette(gui::theme::Skin::DriftOS), measure, 0, focus, 40, 36, 0.625f,
                               &wake};
            ctx.scrollNames = true;
            gui::DrawList dl;
            gui::ModuleCard::draw(dl, ctx, m);
            const auto t = texts(dl);
            REQUIRE(t.size() == 1);
            CHECK(t[0].text == fits);
            CHECK(t[0].cmd.align == gui::Align::Centre);
            CHECK_FALSE(t[0].cmd.marquee);
            CHECK(measure(t[0].cmd.style, fits) <= card.w - 16); // whole inside the card
        }
    }
}

TEST_CASE("snapshot.track_menu: the LFO card's SPEED shows the SYNC division, as the LFO page does", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    const auto r = gui::ModuleCard::rect(6, true); // a sample track's LFO card
    tapAt(fx, r.x + r.w / 2, r.y + r.h / 2);
    fx.settle();
    REQUIRE(fx.shell->current().id == "track.menu");
    REQUIRE(fx.shell->strip().model().tab == "LFO");
    const auto scope = fx.shell->state().trackScope();
    const auto speed = [&] {
        fx.settle();
        return std::string(fx.shell->strip().model().columns[0].valueText);
    };
    namespace lfo = params::display::lfo;
    fx.values.set("lfo.speed", scope, lfo::syncDivisionKnob(9)); // "4": four steps a cycle
    CHECK(speed().empty()); // SYNC off: the column's own formatter (the free rate)
    fx.values.set("lfo.sync", scope, 1);
    CHECK(speed() == "4");
    fx.values.set("lfo.speed", scope, lfo::syncDivisionKnob(13));
    CHECK(speed() == "1/2");
}

TEST_CASE("snapshot.track_menu: in 2000 MODE the AMP ENVELOPE thumbnail shows the 2000's times", "[snapshot][mode2000]")
{
    namespace env = params::display::ampenv;
    AmpCard f;
    f.set("env.hold", 128);
    f.set("env.release", 0);
    f.set("env.attack", 110); // DriftOS 7.27 s; the 2000's ATTACK 87, 3785 ms, whose rate (1 a frame) lasts 2978 ms
    const auto at = [](const EnvThumb& e, double seconds)
    {
        const auto range = env::stageRange(env::EnvStage::Attack);
        return static_cast<double>(e.x0) + 0.5 * static_cast<double>(e.w) * std::log(seconds / range.minSeconds) /
                                               std::log(range.maxSeconds / range.minSeconds);
    };
    auto e = f.frame();
    CHECK(e.xa == Catch::Approx(at(e, env::envSecondsExact(env::EnvStage::Attack, 110, false, 120))).margin(0.05));
    f.set("project.mode2000", 1);
    e = f.frame();
    CHECK(e.xa == Catch::Approx(at(e, 2.978)).margin(0.05));
    // HOLD (knob 3) is the DECAY MODE switch: down is START, whose decay starts at the attack's end (no plateau).
    const float endPlateau = e.xPeak - e.xa;
    e = f.knob(3, -1);
    CHECK(f.fx.values.get("env.hold", f.fx.shell->state().trackScope(1)) == 0.0f);
    CHECK(e.xPeak - e.xa <= 2.0f);
    CHECK(endPlateau > e.xPeak - e.xa + 5.0f);
    e = f.knob(3, 1);
    CHECK(f.fx.values.get("env.hold", f.fx.shell->state().trackScope(1)) == 128.0f);
    CHECK(e.xPeak - e.xa == Catch::Approx(endPlateau));
    // A short ATTACK in START: ATTACK 4 (8 ms, a 7 ms ramp) and DECAY 22 (a 248 ms ramp); the decay starts on the
    // first timer, 20 ms after the hit, where the plateau ends (HOLD's end counts from the trigger). With DECAY 0 the
    // forced stop at 10 ms would come first.
    f.set("env.attack", 5);
    f.set("env.release", 28);
    f.set("env.hold", 0);
    e = f.frame();
    CHECK(e.xPeak == Catch::Approx(at(e, 0.02)).margin(0.5));
    f.set("env.attack", 110);
    f.set("env.release", 0);
    f.set("env.hold", 128);
    f.set("project.mode2000", 0); // OFF again: DriftOS's time
    e = f.frame();
    CHECK(e.xa == Catch::Approx(at(e, env::envSecondsExact(env::EnvStage::Attack, 110, false, 120))).margin(0.05));
}

// ---- The selector on the DEVICE CHAIN: a cursor through its places, the device under it on the six knobs ----------
namespace
{
// Five devices in the chain (FX1-FX5), FX3 bypassed: six places with the place to add one, more than the panel shows.
struct ChainFixture
{
    snapshot::ShellFixture fx;
    gui::screens::FxSlotsView slots;
    std::array<std::array<std::string, 6>, 5> keys;

    // `type`: the track's stored type (model::TrackType: 2 and 3 are EXTERNAL MIDI, 3 with the TORAIZ AS-1's header).
    explicit ChainFixture(float type = 0)
    {
        if (type != 0)
            fx.values.set("track.type", fx.shell->state().trackScope(), type);
        if (type == 2 || type == 3) // the header's TRACK TYPE reads the track's badge
            fx.shell->state().tracks[static_cast<std::size_t>(fx.shell->state().selectedTrack - 1)].typeBadge = "MIDI";
        static constexpr std::string_view names[] = {"DELAY", "REVERB", "CHORUS", "FILTER", "LO-FI"};
        for (int i = 0; i < 5; ++i)
        {
            auto& s = slots.slots[static_cast<std::size_t>(base::kInsertFxSlots[static_cast<std::size_t>(i)])];
            s.effect = "delay";
            s.name = names[i];
            s.bypass = i == 2;
            for (int k = 0; k < 6; ++k)
            {
                keys[static_cast<std::size_t>(i)][static_cast<std::size_t>(k)] =
                    "fx" + std::to_string(i + 1) + ".p" + std::to_string(k + 1);
                s.columns[static_cast<std::size_t>(k)] = keys[static_cast<std::size_t>(i)][static_cast<std::size_t>(k)];
            }
        }
        slots.changes = 1;
        fx.views["fx.slots"] = &slots;
        REQUIRE(fx.shell->open("track.menu"));
        fx.settle();
    }
    void send(hal::ControlEvent::Kind kind, hal::Control c, int value = 0)
    {
        hal::ControlEvent e;
        e.kind = kind;
        e.control = c;
        e.value = static_cast<std::int16_t>(value);
        fx.shell->dispatch(e, fx.now);
        fx.settle();
    }
    void turn(int detents) { send(hal::ControlEvent::Kind::Turn, hal::Control::Selector, detents); }
    std::string tab() const { return std::string(fx.shell->strip().model().tab); }
    // Turns forward one detent at a time until the strip names device 1 (at most 12 detents).
    bool toFirstDevice()
    {
        for (int k = 0; k < 12; ++k)
        {
            turn(1);
            if (tab().rfind("DEVICE 1 ", 0) == 0)
                return true;
        }
        return false;
    }
    gui::RectF panel() const
    {
        const auto a = gui::ModuleCard::rect(2, true), b = gui::ModuleCard::rect(4, true);
        return {a.x, a.y, b.right() - a.x, a.h};
    }
    // The 2 lpx accent outlines on the chain's places (the rotary's place); their x, left to right.
    std::vector<float> cursors()
    {
        std::vector<float> xs;
        const auto pr = panel();
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Stroke && c.strokeWidth == 2 && c.argb == gui::tokens::dark.accent &&
                c.rect.y > pr.y && c.rect.bottom() < pr.bottom() && c.rect.x > pr.x && c.rect.right() < pr.right())
                xs.push_back(c.rect.x);
        std::sort(xs.begin(), xs.end());
        return xs;
    }
};
} // namespace

TEST_CASE("snapshot.track_menu: the selector steps through the device chain's places, one outlined at a time",
          "[snapshot][device-rack]")
{
    ChainFixture c;
    CHECK(c.cursors().empty()); // BROWSE focused: no place is outlined
    REQUIRE(c.toFirstDevice());
    CHECK(c.tab() == "DEVICE 1 \xC2\xB7 DELAY");
    REQUIRE(c.cursors().size() == 1);
    const float first = c.cursors().front();
    CHECK(first < c.panel().x + 20);

    // Each detent is the next place; the knobs follow its device, bypassed or not.
    c.turn(1);
    CHECK(c.tab() == "DEVICE 2 \xC2\xB7 REVERB");
    REQUIRE(c.cursors().size() == 1);
    CHECK(c.cursors().front() == Catch::Approx(first + 126));
    c.turn(1);
    CHECK(c.tab() == "DEVICE 3 \xC2\xB7 CHORUS");
    for (const auto& col : c.fx.shell->strip().model().columns)
        CHECK(col.spec != nullptr);

    // Past the panel's right edge the chain scrolls so the whole place shows.
    c.turn(2);
    CHECK(c.tab() == "DEVICE 5 \xC2\xB7 LO-FI");
    REQUIRE(c.cursors().size() == 1);
    CHECK(c.cursors().front() + 118 <= c.panel().right());

    // The place to add a device: outlined, no device's knobs.
    c.turn(1);
    CHECK(c.tab() == "DEVICE CHAIN");
    CHECK(c.cursors().size() == 1);

    // One more leaves the chain for MIXER; back in from the right lands on the place to add one.
    c.turn(1);
    CHECK(c.cursors().empty());
    c.turn(-2);
    CHECK(c.tab() == "DEVICE 5 \xC2\xB7 LO-FI");
}

TEST_CASE("snapshot.track_menu: SHIFT + turn goes from line to line", "[snapshot][device-rack][fast-scroll]")
{
    constexpr std::string_view firstCard = "PLAYBACK";
    ChainFixture c; // BROWSE focused
    c.fx.shell->state().shift = true;
    c.turn(1);
    CHECK(c.tab() == firstCard);
    c.turn(1);
    const auto sequence = c.tab();
    CHECK(sequence != firstCard);
    CHECK(c.cursors().empty());
    c.turn(-1); // the cards' first again
    CHECK(c.tab() == firstCard);

    // From inside the chain: back to the line's first card, on to the line below.
    c.fx.shell->state().shift = false;
    REQUIRE(c.toFirstDevice());
    c.turn(2);
    REQUIRE(c.tab() == "DEVICE 3 \xC2\xB7 CHORUS");
    c.fx.shell->state().shift = true;
    c.turn(-1);
    CHECK(c.tab() == firstCard);
    c.fx.shell->state().shift = false;
    REQUIRE(c.toFirstDevice());
    c.fx.shell->state().shift = true;
    c.turn(1);
    CHECK(c.tab() == sequence);

    // Up past the actions to the header, whose first control is MUTE MODE.
    c.turn(-3);
    c.fx.shell->state().shift = false;
    const auto scope = c.fx.shell->state().trackScope();
    const float before = c.fx.values.get("track.muteMode", scope);
    c.send(hal::ControlEvent::Kind::Press, hal::Control::SelectorPush);
    CHECK(c.fx.values.get("track.muteMode", scope) != before);
}

TEST_CASE("snapshot.track_menu: SHIFT + turn goes back to the chain's start where it begins the line",
          "[snapshot][device-rack][fast-scroll]")
{
    ChainFixture c(1); // THRU: no card before the DEVICE CHAIN
    REQUIRE(c.toFirstDevice());
    c.turn(2);
    REQUIRE(c.tab() == "DEVICE 3 \xC2\xB7 CHORUS");
    c.fx.shell->state().shift = true;
    c.turn(-1);
    CHECK(c.tab() == "DEVICE 1 \xC2\xB7 DELAY");
    c.turn(-1); // the actions
    const auto actions = c.tab();
    CHECK(c.cursors().empty());
    c.turn(1);
    CHECK(c.tab() == "DEVICE 1 \xC2\xB7 DELAY");
    c.fx.shell->state().shift = false;
    c.turn(2);
    c.fx.shell->state().shift = true;
    c.turn(-2);
    CHECK(c.tab() == actions);
}

TEST_CASE("snapshot.track_menu: a held step hides the chain's cursor", "[snapshot][device-rack]")
{
    ChainFixture c;
    REQUIRE(c.toFirstDevice());
    REQUIRE(c.cursors().size() == 1);
    c.fx.shell->state().stepHeld = 1;
    c.fx.settle();
    CHECK(c.cursors().empty());
}

TEST_CASE("snapshot.track_menu: the Classic selector crosses the device chain scrollbar intact",
          "[snapshot][device-rack][classic-focus]")
{
    ChainFixture c;
    c.fx.shell->state().skin = gui::theme::Skin::Classic;
    REQUIRE(c.toFirstDevice());
    c.turn(1);
    const auto img = snapshot::render(c.fx.settle(), 800, 480);
    const auto pixel = [&](int x, int y) { return img.px[static_cast<std::size_t>(y * img.w + x)]; };
    constexpr auto frame = gui::tokens::classic.text1 & 0x00FFFFFFu;
    constexpr auto gap = gui::tokens::classic.bg & 0x00FFFFFFu;
    // The panel ends at (560, 272). The scrollbar runs through rows 268 and 269.
    CHECK(pixel(549, 268) == frame);
    CHECK(pixel(551, 268) == gap);
    CHECK(pixel(553, 268) == frame);
    CHECK(pixel(548, 269) == frame);
    CHECK(pixel(550, 269) == gap);
    CHECK(pixel(552, 269) == frame);
}

// For a person to judge (hidden: `tests_snapshot '[chain-gallery]'`): TRACK MENU with the selector on the chain's
// second device, in each skin, written as <artifacts>/chain-<skin>.ppm.
TEST_CASE("snapshot.track_menu: the chain's cursor in every skin", "[.][chain-gallery]")
{
    using gui::theme::Skin;
    const std::pair<Skin, std::string_view> skins[] = {
        {Skin::Dark, "dark"}, {Skin::Light, "light"}, {Skin::DriftOS, "driftos"}, {Skin::Classic, "classic"}};
    for (const auto& [skin, name] : skins)
    {
        CAPTURE(name);
        ChainFixture c;
        c.fx.shell->state().skin = skin;
        REQUIRE(c.toFirstDevice());
        c.turn(1);
        const auto file = std::string(APP_ARTIFACT_DIR) + "/chain-" + std::string(name) + ".ppm";
        snapshot::writePpm(snapshot::render(c.fx.settle(), 800, 480), file);
    }
}

TEST_CASE("snapshot.track_menu: an EXTERNAL MIDI track's AUDIO chip cycles OFF, IN 1-2, IN 1, IN 2",
          "[snapshot][synthInput]")
{
    snapshot::ShellFixture fx;
    const auto scope = fx.shell->state().trackScope();
    const gui::RectF chip {456, 210, 112, 28};
    const auto drawn = [&](std::string_view label, bool inChip) {
        const auto& frame = fx.settle();
        return std::any_of(frame.commands().begin(), frame.commands().end(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && frame.textOf(c) == label &&
                   (! inChip || (c.rect.x >= chip.x && c.rect.x <= chip.right() && c.rect.y >= chip.y - 8 &&
                                 c.rect.y <= chip.bottom()));
        });
    };

    REQUIRE(fx.shell->open("track.menu"));
    CHECK_FALSE(drawn("AUDIO", false)); // a SAMPLE track has no AUDIO IN
    fx.shell->open("home");
    fx.values.set("track.type", scope, GENERATE(2.0f, 3.0f)); // EXTERNAL MIDI
    REQUIRE(fx.shell->open("track.menu"));
    CHECK(drawn("AUDIO", true));
    CHECK(drawn("OFF", true)); // a new or old project: OFF
    snapshot::writePpm(snapshot::render(fx.settle()),
                       std::string(APP_ARTIFACT_DIR) + "/track-menu-synth-audio-off.ppm");

    tapAt(fx, chip.x + chip.w / 2, chip.y + chip.h / 2); // the first tap focuses it and binds its knobs
    CHECK(fx.values.get("track.synthInput", scope) == 0.0f);
    CHECK(drawn("AUDIO IN", false)); // the knob strip's title
    const char* shown[] = {"IN 1-2", "IN 1", "IN 2", "OFF"};
    for (int k = 0; k < 4; ++k)
    {
        CAPTURE(k);
        tapAt(fx, chip.x + chip.w / 2, chip.y + chip.h / 2);
        CHECK(fx.values.get("track.synthInput", scope) == static_cast<float>((k + 1) % 4));
        CHECK(drawn(shown[k], true));
        if (k == 0)
            snapshot::writePpm(snapshot::render(fx.settle()),
                               std::string(APP_ARTIFACT_DIR) + "/track-menu-synth-audio-stereo.ppm");
    }
    // The name row still opens TRACK NAME left of the chip.
    tapAt(fx, 400, 224);
    CHECK(dynamic_cast<gui::Dialog*>(fx.shell->topPopup()) != nullptr);
}

namespace
{
// CC1–CC4 occupy the full row until the audio return needs the space for its chain.
constexpr gui::RectF kCcRow[] = {{200, 268, 172, 168}, {380, 268, 172, 168}, {560, 268, 172, 168}, {740, 268, 172, 168}};
constexpr gui::RectF kCcTiles[] = {{200, 268, 152, 80}, {360, 268, 152, 80}, {200, 356, 152, 80}, {360, 356, 152, 80}};
constexpr gui::RectF kMixerCard {920, 268, 160, 80};
constexpr gui::RectF kLfoCard {1088, 268, 160, 168};
// The MIXER card's L and R meters stand upright: two 10 lpx wide wells, taller than wide, side by side in the card.
bool uprightMeters(const gui::DrawList& dl, gui::RectF card)
{
    std::vector<float> xs;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.rect.w == 10 && c.rect.h > 60 && c.rect.x >= card.x &&
            c.rect.right() <= card.right() && c.rect.y >= card.y && c.rect.bottom() <= card.bottom() &&
            std::find(xs.begin(), xs.end(), c.rect.x) == xs.end())
            xs.push_back(c.rect.x);
    return xs.size() == 2;
}
// On the compact mixer, L and R run horizontally above MIDI XY.
bool compactAudioMeters(const gui::DrawList& dl)
{
    std::vector<float> ys;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.rect.h == 6 && c.rect.w > 100 && c.rect.x >= kMixerCard.x &&
            c.rect.right() <= kMixerCard.right() && c.rect.y >= kMixerCard.y && c.rect.bottom() <= kMixerCard.bottom() &&
            std::find(ys.begin(), ys.end(), c.rect.y) == ys.end())
            ys.push_back(c.rect.y);
    return ys.size() == 2;
}
bool textAt(const gui::DrawList& dl, std::string_view text, gui::RectF r)
{
    return std::any_of(dl.commands().begin(), dl.commands().end(), [&](const auto& c) {
        return c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text && c.rect.x >= r.x && c.rect.x <= r.right() &&
               c.rect.y >= r.y - 8 && c.rect.y <= r.bottom();
    });
}
} // namespace

TEST_CASE("snapshot.track_menu: EXTERNAL MIDI makes room for DEVICE CHAIN only with an audio return",
          "[snapshot][synthInput][device-rack]")
{
    const float type = GENERATE(2.0f, 3.0f);
    ChainFixture c(type);
    const auto input = GENERATE(0.0f, 1.0f, 2.0f, 3.0f);
    const auto& cards = input == 0 ? kCcRow : kCcTiles;
    c.fx.values.set("track.synthInput", c.fx.shell->state().trackScope(), input);
    const auto& dl = c.fx.settle();
    CHECK(textAt(dl, type == 3.0f ? "TORAIZ AS-1" : "Generic MIDI", {156, 168, 284, 32}));
    CHECK(textAt(dl, "EXTERNAL MIDI", {0, 0, 1280, 260}));
    CHECK(textAt(dl, "NOTE", gui::ModuleCard::rect(0, true)));
    const char* ccs[] = {"CC1", "CC2", "CC3", "CC4"};
    for (int k = 0; k < 4; ++k)
        CHECK(textAt(dl, ccs[k], cards[k]));
    CHECK(textAt(dl, "DEVICE CHAIN", c.panel()) == (input != 0));
    CHECK(textAt(dl, input == 0 ? "MIDI MIXER" : "MIXER", kMixerCard));
    CHECK(textAt(dl, "MIDI XY", {920, 356, 160, 80}));
    CHECK(textAt(dl, "LFO", kLfoCard));

    // A CC tile takes the focus on the first tap (its page's knobs), and opens its page on the second.
    for (int k = 0; k < 4; ++k)
    {
        CAPTURE(k);
        const auto r = cards[k];
        tapAt(c.fx, r.x + r.w / 2, r.y + r.h / 2);
        CHECK(c.tab() == ccs[k]);
        tapAt(c.fx, r.x + r.w / 2, r.y + r.h / 2);
        CHECK(c.fx.shell->current().id == "track.cc" + std::to_string(k + 1));
        c.fx.shell->back();
        c.fx.settle();
        REQUIRE(c.fx.shell->current().id == "track.menu");
        CHECK(c.tab() == ccs[k]); // BACK lands on the tile
    }
    tapAt(c.fx, kMixerCard.x + kMixerCard.w / 2, kMixerCard.y + kMixerCard.h / 2);
    CHECK(c.tab() == (input == 0 ? "MIDI MIXER" : "MIXER"));
}

TEST_CASE("snapshot.track_menu: the selector skips hidden inserts in both directions", "[snapshot][synthInput][device-rack]")
{
    ChainFixture c(GENERATE(2.0f, 3.0f));
    tapAt(c.fx, 826, 352);
    REQUIRE(c.tab() == "CC4");
    c.turn(1);
    CHECK(c.tab() == "MIDI MIXER");
    c.turn(-1);
    CHECK(c.tab() == "CC4");
    c.fx.values.set("track.synthInput", c.fx.shell->state().trackScope(), 1);
    c.fx.settle();
    c.turn(1);
    REQUIRE(c.tab().starts_with("DEVICE 1 "));
    c.fx.values.set("track.synthInput", c.fx.shell->state().trackScope(), 0);
    c.fx.settle();
    CHECK(c.tab() == "MIDI MIXER");
    c.turn(-1);
    CHECK(c.tab() == "CC4");
}

TEST_CASE("snapshot.track_menu: an audio return puts the chain between CC4 and MIXER",
          "[snapshot][synthInput][device-rack]")
{
    ChainFixture c(3.0f);
    c.fx.values.set("track.synthInput", c.fx.shell->state().trackScope(), 1);
    c.fx.settle();
    // SELECT CH holds the focus on opening; the header, then the row.
    std::vector<std::string> tabs;
    for (int k = 0; k < 17; ++k)
    {
        c.turn(1);
        tabs.push_back(c.tab());
    }
    const auto at = [&](std::string_view t) { return std::find(tabs.begin(), tabs.end(), t) - tabs.begin(); };
    const auto note = at("NOTE"), cc1 = at("CC1"), cc4 = at("CC4"), d1 = at("DEVICE 1 \xC2\xB7 DELAY"),
               d5 = at("DEVICE 5 \xC2\xB7 LO-FI"), mixer = at("MIXER"), lfo = at("LFO");
    REQUIRE(lfo < static_cast<long>(tabs.size()));
    CHECK(cc1 == note + 1);
    CHECK(at("CC2") == cc1 + 1);
    CHECK(at("CC3") == cc1 + 2);
    CHECK(cc4 == cc1 + 3);
    CHECK(d1 == cc4 + 1);
    CHECK(d5 == d1 + 4);
    CHECK(tabs[static_cast<std::size_t>(d5 + 1)] == "DEVICE CHAIN"); // the place to add one
    CHECK(mixer == d5 + 2);
    CHECK(lfo == mixer + 2); // MIDI XY has a selector stop between the mixer and LFO

    // A push on a device opens it in the rack, and BACK lands on it again.
    c.turn(static_cast<int>(d1 - static_cast<long>(tabs.size()) + 1));
    REQUIRE(c.tab() == "DEVICE 1 \xC2\xB7 DELAY");
    c.send(hal::ControlEvent::Kind::Press, hal::Control::SelectorPush);
    REQUIRE(c.fx.shell->current().id == "track.rack");
    c.fx.shell->back();
    c.fx.settle();
    REQUIRE(c.fx.shell->current().id == "track.menu");
    CHECK(c.tab() == "DEVICE 1 \xC2\xB7 DELAY");
}

TEST_CASE("snapshot.track_menu: BACK finds its card by name when the track's type changed on the page",
          "[snapshot][synthInput][device-rack]")
{
    // LFO is the 8th card on an EXTERNAL MIDI track, the 7th on a Sample track; the DEVICE CHAIN the 6th and 3rd.
    for (const auto& [from, to] : {std::pair {3.0f, 0.0f}, std::pair {0.0f, 3.0f}})
    {
        CAPTURE(from, to);
        ChainFixture c(from);
        bool found = false;
        for (int k = 0; k < 24 && ! found; ++k)
        {
            c.turn(1);
            found = c.tab() == "LFO";
        }
        REQUIRE(found);
        const auto menu = c.fx.shell->current().id;
        c.send(hal::ControlEvent::Kind::Press, hal::Control::SelectorPush);
        REQUIRE(c.fx.shell->current().id != menu);
        c.fx.values.set("track.type", c.fx.shell->state().trackScope(), to);
        c.fx.shell->back();
        c.fx.settle();
        REQUIRE(c.fx.shell->current().id == "track.menu");
        CHECK(c.tab() == "LFO");
    }
}


TEST_CASE("snapshot.track_menu: the MIXER card is 112 wide with upright meters in every theme, LFO taking the room",
          "[snapshot][device-rack]")
{
    using gui::theme::Skin;
    for (const Skin skin : {Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic})
    {
        CAPTURE(static_cast<int>(skin));
        ChainFixture c;
        c.fx.shell->state().skin = skin;
        const auto& dl = c.fx.settle();
        const auto slot5 = gui::ModuleCard::rect(5, true), slot6 = gui::ModuleCard::rect(6, true);
        const gui::RectF mixer {slot5.x, slot5.y, 112, slot5.h};
        const gui::RectF lfo {slot6.x - 48, slot6.y, slot6.w + 48, slot6.h};
        CHECK(textAt(dl, "MIXER", mixer));
        CHECK(uprightMeters(dl, mixer));
        CHECK(textAt(dl, "LFO", lfo));
        CHECK(mixer.right() + 16 == lfo.x);
    }
}

TEST_CASE("snapshot.track_menu: an EXTERNAL MIDI track with AUDIO IN on shows the regular MIXER in place of MIDI MIXER",
          "[snapshot][synthInput][device-rack]")
{
    ChainFixture c(3.0f);
    const auto scope = c.fx.shell->state().trackScope();
    CHECK(textAt(c.fx.settle(), "MIDI MIXER", kMixerCard));
    tapAt(c.fx, kMixerCard.x + kMixerCard.w / 2, kMixerCard.y + kMixerCard.h / 2);
    REQUIRE(c.tab() == "MIDI MIXER");

    // AUDIO IN on (IN 1-2, IN 1 or IN 2): the card and the knobs are the regular MIXER's, with the focus kept on it.
    for (const float in : {1.0f, 2.0f, 3.0f})
    {
        CAPTURE(in);
        c.fx.values.set("track.synthInput", scope, in);
        const auto& dl = c.fx.settle();
        CHECK(textAt(dl, "MIXER", kMixerCard));
        CHECK_FALSE(textAt(dl, "MIDI MIXER", kMixerCard));
        CHECK(compactAudioMeters(dl)); // the track's L and R meters, not the MIDI activity
        CHECK(c.tab() == "MIXER");
    }
    // AUDIO IN OFF: MIDI MIXER again.
    c.fx.values.set("track.synthInput", scope, 0.0f);
    CHECK(textAt(c.fx.settle(), "MIDI MIXER", kMixerCard));
    CHECK_FALSE(compactAudioMeters(c.fx.settle()));
    CHECK(c.tab() == "MIDI MIXER");
    // The LFO stays put and the four CC cards expand again.
    CHECK(textAt(c.fx.settle(), "LFO", kLfoCard));
    for (int k = 0; k < 4; ++k)
        CHECK(textAt(c.fx.settle(), std::string("CC") + std::to_string(k + 1), kCcRow[k]));
}

// For a person to judge (hidden: `tests_snapshot '[synth-chain-gallery]'`): an EXTERNAL MIDI track's TRACK MENU with
// the selector on the chain's second device, in each skin, written as <artifacts>/synth-chain-<skin>.ppm.
TEST_CASE("snapshot.track_menu: the EXTERNAL MIDI row in every skin", "[.][synth-chain-gallery]")
{
    using gui::theme::Skin;
    const std::pair<Skin, std::string_view> skins[] = {
        {Skin::Dark, "dark"}, {Skin::Light, "light"}, {Skin::DriftOS, "driftos"}, {Skin::Classic, "classic"}};
    for (const auto& [skin, name] : skins)
    {
        CAPTURE(name);
        ChainFixture c(3.0f);
        c.fx.shell->state().skin = skin;
        c.fx.values.set("track.synthInput", c.fx.shell->state().trackScope(), 1);
        c.fx.settle();
        REQUIRE(c.toFirstDevice());
        c.turn(1);
        const auto file = std::string(APP_ARTIFACT_DIR) + "/synth-chain-" + std::string(name) + ".ppm";
        snapshot::writePpm(snapshot::render(c.fx.settle(), 800, 480), file);
        // AUDIO IN on, the synth playing: the regular MIXER with its meters (synth-audio-<skin>.ppm), then a Sample
        // track's row with the same level (sample-mixer-<skin>.ppm).
        gui::MeterSnapshot meters;
        meters.trackPeak[0] = {0.5f, 0.35f};
        c.fx.shell->feeds().supply(meters, {});
        snapshot::writePpm(snapshot::render(c.fx.settle(), 800, 480),
                           std::string(APP_ARTIFACT_DIR) + "/synth-audio-" + std::string(name) + ".ppm");
        ChainFixture sample;
        sample.fx.shell->state().skin = skin;
        sample.fx.shell->feeds().supply(meters, {});
        snapshot::writePpm(snapshot::render(sample.fx.settle(), 800, 480),
                           std::string(APP_ARTIFACT_DIR) + "/sample-mixer-" + std::string(name) + ".ppm");
    }
    // Full size, dark: CC2 focused, CC3 bypassed (synth-chain-tiles.ppm).
    ChainFixture c(3.0f);
    c.fx.values.set("midi.cc3Bypass", c.fx.shell->state().trackScope(), 1.0f);
    tapAt(c.fx, kCcRow[1].x + 38, kCcRow[1].y + 40);
    snapshot::writePpm(snapshot::render(c.fx.settle()), std::string(APP_ARTIFACT_DIR) + "/synth-chain-tiles.ppm");
}

TEST_CASE("snapshot.track_menu: in 2000 MODE a note too short to sound draws a flat AMP ENVELOPE thumbnail",
          "[snapshot][mode2000]")
{
    // The 2000's 30 ms rule (docs/2000-mode.md): a 1000-frame sample (22 ms) plays nothing. The thumbnail draws no
    // sound: a line along its bottom in the warning ink, no peak.
    const gui::WaveOverview overview {.levels = {}, .frames = 1000};
    gui::screens::SampleViews samples;
    samples.tracks[0] = {&overview, overview.frames};
    AmpCard f;
    f.fx.views["samples"] = &samples;
    const auto& p = gui::theme::palette(f.fx.shell->state().skin);
    const auto t = gui::ModuleCard::thumb(gui::ModuleCard::rect(1, true));
    const auto warnInThumb = [&]
    {
        int n = 0;
        for (const auto& c : f.fx.settle().commands())
            n += c.op == gui::DrawCmd::Op::Fill && c.argb == p.warn && c.rect.x >= t.x && c.rect.right() <= t.right() &&
                         c.rect.y >= t.bottom() - 12 && c.rect.bottom() <= t.bottom()
                     ? 1
                     : 0;
        return n;
    };
    CHECK(warnInThumb() == 0); // 2000 MODE OFF
    CHECK(f.frame().xPeak > 0);
    f.set("project.mode2000", 1);
    CHECK(warnInThumb() > 0);
    CHECK(f.frame().xPeak < 0);
    samples.tracks[0].frames = 44100;
    CHECK(warnInThumb() == 0);
    CHECK(f.frame().xPeak > 0);
}
