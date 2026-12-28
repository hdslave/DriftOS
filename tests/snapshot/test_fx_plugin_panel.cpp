// The effect panel for a PLUGIN slot (gui/screens/effects/EffectScreens.cpp, view "fx.plugin"; freesp16 PR #16's
// panel): the header names the hosted plug-in, or says PLUGIN UNAVAILABLE; the PAGE cell names the encoders' page and
// steps it. A plug-in with a screen opens in its editor on the instrument-sized canvas, which takes the selector and
// touches; the strip tab FX MENU (or SHIFT + push) holds the slot's actions. BACK leaves the slot.
// SELECT FX's PLUGIN opens SELECT EFFECT PLUGIN, whose choice is the command fx.pluginSelect; REMOVE PLUGIN (beside
// SELECT PLUGIN, and last in the FX MENU) sends it with no choice. While the plug-in's screen is open, the PRESET card
// on the context bar carries an FX key (SELECT FX) in its origin badge's place. PRESETS (touch, or its focus
// slot after BYPASS) opens the tracks' PRESETS list over the slot's source; a load from it reaches that source.
#include "snapshot/Fixture.h"
#include "snapshot/Snapshot.h"

#include "gui/popups/FxSelectView.h"
#include "gui/screens/effects/FxPluginView.h"
#include "gui/screens/effects/PluginXy.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/plugin/PluginPresets.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/core/Layout.h"
#include "gui/theme/ClassicMixer.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ContextBar.h"
#include "gui/widgets/PresetBrowser.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
using hal::Control;
using Kind = hal::ControlEvent::Kind;

struct Panel
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::FxSlotsView slots;
    gui::screens::FxPluginView plugin;
    std::map<std::string, const void*, std::less<>> views;
    // fresh: "fx.slots" and "fx.plugin" are built again on each lookup, as the app's are, so a panel that keeps one
    // lookup past a command it sent reads what the views said before that command.
    bool fresh = false;
    std::array<gui::screens::FxSlotsView, 2> slotsBuilt{};
    std::array<gui::screens::FxPluginView, 2> pluginBuilt{};
    std::size_t slotsNext = 0, pluginNext = 0;
    std::vector<gui::UiCommand> sent;
    std::deque<std::string> sentIds; // the ids of `sent` (string_views into these)
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;

    Panel()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        auto& s = slots.slots[0];
        s.effect = "plugin";
        s.name = "PLUGIN";
        s.visual = "meters";
        slots.changes = 1;
        views["fx.slots"] = &slots;
        views["fx.plugin"] = &plugin;
        values.set("ui.theme", 0, 0); // DARK: the frame's only image is the plug-in's (DRIFTOS draws its own)
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c)
        {
            sentIds.emplace_back(c.id);
            sent.push_back(c);
            sent.back().id = sentIds.back();
            if (c.id == "fx.plugin.editor")
            {
                plugin.slots.at(static_cast<std::size_t>(c.a)).editor = c.c != 0;
                ++plugin.changes;
            }
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void*
        {
            if (fresh && n == "fx.slots")
                return &(slotsBuilt[slotsNext ^= 1] = slots);
            if (fresh && n == "fx.plugin")
                return &(pluginBuilt[pluginNext ^= 1] = plugin);
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
        settle();
    }
    ~Panel() { shell.reset(); }
    Panel(const Panel&) = delete;
    Panel& operator=(const Panel&) = delete;

    void settle()
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
    }
    void changed()
    {
        ++plugin.changes;
        settle();
    }
    void send(hal::ControlEvent e)
    {
        now += 1;
        shell->dispatch(e, now);
        settle();
    }
    void touch(float x, float y, std::int16_t phase)
    {
        const auto lx = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        const auto ly = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        send({Kind::Touch, Control::Screen, phase, 0, 0, lx, ly});
    }
    void tap(float x, float y)
    {
        touch(x, y, gui::touch::kDown);
        touch(x, y, gui::touch::kUp);
    }
    const gui::DrawCmd* image() const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Image)
                return &c;
        return nullptr;
    }
    std::vector<const gui::DrawCmd*> texts(std::string_view t) const
    {
        std::vector<const gui::DrawCmd*> out;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                out.push_back(&c);
        return out;
    }
    void tapIn(const gui::RectF& r) { tap(r.x + r.w / 2, r.y + r.h / 2); }
    // The position of text `t` in the frame's commands (cells draw in grid order), −1: not drawn.
    int drawnAt(std::string_view t) const
    {
        int i = 0;
        for (const auto& c : dl.commands())
        {
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return i;
            ++i;
        }
        return -1;
    }
    bool drew(std::string_view t) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    }
    const gui::UiCommand* last(std::string_view id) const
    {
        for (auto it = sent.rbegin(); it != sent.rend(); ++it)
            if (it->id == id)
                return &*it;
        return nullptr;
    }
    std::size_t count(std::string_view id) const
    {
        return static_cast<std::size_t>(
            std::count_if(sent.begin(), sent.end(), [id](const auto& c) { return c.id == id; }));
    }
};
} // namespace

TEST_CASE("fx plugin panel: the header names the plug-in or says it is unavailable; the PAGE cell",
          "[snapshot][fx][plugin]")
{
    Panel p;
    REQUIRE(p.shell->open("track.fx1"));
    p.settle();
    CHECK(p.drew("PLUGIN UNAVAILABLE")); // no plug-in loaded
    CHECK(p.drew("PLUGIN"));
    CHECK(p.drew("SELECT FX"));
    CHECK(p.drew("BYPASS"));
    CHECK_FALSE(p.drew("EDITOR"));

    auto& v = p.plugin.slots[0];
    v.name = "Stereo gain";
    v.loaded = true;
    v.page = "Main";
    v.pageIndex = 0;
    v.pageCount = 2;
    p.changed();
    CHECK(p.drew("Stereo gain"));
    CHECK_FALSE(p.drew("PLUGIN UNAVAILABLE"));
    CHECK(p.drew("FX1 \xC2\xB7 INSERT"));
    CHECK(p.drew("PAGE"));
    CHECK(p.drew("Main  1/2"));
    CHECK_FALSE(p.drew("EDITOR"));
    p.tap(100, 280); // the PAGE cell
    const auto* page = p.last("fx.plugin.page");
    REQUIRE(page != nullptr);
    CHECK(page->a == 0);
    CHECK(page->c == 1);
    // Rotary: SELECT FX → BYPASS → PRESETS → PAGE; push steps the page.
    p.send({Kind::Turn, Control::Selector, -20});
    p.send({Kind::Turn, Control::Selector, 3});
    p.send({Kind::Press, Control::SelectorPush, 1});
    CHECK(std::count_if(p.sent.begin(), p.sent.end(), [](const auto& c) { return c.id == "fx.plugin.page"; }) == 2);

    v.loaded = false; // taken down (not installed after a rescan)
    p.changed();
    CHECK(p.drew("PLUGIN UNAVAILABLE"));
    CHECK(p.drew("Stereo gain"));

    v.loaded = true; // mounted, and its start_processing refused
    v.refused = true;
    p.changed();
    CHECK(p.drew("PLUGIN COULD NOT START"));
    CHECK_FALSE(p.drew("PLUGIN UNAVAILABLE"));
}

