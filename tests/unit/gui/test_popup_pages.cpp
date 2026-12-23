// ListPopup and SettingPopup as an editor's pages: rows that leave the list open, a question before BACK, pads that
// play in the list, and settings that tell their owner how they closed.
#include "gui/core/Touch.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/SettingPopup.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

using Kind = hal::ControlEvent::Kind;
using hal::Control;

namespace
{
struct Pages
{
    gui::FocusState focus;
    gui::TextMeasure measure;
    gui::UiContext ctx {gui::theme::palette(), measure, 0, focus};
    void press(gui::PopupWidget& p, Control c) { p.handle({Kind::Press, c, 100}, ctx); }
    void turn(gui::PopupWidget& p, int n) { p.handle({Kind::Turn, Control::Selector, static_cast<std::int16_t>(n)}, ctx); }
    void tap(gui::PopupWidget& p, float x, float y)
    {
        const auto px = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        const auto py = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        p.handle({Kind::Touch, Control::Screen, gui::touch::kDown, 0, 0, px, py}, ctx);
        p.handle({Kind::Touch, Control::Screen, gui::touch::kUp, 0, 0, px, py}, ctx);
    }
};
gui::ListRequest four()
{
    gui::ListRequest r;
    r.title = "PAGE";
    r.items = {{.label = "SWITCH", .stays = true}, {.label = "GO"}, {.label = "THREE"}, {.label = "FOUR"}};
    return r;
}
} // namespace

TEST_CASE("a list row that stays is chosen again and again; another closes the list", "[gui][popup]")
{
    Pages t;
    auto r = four();
    std::vector<int> chosen;
    r.onChoose = [&](int i, const gui::ListItem&) { chosen.push_back(i); };
    r.focus = 1;
    gui::ListPopup list(std::move(r));
    CHECK(list.focusedItem() == 1); // where the page left off, without the current value's ✓
    t.turn(list, -1);
    t.press(list, Control::SelectorPush);
    t.press(list, Control::SelectorPush);
    CHECK_FALSE(list.closed);
    CHECK(list.focusedItem() == 0);
    t.turn(list, 1);
    t.press(list, Control::SelectorPush);
    CHECK(list.closed);
    t.press(list, Control::SelectorPush);
    CHECK(chosen == std::vector<int> {0, 0, 1});
}

TEST_CASE("an editor's list asks before BACK and its cross, and a touch beside it does nothing", "[gui][popup]")
{
    Pages t;
    auto r = four();
    int asked = 0, back = 0, cancelled = 0;
    bool yes = false;
    r.leave = [&] { return ++asked, yes; };
    r.onBack = [&] { ++back; };
    r.onCancel = [&] { ++cancelled; };
    gui::ListPopup list(std::move(r));
    const auto b = list.bounds();
    t.tap(list, b.x - 20, b.y + 100);
    CHECK(asked == 0);
    CHECK_FALSE(list.closed);
    list.back();
    t.tap(list, b.right() - 28, b.y + 24);
    CHECK(asked == 2);
    CHECK_FALSE(list.closed);
    CHECK(back + cancelled == 0);
    yes = true;
    t.tap(list, b.right() - 28, b.y + 24);
    CHECK(list.closed);
    CHECK(back == 1); // the cross goes where BACK goes
    CHECK(cancelled == 1);
}

TEST_CASE("the pads play in a list that takes them, and choose its row", "[gui][popup]")
{
    Pages t;
    auto r = four();
    std::vector<int> pads;
    int focused = 0;
    r.onPad = [&](int pad) { return pads.push_back(pad), pad <= 4 ? pad - 1 : -1; };
    r.onFocus = [&](const gui::ListItem&) { ++focused; };
    gui::ListPopup list(std::move(r));
    CHECK(list.capturesPads());
    t.press(list, Control::Pad3);
    CHECK(list.focusedItem() == 2);
    t.press(list, Control::Pad16);
    list.handle({Kind::Release, Control::Pad1}, t.ctx);
    CHECK(list.focusedItem() == 2);
    CHECK(pads == std::vector<int> {3, 16});
    CHECK(focused == 0);
    CHECK_FALSE(gui::ListPopup(four()).capturesPads());
}

TEST_CASE("a settings page opens on its row and tells when it closes", "[gui][popup]")
{
    Pages t;
    int cancelled = 0;
    const auto make = [&] {
        gui::SettingRequest r;
        r.title = "PAGE";
        r.rows = {{"MODE", {"A", "B", "C"}}, {"ACTION", {}, 0, nullptr, 0, false, true}, {"LAST", {"OFF", "ON"}}};
        r.focus = 2;
        r.onCancel = [&] { ++cancelled; };
        return gui::SettingPopup(std::move(r));
    };
    auto page = make();
    CHECK(page.focusedRow() == 2);
    t.press(page, Control::SelectorPush); // editing LAST: BACK leaves the value, not the page
    REQUIRE(page.editing());
    t.press(page, Control::Back);
    CHECK(cancelled == 0);
    t.press(page, Control::Back);
    CHECK(page.closed);
    page.cancel(); // closed already
    CHECK(cancelled == 1);
    auto other = make();
    t.tap(other, 5, 5);
    CHECK(other.closed);
    CHECK(cancelled == 2);
    auto third = make();
    third.setOption(0, 2);
    gui::DrawList dl;
    third.build(dl, t.ctx);
    CHECK(std::ranges::any_of(dl.commands(), [&](const auto& c) { return c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == "C"; }));
}
