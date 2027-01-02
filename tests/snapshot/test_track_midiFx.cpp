// MIDI FX in the real shell: the TRACK MENU's three MIDI FX tiles on a MIDI track (the first tap binds the slot's
// values to the strip, a turn sends midiFx.setValue, the second tap opens the MIDI FX page on that slot, BYPASS mode
// toggles the slot's bypass), the page's rail (SLOT, SELECT FX, BYPASS, PATTERN OFF, FREEZE TO PATTERN with its report
// and UNDO, the REPLACE question), the strip's SHIFT layer and the value shown in the other's place (NOTE ECHO MS while
// SYNC is off). Without the view the TRACK MENU keeps its full-width SEQUENCE card.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/theme/Theme.h"
#include "gui/screens/midifx/MidiFxView.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/Message.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace fxp = params::midifx;
using Kind = hal::ControlEvent::Kind;

namespace
{
struct MidiFxFixture
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<std::string> sent; // "id a b c"
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;
    gui::screens::MidiFxSlotsView mfx;
    bool freezeWorks = true;

    MidiFxFixture()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c) {
            sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                           std::to_string(c.c));
            if (c.id == "midiFx.select")
                mfx.selected = c.a;
            if (c.id == "midiFx.freeze")
            {
                mfx.freeze = {};
                mfx.freeze.source = 0;
                if (! freezeWorks && c.a == 0)
                {
                    mfx.freeze.why = "NO EMPTY PATTERN IN THIS SCENE";
                    mfx.freeze.noEmptyPattern = true;
                    return false;
                }
                mfx.freeze.target = c.a != 0 ? 0 : 2;
                mfx.freeze.lines = {"TRACK 1 TO PATTERN 3", "16 STEPS (1 PASS)", "9 NOTES ON 9 STEPS",
                                    "EVERY NOTE IN PLACE", "MIDI FX OFF IN PATTERN 3"};
            }
            ++mfx.changes;
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void* {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
        values.set("track.type", shell->state().trackScope(), 2); // MIDI (model::TrackType: SAMPLE, THRU, MIDI, …)
        mfx.takes = mfx.freezable = true;
        mfx.slots[0].type = static_cast<int>(fxp::Type::Arp);
        mfx.slots[0].values = fxp::defaults(fxp::Type::Arp);
        mfx.slots[2].type = static_cast<int>(fxp::Type::Echo);
        mfx.slots[2].values = fxp::defaults(fxp::Type::Echo);
        mfx.slots[2].values[fxp::echo::Sync] = 0; // MS in TIME's place
        mfx.changes = 1;
        views[std::string(gui::screens::kMidiFxView)] = &mfx;
        settle();
    }
    ~MidiFxFixture() { shell.reset(); }
    MidiFxFixture(const MidiFxFixture&) = delete;
    MidiFxFixture& operator= (const MidiFxFixture&) = delete;

    void settle()
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
    }
    void send(hal::Control c, Kind k, int v = 0)
    {
        hal::ControlEvent e;
        e.control = c;
        e.kind = k;
        e.value = static_cast<std::int16_t>(v);
        shell->dispatch(e, now);
        settle();
    }
    void touch(float x, float y, std::int16_t phase)
    {
        hal::ControlEvent e;
        e.control = hal::Control::Screen;
        e.kind = Kind::Touch;
        e.value = phase;
        e.x = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
        e.y = static_cast<std::int16_t>(y / gui::touch::kToCanvas);
        shell->dispatch(e, now);
        settle();
    }
    void tap(gui::RectF r)
    {
        touch(r.x + r.w / 2, r.y + r.h / 2, gui::touch::kDown);
        touch(r.x + r.w / 2, r.y + r.h / 2, gui::touch::kUp);
    }
    bool drew(std::string_view text) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
                return true;
        return false;
    }
    bool sentAny(std::string_view s) const { return std::find(sent.begin(), sent.end(), s) != sent.end(); }
    const gui::ParamColumnModel& column(int n) const
    {
        return shell->strip().model().columns[static_cast<std::size_t>(n)];
    }
    gui::ListPopup* list() { return dynamic_cast<gui::ListPopup*>(shell->topPopup()); }
    gui::Message* message() { return dynamic_cast<gui::Message*>(shell->topPopup()); }
};

constexpr gui::RectF tile(int slot) noexcept
{
    return {752 + 168 * static_cast<float>(slot), 448, 160, 88};
}
gui::RectF rail(int i)
{
    return gui::layout::railItem(i, true);
}
} // namespace

