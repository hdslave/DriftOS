// The shell's popup stack (v1 tests/unit/ui/test_shell.cpp "[popup]"; popups-and-feedback.md UID-900…916): list,
// setting, message, dialog, toast, progress, bindings, nesting and cautions, on the v2 shell with the snapshot
// fixture's HOME.
#include "gui/core/Layout.h"
#include "gui/widgets/Dialog.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/Message.h"
#include "gui/widgets/Progress.h"
#include "gui/widgets/SettingPopup.h"
#include "gui/widgets/Toast.h"
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <string>
#include <vector>

namespace
{
using hal::Control;
using Kind = hal::ControlEvent::Kind;

struct Harness : snapshot::ShellFixture
{
    void frame(double ms = 16)
    {
        now += ms;
        dl.clear();
        shell->frame(dl, now);
    }
    void send(hal::ControlEvent e)
    {
        now += 1;
        shell->dispatch(e, now);
    }
    void press(Control c) { send({Kind::Press, c, 100}); }
    void release(Control c) { send({Kind::Release, c, 0}); }
    void turn(Control c, int detents) { send({Kind::Turn, c, static_cast<std::int16_t>(detents)}); }
    void touch(float x, float y) // canvas lpx: down + up
    {
        const auto lx = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        const auto ly = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        send({Kind::Touch, Control::Screen, gui::touch::kDown, 0, 0, lx, ly});
        send({Kind::Touch, Control::Screen, gui::touch::kUp, 0, 0, lx, ly});
    }
    bool drewText(std::string_view t) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    }
    bool hasScrim() const
    {
        const auto& p = gui::theme::palette(shell->state().skin);
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Fill && c.argb == p.overlay && c.rect.w == gui::layout::canvas.w && c.rect.h == gui::layout::canvas.h)
                return true;
        return false;
    }
    float value(std::string_view key, int track = 1) { return values.get(key, shell->state().trackScope(track)); }
};
} // namespace

TEST_CASE("popup stack: a ListPopup opens on the current value, chooses on push, BACK closes unchanged (UID-902)",
          "[gui][shell][popup]")
{
    Harness h;
    int chosen = -1;
    bool cancelled = false;
    gui::ListRequest r;
    r.title = "TRACK TYPE";
    r.items = {{"SAMPLE", {}, {}, 0}, {"THRU", {}, {}, 1}, {"EXTERNAL MIDI", {}, {}, 2}, {"PLUGIN", {}, {}, 4}};
    r.current = 1;
    r.onChoose = [&](int i, const gui::ListItem&) { chosen = i; };
    r.onCancel = [&] { cancelled = true; };
    h.shell->showList(r);
    h.frame(300); // past the open fade (the scrim fades in with the popup)
    auto* list = dynamic_cast<gui::ListPopup*>(h.shell->topPopup());
    REQUIRE(list != nullptr);
    CHECK(list->focusedItem() == 1);
    CHECK(h.hasScrim());
    CHECK(h.drewText("TRACK TYPE"));
    // The strip is dimmed (no bindings) but the encoders keep editing the screen behind (UI-289, UID-125).
    h.turn(hal::knob(1), -1);
    CHECK(h.value("track.volume") == 99.0f);
    // Pads keep working (UID-913).
    h.press(hal::pad(7));
    CHECK(h.shell->state().selectedTrack == 7);
    h.turn(Control::Selector, 5); // no wrap
    CHECK(list->focusedItem() == 3);
    h.press(Control::Back);
    CHECK(cancelled);
    CHECK(chosen == -1);
    CHECK(h.shell->popupDepth() == 0);
    // A click outside closes too; a click on the focused row chooses.
    h.shell->showList(r);
    h.frame();
    const auto b = h.shell->topPopup()->bounds();
    h.touch(b.x + 100, b.y + 48 + 44 * 2 + 10); // focus MIDI
    h.touch(b.x + 100, b.y + 48 + 44 * 2 + 10); // choose it
    CHECK(chosen == 2);
}