TEST_CASE("fx plugin panel: the device chain opens a plug-in editor and BACK returns to its device", "[snapshot][device-rack]")
{
    Panel p;
    const auto slot = base::FxSlot::Fx6;
    const auto index = static_cast<std::size_t>(slot);
    p.slots.slots[index] = p.slots.slots[0];
    auto& plug = p.plugin.slots[index];
    plug.name = "Screen FX";
    plug.loaded = true;
    plug.screen = true;
    p.shell->state().rackSlot = slot;
    REQUIRE(p.shell->open("track.rack"));
    p.settle();
    CHECK_FALSE(p.drew("PANEL"));
    CHECK(p.count("fx.plugin.editor") == 1);
    static const std::uint32_t pixels[780 * 285]{};
    p.plugin.pixels = pixels;
    p.plugin.width = p.plugin.stride = 780;
    p.plugin.height = 285;
    p.plugin.image = {pixels, 780, 285, 780, 1, {}};
    p.changed();
    REQUIRE(p.image() != nullptr);
    const auto compact = p.image()->rect;
    CHECK(p.image()->imageFilter == gui::ImageFilter::Linear);
    CHECK(compact.w == Catch::Approx(540 * gui::touch::kToCanvas));
    CHECK(compact.y >= 280); // below the device row and its margin
    CHECK(compact.bottom() <= gui::layout::contentBottom);
    CHECK(compact.w / compact.h == Catch::Approx(780.0 / 285.0));
    p.tap(1220, 268); // bottom of device six, above the plug-in rail
    REQUIRE(p.last("fx.toggleBypass") != nullptr);
    CHECK(p.last("fx.toggleBypass")->a == static_cast<int>(slot));
    CHECK(p.count("fx.plugin.touch") == 0);
    p.touch(compact.x + compact.w / 2, compact.y + compact.h / 2, gui::touch::kDown);
    const auto* touch = p.last("fx.plugin.touch");
    REQUIRE(touch != nullptr);
    CHECK(touch->a == 0);
    CHECK(std::abs(touch->b - 390) <= 1);
    CHECK(std::abs(touch->c - 142) <= 1);
    p.touch(compact.right() + 80, compact.bottom() + 2, gui::touch::kDrag);
    CHECK(p.last("fx.plugin.touch")->b == 779);
    p.touch(compact.right() + 80, compact.bottom() + 2, gui::touch::kUp);
    CHECK(p.last("fx.plugin.touch")->a == 2);
    // The top-right edge of the plug-in remains playable, including a drag across the expand control.
    p.touch(compact.right() - 3, compact.y + 38, gui::touch::kDown);
    REQUIRE(p.last("fx.plugin.touch")->a == 0);
    CHECK(p.last("fx.plugin.touch")->b >= 775);
    p.touch(compact.right() + 1, compact.y + 8, gui::touch::kDrag);
    p.touch(compact.right() + 1, compact.y + 8, gui::touch::kUp);
    CHECK(p.last("fx.plugin.touch")->b == 779);
    CHECK(p.last("fx.plugin.touch")->a == 2);
    REQUIRE(p.shell->current().id == "track.rack");
    const auto touchCount = p.count("fx.plugin.touch");
    REQUIRE(p.drew("XY PAD"));
    p.tap(1190, 520); // lower edge of XY PAD, above the plug and remove keys
    REQUIRE(p.shell->current().id == "track.rack.xy");
    p.shell->back();
    p.settle();
    CHECK(p.shell->state().rackSlot == slot);
    p.tap(1088, 620); // plug key
    REQUIRE(p.drew("SELECT EFFECT PLUGIN"));
    p.shell->back();
    p.settle();
    p.tap(compact.right() - 4, compact.y + 4); // arrows overlay the preview corner
    REQUIRE(p.shell->current().id == "track.rack.editor");
    p.settle();
    REQUIRE(p.image() != nullptr);
    CHECK(p.image()->rect.w == 780 * gui::touch::kToCanvas);
    CHECK(p.image()->imageFilter == gui::ImageFilter::Nearest);
    CHECK(p.count("fx.plugin.editor") == 1);
    p.shell->back();
    p.settle();
    CHECK(p.shell->current().id == "track.rack");
    CHECK(p.shell->state().rackSlot == slot);
    REQUIRE(p.image() != nullptr);
    CHECK(p.image()->rect.w == compact.w);
    CHECK(p.image()->imageFilter == gui::ImageFilter::Linear);
    // Smaller native panels stay centred, and the arrows follow their actual corner.
    p.plugin.width = p.plugin.stride = 64;
    p.plugin.height = 32;
    p.plugin.image = {pixels, 64, 32, 64, 2, {}};
    p.changed();
    REQUIRE(p.image() != nullptr);
    const auto small = p.image()->rect;
    CHECK(p.image()->imageFilter == gui::ImageFilter::Nearest);
    CHECK(small.w == Catch::Approx(64 * gui::touch::kToCanvas));
    p.tap(compact.right() - 4, compact.y + 4);
    REQUIRE(p.shell->current().id == "track.rack");
    p.tap(small.right() - 4, small.y + 4);
    REQUIRE(p.shell->current().id == "track.rack.editor");
    p.shell->back();
    p.settle();
    p.tap(1120, 620); // × key
    REQUIRE(p.last("fx.pluginSelect") != nullptr);
    CHECK(p.last("fx.pluginSelect")->a == static_cast<int>(slot));
    CHECK(p.last("fx.pluginSelect")->c == -1);
    CHECK(p.count("fx.plugin.touch") == touchCount);
}

TEST_CASE("rack panel touch follows shared effects across a performance pad press", "[snapshot][device-rack]")
{
    const auto slot = GENERATE(base::FxSlot::Send2, base::FxSlot::Master2);
    const auto page = GENERATE("track.rack", "track.rack.editor");
    Panel p;
    const auto index = static_cast<std::size_t>(slot);
    p.slots.slots[index] = p.slots.slots[0];
    auto& plugin = p.plugin.slots[index];
    plugin.loaded = plugin.screen = true;
    static const std::uint32_t pixels[64 * 32]{};
    p.plugin.pixels = pixels;
    p.plugin.width = p.plugin.stride = 64;
    p.plugin.height = 32;
    p.plugin.image = {pixels, 64, 32, 64, 1, {}};
    p.shell->state().rackSlot = slot;
    REQUIRE(p.shell->open(page));
    p.settle();
    REQUIRE(p.image());
    const auto panel = p.image()->rect;
    p.touch(panel.x + 8, panel.y + 26, gui::touch::kDown);
    REQUIRE(p.count("fx.plugin.touch") == 1);
    p.shell->selectTrack(3);
    REQUIRE(p.shell->state().selectedTrack == 3);
    p.touch(panel.x + 12, panel.y + 32, gui::touch::kDrag);
    p.touch(panel.x + 14, panel.y + 35, gui::touch::kUp);
    CHECK(p.count("fx.plugin.touch") == 3);
    CHECK(p.last("fx.plugin.touch")->a == 2);
}

TEST_CASE("rack: a plug-in device whose panel is shown under the row still drags to another place",
          "[snapshot][device-rack][bus-order]")
{
    const auto [slot, neighbour] =
        GENERATE(table<base::FxSlot, base::FxSlot>({{base::FxSlot::Fx1, base::FxSlot::Fx2},
                                                    {base::FxSlot::Master, base::FxSlot::Master2}}));
    CAPTURE(static_cast<int>(slot));
    Panel p;
    p.fresh = true;
    const auto index = static_cast<std::size_t>(slot);
    p.slots.slots[index] = p.slots.slots[0];
    p.slots.slots[static_cast<std::size_t>(neighbour)].effect = "chorus";
    auto& plugin = p.plugin.slots[index];
    plugin.loaded = plugin.screen = true;
    static const std::uint32_t pixels[780 * 285]{};
    p.plugin.pixels = pixels;
    p.plugin.width = p.plugin.stride = 780;
    p.plugin.height = 285;
    p.plugin.image = {pixels, 780, 285, 780, 1, {}};
    p.shell->state().rackSlot = neighbour;
    REQUIRE(p.shell->open("track.rack"));
    p.settle();
    const auto editors = p.count("fx.plugin.editor");
    p.touch(90, 244, gui::touch::kDown); // the plug-in: it is selected and its panel opens under the finger
    REQUIRE(p.count("fx.plugin.editor") == editors + 1);
    REQUIRE(p.image() != nullptr);
    p.touch(190, 250, gui::touch::kDrag);
    p.touch(300, 300, gui::touch::kDrag); // over the top of the panel
    p.touch(300, 300, gui::touch::kUp);
    CHECK(p.count("fx.plugin.touch") == 0);
    REQUIRE(p.count("fx.placeDevice") == 1);
    CHECK(p.last("fx.placeDevice")->a == static_cast<int>(slot));
    CHECK(p.last("fx.placeDevice")->b == static_cast<int>(neighbour));
}

TEST_CASE("rack: an inactive Master plug-in's first stop under the row is USE MASTER", "[snapshot][device-rack]")
{
    Panel p;
    const auto master = static_cast<std::size_t>(base::FxSlot::Master);
    p.slots.slots[master].effect = "plugin";
    p.slots.slots[master].name = "PLUGIN";
    p.slots.mode = gui::screens::FxMode::Send; // SEND mode: the Master chain does not run, PRESETS is not shown
    ++p.slots.changes;
    p.plugin.slots[master].name = "Test Effect";
    p.plugin.slots[master].loaded = true;
    p.shell->state().rackSlot = base::FxSlot::Master;
    REQUIRE(p.shell->open("track.rack"));
    p.settle();
    CHECK_FALSE(p.drew("PRESETS"));
    // From the selected device past the other five Master places, then one more stop: the banner's button.
    p.send({Kind::Turn, Control::Selector, 6});
    p.send({Kind::Press, Control::SelectorPush});
    const auto* mode = p.last("fx.setMode");
    REQUIRE(mode != nullptr);
    CHECK(mode->b == 2); // MASTER
}

