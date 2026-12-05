// The knobs' live markers (ParamSource::liveOf; in the app the engine's UiFeed::fxInserts through the FX key layer):
// the effect panel's knob glyph gets an accent dot on its arc at the value the effect hears now, and the strip
// column (the FX page's and TRACK MENU's FX dock) an accent tick on its value track (gui/widgets/LiveMarks.h, as the
// track values' marks); the readout stays the set value. A change of the live serial redraws; nothing is drawn while
// the live value sits on the knob's own or while a held step shows its locks. No reference frame changes: without
// live values nothing is added.
#include "gui/screens/effects/FxView.h"
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <string>

namespace
{
constexpr std::string_view kKey = "send.amount"; // a key with a column (the fixture has no FX key layer), 0–127

struct Panel
{
    snapshot::ShellFixture fx;
    gui::screens::FxSlotsView slots;
    Panel()
    {
        auto& s = slots.slots[0];
        s.effect = "delay";
        s.name = "DELAY";
        s.visual = "none";
        s.columns[0] = kKey;
        slots.changes = 1;
        fx.views["fx.slots"] = &slots;
        REQUIRE(fx.shell->open("track.fx1"));
        fx.settle();
    }
    std::uint16_t scope() const { return fx.shell->state().trackScope(); }
    void live(float v)
    {
        fx.values.live[{std::string(kKey), scope()}] = v;
        ++fx.values.liveChanges;
    }
};

// Fills of the accent, w × h, with their top inside [y0, y1].
int accentFills(const gui::DrawList& dl, float w, float h, float y0, float y1)
{
    int n = 0;
    for (const auto& c : dl.commands())
        n += c.op == gui::DrawCmd::Op::Fill && c.argb == gui::tokens::dark.accent && c.rect.w == w && c.rect.h == h &&
                     c.rect.y >= y0 && c.rect.y <= y1
                 ? 1
                 : 0;
    return n;
}
int knobDots(const gui::DrawList& dl) { return accentFills(dl, 8, 8, 500, 590); }  // on the knob arc (y 548 ± 33)
int stripTicks(const gui::DrawList& dl) { return accentFills(dl, 4, 12, 724, 744); } // on the strip's value track
} // namespace

TEST_CASE("fx live marker: the knob and its strip column show the value the effect hears", "[snapshot][fx][fx-live]")
{
    Panel p;
    CHECK(knobDots(p.fx.dl) == 0); // no live values: the page as before
    CHECK(stripTicks(p.fx.dl) == 0);

    p.live(0.0f); // live, on the knob's own value (SEND AMOUNT 0): nothing to mark
    const auto& still = p.fx.settle();
    CHECK(knobDots(still) == 0);
    CHECK(stripTicks(still) == 0);
    CHECK_FALSE(p.fx.shell->dirty(p.fx.now + 1000));

    ++p.fx.values.liveChangesOf["track.volume"]; // the track's heard VOLUME: not on this page
    CHECK_FALSE(p.fx.shell->dirty(p.fx.now + 1000));
    p.live(100.0f); // moved by a modulation
    CHECK(p.fx.shell->dirty(p.fx.now + 1000)); // the serial changed: a redraw
    const auto& moved = p.fx.settle();
    CHECK(knobDots(moved) == 1);
    CHECK(stripTicks(moved) == 1);
    bool readout = false; // the strip's readout stays the set value
    for (const auto& c : moved.commands())
        readout = readout || (c.op == gui::DrawCmd::Op::Text && moved.textOf(c) == "100");
    CHECK_FALSE(readout);

    p.fx.shell->state().stepHeld = 1; // a held step shows its locks, not the moving value
    const auto& held = p.fx.settle();
    CHECK(knobDots(held) == 0);
    CHECK(stripTicks(held) == 0);
}