TEST_CASE("popup stack: group headers are skipped and SHIFT + turn jumps by group (UID-904)", "[gui][shell][popup]")
{
    Harness h;
    gui::ListRequest r;
    r.title = "DESTINATION";
    r.grouped = true;
    for (int i = 0; i < 12; ++i)
        r.items.push_back({i < 4 ? "P" : (i < 8 ? "Q" : "R"), i < 4 ? "PLAYBACK" : (i < 8 ? "AMP" : "FX1"), {}, i});
    h.shell->showList(r);
    auto* list = dynamic_cast<gui::ListPopup*>(h.shell->topPopup());
    REQUIRE(list != nullptr);
    CHECK(list->focusedItem() == 0);
    CHECK(list->rowCount() == 15);
    h.turn(Control::Selector, 4); // crosses the AMP header
    CHECK(list->focusedItem() == 4);
    h.press(Control::Shift);
    h.turn(Control::Selector, 1);
    CHECK(list->focusedItem() == 8);
    h.turn(Control::Selector, 1); // the last group: to its end
    CHECK(list->focusedItem() == 11);
    h.turn(Control::Selector, -1);
    CHECK(list->focusedItem() == 8);
    h.turn(Control::Selector, -1);
    CHECK(list->focusedItem() == 4);
    h.release(Control::Shift);
    h.frame();
    CHECK(list->firstVisibleRow() > 0); // scrolled with one row of context
}

TEST_CASE("popup stack: SHIFT + turn passes a group longer than the list in one detent",
          "[gui][shell][popup][fast-scroll]")
{
    Harness h;
    gui::ListRequest r;
    r.title = "DESTINATION";
    r.grouped = true;
    r.items.push_back({"NONE", {}, {}, 0}); // above the first header
    for (int i = 1; i < 41; ++i)
        r.items.push_back({"P", i < 21 ? "PLAYBACK" : "AMP", {}, i});
    h.shell->showList(r);
    auto* list = dynamic_cast<gui::ListPopup*>(h.shell->topPopup());
    REQUIRE(list != nullptr);
    h.press(Control::Shift);
    const auto turn = [&](int detents)
    {
        h.turn(Control::Selector, detents);
        return list->focusedItem();
    };
    CHECK(turn(1) == 1);
    CHECK(turn(1) == 21);
    CHECK(turn(1) == 29); // the last group: by the screenful
    CHECK(turn(9) == 40);
    CHECK(turn(-1) == 21);
    CHECK(turn(-1) == 1);
    CHECK(turn(-1) == 0);
    CHECK(turn(-1) == 0);
}

TEST_CASE("popup stack: SHIFT + turn goes through a long list by the screenful, searched or not",
          "[gui][shell][popup][fast-scroll]")
{
    Harness h;
    gui::ListRequest r;
    r.title = "LONG LIST";
    std::vector<std::string> names(30); // the items refer to them
    for (int i = 0; i < 30; ++i)
    {
        names[static_cast<std::size_t>(i)] = "ROW " + std::to_string(i + 1);
        r.items.push_back({names[static_cast<std::size_t>(i)], {}, {}, i});
    }
    int rows = 8;
    SECTION("a plain list") {}
    SECTION("searched")
    {
        // Every second row answers the search; its panel shows seven.
        r.search = [](std::string_view, std::vector<int>& found)
        {
            found.clear();
            for (int i = 0; i < 30; i += 2)
                found.push_back(i);
        };
        rows = 7;
    }
    h.shell->showList(r);
    h.frame();
    auto* list = dynamic_cast<gui::ListPopup*>(h.shell->topPopup());
    REQUIRE(list != nullptr);
    if (r.search)
    {
        list->text("R");
        h.frame();
        REQUIRE(list->rowCount() == 15);
    }
    const int step = r.search ? 2 : 1;
    REQUIRE(list->focusedItem() == 0);
    h.press(Control::Shift);
    h.turn(Control::Selector, 1);
    CHECK(list->focusedItem() == rows * step);
    h.turn(Control::Selector, 1);
    CHECK(list->focusedItem() == 2 * rows * step);
    h.turn(Control::Selector, 9); // the end, no wrap
    CHECK(list->focusedItem() == (list->rowCount() - 1) * step);
    h.turn(Control::Selector, -1);
    CHECK(list->focusedItem() == (list->rowCount() - 1 - rows) * step);
    h.release(Control::Shift);
    h.turn(Control::Selector, 1); // without SHIFT: the next row
    CHECK(list->focusedItem() == (list->rowCount() - rows) * step);
}