TEST_CASE("fx plugin panel: XY touches use the selected slot, increase upwards and clamp during a drag",
          "[snapshot][device-rack][plugin-xy]")
{
    using namespace gui::screens;
    struct Pad final : PluginXySource
    {
        PluginXyTarget bind(int slot, int scope) const override { return {slot, 0, scope, 7}; }
        std::uint64_t revision(PluginXyTarget) const override { return 1; }
        PluginXyState read(PluginXyTarget) const override { return {"XY fixture", {}}; }
        std::vector<PluginXyChoice> choices(PluginXyTarget) const override { return {{0, "Cutoff", "Filter"}}; }
        bool assign(PluginXyTarget target, int axis, std::uint32_t id) override
        {
            selection = target;
            assigned = axis;
            return id == 0;
        }
        void touchPad(PluginXyTarget target, int nextPhase, float x, float y) override
        {
            selection = target;
            phase = nextPhase;
            pos = {x, y};
        }
        PluginXyTarget selection;
        int phase = -1, assigned = -1;
        std::array<float, 2> pos{};
    } pad;
    Panel p;
    PluginXyView view{&pad};
    p.views["fx.plugin.xy"] = &view;
    p.shell->state().rackSlot = base::FxSlot::Master2;
    REQUIRE(p.shell->open("track.rack.xy"));
    p.settle();
    REQUIRE(p.drew("X PARAMETER"));
    REQUIRE(p.drew("Y PARAMETER"));
    p.touch(430, 378, gui::touch::kDown);
    REQUIRE(pad.phase == 0);
    CHECK(pad.selection.slot == static_cast<int>(base::FxSlot::Master2));
    CHECK(pad.pos[0] == Catch::Approx(0.5f).margin(0.01));
    CHECK(pad.pos[1] == Catch::Approx(0.5f).margin(0.01));
    p.touch(880, 158, gui::touch::kDrag);
    CHECK(pad.phase == 1);
    CHECK(pad.pos == std::array<float, 2>{1, 1});
    p.touch(880, 598, gui::touch::kUp);
    CHECK(pad.phase == 2);
    CHECK(pad.pos == std::array<float, 2>{1, 0});
    p.tap(1024, 462); // Y selector
    REQUIRE(p.drew("Cutoff"));
    p.send({Kind::Turn, Control::Selector, 1});
    p.send({Kind::Press, Control::SelectorPush, 1});
    CHECK(pad.assigned == 1);
    CHECK(pad.phase == 2);
    p.shell->selectTrack(2);
    CHECK(p.shell->state().selectedTrack == 2); // a master device is shared by all tracks

    p.shell->back();
    p.settle();
    p.shell->state().rackSlot = base::FxSlot::Fx2;
    REQUIRE(p.shell->open("track.rack.xy"));
    p.settle();
    p.shell->selectTrack(3); // playing another pad keeps this insert on screen
    CHECK(p.shell->state().selectedTrack == 2);
    CHECK(p.shell->current().id == "track.rack.xy");

    // The status row's take chip leaves it all the same, and BACK returns to this insert of this track.
    p.shell->state().take = {p.shell->state().scene, 4, true};
    p.settle();
    const auto chip = p.texts("REC T04");
    REQUIRE(chip.size() == 1);
    p.tap(chip[0]->rect.x, 20);
    CHECK(p.shell->current().id == "sampling.edit");
    CHECK(p.shell->state().selectedTrack == 4);
    p.shell->back();
    p.settle();
    CHECK(p.shell->current().id == "track.rack.xy");
    CHECK(p.shell->state().selectedTrack == 2);
    p.touch(430, 378, gui::touch::kDown);
    CHECK(pad.selection.slot == static_cast<int>(base::FxSlot::Fx2));
    CHECK(pad.selection.track == p.shell->state().trackScope(2)); // the scope it was bound with
    p.touch(430, 378, gui::touch::kUp);
}

TEST_CASE("fx plugin panel: the frame that opens the native editor draws it", "[snapshot][fx][plugin]")
{
    Panel p;
    p.fresh = true;
    auto& v = p.plugin.slots[0];
    v.name = "Screen fx";
    v.loaded = true;
    v.screen = true;
    static const std::uint32_t pixels[780 * 285] = {};
    p.plugin.pixels = pixels;
    p.plugin.width = 780;
    p.plugin.height = 285;
    p.plugin.stride = 780;
    p.plugin.image = {pixels, 780, 285, 780, 1, {}};
    p.changed();
    REQUIRE(p.shell->open("track.menu"));
    p.settle();
    REQUIRE(p.shell->open("track.fx1"));
    p.now += 1000;
    p.dl.clear();
    p.shell->frame(p.dl, p.now); // one frame: its build sends the command that opens the editor
    REQUIRE(p.count("fx.plugin.editor") == 1);
    CHECK(p.plugin.slots[0].editor);
    CHECK(p.image() != nullptr); // the same frame already shows the plug-in's screen …
    CHECK(p.drew("FX MENU"));
    CHECK_FALSE(p.drew("SELECT PLUGIN")); // … not the panel it replaces
}

TEST_CASE("fx plugin panel: the native editor is the slot screen and BACK leaves in one press", "[snapshot][fx][plugin]")
{
    Panel p;
    auto& v = p.plugin.slots[0];
    v.name = "Screen fx";
    v.loaded = true;
    v.screen = true;
    v.page = "FILTER";
    v.pageCount = 1;
    p.changed();
    REQUIRE(p.shell->open("track.menu"));
    REQUIRE(p.shell->open("track.fx1"));
    p.settle();
    CHECK_FALSE(p.drew("SELECT PLUGIN"));
    CHECK_FALSE(p.drew("EDITOR"));
    CHECK(p.drew("FX MENU"));
    CHECK(p.count("fx.plugin.editor") == 1); // opens automatically on entry
    const auto* open = p.last("fx.plugin.editor");
    REQUIRE(open != nullptr);
    CHECK(open->c == 1);

    // The first image fills the instrument canvas.
    static const std::uint32_t pixels[780 * 285] = {};
    p.plugin.pixels = pixels;
    p.plugin.width = 780;
    p.plugin.height = 285;
    p.plugin.stride = 780;
    p.plugin.image = {pixels, 780, 285, 780, 1, {}};
    p.changed();
    CHECK_FALSE(p.drew("SELECT FX"));
    CHECK_FALSE(p.drew("EDITOR"));
    const auto* img = p.image();
    REQUIRE(img != nullptr);
    CHECK(img->image == &p.plugin.image);
    CHECK(img->rect.x == 16);
    CHECK(img->rect.y == 152);
    CHECK(img->rect.w == 780 * gui::touch::kToCanvas);
    CHECK(img->rect.h == 285 * gui::touch::kToCanvas);
    const auto r = img->rect;
    CHECK_FALSE(p.drew("PAGE"));
    p.touch(r.x + r.w / 2, r.y + r.h / 2, gui::touch::kDown); // the screen's centre
    const auto* t = p.last("fx.plugin.touch");
    REQUIRE(t != nullptr);
    CHECK(t->a == 0);
    CHECK(std::abs(t->b - 390) <= 1);
    CHECK(std::abs(t->c - 142) <= 1);
    p.touch(r.x + r.w * 0.25f, r.y + r.h * 0.75f, gui::touch::kDrag); // the same scale both ways
    t = p.last("fx.plugin.touch");
    CHECK(std::abs(t->b - 195) <= 1);
    CHECK(std::abs(t->c - 214) <= 1);
    p.touch(r.right() + 8, r.bottom() + 8, gui::touch::kDrag); // clamped to the screen
    t = p.last("fx.plugin.touch");
    CHECK(t->a == 1);
    CHECK(t->b == 779);
    CHECK(t->c == 284);
    p.touch(r.right() + 8, r.bottom() + 8, gui::touch::kUp);
    CHECK(p.last("fx.plugin.touch")->a == 2);
    // The former host header belongs to the editor as well.
    p.tap(540, 188);
    t = p.last("fx.plugin.touch");
    REQUIRE(t != nullptr);
    CHECK(t->a == 2);
    CHECK(t->b == 328);
    CHECK(t->c == 23);
    CHECK(p.count("fx.plugin.editor") == 1);

    // A plug-in that requests a smaller canvas also gets native pixels at the same origin.
    static const std::uint32_t small[64 * 32] = {};
    p.plugin.pixels = small;
    p.plugin.width = 64;
    p.plugin.height = 32;
    p.plugin.stride = 64;
    p.plugin.image = {small, 64, 32, 64, 2, {}};
    p.changed();
    img = p.image();
    REQUIRE(img != nullptr);
    CHECK(img->rect.x == r.x);
    CHECK(img->rect.y == r.y);
    CHECK(img->rect.w == 64 * gui::touch::kToCanvas);
    CHECK(img->rect.h == 32 * gui::touch::kToCanvas);
    const auto touches = p.count("fx.plugin.touch");
    p.tap(540, 188); // empty space is neither a slot control nor part of the canvas
    CHECK(p.count("fx.plugin.touch") == touches);
    CHECK(p.count("fx.plugin.editor") == 1);
    p.touch(img->rect.x + img->rect.w / 4, img->rect.y + img->rect.h / 2, gui::touch::kDown);
    t = p.last("fx.plugin.touch");
    CHECK(t->b == 16);
    CHECK(t->c == 16);
    p.touch(img->rect.x + img->rect.w / 4, img->rect.y + img->rect.h / 2, gui::touch::kUp);
    // On desktop, center inside the 780 × 285 viewport and route touch through the new origin.
    p.plugin.centerCanvas = true;
    p.changed();
    img = p.image();
    REQUIRE(img != nullptr);
    CHECK(img->rect.x == r.x + 358 * gui::touch::kToCanvas);
    CHECK(img->rect.y == r.y + 126 * gui::touch::kToCanvas);
    const auto desktop = img->rect;
    CHECK(desktop.w == 64 * gui::touch::kToCanvas);
    CHECK(desktop.h == 32 * gui::touch::kToCanvas);
    const auto desktopTouches = p.count("fx.plugin.touch");
    p.tap(r.x + 8, r.y + 8); // the top-left gutter is outside the canvas
    CHECK(p.count("fx.plugin.touch") == desktopTouches);
    p.tap(desktop.x + desktop.w / 4, desktop.y + desktop.h / 2);
    REQUIRE(p.count("fx.plugin.touch") == desktopTouches + 2);
    t = p.last("fx.plugin.touch");
    CHECK(t->b == 16);
    CHECK(t->c == 16);

    p.send({Kind::Turn, Control::Selector, -2});
    const auto* sel = p.last("fx.plugin.selector");
    REQUIRE(sel != nullptr);
    CHECK(sel->a == 0);
    CHECK(sel->b == -2);
    p.send({Kind::Press, Control::SelectorPush, 1});
    CHECK(p.last("fx.plugin.selector")->a == 1);
    // Both shortcuts open host actions over the same editor.
    p.tap(60, gui::layout::stripY + gui::layout::tabH / 2); // strip tab, outside the canvas
    CHECK(p.drew("SELECT PLUGIN"));
    p.send({Kind::Press, Control::Back, 1});
    CHECK(p.shell->current().id == "track.fx1");
    CHECK(p.image() != nullptr);
    p.send({Kind::Press, Control::Shift, 1});
    p.send({Kind::Press, Control::SelectorPush, 1});
    p.send({Kind::Release, Control::Shift, 0});
    CHECK(p.drew("BYPASS EFFECT"));
    p.send({Kind::Turn, Control::Selector, 2});
    p.send({Kind::Press, Control::SelectorPush, 1});
    REQUIRE(p.last("fx.toggleBypass") != nullptr);
    CHECK(p.shell->popupDepth() == 0);
    CHECK(p.image() != nullptr);
    p.send({Kind::Press, Control::Back, 1});
    CHECK(p.shell->current().id == "track.menu");
    CHECK(p.count("fx.plugin.editor") == 1); // no command to switch to a host panel
}

