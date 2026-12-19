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

struct PadContact final : gui::ParamSource
{
    const gui::ColumnSpec* spec(std::string_view) const override { return nullptr; }
    float get(std::string_view, std::uint16_t) const override { return 0; }
    void set(std::string_view key, std::uint16_t, float value) override
    {
        if (key == "xy.touch")
            down = value != 0;
    }
    bool down = false;
};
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
    CHECK(has("MASTER")); // the destination and the meter
    CHECK(has("OUTPUT"));
    CHECK(has("TRACKS"));
    CHECK(has("MARBLE"));
    CHECK_FALSE(has("GRAVITY"));
    CHECK_FALSE(has("READY"));
    const auto checkFocus = [&](float x) {
        const auto& frame = fx.settle();
        const auto cmds = frame.commands();
        CHECK_FALSE(std::any_of(cmds.begin(), cmds.end(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && frame.textOf(cmd).starts_with("TURN =");
        }));
        CHECK(std::any_of(cmds.begin(), cmds.end(), [=](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Stroke && cmd.rect.x == x && cmd.rect.h == gui::layout::contentH;
        }));
    };
    checkFocus(16); // the EFFECT box has the rotary by default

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
    checkFocus(880);
    turn(-1);
    checkFocus(16);

    const auto tap = [&](float x, float y) {
        touch(fx, gui::touch::kDown, x, y);
        touch(fx, gui::touch::kUp, x, y);
    };
    tap(1000, 222);
    CHECK(shows("XY FX ASSIGN"));
    CHECK(shows("FULL MIX"));
    CHECK(shows("XFADER A"));
    CHECK(shows("XFADER B"));
    CHECK(shows("BYPASS"));
    CHECK(shows("DONE"));
    CHECK(shows("16"));
    CHECK_FALSE(shows("X \xC2\xB7 CUT OFF"));
    tap(760, 588);
    CHECK_FALSE(shows("XY FX ASSIGN"));
    CHECK(shows("X \xC2\xB7 CUT OFF"));

    gui::MeterSnapshot levels;
    levels.xyOutputs = 0;
    fx.shell->feeds().supply(levels, {});
    CHECK(shows("UNAVAILABLE"));
    CHECK_FALSE(shows("OUTPUT"));
}

TEST_CASE("snapshot.xyfx: output opens a mode-aware picker and the active halo pulses", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("xyfx"));
    gui::MeterSnapshot levels;
    levels.xyOutputs = (1u << 0) | (1u << 2) | (1u << 7);
    fx.shell->feeds().supply(levels, {});
    fx.settle();
    touch(fx, gui::touch::kDown, 1020, 179);
    touch(fx, gui::touch::kUp, 1020, 179);
    const auto& popup = fx.settle();
    const auto shows = [&](std::string_view label) {
        return std::any_of(popup.commands().begin(), popup.commands().end(), [&](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Text && popup.textOf(cmd) == label;
        });
    };
    CHECK(shows("XY FX OUTPUT"));
    CHECK(shows("MASTER (OUT 1-2)"));
    CHECK(shows("OUT 3-4"));
    CHECK(shows("OUT 3"));
    CHECK_FALSE(shows("OUT 1"));
    CHECK_FALSE(shows("OUT 5-6"));

    fx.shell->back();
    REQUIRE(fx.shell->open("home"));
    REQUIRE(fx.shell->open("xyfx"));
    fx.settle();
    gui::DrawList frame;
    const auto halo = [&](double ms) {
        frame.clear();
        fx.shell->frame(frame, ms);
        const auto cmds = frame.commands();
        const auto it = std::find_if(cmds.begin(), cmds.end(), [](const auto& cmd) {
            return cmd.op == gui::DrawCmd::Op::Fill && cmd.rect.w == 88 && cmd.rect.h == 88 && cmd.radius == 44;
        });
        return it == cmds.end() ? 0u : it->argb;
    };
    const auto start = (std::floor(fx.now / 1600.0) + 1) * 1600.0;
    CHECK(halo(start) == 0u);
    levels.xyActive = true;
    fx.shell->feeds().supply(levels, {});
    gui::FrameDamage damage;
    const auto low = halo(start + 1600);
    REQUIRE(low != 0u);
    damage.compute(frame, 800, 480, false);
    CHECK(halo(start + 2400) != low);
    CHECK(damage.compute(frame, 800, 480, false) == gui::FrameDamage::Kind::Partial);
    CHECK(damage.pixels() < 4000); // only the 55 × 55 device-pixel halo, with damage padding
    fx.shell->state().reduceMotion = true;
    const auto still = halo(start + 3200);
    damage.compute(frame, 800, 480, false);
    CHECK(halo(start + 4000) == still);
    CHECK(damage.compute(frame, 800, 480, false) == gui::FrameDamage::Kind::None);
}

TEST_CASE("snapshot.xyfx: opening the output picker or leaving the page releases pad contact", "[snapshot]")
{
    PadContact contact;
    snapshot::ShellFixture fx;
    gui::ShellConfig cfg;
    cfg.screens = &fx.screens;
    cfg.bodies = &fx.bodies;
    cfg.popups = &fx.popups;
    cfg.values = &contact;
    cfg.measure = &snapshot::measure;
    fx.shell = std::make_unique<gui::Shell>(std::move(cfg));
    REQUIRE(fx.shell->open("xyfx"));
    fx.settle();

    touch(fx, gui::touch::kDown, 500, 400);
    REQUIRE(contact.down);
    REQUIRE(fx.shell->open("home"));
    CHECK_FALSE(contact.down);

    REQUIRE(fx.shell->open("xyfx"));
    fx.settle();
    touch(fx, gui::touch::kDown, 1020, 179); // focus the OUTPUT row
    fx.shell->back();
    fx.settle();
    touch(fx, gui::touch::kDown, 500, 400);
    REQUIRE(contact.down);
    hal::ControlEvent select;
    select.kind = hal::ControlEvent::Kind::Press;
    select.control = hal::Control::SelectorPush; // opens OUTPUT while the finger is on the pad
    fx.shell->dispatch(select, fx.now);
    CHECK_FALSE(contact.down);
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