TEST_CASE("popup stack: a SettingPopup edits with push, turn, push; BACK restores (UID-903, UI-004)",
          "[gui][shell][popup]")
{
    Harness h;
    int committedRow = -1, committedOption = -1;
    gui::SettingRequest r;
    r.title = "SETTING";
    r.rows = {{"Mode", {"TRIGGER", "FREE"}, 0}, {"Trigger On", {"FULL", "HALF", "PARAM"}, 0}};
    r.onCommit = [&](int row, int option, float) { committedRow = row, committedOption = option; };
    h.shell->showSetting(r);
    auto* s = dynamic_cast<gui::SettingPopup*>(h.shell->topPopup());
    REQUIRE(s != nullptr);
    h.turn(Control::Selector, 1);
    CHECK(s->focusedRow() == 1);
    h.press(Control::SelectorPush);
    CHECK(s->editing());
    h.turn(Control::Selector, 2);
    h.press(Control::Back); // value side → name side, value restored
    CHECK_FALSE(s->editing());
    CHECK(s->row(1).current == 0);
    CHECK(committedRow == -1);
    h.press(Control::SelectorPush);
    h.turn(Control::Selector, 1);
    h.press(Control::SelectorPush);
    CHECK(committedRow == 1);
    CHECK(committedOption == 1);
    h.press(Control::Back);
    CHECK(h.shell->popupDepth() == 0);
}

TEST_CASE("popup stack: a long enum row opens the nested list (UID-914)", "[gui][shell][popup]")
{
    Harness h;
    REQUIRE(h.shell->open("midi.progChange"));
    h.frame();
    REQUIRE(h.shell->popupDepth() == 1);
    h.press(Control::SelectorPush); // 128 options: the nested ListPopup
    h.frame();
    REQUIRE(h.shell->popupDepth() == 2);
    auto* list = dynamic_cast<gui::ListPopup*>(h.shell->topPopup());
    REQUIRE(list != nullptr);
    CHECK(list->focusedItem() == 0);
    h.turn(Control::Selector, 5);
    h.press(Control::SelectorPush);
    h.frame();
    CHECK(h.shell->popupDepth() == 1);
    CHECK(h.value("midi.program") == 5.0f);
}

TEST_CASE("Pattern MIDI pickers show their target and let the track inherit its scene", "[midi-program-scope]")
{
    const bool as1 = GENERATE(false, true);
    const bool bank = GENERATE(false, true);
    Harness h;
    h.values.set("midi.out.programScope", 0, 1);
    h.shell->state().pattern = 16;
    const auto id = as1 ? (bank ? "as1.bankSelect" : "as1.progChange")
                        : (bank ? "midi.bankSelect" : "midi.progChange");
    REQUIRE(h.shell->open(id));
    h.frame();
    CHECK(h.drewText(bank ? "BANK SELECT \xC2\xB7 PATTERN 16" : "PROG CHANGE \xC2\xB7 PATTERN 16"));
    if (! as1)
    {
        h.press(Control::SelectorPush);
        h.frame();
    }
    auto* list = dynamic_cast<gui::ListPopup*>(h.shell->topPopup());
    REQUIRE(list != nullptr);
    CHECK(list->rowCount() == (as1 ? (bank ? 11 : 100) : 129));
    CHECK(list->focusedItem() == 1);
    CHECK(h.drewText("USE SCENE"));
    h.turn(Control::Selector, -1);
    CHECK(list->focusedItem() == 0);
}