TEST_CASE("Switching between the compressor and an external effect replaces its controls",
          "[snapshot][fx][plugin]")
{
    Panel p;
    auto& slot = p.slots.slots[0];
    slot.effect = "compressor";
    slot.name = "COMPRESSOR";
    REQUIRE(p.shell->open("track.fx1"));
    p.settle();
    CHECK(p.drew("TRANSFER"));
    CHECK(p.drew("GR"));
    slot.effect = "plugin";
    auto& plug = p.plugin.slots[0];
    plug.id = "lv2:example";
    plug.name = "LV2 Gain";
    plug.format = "LV2";
    plug.loaded = true;
    p.changed();
    CHECK(p.drew("LV2 Gain"));
    CHECK(p.drew("FX1 · LV2"));
    CHECK_FALSE(p.drew("SELECT PLUGIN"));
    CHECK_FALSE(p.drew("TRANSFER"));
    CHECK_FALSE(p.drew("GR"));
    CHECK_FALSE(p.drew("EDITOR"));
    p.tap(1136, 276);
    CHECK(p.drew("SELECT EFFECT PLUGIN"));
    p.send({Kind::Press, Control::Back, 1});
    slot.effect = "compressor";
    ++p.slots.changes;
    p.settle();
    CHECK(p.drew("TRANSFER"));
    CHECK(p.drew("GR"));
    CHECK_FALSE(p.drew("SELECT PLUGIN"));
}

TEST_CASE("SHIFT on an external effect reaches its own SHIFT controls and turns the other knobs finely",
          "[snapshot][fx][plugin]")
{
    Panel p;
    auto& slot = p.slots.slots[0];
    // Catalogue keys stand in for the plug-in's controls (the fixture's values know their specs).
    slot.columns = {"env.attack", "playback.pitch", "env.sustain", "env.release", "", "track.pan"};
    slot.shiftColumns = {"lfo.depth", "playback.pitch", "env.sustain", "env.release", "", "track.pan"};
    slot.shiftFine = 0b101110; // knob 1 has a SHIFT control of its own; knob 5 has none at all
    ++p.slots.changes;
    REQUIRE(p.shell->open("track.fx1"));
    p.settle();
    const auto scope = p.shell->state().trackScope();
    const auto column = [&](int n) -> const gui::ParamColumnModel& {
        return p.shell->strip().model().columns[static_cast<std::size_t>(n)];
    };
    const auto turn = [&](int knob, int detents)
    { p.send({Kind::Turn, hal::knob(knob), static_cast<std::int16_t>(detents)}); };
    const auto* pitch = p.values.spec("playback.pitch");
    REQUIRE(pitch != nullptr);
    const float start = p.values.get("playback.pitch", scope);
    REQUIRE(pitch->step(start, 1, true) != pitch->step(start, 1, false)); // FINE is visible on this key

    p.send({Kind::Press, Control::Shift, 1});
    REQUIRE(p.shell->strip().model().tab == "FX1 \xC2\xB7 SHIFT");
    CHECK(column(0).spec == p.values.spec("lfo.depth")); // its own SHIFT control, at its usual step
    CHECK_FALSE(column(0).fine);
    CHECK(column(1).spec == pitch); // the same control, finely
    CHECK(column(1).fine);
    CHECK(column(4).spec == nullptr);
    turn(2, 1);
    CHECK(p.values.get("playback.pitch", scope) == Catch::Approx(pitch->step(start, 1, true)));
    const auto* depth = p.values.spec("lfo.depth");
    const float depth0 = p.values.get("lfo.depth", scope);
    turn(1, 1);
    CHECK(p.values.get("lfo.depth", scope) == Catch::Approx(depth->step(depth0, 1, false)));
    p.send({Kind::Release, Control::Shift, 0});

    const float fine = p.values.get("playback.pitch", scope);
    turn(2, 1); // without SHIFT: the usual step
    CHECK(p.values.get("playback.pitch", scope) == Catch::Approx(pitch->step(fine, 1, false)));
    CHECK_FALSE(column(1).fine);
}

TEST_CASE("An empty Master slot opens the external picker directly and keeps its target during a scan",
          "[snapshot][fx][plugin][popup]")
{
    Panel p;
    gui::popups::FxSelectView grid{};
    p.views["fx.select"] = &grid;
    gui::popups::FxPluginSelectView list{};
    list.scanning = true;
    p.views["fx.pluginSelect"] = &list;
    p.shell->state().rackSlot = base::FxSlot::Master; // MIXER's MASTER row opens the DEVICE CHAIN on MASTER
    REQUIRE(p.shell->open("mixer.busFx"));
    p.settle();
    CHECK(p.drew("ADD PLUG-IN"));
    CHECK_FALSE(p.drew("SELECT PLUGIN"));
    p.tap(784, 450); // the empty device's ADD PLUG-IN
    CHECK(p.drew("SELECT EFFECT PLUGIN"));
    const auto scope = p.shell->state().trackScope();
    p.shell->state().selectedTrack = 4;
    static constexpr gui::popups::FxPluginChoice plugins[] = {{"lv2:gain", "LV2 Gain", "test"}};
    list.plugins = plugins;
    list.scanning = false;
    p.settle();
    p.send({Kind::Turn, Control::Selector, 1});
    p.send({Kind::Press, Control::SelectorPush, 1});
    const auto* chosen = p.last("fx.pluginSelect");
    REQUIRE(chosen != nullptr);
    CHECK(chosen->a == static_cast<int>(base::FxSlot::Master));
    CHECK(chosen->b == scope);
    CHECK(chosen->c == 0);
}

