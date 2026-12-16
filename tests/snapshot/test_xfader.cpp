// XFADER (freesp16): MIXER's rail item XFADER (above OUTPUT SETTING) opens the crossfader — the playing pattern's
// groups as chips, HP A / HP B / AUTO LENGTH, the AUTO card and the fader (the xf.* values are the app's: the
// fixture's table reads them as 0, the fader at A). Golden: tests/snapshot/v1/xfader.dl.
#include "snapshot/Fixture.h"

#include "gui/core/Touch.h"
#include "gui/screens/xfader/XfaderView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace
{
void tap(snapshot::ShellFixture& fx, float x, float y)
{
    for (const int phase : {gui::touch::kDown, gui::touch::kUp})
    {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        e.value = static_cast<std::int16_t>(phase);
        fx.shell->dispatch(e, fx.now);
    }
}
} // namespace

TEST_CASE("snapshot.xfader: MIXER's XFADER opens the crossfader (freesp16)", "[snapshot]")
{
    snapshot::ShellFixture fx;
    gui::screens::XfaderView view;
    view.groupB = 0xFF00;
    for (int t = 0; t < 8; ++t)
        view.gain[static_cast<std::size_t>(t)] = 1.0f;
    int toggled = -1;
    view.toggle = [&](int t) { toggled = t; };
    fx.views[std::string(gui::screens::kXfaderView)] = &view;
    REQUIRE(fx.shell->open("mixer"));
    fx.settle();
    tap(fx, 88, 557); // centre of the rail's XFADER button
    fx.settle();
    REQUIRE(fx.shell->current().id == "xfader");
    const auto& dl = fx.settle();
    std::vector<std::string> texts;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            texts.emplace_back(dl.textOf(c));
    const auto has = [&](std::string_view t) { return std::find(texts.begin(), texts.end(), t) != texts.end(); };
    CHECK(has("GROUPS \xC2\xB7 PATTERN 01  (TAP A TRACK: A \xE2\x86\x94 B)"));
    CHECK(has("AUTO \xE2\x86\x92 B")); // at A: AUTO goes to B
    CHECK(has("CROSSFADER"));
    CHECK(has("CENTER"));
    CHECK(has("XFADER ON"));
    CHECK(has("STRIP OFF"));
    CHECK(has("RES --")); // the fixture has no xf.* values
    CHECK(has("0.0 dB"));  // A at full …
    CHECK(has("-inf dB")); // … B silent
    // The golden holds no text clip, so the chips' long names are compared shortened (SCROLL NAMES OFF); the next test
    // checks them scrolled.
    fx.values.set("ui.scrollNames", 0, 0);
    const auto d = fx.against("xfader");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
    tap(fx, 32 + 92 * 2 + 40, 284 + 40); // track 11's chip
    CHECK(toggled == 10);
}

TEST_CASE("snapshot.xfader: group names are track names: SCROLL NAMES scrolls them, OFF shortens them", "[snapshot]")
{
    // XFADER shortened every long name in the middle ("Hat_…_01") whatever SCROLL NAMES said; HOME scrolls them.
    snapshot::ShellFixture fx;
    gui::screens::XfaderView view;
    fx.views[std::string(gui::screens::kXfaderView)] = &view;
    auto& track = fx.shell->state().tracks[2];
    track.name = "Hat_Closed_Room_Long_01";
    track.hasContent = true;
    REQUIRE(fx.shell->open("xfader"));
    const auto find = [](const gui::DrawList& dl, auto&& match) -> const gui::DrawCmd*
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && match(dl.textOf(c)))
                return &c;
        return nullptr;
    };
    const auto whole = [&](std::string_view t) { return t == track.name; };
    const auto* on = find(fx.settle(), whole);
    REQUIRE(on != nullptr); // whole, clipped to its chip and scrolled
    CHECK(on->textClip.active());
    CHECK(on->marquee);

    fx.values.set("ui.scrollNames", 0, 0);
    const auto& off = fx.settle();
    CHECK(find(off, whole) == nullptr);
    CHECK(find(off, [](std::string_view t)
               { return t.starts_with("Hat") && t.ends_with("01") && t.find("\xE2\x80\xA6") != t.npos; }) != nullptr);
}