TEST_CASE("midi fx: EXTERNAL MIDI gives GENERATE the space left of three equal tiles", "[snapshot][midi-fx]")
{
    MidiFxFixture fx;
    const auto scope = fx.shell->state().trackScope();
    fx.values.set("track.type", scope, GENERATE(2.0f, 3.0f)); // MIDI and AS-1
    fx.values.set("track.synthInput", scope, GENERATE(0.0f, 1.0f));
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    const auto buttonAt = [&](gui::RectF r) {
        return std::ranges::any_of(fx.dl.commands(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Fill && c.rect.x == r.x && c.rect.y == r.y &&
                   c.rect.w == r.w && c.rect.h == r.h;
        });
    };
    CHECK(buttonAt({520, 448, 224, 88}));
    for (int i = 0; i < 3; ++i)
        CHECK(buttonAt(tile(i)));

    fx.tap({720, 448, 24, 88}); // space formerly occupied by the left edge of MIDI FX1
    REQUIRE(fx.shell->current().id == "track.generate");
    fx.send(hal::Control::Back, Kind::Press);
    REQUIRE(fx.shell->current().id == "track.menu");
    fx.tap({752, 448, 16, 88});
    CHECK(fx.shell->strip().model().tab == "MIDI FX1 : ARP");
}

TEST_CASE("midi fx: the TRACK MENU tiles bind the slot's values, open its page, toggle BYPASS", "[snapshot][midi-fx]")
{
    MidiFxFixture fx;
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    for (const char* t : {"MIDI FX1", "MIDI FX2", "MIDI FX3", "ARP", "ECHO", "NONE", "SEQUENCE"})
    {
        INFO(t);
        CHECK(fx.drew(t));
    }

    // First tap: the strip holds ARP's values; a turn of knob 2 (RATE) sends the new value.
    fx.tap(tile(0));
    CHECK(fx.shell->current().id == "track.menu");
    CHECK(fx.shell->strip().model().tab == "MIDI FX1 : ARP");
    REQUIRE(fx.column(0).spec != nullptr);
    CHECK(fx.column(0).spec->label == fxp::def(fxp::Type::Arp)->values[fxp::arp::Mode].name);
    const int rate = fx.mfx.slots[0].values[fxp::arp::Rate];
    fx.send(hal::Control::Knob2, Kind::Turn, 1);
    CHECK(fx.sent.back() == "midiFx.setValue 0 " + std::to_string(fxp::arp::Rate) + " " + std::to_string(rate + 1));
    // A new effect in the slot rebinds the strip.
    fx.mfx.slots[0].type = static_cast<int>(fxp::Type::Velocity);
    fx.mfx.slots[0].values = fxp::defaults(fxp::Type::Velocity);
    ++fx.mfx.changes;
    fx.settle();
    CHECK(fx.shell->strip().model().tab == "MIDI FX1 : VELOCITY");

    // Second tap: the MIDI FX page on that slot.
    fx.tap(tile(0));
    CHECK(fx.sentAny("midiFx.select 0 0 0"));
    CHECK(fx.shell->current().id == "track.midiFx");
    fx.send(hal::Control::Back, Kind::Press);
    REQUIRE(fx.shell->current().id == "track.menu");

    // BYPASS mode: a tap on a slot with an effect toggles its bypass; an empty slot does nothing.
    fx.shell->state().bypassMode = true;
    fx.settle();
    { // the slot with an effect wears a solid warn outline just inside its tile, never dashes
        const auto& p = gui::theme::palette(fx.shell->state().skin);
        const auto t = tile(2);
        const auto& cmds = fx.dl.commands();
        CHECK(std::any_of(cmds.begin(), cmds.end(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Stroke && c.argb == p.warn && c.rect.x == t.x + 0.75f &&
                   c.rect.y == t.y + 0.75f && c.rect.w == t.w - 1.5f && c.rect.h == t.h - 1.5f;
        }));
        CHECK(std::none_of(cmds.begin(), cmds.end(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Fill && c.argb == p.warn && c.rect.w == 6 && c.rect.h == 1;
        }));
    }
    fx.tap(tile(2));
    CHECK(fx.sent.back() == "midiFx.toggleBypass 2 0 0");
    const auto n = fx.sent.size();
    fx.tap(tile(1));
    CHECK(fx.sent.size() == n);
    CHECK(fx.shell->current().id == "track.menu");
}