TEST_CASE("fx plugin panel: SELECT FX's PLUGIN opens SELECT EFFECT PLUGIN; BACK returns to the groups; its choice is "
          "fx.pluginSelect",
          "[snapshot][fx][plugin][popup]")
{
    Panel p;
    static constexpr gui::popups::FxChoice kInserts[] = {
        {"NONE", "none"}, {"CHORUS", "chorus", false, 0}, {"PLUGIN", "ext", true}};
    static constexpr gui::popups::FxPluginChoice kPlugins[] = {{"test.mono", "Mono gain", "test"},
                                                               {"test.stereo", "Stereo gain", "test"}};
    gui::popups::FxSelectView grid{kInserts, {}, {}, {0, 0, 0, 0}};
    gui::popups::FxPluginSelectView list;
    list.plugins = kPlugins;
    list.current = {1, -1, -1, -1};
    gui::popups::FxPluginSelectView peek; // what PLUGIN's caption reads: no scan has run yet
    p.views["fx.select"] = &grid;
    p.views["fx.pluginSelect"] = &list;
    p.views["fx.pluginSelect.peek"] = &peek;
    REQUIRE(p.shell->open("track.fx1"));
    p.settle();
    REQUIRE(p.shell->open("fx.select"));
    p.settle();
    CHECK(p.drew("STOCK"));
    CHECK_FALSE(p.drew("NEW")); // no effect of this list is under NEW: the group is hidden
    CHECK_FALSE(p.drew("CHORUS"));
    CHECK(p.drew("1 EFFECT")); // each card says what it holds
    // PLUGIN's caption reads the view that starts no scan: before any scan it says nothing, though the picker's own
    // view (asking for it starts the first scan) lists two.
    CHECK_FALSE(p.drew("2 PLUG-INS"));
    CHECK_FALSE(p.drew("NO PLUG-INS"));
    peek = list;
    peek.scanned = true;
    p.settle();
    CHECK(p.drew("2 PLUG-INS")); // after a scan: the effect plug-ins found
    CHECK_FALSE(p.drew("EXT"));  // its card needs no badge
    CHECK(p.drew("Turn to move \xC2\xB7 push or tap to open \xC2\xB7 BACK cancels"));
    p.send({Kind::Turn, Control::Selector, 1}); // STOCK → PLUGIN
    p.send({Kind::Press, Control::SelectorPush, 1});
    CHECK(p.last("fx.select") == nullptr); // PLUGIN is not chosen in the grid
    CHECK(p.drew("SELECT EFFECT PLUGIN"));
    p.send({Kind::Press, Control::Back, 1}); // back to the groups, on PLUGIN
    CHECK(p.shell->popupDepth() == 1);
    CHECK_FALSE(p.drew("SELECT EFFECT PLUGIN"));
    CHECK(p.drew("STOCK"));
    p.send({Kind::Press, Control::SelectorPush, 1});
    CHECK(p.drew("SELECT EFFECT PLUGIN"));
    CHECK(p.drew("Mono gain \xC2\xB7 test"));
    CHECK(p.drew("Stereo gain \xC2\xB7 test"));
    p.send({Kind::Turn, Control::Selector, -1}); // from the current (Stereo gain) up to Mono gain
    p.send({Kind::Press, Control::SelectorPush, 1});
    const auto* chosen = p.last("fx.pluginSelect");
    REQUIRE(chosen != nullptr);
    CHECK(chosen->a == 0);
    CHECK(chosen->b == p.shell->state().trackScope());
    CHECK(chosen->c == 0);
}

TEST_CASE("fx plugin panel: SELECT FX's STOCK and NEW list NONE and their effects; a choice is the list's index; BACK "
          "returns to the groups",
          "[snapshot][fx][popup]")
{
    Panel p;
    // STOCK's own order (DELAY's place 4, after CHORUS's 0) is not the list's: STOCK shows CHORUS first.
    static constexpr gui::popups::FxChoice kInserts[] = {{"NONE", "none"},
                                                         {"DELAY", "delay", false, 4},
                                                         {"PLATE REVERB", "platereverb"},
                                                         {"CHORUS", "chorus", false, 0},
                                                         {"TAPE ECHO", "tapeecho"},
                                                         {"PLUGIN", "ext", true}};
    gui::popups::FxSelectView grid{kInserts, {}, {}, {4, 0, 0, 0}}; // FX1 holds TAPE ECHO
    p.views["fx.select"] = &grid;
    REQUIRE(p.shell->open("track.fx1"));
    p.settle();
    const auto behind = p.texts("PLUGIN").size(); // the page's own PLUGIN, under the popup
    REQUIRE(p.shell->open("fx.select"));
    p.settle();
    CHECK(p.drew("STOCK"));
    CHECK(p.drew("NEW"));
    CHECK(p.drew("2 EFFECTS"));
    CHECK(p.texts("PLUGIN").size() == behind + 1); // the PLUGIN card
    CHECK_FALSE(p.drew("EXT"));       // the PLUGIN card needs no badge
    CHECK_FALSE(p.drew("NO PLUG-INS")); // and with no plug-in host it has no caption
    CHECK_FALSE(p.drew("TAPE ECHO"));
    // It opens on NEW, the group of the slot's effect: NONE, then the NEW effects by name.
    p.send({Kind::Press, Control::SelectorPush, 1});
    CHECK(p.shell->popupDepth() == 1);
    CHECK(p.drew("NONE"));
    CHECK(p.drew("PLATE REVERB"));
    CHECK(p.drew("TAPE ECHO"));
    CHECK_FALSE(p.drew("CHORUS"));
    CHECK_FALSE(p.drew("EXT"));
    CHECK(p.drew("NEW \xC2\xB7 FX1 \xC2\xB7 TRACK " + std::to_string(p.shell->state().selectedTrack)));
    p.send({Kind::Turn, Control::Selector, -1}); // from the current (TAPE ECHO) to PLATE REVERB
    p.send({Kind::Press, Control::SelectorPush, 1});
    const auto* chosen = p.last("fx.select");
    REQUIRE(chosen != nullptr);
    CHECK(chosen->a == 0);
    CHECK(chosen->b == p.shell->state().trackScope());
    CHECK(chosen->c == 2); // the index into the whole list
    CHECK(p.shell->popupDepth() == 0);

    // STOCK: NONE, CHORUS and DELAY, in STOCK's order; BACK returns to the groups with STOCK focused.
    REQUIRE(p.shell->open("fx.select"));
    p.settle();
    p.send({Kind::Turn, Control::Selector, -1}); // NEW → STOCK
    p.send({Kind::Press, Control::SelectorPush, 1});
    CHECK(p.drew("CHORUS"));
    CHECK(p.drew("DELAY"));
    CHECK(p.drawnAt("NONE") < p.drawnAt("CHORUS"));
    CHECK(p.drawnAt("CHORUS") < p.drawnAt("DELAY"));
    CHECK_FALSE(p.drew("TAPE ECHO"));
    CHECK_FALSE(p.drew("PLATE REVERB"));
    p.send({Kind::Press, Control::Back, 1});
    CHECK(p.shell->popupDepth() == 1);
    CHECK(p.drew("NEW"));
    CHECK_FALSE(p.drew("CHORUS"));
    p.send({Kind::Press, Control::SelectorPush, 1}); // the focus stayed on STOCK
    CHECK(p.drew("CHORUS"));
    p.send({Kind::Turn, Control::Selector, 2}); // NONE (nothing in STOCK is current) → CHORUS → DELAY
    p.send({Kind::Press, Control::SelectorPush, 1});
    chosen = p.last("fx.select");
    REQUIRE(chosen != nullptr);
    CHECK(chosen->c == 1); // DELAY's index in the whole list
    REQUIRE(p.shell->open("fx.select"));
    p.settle();
    p.send({Kind::Turn, Control::Selector, -1}); // NEW (TAPE ECHO is still current) → STOCK
    p.send({Kind::Press, Control::SelectorPush, 1});
    p.send({Kind::Turn, Control::Selector, 1}); // NONE → CHORUS
    p.send({Kind::Press, Control::SelectorPush, 1});
    chosen = p.last("fx.select");
    REQUIRE(chosen != nullptr);
    CHECK(chosen->c == 3); // CHORUS's
    CHECK(p.count("fx.select") == 3);

    // BACK in the groups closes SELECT FX; ✕ in a group's grid closes it too, without the groups.
    REQUIRE(p.shell->open("fx.select"));
    p.settle();
    p.send({Kind::Press, Control::Back, 1});
    CHECK(p.shell->popupDepth() == 0);
    REQUIRE(p.shell->open("fx.select"));
    p.settle();
    p.send({Kind::Press, Control::SelectorPush, 1}); // NEW
    REQUIRE(p.drew("TAPE ECHO"));
    p.tap(1204, 76); // ✕
    CHECK(p.shell->popupDepth() == 0);
    CHECK_FALSE(p.drew("STOCK"));
    CHECK(p.count("fx.select") == 3);
}

