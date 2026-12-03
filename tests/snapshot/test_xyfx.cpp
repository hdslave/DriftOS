// XY FX (freesp16): the context bar's fifth menu button opens it (between MIXER and ARRANGER); the screen lists the
// effects of its view, the pad, the info column and the MASTER meter (the xy.* values are the app's: the fixture's
// table reads them as 0, the first effect and knob 1 on both axes).
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/xyfx/XyFxView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace
{
void touch(snapshot::ShellFixture& fx, int phase, float x, float y)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
    e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
    e.value = static_cast<std::int16_t>(phase);
    fx.shell->dispatch(e, fx.now);
}
} // namespace

TEST_CASE("snapshot.xyfx: the XY FX menu button opens the pad, its list and MASTER (freesp16)", "[snapshot]")
{
    snapshot::ShellFixture fx;
    static const std::array<gui::screens::XyFxEffectInfo, 2> effects {
        gui::screens::XyFxEffectInfo {"FILTER", "Filter", 0, 2, {"CUT OFF", "GAIN", "RESONANCE", "GLIDE", "", "MX"}},
        gui::screens::XyFxEffectInfo {"REVERB", "Reverb", 2, 3, {"PRE DELAY", "", "TIME", "TONE", "", "MIX"}}};
    gui::screens::XyFxView view;
    view.effects = effects;
    fx.views[std::string(gui::screens::kXyFxView)] = &view;
    REQUIRE(fx.shell->open("home"));
    fx.settle();
    const auto b = gui::layout::menuButton(2);
    touch(fx, gui::touch::kDown, b.x + b.w / 2, b.y + b.h / 2);
    touch(fx, gui::touch::kUp, b.x + b.w / 2, b.y + b.h / 2);
    fx.settle();
    CHECK(fx.shell->current().id == "xyfx");
    const auto& dl = fx.settle();
    std::vector<std::string> texts;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            texts.emplace_back(dl.textOf(c));
    const auto has = [&](std::string_view t) { return std::find(texts.begin(), texts.end(), t) != texts.end(); };
    CHECK(has("XY FX"));     // the menu caption
    CHECK(has("FILTER"));    // the list
    CHECK(has("REVERB"));
    CHECK(has("X \xC2\xB7 CUT OFF")); // the pad's axes
    CHECK(has("MASTER")); // the template's MASTER meter (as on HOME / ARRANGER)
    CHECK(has("TURN = EFFECT \xC2\xB7 PUSH = HOLD")); // the EFFECT box has the rotary by default

    // The rotary on past the last effect moves to the XY FX → MASTER box; back before its first row, to EFFECT.
    const auto turn = [&](int v) {
        hal::ControlEvent e;
        e.control = hal::Control::Selector;
        e.kind = hal::ControlEvent::Kind::Turn;
        e.value = static_cast<std::int16_t>(v);
        fx.shell->dispatch(e, fx.now);
    };
    const auto shows = [&](std::string_view t) {
        const auto& d = fx.settle();
        for (const auto& c : d.commands())
            if (c.op == gui::DrawCmd::Op::Text && d.textOf(c) == t)
                return true;
        return false;
    };
    turn(2); // the fixture's table keeps xy.effect at 0: two detents go past the second (last) effect
    CHECK(shows("TURN = SELECT \xC2\xB7 PUSH = SET"));
    turn(-1);
    CHECK(shows("TURN = EFFECT \xC2\xB7 PUSH = HOLD"));
}