TEST_CASE("popup stack: a Message defaults to the affirmative button, BACK is CANCEL (UID-906)", "[gui][shell][popup]")
{
    Harness h;
    int result = -1;
    gui::MessageRequest m;
    m.icon = gui::glyph::Kind::Caution;
    m.title = "Delete pattern 3 of scene 1?";
    m.buttons = {{"CANCEL"}, {"DELETE", gui::ButtonStyle::Destructive}};
    m.onResult = [&](int b) { result = b; };
    h.shell->showMessage(m);
    auto* msg = dynamic_cast<gui::Message*>(h.shell->topPopup());
    REQUIRE(msg != nullptr);
    CHECK(msg->focusedButton() == 1);
    h.press(Control::Back);
    CHECK(result == 0);
    h.shell->showMessage(m);
    h.press(Control::SelectorPush);
    CHECK(result == 1);
    // HOME cancels a popup (UID-913)
    h.shell->showMessage(m);
    result = -1;
    h.press(Control::Home);
    h.frame();
    CHECK(result == 0);
    CHECK(h.shell->popupDepth() == 0);
    CHECK(h.shell->current().id == "home");
}

TEST_CASE("popup stack: the name Dialog types from the keyboard, validates and covers the strip (UID-905, UI-122)",
          "[gui][shell][popup]")
{
    Harness h;
    std::string saved;
    int button = -1;
    gui::DialogRequest d;
    d.title = "SAVE AS";
    d.prompt = "Save current PROJECT as:";
    d.text = "Project_005";
    d.buttons = {{"CANCEL"}, {"SAVE", gui::ButtonStyle::Primary}, {"SAVE TO USB"}};
    d.validate = [](std::string_view t)
    { return t.find('/') != std::string_view::npos ? std::string("Characters / \\ : not allowed") : std::string(); };
    d.onResult = [&](int b, std::string_view t) { button = b, saved = t; };
    h.shell->showDialog(d);
    h.frame();
    auto* dialog = dynamic_cast<gui::Dialog*>(h.shell->topPopup());
    REQUIRE(dialog != nullptr);
    CHECK(dialog->field().allSelected());
    CHECK(dialog->coversStrip());
    CHECK_FALSE(h.drewText("TRACK 1")); // the keyboard sits over the knob strip
    h.shell->typeText("Beat");          // typing replaces the selection
    CHECK(dialog->field().text() == "Beat");
    auto keyCentre = [&](int i)
    {
        const auto r = dialog->keyboard().key(i).rect;
        return std::pair {r.x + r.w / 2, r.y + r.h / 2};
    };
    auto [sx, sy] = keyCentre(12); // row 1: a s d …
    h.touch(sx, sy);
    CHECK(dialog->field().text() == "Beats");
    auto [bx, by] = keyCentre(10); // ⌫
    h.touch(bx, by);
    auto [lx, ly] = keyCentre(32); // 123
    h.touch(lx, ly);
    auto [dx, dy] = keyCentre(0); // "1" on the digit layer
    h.touch(dx, dy);
    CHECK(dialog->field().text() == "Beat1");
    h.shell->typeText("/");
    CHECK_FALSE(dialog->valid());
    h.shell->textKey(gui::TextKey::Return); // primary disabled while invalid
    CHECK(button == -1);
    h.shell->textKey(gui::TextKey::Backspace);
    h.shell->textKey(gui::TextKey::Return);
    CHECK(button == 1);
    CHECK(saved == "Beat1");
    h.shell->showDialog(d);
    h.shell->textKey(gui::TextKey::Escape);
    CHECK(button == 0);
}

TEST_CASE("popup stack: toasts never block input and hide after 2 s; progress shows after 300 ms (UID-907, UID-908)",
          "[gui][shell][popup]")
{
    Harness h;
    h.frame();
    gui::ToastRequest t;
    t.text = "Saved";
    h.shell->showToast(t);
    h.frame(10);
    CHECK(h.drewText("Saved"));
    CHECK_FALSE(h.hasScrim());
    h.press(hal::pad(2)); // input still reaches the screen
    CHECK(h.shell->state().selectedTrack == 2);
    h.frame(2200);
    h.frame(10);
    CHECK_FALSE(h.drewText("Saved"));
    h.shell->showToast(std::string_view("Tap the destination track")); // the plain-text form
    h.frame(10);
    CHECK(h.drewText("Tap the destination track"));

    bool cancelled = false;
    gui::ProgressRequest p;
    p.title = "LOADING";
    p.cancellable = true;
    p.onCancel = [&] { cancelled = true; };
    auto* progress = h.shell->showProgress(p);
    REQUIRE(progress != nullptr);
    h.frame(100);
    CHECK_FALSE(h.drewText("LOADING"));
    h.frame(300);
    CHECK(h.drewText("LOADING"));
    h.press(Control::Home); // ignored until done
    CHECK(h.shell->popupDepth() == 1);
    progress->set(1.0f);
    progress->done();
    h.frame();
    CHECK(h.shell->popupDepth() == 0);
    CHECK_FALSE(cancelled);
}