TEST_CASE("fx plugin panel: SELECT FX's NEW lists the EQs first, then A to Z; the BACK key at a group's foot returns "
          "to the groups",
          "[snapshot][fx][popup]")
{
    Panel p;
    static constexpr gui::popups::FxChoice kInserts[] = {{"NONE", "none"},         {"TREMOLO", "tremolo"},
                                                         {"CHORUS", "chorus", false, 0}, {"PARAM EQ", "parameq"},
                                                         {"AUTO PAN", "autopan"},  {"CHANNEL EQ", "channeleq"},
                                                         {"PLUGIN", "ext", true}};
    gui::popups::FxSelectView grid{kInserts, {}, {}, {0, 0, 0, 0}};
    p.views["fx.select"] = &grid;
    REQUIRE(p.shell->open("track.fx1"));
    p.settle();
    REQUIRE(p.shell->open("fx.select"));
    p.settle();
    CHECK_FALSE(p.drew("BACK")); // the groups have no parent
    p.send({Kind::Turn, Control::Selector, 1}); // STOCK → NEW
    p.send({Kind::Press, Control::SelectorPush, 1});
    CHECK(p.drawnAt("NONE") >= 0);
    CHECK(p.drawnAt("NONE") < p.drawnAt("CHANNEL EQ"));
    CHECK(p.drawnAt("CHANNEL EQ") < p.drawnAt("PARAM EQ"));
    CHECK(p.drawnAt("PARAM EQ") < p.drawnAt("AUTO PAN"));
    CHECK(p.drawnAt("AUTO PAN") < p.drawnAt("TREMOLO"));
    CHECK(p.drew("BACK"));
    p.send({Kind::Turn, Control::Selector, 1}); // NONE → CHANNEL EQ
    p.send({Kind::Press, Control::SelectorPush, 1});
    const auto* chosen = p.last("fx.select");
    REQUIRE(chosen != nullptr);
    CHECK(chosen->c == 5); // CHANNEL EQ's index in the whole list
    grid.current[0] = 5;
    REQUIRE(p.shell->open("fx.select"));
    p.settle();
    p.send({Kind::Press, Control::SelectorPush, 1}); // NEW, the current effect's group, on CHANNEL EQ
    p.send({Kind::Turn, Control::Selector, 1});      // → PARAM EQ
    p.send({Kind::Press, Control::SelectorPush, 1});
    chosen = p.last("fx.select");
    REQUIRE(chosen != nullptr);
    CHECK(chosen->c == 3);

    // One page: the BACK key takes the page buttons' place, at the foot's right; a tap returns to the groups.
    REQUIRE(p.shell->open("fx.select"));
    p.settle();
    p.send({Kind::Press, Control::SelectorPush, 1}); // NEW
    REQUIRE(p.drew("TREMOLO"));
    p.tap(1148, 680);
    CHECK(p.shell->popupDepth() == 1);
    CHECK_FALSE(p.drew("TREMOLO"));
    CHECK(p.drew("STOCK"));
    CHECK(p.count("fx.select") == 2); // BACK chose nothing
    p.tap(1148, 680); // the same place in the groups is empty: nothing happens
    CHECK(p.shell->popupDepth() == 1);
    CHECK(p.drew("STOCK"));
    // BACK from the keyboard (Escape): from a group to the groups, then from the groups out.
    p.send({Kind::Press, Control::SelectorPush, 1}); // NEW, where BACK returned
    REQUIRE(p.drew("TREMOLO"));
    CHECK(p.shell->textKey(gui::TextKey::Escape));
    p.settle();
    CHECK(p.shell->popupDepth() == 1);
    CHECK_FALSE(p.drew("TREMOLO"));
    CHECK(p.drew("STOCK"));
    CHECK(p.shell->textKey(gui::TextKey::Escape));
    p.settle();
    CHECK(p.shell->popupDepth() == 0);
    CHECK(p.count("fx.select") == 2);
}

TEST_CASE("fx plugin panel: SELECT FX's PLUGIN opened while the scan runs: BACK returns to the groups",
          "[snapshot][fx][plugin][popup]")
{
    Panel p;
    static constexpr gui::popups::FxChoice kInserts[] = {
        {"NONE", "none"}, {"CHORUS", "chorus", false, 0}, {"PLUGIN", "ext", true}};
    gui::popups::FxSelectView grid{kInserts, {}, {}, {0, 0, 0, 0}};
    gui::popups::FxPluginSelectView list;
    list.scanning = true;
    p.views["fx.select"] = &grid;
    p.views["fx.pluginSelect"] = &list;
    p.views["fx.pluginSelect.peek"] = &list;
    REQUIRE(p.shell->open("track.fx1"));
    p.settle();
    REQUIRE(p.shell->open("fx.select"));
    p.settle();
    CHECK(p.drew("SCANNING\xE2\x80\xA6")); // PLUGIN's caption while the scan runs
    p.send({Kind::Turn, Control::Selector, 1}); // STOCK → PLUGIN
    p.send({Kind::Press, Control::SelectorPush, 1});
    REQUIRE(p.drew("SCANNING FOR PLUG-INS\xE2\x80\xA6"));
    p.send({Kind::Press, Control::Back, 1});
    CHECK(p.shell->popupDepth() == 1);
    CHECK_FALSE(p.drew("SELECT EFFECT PLUGIN"));
    CHECK(p.drew("STOCK"));
    p.send({Kind::Press, Control::SelectorPush, 1}); // still on PLUGIN
    CHECK(p.drew("SELECT EFFECT PLUGIN"));
    p.shell->back(); // BACK through the shell (the navigator's) reaches the list's onBack too
    CHECK(p.shell->popupDepth() == 1);
    p.settle();
    CHECK(p.drew("STOCK"));
    // PLUGIN's caption follows the scan while the groups are shown.
    static constexpr gui::popups::FxPluginChoice kOne[] = {{"test.mono", "Mono gain", "test"}};
    list.scanning = false;
    list.scanned = true;
    list.plugins = kOne;
    p.settle();
    CHECK(p.drew("1 PLUG-IN"));
    CHECK_FALSE(p.drew("SCANNING\xE2\x80\xA6"));
    list.plugins = {};
    p.settle();
    CHECK(p.drew("NO PLUG-INS"));
}

TEST_CASE("fx plugin panel: SELECT EFFECT PLUGIN opened while the scan runs lists the plug-ins once it has finished",
          "[snapshot][fx][plugin][popup]")
{
    Panel p;
    static constexpr gui::popups::FxPluginChoice kPlugins[] = {{"test.mono", "Mono gain", "test"}};
    gui::popups::FxPluginSelectView list;
    list.scanning = true;
    list.current = {-1, -1, -1, -1};
    p.views["fx.pluginSelect"] = &list;
    REQUIRE(p.shell->open("track.fx1"));
    p.settle();
    REQUIRE(p.shell->open("fx.pluginSelect"));
    p.settle();
    CHECK(p.drew("SCANNING FOR PLUG-INS\xE2\x80\xA6"));
    CHECK_FALSE(p.drew("Mono gain \xC2\xB7 test"));
    CHECK(p.shell->topPopup()->dirty(p.now + 40));
    // The scan finishes: the open list shows what it found.
    list.plugins = kPlugins;
    list.scanning = false;
    CHECK(p.shell->dirty(p.now + 1));
    p.settle();
    CHECK_FALSE(p.drew("SCANNING FOR PLUG-INS\xE2\x80\xA6"));
    CHECK(p.drew("Mono gain \xC2\xB7 test"));
    CHECK_FALSE(p.shell->dirty(p.now + 1000));
    p.send({Kind::Turn, Control::Selector, 1}); // NONE → Mono gain
    p.send({Kind::Press, Control::SelectorPush, 1});
    const auto* chosen = p.last("fx.pluginSelect");
    REQUIRE(chosen != nullptr);
    CHECK(chosen->c == 0);
    CHECK(p.shell->popupDepth() == 0);
}

namespace
{
// A slot's presets as the app lists them: one user preset and INIT.
struct FxDemoPresets final : gui::screens::PluginPresetSource
{
    std::vector<gui::screens::PluginPresetItem> items{
        {"Loud", gui::screens::PluginPresetItem::Kind::User, false},
        {"INIT (parameter defaults)", gui::screens::PluginPresetItem::Kind::Init, false}};
    std::uint64_t token = 7;
    std::vector<std::string> calls;
    std::string name = "Soft Pad"; // the preset the slot names
    std::string target = "DEMO";   // the slot's kind: the plug-in's name
    bool list(std::vector<gui::screens::PluginPresetItem>& out, std::uint64_t& t) override
    {
        out = items;
        t = ++token;
        calls.push_back("list");
        return true;
    }
    bool info(gui::PresetInfo& out) const override
    {
        out.target = target;
        out.name = name;
        out.origin = gui::PresetKind::Factory;
        return true;
    }
    std::string validateName(std::string_view) const override { return {}; }
    Saved save(std::uint64_t, const std::string&, bool, std::string&) override { return Saved::Done; }
    bool load(std::uint64_t t, std::size_t index, std::string&) override
    {
        calls.push_back("load " + std::to_string(index) + " " + std::to_string(t));
        return true;
    }
};
} // namespace