TEST_CASE("midi fx: without the view the SEQUENCE card keeps its full width", "[snapshot][midi-fx]")
{
    MidiFxFixture fx;
    fx.views.clear();
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    CHECK_FALSE(fx.drew("MIDI FX1"));
    CHECK(fx.drew("SEQUENCE"));
}

TEST_CASE("midi fx: the page's rail, the strip's SHIFT layer, FREEZE TO PATTERN with UNDO", "[snapshot][midi-fx]")
{
    MidiFxFixture fx;
    fx.mfx.selected = 2; // NOTE ECHO, SYNC off
    REQUIRE(fx.shell->open("track.midiFx"));
    fx.settle();
    CHECK(fx.drew("NOTE ECHO"));
    CHECK(fx.drew("FX3"));
    CHECK(fx.shell->strip().model().tab == "MIDI FX3 : ECHO");
    // REPEATS, then MS in TIME's place; SYNC, the seventh, on the SHIFT layer.
    const auto& echo = fxp::def(fxp::Type::Echo)->values;
    REQUIRE(fx.column(1).spec != nullptr);
    CHECK(fx.column(1).spec->label == echo[fxp::echo::Ms].name);
    fx.shell->state().shift = true;
    fx.settle();
    REQUIRE(fx.column(0).spec != nullptr);
    CHECK(fx.column(0).spec->label == echo[fxp::echo::Sync].name);
    fx.shell->state().shift = false;
    fx.settle();

    // SLOT steps the slot; SELECT FX lists NONE and all effects, the current one focused.
    fx.tap(rail(0));
    CHECK(fx.sent.back() == "midiFx.select 0 0 0");
    fx.tap(rail(1));
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.list()->focusedItem() == static_cast<int>(fxp::Type::Arp));
    fx.send(hal::Control::Selector, Kind::Turn, 3);
    fx.send(hal::Control::SelectorPush, Kind::Press);
    CHECK(fx.sent.back() == "midiFx.setType 0 " + std::to_string(static_cast<int>(fxp::Type::Arp) + 3) + " 0");
    fx.tap(rail(2));
    CHECK(fx.sent.back() == "midiFx.toggleBypass 0 0 0");
    fx.tap(rail(3));
    CHECK(fx.sent.back() == "midiFx.togglePatternOff 0 0 0");

    // FREEZE: the target queued, the report; UNDO takes it back and queues the source again.
    fx.tap(rail(4));
    CHECK(fx.sentAny("midiFx.freeze 0 0 0"));
    CHECK(fx.sent.back() == "scene.queue 0 2 0");
    auto* report = fx.message();
    REQUIRE(report != nullptr);
    CHECK(fx.drew("EVERY NOTE IN PLACE"));
    report->press(0);
    fx.settle();
    CHECK(fx.sent[fx.sent.size() - 2] == "edit.undo 0 0 0");
    CHECK(fx.sent.back() == "scene.queue 0 0 0");
    CHECK(fx.shell->popupDepth() == 0);

    // No empty pattern: the REPLACE question; REPLACE freezes into the shown pattern.
    fx.freezeWorks = false;
    fx.tap(rail(4));
    auto* ask = fx.message();
    REQUIRE(ask != nullptr);
    fx.settle();
    CHECK(fx.drew("REPLACE PATTERN 1 WITH WHAT THE"));
    ask->press(1);
    fx.settle();
    CHECK(fx.sentAny("midiFx.freeze 1 0 0"));
    REQUIRE(fx.message() != nullptr); // the report
    fx.message()->press(1);           // OK
    fx.settle();
    CHECK(fx.sent.back() == "midiFx.freeze 1 0 0"); // nothing queued: the shown pattern itself
}