TEST_CASE("popup stack: background project jobs block repeat input without a false percentage", "[gui][popup]")
{
    Harness h;
    auto* progress = h.shell->showProgress({"SAVING PACKAGE", "Live Set", false, {}});
    REQUIRE(progress != nullptr);
    progress->setIndeterminate();
    h.frame(400);
    CHECK(h.drewText("SAVING PACKAGE"));
    CHECK(h.drewText("Live Set"));
    CHECK_FALSE(h.drewText("0 %"));
    h.press(Control::Back);
    h.press(Control::SelectorPush);
    REQUIRE(h.shell->popupDepth() == 1);
    progress->done();
    h.frame();
    CHECK_FALSE(h.shell->popupOpen());
}

TEST_CASE("popup stack: blocking progress holds navigation and step keys",
          "[gui][shell][popup]")
{
    Harness h;
    gui::ProgressRequest p;
    p.title = "SAVING";
    auto* progress = h.shell->showProgress(p);
    REQUIRE(progress != nullptr);
    h.frame(400);
    REQUIRE(h.shell->popupDepth() == 1);
    REQUIRE(h.shell->current().id == "home");

    h.press(Control::Shift);
    h.press(Control::Home);
    CHECK(h.shell->current().id == "home");
    h.release(Control::Shift);
    h.press(Control::ExtProject);
    CHECK(h.shell->current().id == "home");
    h.press(hal::step(1));
    CHECK(h.shell->state().heldPatternSteps() == 0);
    h.release(hal::step(1));
    CHECK(h.shell->popupDepth() == 1);
    progress->done();
}

TEST_CASE("popup stack: a popup whose panel runs into the knob strip hides the strip", "[gui][shell][popup]")
{
    // BPM/QUANTIZE's panel ends at 704, inside the strip (648–768): the strip's values showed below its lower edge,
    // cut in half. A popup clear of the strip leaves it as it is.
    Harness h;
    h.frame();
    REQUIRE(h.drewText("TRACK 1"));
    REQUIRE(h.drewText("VOLUME"));
    gui::ListRequest r;
    r.title = "SHORT";
    r.items = {{"A"}, {"B"}};
    h.shell->showList(r);
    h.frame();
    REQUIRE(h.shell->topPopup()->bounds().bottom() <= gui::layout::stripY);
    CHECK(h.drewText("TRACK 1"));
    CHECK(h.drewText("VOLUME"));
    h.press(Control::Back);
    h.frame(1000);
    h.frame(1000);
    REQUIRE(h.shell->popupDepth() == 0);
    REQUIRE(h.shell->open("bpmQuantize"));
    h.frame();
    REQUIRE(h.shell->topPopup()->bounds().bottom() > gui::layout::stripY + 8);
    CHECK_FALSE(h.drewText("TRACK 1"));
    CHECK_FALSE(h.drewText("VOLUME"));
    h.press(Control::Back);
    h.frame(); // closing: the panel fades out over a still hidden strip
    CHECK_FALSE(h.drewText("VOLUME"));
    h.frame(1000);
    h.frame(1000);
    CHECK(h.drewText("VOLUME"));
}