TEST_CASE("fx plugin panel: the header's PRESET card chip takes the track's PAD COLOR in every theme",
          "[snapshot][fx][plugin][presets][pad-colour]")
{
    using gui::theme::Skin;
    for (const auto skin : {Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic})
    {
        CAPTURE(static_cast<int>(skin));
        Panel p;
        FxDemoPresets fx1;
        auto& v = p.plugin.slots[0];
        v.name = "Stereo gain";
        v.loaded = true;
        v.presets.source = &fx1;
        p.changed();
        p.shell->state().skin = skin;
        p.shell->state().selectedTrack = 11;
        p.values.set("track.colour", p.shell->state().trackScope(11), 2); // track 11 ORANGE (PAD COLOR 3)
        REQUIRE(p.shell->open("track.fx1"));
        p.settle();
        REQUIRE(p.drew("Soft Pad")); // the PRESET card, not the track box
        const auto& pal = gui::theme::screenPalette(skin, "track.fx1");
        auto chips = [&](std::uint32_t ink)
        {
            return std::count_if(
                p.dl.commands().begin(), p.dl.commands().end(), [&](const auto& c)
                { return c.op == gui::DrawCmd::Op::Fill && c.argb == ink && c.rect.w == 40 && c.rect.h == 40; });
        };
        CHECK(chips(gui::theme::trackIndicator(pal, 3)) == 1);
        CHECK(chips(gui::theme::trackIndicator(pal, 11)) == 0); // track 11's own SKY BLUE
    }
}

TEST_CASE("fx plugin panel: PRESETS opens the plug-in's presets over the slot's source",
          "[snapshot][fx][plugin][presets]")
{
    Panel p;
    FxDemoPresets fx1, send;
    auto& v = p.plugin.slots[0];
    v.name = "Stereo gain";
    v.loaded = true;
    v.presets.source = &fx1;
    p.plugin.slots[2].presets.source = &send;
    p.changed();
    REQUIRE(p.shell->open("track.fx1"));
    p.settle();
    CHECK(p.drew("PRESETS"));
    p.tap(384, 188); // PRESETS: the browser over the slot's source
    CHECK(fx1.calls == std::vector<std::string>{"list"});
    CHECK(send.calls.empty());
    auto* browser = dynamic_cast<gui::PresetBrowser*>(p.shell->topPopup());
    REQUIRE(browser != nullptr);
    p.settle();
    CHECK(p.drew("PRESETS \xC2\xB7 DEMO"));
    CHECK(p.drew("Loud"));
    CHECK(p.drew("INIT (parameter defaults)"));
    CHECK(p.drew("SAVE AS\xE2\x80\xA6"));
    CHECK(browser->selectedItem() == 0);             // no current preset: the first
    p.send({Kind::Press, Control::SelectorPush, 1}); // loads Loud; the browser stays to audition
    REQUIRE(fx1.calls.size() == 3);
    CHECK(fx1.calls[1] == "load 0 8");
    CHECK(fx1.calls[2] == "list");
    CHECK(p.shell->popupDepth() == 1);
    p.send({Kind::Press, Control::Back, 1});
    CHECK(p.shell->popupDepth() == 0);

    // The rotary: SELECT FX → BYPASS → PRESETS.
    p.send({Kind::Turn, Control::Selector, -20});
    p.send({Kind::Turn, Control::Selector, 2});
    p.send({Kind::Press, Control::SelectorPush, 1});
    CHECK(fx1.calls.back() == "list");
    CHECK(dynamic_cast<gui::PresetBrowser*>(p.shell->topPopup()) != nullptr);

    // No plug-in host (no source): nothing to browse. Not a PLUGIN slot: no PRESETS.
    Panel q;
    q.plugin.slots[0].name = "Stereo gain";
    q.changed();
    REQUIRE(q.shell->open("track.fx1"));
    q.settle();
    q.touch(384, 188, gui::touch::kDown); // (the toast, before the up's frames time it out)
    CHECK(q.shell->popupDepth() == 0);
    CHECK(q.drew("Nothing here has presets"));
    q.touch(384, 188, gui::touch::kUp);
    Panel r;
    r.slots.slots[0].effect = "chorus";
    r.slots.slots[0].name = "CHORUS";
    ++r.slots.changes;
    REQUIRE(r.shell->open("track.fx1"));
    r.settle();
    CHECK_FALSE(r.drew("PRESETS"));
}

TEST_CASE("fx plugin panel: REMOVE PLUGIN empties the slot from the parameter page and from the FX MENU",
          "[snapshot][fx][plugin]")
{
    Panel p;
    auto& v = p.plugin.slots[0];
    v.name = "Stereo gain";
    v.loaded = true;
    p.changed();
    REQUIRE(p.shell->open("track.fx1"));
    p.settle();
    const auto scope = p.shell->state().trackScope();
    CHECK_FALSE(p.drew("REMOVE PLUGIN"));
    p.tap(1232, 276); // cross beside the plug icon
    const auto* removed = p.last("fx.pluginSelect");
    REQUIRE(removed != nullptr);
    CHECK(removed->a == 0);
    CHECK(removed->b == scope);
    CHECK(removed->c == -1);
    CHECK(p.shell->popupDepth() == 0); // no picker: the slot is emptied at once (one undo step)
    // Rotary: SELECT FX → BYPASS → PRESETS → SELECT PLUGIN → REMOVE PLUGIN (no PAGE cell without pages).
    p.send({Kind::Turn, Control::Selector, -20});
    p.send({Kind::Turn, Control::Selector, 4});
    p.send({Kind::Press, Control::SelectorPush, 1});
    CHECK(p.count("fx.pluginSelect") == 2);
    CHECK(p.last("fx.pluginSelect")->c == -1);

    v.screen = true; // a plug-in with a screen: the FX MENU holds it, last
    p.changed();
    REQUIRE(p.shell->open("track.menu"));
    REQUIRE(p.shell->open("track.fx1"));
    p.settle();
    CHECK_FALSE(p.drew("REMOVE PLUGIN"));
    p.tap(60, gui::layout::stripY + gui::layout::tabH / 2); // the strip tab FX MENU
    CHECK(p.drew("REMOVE PLUGIN"));
    p.send({Kind::Turn, Control::Selector, 20});
    p.send({Kind::Press, Control::SelectorPush, 1});
    CHECK(p.count("fx.pluginSelect") == 3);
    CHECK(p.last("fx.pluginSelect")->c == -1);
    CHECK(p.count("fx.toggleBypass") == 0);
}

TEST_CASE("fx plugin panel: FX MENU REMOVE keeps the track it was opened on",
          "[snapshot][fx][plugin]")
{
    Panel p;
    auto& v = p.plugin.slots[0];
    v.name = "Screen fx";
    v.loaded = true;
    v.screen = true;
    p.changed();
    REQUIRE(p.shell->open("track.fx1"));
    p.settle();
    const auto openedScope = p.shell->state().trackScope();
    p.tap(60, gui::layout::stripY + gui::layout::tabH / 2); // FX MENU
    REQUIRE(p.drew("REMOVE PLUGIN"));
    p.send({Kind::Press, hal::pad(7), 127});
    REQUIRE(p.shell->state().selectedTrack == 7);
    REQUIRE(p.drew("REMOVE PLUGIN")); // the same menu is still open
    p.send({Kind::Turn, Control::Selector, 20});
    p.send({Kind::Press, Control::SelectorPush, 1});
    const auto* removed = p.last("fx.pluginSelect");
    REQUIRE(removed != nullptr);
    CHECK(removed->c == -1);
    CHECK(removed->b == openedScope);
}

TEST_CASE("fx plugin panel: the first editor frame already has the REPLACE key",
          "[snapshot][fx][plugin][presets]")
{
    Panel p;
    FxDemoPresets fx1;
    auto& v = p.plugin.slots[0];
    v.name = "Screen fx";
    v.loaded = true;
    v.screen = true;
    v.presets.source = &fx1;
    p.changed();
    REQUIRE(p.shell->open("track.menu"));
    REQUIRE(p.shell->open("track.fx1"));
    p.now += 1;
    p.dl.clear();
    p.shell->frame(p.dl, p.now); // no settle(): inspect the first frame
    CHECK(p.texts("REPLACE").size() == 1);
    CHECK_FALSE(p.drew("FACTORY"));
    p.settle();
    CHECK(p.texts("REPLACE").size() == 1);
    CHECK_FALSE(p.drew("FACTORY"));
}