TEST_CASE("snapshot.xyfx: the effect list scrolls by rows; a tap still picks (freesp16)", "[snapshot]")
{
    snapshot::ShellFixture fx;
    static std::array<gui::screens::XyFxEffectInfo, 14> effects {};
    static const std::array<std::string, 14> names = {"E01", "E02", "E03", "E04", "E05", "E06", "E07",
                                                       "E08", "E09", "E10", "E11", "E12", "E13", "E14"};
    for (std::size_t i = 0; i < effects.size(); ++i)
        effects[i] = {names[i], names[i], 0, 1, {"A", "B"}};
    gui::screens::XyFxView view;
    view.effects = effects;
    fx.views[std::string(gui::screens::kXyFxView)] = &view;
    REQUIRE(fx.shell->open("xyfx"));
    const auto texts = [&] {
        std::vector<std::string> out;
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text)
                out.emplace_back(dl.textOf(c));
        return out;
    };
    const auto has = [](const std::vector<std::string>& t, std::string_view s) {
        return std::find(t.begin(), t.end(), s) != t.end();
    };
    auto t = texts();
    CHECK(has(t, "E01"));
    CHECK_FALSE(has(t, "E14"));      // below the view
    CHECK(has(t, "\xE2\x96\xBC"));  // ▼ more below
    CHECK_FALSE(has(t, "\xE2\x96\xB2"));
    // A drag up by five rows scrolls; nothing is picked.
    touch(fx, gui::touch::kDown, 120, 500);
    touch(fx, gui::touch::kDrag, 120, 400);
    touch(fx, gui::touch::kUp, 120, 260);
    t = texts(); // rows 6–13 in view (E01 stays in the info box's title: it is the selected effect)
    CHECK_FALSE(has(t, "E02"));
    CHECK(has(t, "E13"));
    CHECK(has(t, "\xE2\x96\xB2")); // ▲ more above
    // Six rows is the end: a longer drag stops at E14 in the last row.
    touch(fx, gui::touch::kDown, 120, 600);
    touch(fx, gui::touch::kUp, 120, 190);
    t = texts();
    CHECK(has(t, "E14"));
    CHECK_FALSE(has(t, "\xE2\x96\xBC"));
}

TEST_CASE("snapshot.xyfx: an option whose labels do not fit its segments is ‹ value › with a list (freesp16)",
          "[snapshot]")
{
    snapshot::ShellFixture fx;
    static constexpr std::string_view waves[] = {"SUPERSAW", "SAW", "SQUARE"};
    static constexpr std::string_view types[] = {"LPF", "HPF", "BPF"};
    static std::array<gui::screens::XyFxEffectInfo, 1> effects {};
    effects[0] = {"SYNTH SWEEP", "SYNTH SWEEP", 0, 1, {"PITCH", "CUTOFF", "LEVEL"}};
    effects[0].options[0] = {"WAVE", waves};
    effects[0].options[1] = {"TYPE", types};
    effects[0].optionCount = 2;
    static std::array<int, 2> chosen {};
    chosen = {};
    gui::screens::XyFxView view;
    view.effects = effects;
    view.option = [](int, int i) { return chosen[static_cast<std::size_t>(i)]; };
    view.setOption = [](int, int i, int v) { chosen[static_cast<std::size_t>(i)] = v; };
    fx.views[std::string(gui::screens::kXyFxView)] = &view;
    REQUIRE(fx.shell->open("xyfx"));
    const auto texts = [&] {
        std::vector<std::string> out;
        const auto& dl = fx.settle();
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text)
                out.emplace_back(dl.textOf(c));
        return out;
    };
    const auto count = [](const std::vector<std::string>& t, std::string_view s) {
        return std::count(t.begin(), t.end(), s);
    };
    auto t = texts();
    CHECK(count(t, "SUPERSAW") == 1);          // WAVE: only its value, between the arrows …
    CHECK(count(t, "SQUARE") == 0);            // … not three cut segments
    CHECK(count(t, "\xE2\x80\xB9") == 1);      // one ‹ (WAVE's)
    CHECK(count(t, "LPF") == 1);               // TYPE's short labels stay segments
    CHECK(count(t, "BPF") == 1);
    // The arrows step; a tap on the value opens the list with every wave.
    touch(fx, gui::touch::kDown, 1130, 332);
    touch(fx, gui::touch::kUp, 1130, 332);
    t = texts();
    CHECK(chosen[0] == 1);
    CHECK(count(t, "SAW") == 1);
    touch(fx, gui::touch::kDown, 1058, 332);
    touch(fx, gui::touch::kUp, 1058, 332);
    t = texts();
    CHECK(count(t, "SQUARE") >= 1); // the list is open
    CHECK(count(t, "SUPERSAW") >= 1);
}