TEST_CASE("MIDI FX: swipe to the last effect without changing the slot, then focus and confirm it", "[snapshot][midi-fx]")
{
    MidiFxFixture fx;
    REQUIRE(fx.shell->open("track.midiFx"));
    fx.settle();
    fx.tap(rail(1));
    REQUIRE(fx.list());
    CHECK(fx.list()->rowCount() == fxp::kTypes + 1);
    const auto box = fx.list()->bounds();
    const auto y = box.bottom() - 24;
    const auto before = fx.sent.size();
    for (int i = 0; i < 3; ++i)
    {
        fx.touch(600, y, gui::touch::kDown);
        fx.touch(600, box.y + 80, gui::touch::kDrag);
        fx.touch(600, box.y + 80, gui::touch::kUp);
        REQUIRE(fx.list());
    }
    CHECK(fx.sent.size() == before);
    CHECK(fx.list()->firstVisibleRow() > 0);
    CHECK(fx.drew("GRID GROOVE"));
    fx.touch(600, y, gui::touch::kDown);
    fx.touch(600, y, gui::touch::kUp);
    REQUIRE(fx.list());
    const int grid = static_cast<int>(fxp::Type::Grid);
    CHECK(fx.list()->focusedItem() == grid);
    CHECK(fx.sent.size() == before);
    fx.touch(600, y, gui::touch::kDown);
    fx.touch(600, y, gui::touch::kUp);
    CHECK(fx.list() == nullptr);
    REQUIRE(fx.sent.size() == before + 1);
    CHECK(fx.sent.back() == "midiFx.setType 0 " + std::to_string(grid) + " 0");
}

TEST_CASE("External MIDI has a playable XY page below its compact mixer", "[snapshot][midi-xy]")
{
    MidiFxFixture fx;
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    CHECK(fx.drew("MIDI MIXER"));
    CHECK(fx.drew("MIDI XY"));
    fx.tap({912, 356, 112, 80});
    REQUIRE(fx.shell->current().id == "track.midiXy");
    CHECK(fx.drew("TOUCH CC"));
    CHECK(fx.drew("REVERSE"));
    REQUIRE(fx.column(1).spec);
    fx.send(hal::Control::Knob2, Kind::Turn, 1);
    CHECK(fx.values.get("midi.out.padX", 0) == 86);
    CHECK(fx.drew("USE DIFFERENT CC NUMBERS"));
    CHECK(fx.values.get("midi.out.padX", 1) == 85);
    CHECK(fx.values.get("midi.out.xyX", 0) == 85);
    fx.touch(32, 164, gui::touch::kDown);
    CHECK(fx.drew("USE DIFFERENT CC NUMBERS"));
    fx.touch(820, 620, gui::touch::kDrag);
    CHECK(fx.sentAny("midi.xy 0 127 0"));
    fx.touch(820, 620, gui::touch::kUp);
    CHECK(fx.drew("USE DIFFERENT CC NUMBERS"));
    CHECK(fx.sentAny("midi.xy -1 0 0"));
    fx.tap({848, 307, 416, 76});
    REQUIRE(fx.list() != nullptr);
    fx.send(hal::Control::Selector, Kind::Turn, -1);
    fx.send(hal::Control::SelectorPush, Kind::Press);
    CHECK(fx.values.get("midi.out.padX", 0) == 85);
    CHECK(fx.drew("PAD IDLE"));

    fx.values.set("track.type", 1, 2);
    fx.touch(240, 260, gui::touch::kDown);
    CHECK(fx.drew("PAD ACTIVE"));
    fx.sent.clear();
    fx.shell->selectTrack(2);
    fx.settle();
    CHECK(fx.sentAny("midi.xy -1 0 0"));
    fx.send(hal::Control::Knob3, Kind::Turn, 1);
    CHECK(fx.values.get("midi.out.padY", 0) == 86);
    CHECK(fx.values.get("midi.out.padY", 1) == 87);
    fx.touch(200, 350, gui::touch::kDown);
    fx.sent.clear();
    fx.send(hal::Control::Back, Kind::Press);
    CHECK(fx.sentAny("midi.xy -1 0 0"));
    CHECK(fx.shell->current().id == "track.menu");
}