TEST_CASE("popup stack: popup bindings rebind the strip, nesting stops at two (UID-125, UID-914)", "[gui][shell][popup]")
{
    static constexpr gui::PopupBinding bindings[] = {{0, "playback.pitch"}, {2, "track.pan"}};
    Harness h;
    h.popups.add({.kind = gui::PopupSpec::Kind::Modal, .id = "bpm.test", .title = "TEST", .bindings = bindings});
    REQUIRE(h.shell->open("bpm.test"));
    h.frame();
    CHECK(h.drewText("PITCH")); // the panel runs into the strip, but the strip is the popup's own: it stays
    CHECK(h.shell->strip().model().columns[0].spec == h.values.spec("playback.pitch"));
    CHECK(h.shell->strip().model().columns[1].spec == nullptr);
    h.turn(hal::knob(3), 4);
    CHECK(h.value("track.pan") == 4.0f);
    gui::ListRequest r;
    r.title = "NESTED";
    r.items = {{"A"}};
    h.shell->showList(r);
    h.shell->showList(r); // a third modal popup is refused
    CHECK(h.shell->popupDepth() == 2);
    h.press(Control::Back);
    h.press(Control::Back);
    h.frame();
    CHECK(h.shell->popupDepth() == 0);
    CHECK(h.shell->strip().model().columns[0].spec == h.values.spec("track.volume")); // the screen's own strip again
}

TEST_CASE("popup stack: caution chips persist, tap opens CAUTIONS, and SHIFT + BACK/HOME trigger undo/redo (UID-909)",
          "[gui][shell][popup]")
{
    Harness h;
    h.shell->setCaution("disk", "DISK FULL");
    h.shell->setCaution("midi", "MIDI CLOCK LOST");
    h.shell->setCaution("cpu", "CPU OVERLOAD");
    h.frame();
    CHECK(h.drewText("+2"));
    CHECK(h.drewText("CPU OVERLOAD"));
    CHECK_FALSE(h.drewText("DISK FULL"));
    h.touch((gui::layout::notifyX0 + gui::layout::notifyX1) / 2, gui::layout::statusH / 2);
    h.frame();
    REQUIRE(h.shell->popupDepth() == 1);
    CHECK(h.drewText("CAUTIONS"));
    // SHIFT + HOME must not fire redo behind an open modal popup.
    const auto beforeLogs = h.log.size();
    h.press(Control::Shift);
    h.press(Control::Home);
    h.release(Control::Shift);
    for (std::size_t i = beforeLogs; i < h.log.size(); ++i)
        CHECK(h.log[i].find("INPUT redo") == std::string::npos);
    REQUIRE(h.shell->popupDepth() == 1);
    // Pressing BACK while SHIFT is held still dismisses the open popup rather than firing undo behind it.
    const auto beforeShiftBack = h.log.size();
    h.press(Control::Shift);
    h.press(Control::Back);
    h.release(Control::Shift);
    for (std::size_t i = beforeShiftBack; i < h.log.size(); ++i)
        CHECK(h.log[i].find("INPUT undo") == std::string::npos);
    REQUIRE(h.shell->popupDepth() == 0);
    h.shell->clearCaution("cpu");
    h.shell->clearCaution("midi");
    h.frame();
    CHECK(h.drewText("DISK FULL"));
    CHECK_FALSE(h.drewText("+2"));
    const auto afterClose = h.log.size();
    h.press(Control::Shift);
    h.press(Control::Back);
    h.press(Control::Home);
    h.release(Control::Shift);
    bool sawUndo = false, sawRedo = false;
    for (std::size_t i = afterClose; i < h.log.size(); ++i)
    {
        sawUndo |= h.log[i] == "INPUT undo";
        sawRedo |= h.log[i] == "INPUT redo";
    }
    CHECK(sawUndo);
    CHECK(sawRedo);
}

TEST_CASE("popup stack: a registered list popup writes its bound parameter; a closing popup fades (UID-065)",
          "[gui][shell][popup]")
{
    Harness h;
    REQUIRE(h.shell->open("track.type"));
    h.frame();
    h.turn(Control::Selector, 2); // SAMPLE → PLUGIN → EXTERNAL MIDI
    h.press(Control::SelectorPush);
    CHECK(h.value("track.type") == 2.0f);
    CHECK(h.shell->popupDepth() == 0);
    // The close fade runs only without input in between (input ends every transition at once).
    h.shell->open("track.type");
    h.frame(500);
    h.shell->topPopup()->closed = true; // what a choice does, without an input event
    h.frame(10);
    CHECK(h.shell->closingPopups() == 1);
    CHECK(h.hasScrim());
    h.frame(500);
    CHECK(h.shell->closingPopups() == 0);
    CHECK(h.shell->current().id == "home");
}