TEST_CASE("fx plugin panel: while the plug-in's screen is open, the PRESET card carries a REPLACE key in its origin "
          "badge's place; a long plug-in name scrolls (SCROLL NAMES)",
          "[snapshot][fx][plugin][presets]")
{
    Panel p;
    FxDemoPresets fx1;
    static constexpr gui::popups::FxChoice kInserts[] = {
        {"NONE", "none"}, {"CHORUS", "chorus"}, {"PLUGIN", "ext", true}};
    gui::popups::FxSelectView grid{kInserts, {}, {}, {0, 0, 0, 0}};
    p.views["fx.select"] = &grid;
    auto& v = p.plugin.slots[0];
    v.name = "Screen fx";
    v.loaded = true;
    v.presets.source = &fx1;
    p.changed();
    REQUIRE(p.shell->open("track.menu"));
    REQUIRE(p.shell->open("track.fx1"));
    p.settle();
    // The parameter page: the card has its origin badge and no key (SELECT FX is the panel header's).
    CHECK(p.drew("Soft Pad"));
    CHECK(p.drew("FACTORY"));
    REQUIRE_FALSE(p.texts("SELECT FX").empty());
    for (const auto* t : p.texts("SELECT FX"))
        CHECK(t->rect.y > gui::layout::bodyY);
    CHECK(p.texts("REPLACE").empty());

    v.screen = true; // the plug-in's screen fills the page
    p.changed();
    REQUIRE(p.shell->open("track.menu"));
    REQUIRE(p.shell->open("track.fx1"));
    p.settle();
    REQUIRE(v.editor);
    CHECK(p.drew("Soft Pad")); // the card stays
    const auto key = gui::ContextBar::presetKeyRect(), prev = gui::ContextBar::presetPrevRect();
    const auto label = p.texts("REPLACE");
    REQUIRE(label.size() == 1);
    CHECK(label[0]->rect.x == key.x + key.w / 2);
    CHECK(label[0]->rect.y == key.y + key.h / 2 + gui::capMidAboveCentre(label[0]->style));
    // In the FACTORY badge's place, which it takes: as tall as ‹ ›, as far from ‹ as ‹ is from ›.
    CHECK_FALSE(p.drew("FACTORY"));
    CHECK(key.y == prev.y);
    CHECK(key.h == prev.h);
    CHECK(key.x + key.w == prev.x - 8);
    CHECK(gui::ContextBar::presetNextRect().x - (prev.x + prev.w) == 8);
    CHECK(key.w == 88); // sp16plugins 9.8 names it: "REPLACE"
    CHECK(key.y + key.h <= gui::layout::slotE.y + gui::layout::slotE.h);
    const auto hit = gui::ContextBar::presetKeyHit();
    CHECK(hit.h >= 44);
    CHECK(hit.x + hit.w <= prev.x);
    constexpr float midY = gui::layout::slotE.y + gui::layout::slotE.h / 2;
    // A long name is shortened before the key.
    fx1.name = "Bell Ringer Through The Long Night Hall";
    p.settle();
    const gui::DrawCmd* name = nullptr;
    for (const auto& c : p.dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && c.rect.x == gui::layout::slotE.x + 72 && c.rect.y == midY + 14)
            name = &c;
    REQUIRE(name != nullptr);
    const auto shown = p.dl.textOf(*name);
    CHECK(shown != fx1.name);
    CHECK(shown.find("\xE2\x80\xA6") != std::string_view::npos);
    CHECK(name->rect.x + snapshot::measure(name->style, shown) <= key.x - 8);
    fx1.name = "Soft Pad";
    // A long plug-in name (the caption) scrolls in its room before the key (SCROLL NAMES, ON by default) ...
    constexpr std::string_view longName = "HDSLAVE CORTEX FILTER DELUXE";
    fx1.target = std::string(longName);
    p.settle();
    auto caption = p.texts(longName);
    REQUIRE(caption.size() == 1);
    CHECK(caption[0]->rect.x == gui::layout::slotE.x + 72);
    CHECK(caption[0]->rect.y == midY - 15);
    CHECK(caption[0]->textClip.active());
    CHECK(caption[0]->textClip.left == caption[0]->rect.x);
    CHECK(caption[0]->textClip.right == key.x - 8);
    CHECK(caption[0]->marquee);
    CHECK(p.dl.scrollingText());
    // ... and is shortened in the middle, still, when SCROLL NAMES is OFF.
    p.values.set("ui.scrollNames", 0, 0);
    p.settle();
    CHECK(p.texts(longName).empty());
    CHECK_FALSE(p.dl.scrollingText());
    const gui::DrawCmd* cut = nullptr;
    for (const auto& c : p.dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && c.rect.x == gui::layout::slotE.x + 72 && c.rect.y == midY - 15)
            cut = &c;
    REQUIRE(cut != nullptr);
    const auto cutText = p.dl.textOf(*cut);
    CHECK(cutText.starts_with("HD"));
    CHECK(cutText.find("\xE2\x80\xA6") != std::string_view::npos);
    CHECK(cut->rect.x + snapshot::measure(cut->style, cutText) <= key.x - 8);
    p.values.set("ui.scrollNames", 0, 1);
    fx1.target = "DEMO";
    p.settle();

    // FX opens the slot's SELECT FX groups (CHORUS is under NEW in this list): no preset is listed or loaded, no
    // browser.
    p.tapIn(key);
    CHECK(p.drew("NEW"));
    CHECK(p.shell->popupDepth() == 1);
    CHECK(dynamic_cast<gui::PresetBrowser*>(p.shell->topPopup()) == nullptr);
    CHECK(fx1.calls.empty());
    p.send({Kind::Press, Control::Back, 1});
    CHECK(p.shell->popupDepth() == 0);
    CHECK(p.shell->current().id == "track.fx1");

    // The rest of the card works as before: \xE2\x80\xBA loads the next preset, a tap on its name opens the browser.
    p.tapIn(gui::ContextBar::presetNextRect());
    REQUIRE_FALSE(fx1.calls.empty());
    CHECK(fx1.calls.back().rfind("load ", 0) == 0);
    p.tap(gui::layout::slotE.x + 120, gui::layout::slotE.y + 20);
    CHECK(dynamic_cast<gui::PresetBrowser*>(p.shell->topPopup()) != nullptr);
}

TEST_CASE("rack: an empty device offers ADD EFFECT beside ADD PLUG-IN; a tap or the selector opens each picker",
          "[snapshot][device-rack][plugin]")
{
    Panel p;
    p.slots.slots[0] = {}; // FX1 empty: the track chain is one place to add a device
    ++p.slots.changes;
    gui::popups::FxSelectView grid{};
    p.views["fx.select"] = &grid;
    gui::popups::FxPluginSelectView list{};
    p.views["fx.pluginSelect"] = &list;
    p.shell->state().rackSlot = base::FxSlot::Fx1;
    REQUIRE(p.shell->open("track.rack"));
    p.settle();
    const gui::RectF effect{384, 374, 256, 152}, plug{656, 374, 256, 152};
    const auto in = [&](std::string_view label, gui::RectF r) {
        return std::ranges::any_of(p.texts(label), [&](const auto* c) {
            return c->rect.x >= r.x && c->rect.x < r.right() && c->rect.y >= r.y && c->rect.y < r.bottom();
        });
    };
    CHECK(in("ADD EFFECT", effect));
    CHECK(in("ADD PLUG-IN", plug));
    p.tap(plug.x + 8, plug.y + 8);
    CHECK(p.shell->popupDepth() == 1);
    CHECK(p.drew("SELECT EFFECT PLUGIN"));
    p.shell->back();
    p.settle();
    p.tap(effect.right() - 8, effect.y + 8);
    CHECK(p.shell->popupDepth() == 1);
    CHECK_FALSE(p.drew("SELECT EFFECT PLUGIN"));
    p.shell->back();
    p.settle();
    p.tap(648, 420); // the 16 lpx between the tiles: nothing opens
    CHECK(p.shell->popupDepth() == 0);
    // The selector: the place, then ADD EFFECT, then ADD PLUG-IN.
    p.send({Kind::Turn, Control::Selector, 2});
    p.send({Kind::Press, Control::SelectorPush});
    CHECK(p.shell->popupDepth() == 1);
    CHECK(p.drew("SELECT EFFECT PLUGIN"));
    p.shell->back();
    p.settle();
    p.send({Kind::Turn, Control::Selector, -1});
    p.send({Kind::Press, Control::SelectorPush});
    CHECK(p.shell->popupDepth() == 1);
    CHECK_FALSE(p.drew("SELECT EFFECT PLUGIN"));
}