TEST_CASE("MIDI XY CC picker supports ten-step turns and touch scrolling without assigning on drag", "[snapshot][midi-xy]")
{
    MidiFxFixture fx;
    REQUIRE(fx.shell->open("track.midiXy"));
    fx.settle();
    CHECK(fx.column(3).value == -1);
    fx.tap({848, 307, 416, 76});
    auto* list = fx.list();
    REQUIRE(list);
    CHECK(list->rowCount() == 121);
    const int start = list->focusedItem();
    fx.send(hal::Control::Shift, Kind::Press);
    fx.send(hal::Control::Selector, Kind::Turn, 1);
    CHECK(list->focusedItem() == start + 10);
    fx.send(hal::Control::Selector, Kind::Turn, -2);
    CHECK(list->focusedItem() == start - 10);
    fx.send(hal::Control::Selector, Kind::Turn, 8);
    CHECK(list->focusedItem() == 120);
    fx.send(hal::Control::Selector, Kind::Turn, -14);
    CHECK(list->focusedItem() == 0);
    fx.send(hal::Control::Shift, Kind::Release);
    fx.send(hal::Control::Selector, Kind::Turn, 1);
    CHECK(list->focusedItem() == 1);
    const auto box = list->bounds();
    fx.touch(600, box.bottom() - 24, gui::touch::kDown);
    fx.touch(600, box.bottom() - 200, gui::touch::kDrag);
    fx.touch(600, box.bottom() - 200, gui::touch::kUp);
    REQUIRE(fx.list() == list);
    CHECK(list->firstVisibleRow() == 4);
    CHECK(fx.values.get("midi.out.padX", 0) == 85);
    fx.tap({500, box.y + 48, 200, 44});
    CHECK(fx.list() == nullptr);
    CHECK(fx.values.get("midi.out.padX", 0) == 3);
    CHECK(fx.values.get("midi.out.padTouch", 0) == -1);
}

TEST_CASE("MIDI CC2 uses the scrollable CC list with the full seven-bit address range", "[snapshot][midi-xy]")
{
    MidiFxFixture fx;
    REQUIRE(fx.shell->open("track.cc2"));
    fx.settle();
    fx.tap({20, 152, 200, 320});
    REQUIRE(fx.list());
    fx.send(hal::Control::SelectorPush, Kind::Press);
    auto* list = fx.list();
    REQUIRE(list);
    CHECK(list->rowCount() == 128);
    fx.send(hal::Control::Shift, Kind::Press);
    fx.send(hal::Control::Selector, Kind::Turn, -13);
    fx.send(hal::Control::Selector, Kind::Turn, 3);
    CHECK(list->focusedItem() == 30);
    fx.send(hal::Control::Shift, Kind::Release);
    fx.send(hal::Control::SelectorPush, Kind::Press);
    CHECK(fx.values.get("midi.cc2.p1.cc", 0) == 30);
}

TEST_CASE("External MIDI mixer and effects retain independent touch areas", "[snapshot][midi-xy]")
{
    MidiFxFixture fx;
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    CHECK_FALSE(fx.drew("NOTE THRU"));
    fx.tap({1025, 296, 12, 14});
    CHECK(fx.shell->strip().model().tab == "MIDI MIXER");
    fx.tap({1228, 458, 10, 60});
    CHECK(fx.shell->strip().model().tab == "MIDI FX3 : ECHO");
    fx.tap({1025, 388, 12, 14});
    CHECK(fx.shell->current().id == "track.midiXy");
}

TEST_CASE("CC and pad pickers discard edits after a scene change", "[snapshot][midi-xy]")
{
    MidiFxFixture fx;
    SECTION("pad")
    {
        REQUIRE(fx.shell->open("track.midiXy"));
        fx.settle();
        fx.tap({848, 307, 416, 76});
        REQUIRE(fx.list());
        fx.send(hal::Control::Selector, Kind::Turn, 2);
        fx.shell->state().scene = 2;
        fx.send(hal::Control::SelectorPush, Kind::Press);
        CHECK(fx.values.get("midi.out.padX", 0) == 85);
    }
    SECTION("controller menu")
    {
        REQUIRE(fx.shell->open("track.cc2"));
        fx.settle();
        fx.tap({20, 152, 200, 320});
        REQUIRE(fx.list());
        fx.shell->state().scene = 2;
        fx.send(hal::Control::SelectorPush, Kind::Press);
        CHECK_FALSE(fx.list());
    }
    SECTION("CC1 number")
    {
        REQUIRE(fx.shell->open("track.cc1"));
        fx.settle();
        fx.tap({428, 152, 200, 320}); // focus the first numbered card after bend and pressure
        fx.tap({428, 152, 200, 320});
        REQUIRE(fx.list());
        fx.send(hal::Control::SelectorPush, Kind::Press);
        REQUIRE(fx.list());
        REQUIRE(fx.list()->rowCount() == 128);
        fx.send(hal::Control::Selector, Kind::Turn, 130);
        CHECK(fx.list()->focusedItem() == 127);
        fx.send(hal::Control::SelectorPush, Kind::Press);
        CHECK(fx.values.get("midi.cc1.p3.cc", 0) == 127);
    }
}
