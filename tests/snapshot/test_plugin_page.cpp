// The PLUGIN page (gui/screens/plugin/PluginPageScreen.cpp) and a PLUGIN track's TRACK MENU in the real shell, over a
// demo plugin.page view: the host's parameter page (name, vendor, ‹ PG n/m ›, PRESETS, SELECT PLUGIN, BYPASS, six
// cards), the plug-in's canvas as a DrawList image (also while the page fades in) with touches, the rotary and its
// push sent to the plug-in, SHIFT + push's PLUGIN menu, the empty state; the six encoders as the plug-in's parameters
// (SHIFT: slots 7–8) sending plugin.turn; the PLUGIN card opening the page; BYPASS through the page, the
// menu and the TRACK MENU's BYPASS mode (the parameter plugin.bypass); PRESETS (gui/screens/plugin/PluginPresets.cpp)
// from the page, the menu and the TRACK MENU over a demo plugin.presets source: the list, a load, SAVE PLUGIN PRESET
// and REPLACE PRESET. A frozen track's TRACK MENU: what its print holds drawn disabled, passed by the focus, refused.
#include "gui/screens/plugin/PluginFreezeView.h"
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/popups/PluginSelectView.h"
#include "gui/screens/midifx/MidiFxView.h"
#include "gui/screens/plugin/PluginPresets.h"
#include "gui/screens/plugin/PluginView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ContextBar.h"
#include "gui/widgets/Dialog.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/Message.h"
#include "gui/widgets/ModuleCard.h"
#include "gui/widgets/PresetBrowser.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

namespace
{
using gui::screens::PluginPageView;
using gui::screens::PluginPresetItem;
using Kind = hal::ControlEvent::Kind;

// A slot's presets as the app would list them: one user preset, two bundled ones (the second is current).
struct DemoPresets final : gui::screens::PluginPresetSource
{
    std::vector<PluginPresetItem> items{{"My Bass", PluginPresetItem::Kind::User, false},
                                        {"Init", PluginPresetItem::Kind::Factory, false},
                                        {"Soft Pad", PluginPresetItem::Kind::Factory, true}};
    bool running = true;
    std::uint64_t token = 40;
    std::set<std::string> names{"My Bass"};
    std::vector<std::string> calls;

    bool list(std::vector<PluginPresetItem>& out, std::uint64_t& t) override
    {
        if (! running)
            return false;
        out = items;
        t = ++token;
        return true;
    }
    bool info(gui::PresetInfo& out) const override
    {
        out.target = "DEMO";
        out.name = "Soft Pad";
        out.origin = gui::PresetKind::Factory;
        return true;
    }
    std::string validateName(std::string_view n) const override
    {
        return n.empty() || n.find('/') != std::string_view::npos ? "Not a preset name" : "";
    }
    Saved save(std::uint64_t t, const std::string& name, bool replace, std::string&) override
    {
        calls.push_back("save " + name + (replace ? " replace " : " ") + std::to_string(t));
        if (! replace && names.count(name) != 0)
            return Saved::Exists;
        names.insert(name);
        return Saved::Done;
    }
    bool remove(std::uint64_t t, std::size_t index, std::string&) override
    {
        calls.push_back("remove " + std::to_string(index) + " " + std::to_string(t));
        return true;
    }
    Saved rename(std::uint64_t t, std::size_t index, const std::string& to, std::string&) override
    {
        calls.push_back("rename " + std::to_string(index) + " " + to + " " + std::to_string(t));
        items[index].name = to;
        return Saved::Done;
    }
    bool load(std::uint64_t t, std::size_t index, std::string& message) override
    {
        calls.push_back("load " + std::to_string(index) + " " + std::to_string(t));
        if (items[index].name == "Init")
        {
            message = "The plug-in could not load the preset";
            return false;
        }
        return true;
    }
};

struct PageFixture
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

    PluginPageView page;
    std::vector<gui::popups::PluginChoice> choices{{"org.acme.bass", "Bass Station", "Acme"}};
    gui::popups::PluginSelectView select;
    DemoPresets presets;
    gui::screens::PluginPresetsView presetsView{&presets};
    std::vector<std::uint32_t> pixels = std::vector<std::uint32_t>(780u * 285u, 0xFF2040C0u);

    PageFixture()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        values.set("ui.theme", 0, 0); // DARK: the frame's only image is the plug-in's (DRIFTOS draws its own)
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c)
        {
            sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                           std::to_string(c.c));
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void*
        {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
        // Track 1 is a PLUGIN track holding "Bass Station": two pages, slots 1–6 and SHIFT slots 7–8.
        values.set("track.type", shell->state().trackScope(), 4);
        page.status = PluginPageView::Status::Live;
        page.name = "Bass Station";
        page.vendor = "Acme";
        page.page = 0;
        page.pages = 2;
        page.pageName = "Main";
        page.shiftSlots = true;
        const char* names[] = {"Cutoff", "Reso", "Drive", "", "Env", "Volume", "Width", "Octave"};
        const char* texts[] = {"1.2 kHz", "40 %", "OFF", "", "0.5", "-6 dB", "50 %", "+1"};
        for (int k = 0; k < PluginPageView::kSlots; ++k)
            page.slots[static_cast<std::size_t>(k)] = {names[k], texts[k], 0.25f * static_cast<float>(k % 4), k == 2,
                                                       k == 7};
        page.changes = 1;
        select.plugins = choices;
        select.current = 0;
        select.currentName = "Bass Station";
        views["plugin.page"] = &page;
        views["plugin.select"] = &select;
        views["plugin.presets"] = &presetsView;
        settle();
    }
    ~PageFixture() { shell.reset(); }
    PageFixture(const PageFixture&) = delete;
    PageFixture& operator=(const PageFixture&) = delete;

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
    // A touch at canvas lpx (the panel reports 800 × 480 points).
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
    void tap(float x, float y)
    {
        touch(x, y, gui::touch::kDown);
        touch(x, y, gui::touch::kUp);
    }
    bool drew(std::string_view text) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
                return true;
        return false;
    }
    const gui::DrawCmd* image() const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Image)
                return &c;
        return nullptr;
    }
    bool sentLast(std::string_view s) const { return ! sent.empty() && sent.back() == s; }
    float value(std::string_view key) const { return values.get(key, shell->state().trackScope()); }
    const gui::ParamColumnModel& column(int n) const
    {
        return shell->strip().model().columns[static_cast<std::size_t>(n)];
    }
    gui::ListPopup* list() { return dynamic_cast<gui::ListPopup*>(shell->topPopup()); }
    gui::PresetBrowser* browser() { return dynamic_cast<gui::PresetBrowser*>(shell->topPopup()); }
    void withCanvas()
    {
        page.hasScreen = page.screenOpen = true;
        page.screen = {pixels.data(), 780, 285, 780, 7, {}};
        ++page.changes;
    }
};
} // namespace

TEST_CASE("plugin page: NOTE and CHORD MODE show the assigned instrument", "[snapshot][plugin]")
{
    PageFixture fx;
    auto& track = fx.shell->state().tracks[0];
    track.typeBadge = "PLUG";
    track.name = {};
    track.pluginName = "Zilla";

    REQUIRE(fx.shell->open("track.note"));
    fx.settle();
    CHECK(fx.drew("Zilla"));
    CHECK_FALSE(fx.drew("No sample"));

    track.name = "Lead";
    REQUIRE(fx.shell->open("track.chords"));
    fx.settle();
    CHECK(fx.drew("Zilla"));
    CHECK_FALSE(fx.drew("Lead"));

    track.name = {};
    track.pluginName = {};
    fx.settle();
    CHECK(fx.drew("No plug-in"));
}

TEST_CASE("plugin page: the host's parameter page; the encoders turn the plug-in's page", "[snapshot][plugin]")
{
    PageFixture fx;
    REQUIRE(fx.shell->open("track.plugin"));
    fx.settle();
    CHECK(fx.shell->current().id == "track.plugin");
    CHECK(std::find(fx.sent.begin(), fx.sent.end(), "plugin.screen 1 0 0") != fx.sent.end());
    for (const char* t : {"Bass Station", "Acme", "PG 1/2", "Main", "PRESETS", "SELECT PLUGIN", "BYPASS", "Cutoff",
                          "1.2 kHz", "Volume", "-6 dB", "--"})
    {
        INFO(t);
        CHECK(fx.drew(t));
    }
    CHECK(fx.image() == nullptr);

    // The host's six cards, including the empty slot, line up with the strip below.
    int cards = 0;
    for (const auto& cmd : fx.dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Fill && cmd.rect.y == 252 && cmd.rect.h == 336)
        {
            REQUIRE(cards < base::kKnobs);
            CHECK(cmd.rect.w == 192);
            CHECK(cmd.rect.x + cmd.rect.w / 2 == gui::layout::columnCentre(cards));
            ++cards;
        }
    CHECK(cards == base::kKnobs);

    // The strip: the plug-in's names and texts, an empty slot as an empty column, the page's name as its tab.
    REQUIRE(fx.column(0).spec != nullptr);
    CHECK(fx.column(0).spec->label == "Cutoff");
    CHECK(fx.column(0).valueText == "1.2 kHz");
    CHECK(fx.column(2).stepped);
    CHECK(fx.column(3).spec == nullptr);
    CHECK(fx.shell->strip().model().tab == "Main");
    fx.send(hal::Control::Knob1, Kind::Turn, 2);
    CHECK(fx.sentLast("plugin.turn 0 2 0"));
    fx.send(hal::Control::Knob5, Kind::Turn, -1);
    CHECK(fx.sentLast("plugin.turn 4 -1 0"));
    // SHIFT: encoders 1–2 show and turn slots 7–8; the others turn finely.
    fx.send(hal::Control::Shift, Kind::Press);
    CHECK(fx.column(0).spec->label == "Width");
    CHECK(fx.column(1).valueText == "+1");
    CHECK_FALSE(fx.column(0).fine);
    CHECK(fx.column(2).fine);
    CHECK(fx.drew("Width")); // the cards follow
    fx.send(hal::Control::Knob1, Kind::Turn, 1);
    CHECK(fx.sentLast("plugin.turn 0 1 1"));
    fx.send(hal::Control::Shift, Kind::Release);
    CHECK(fx.column(0).spec->label == "Cutoff");

    // The rotary and ‹ › step the page; a new page renames the strip.
    fx.send(hal::Control::Selector, Kind::Turn, 1);
    CHECK(fx.sentLast("plugin.page 1 0 0"));
    fx.tap(702, 196); // ›
    CHECK(fx.sentLast("plugin.page 1 0 0"));
    fx.tap(526, 196); // ‹ (greyed on the first page, still sent: the app clamps)
    CHECK(fx.sentLast("plugin.page -1 0 0"));
    fx.page.page = 1;
    fx.page.pageName = "Mod";
    ++fx.page.changes;
    fx.settle();
    CHECK(fx.drew("PG 2/2"));
    CHECK(fx.shell->strip().model().tab == "Mod");
    // The page bound while the body is built: the strip names it in that same frame, whatever the length of the name it
    // replaces (the model used to view the new text by the old name's length until another frame was drawn).
    fx.page.pageName = "Modulation";
    ++fx.page.changes;
    fx.now += 1000;
    fx.dl.clear();
    fx.shell->frame(fx.dl, fx.now);
    CHECK(fx.shell->strip().model().tab == "Modulation");
    CHECK(fx.drew("Modulation"));
    fx.page.pageName = "Mod";
    ++fx.page.changes;
    fx.now += 1000;
    fx.dl.clear();
    fx.shell->frame(fx.dl, fx.now);
    CHECK(fx.shell->strip().model().tab == "Mod");

    // BYPASS is the track's plugin.bypass; SELECT PLUGIN opens the list.
    fx.tap(1176, 196);
    CHECK(fx.value("plugin.bypass") == 1.0f);
    CHECK(fx.column(0).inactive);
    fx.tap(1176, 196);
    CHECK(fx.value("plugin.bypass") == 0.0f);
    fx.tap(1004, 196);
    REQUIRE(fx.list() != nullptr);
    fx.send(hal::Control::Back, Kind::Press);
    CHECK(fx.shell->popupDepth() == 0);

    // A touch on a card turns its parameter by dragging (8 lpx a detent).
    fx.touch(128, 400, gui::touch::kDown);
    fx.touch(128, 336, gui::touch::kDrag); // 40 panel points up: 5 detents
    CHECK(fx.sentLast("plugin.turn 0 5 0"));
    fx.touch(128, 336, gui::touch::kUp);

    // Leaving closes the canvas.
    fx.send(hal::Control::Back, Kind::Press);
    CHECK(fx.shell->current().id != "track.plugin");
    CHECK(fx.sentLast("plugin.screen 0 0 0"));
}

TEST_CASE("plugin page: the plug-in's canvas fills the body; input goes to the plug-in; SHIFT + push: the PLUGIN menu",
          "[snapshot][plugin][screen]")
{
    PageFixture fx;
    fx.withCanvas();
    REQUIRE(fx.shell->open("track.plugin"));
    // While the page fades in, the image is already in its place.
    fx.dl.clear();
    fx.shell->frame(fx.dl, fx.now + 16);
    REQUIRE(fx.image() != nullptr);
    CHECK(fx.image()->image == &fx.page.screen);
    CHECK(fx.image()->rect.x == 16);
    fx.settle();
    const auto* img = fx.image();
    REQUIRE(img != nullptr);
    CHECK(img->rect.x == 16);
    CHECK(img->rect.y == 152);
    CHECK(img->rect.w == Catch::Approx(1248));
    CHECK(img->rect.h == Catch::Approx(456));
    CHECK_FALSE(fx.drew("SELECT PLUGIN"));
    // On the unit's panel the canvas lands 1:1: its first pixel at {10, 95}.
    const auto shot = snapshot::render(fx.dl, 800, 480);
    CHECK(shot.px[95u * 800u + 10u] == 0x2040C0u);
    CHECK(shot.px[95u * 800u + 789u] == 0x2040C0u);

    // A touch that starts on the canvas is the plug-in's, in canvas pixels, until it ends.
    fx.touch(16 + 100 * 1.6f, 152 + 50 * 1.6f, gui::touch::kDown);
    CHECK(fx.sentLast("plugin.touch 0 100 50"));
    fx.touch(16 + 120 * 1.6f, 152 + 60 * 1.6f, gui::touch::kDrag);
    CHECK(fx.sentLast("plugin.touch 1 120 60"));
    fx.touch(16 + 120 * 1.6f, 700, gui::touch::kUp); // released over the strip: clamped to the canvas
    CHECK(fx.sentLast("plugin.touch 2 120 284"));
    fx.send(hal::Control::Selector, Kind::Turn, 2);
    CHECK(fx.sentLast("plugin.selector 2 0 0"));
    fx.send(hal::Control::SelectorPush, Kind::Press);
    CHECK(fx.sentLast("plugin.push 0 0 0"));
    // The encoders stay the plug-in's parameters.
    fx.send(hal::Control::Knob2, Kind::Turn, 1);
    CHECK(fx.sentLast("plugin.turn 1 1 0"));

    // A new picture redraws the page.
    fx.settle();
    CHECK_FALSE(fx.shell->dirty(fx.now + 1));
    ++fx.page.screen.serial;
    CHECK(fx.shell->dirty(fx.now + 1));

    // SHIFT + push: SELECT PLUGIN, PRESETS and BYPASS.
    fx.send(hal::Control::Shift, Kind::Press);
    fx.send(hal::Control::SelectorPush, Kind::Press);
    fx.send(hal::Control::Shift, Kind::Release);
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.drew("SELECT PLUGIN"));
    CHECK(fx.drew("PRESETS"));
    CHECK(fx.drew("BYPASS: OFF"));
    fx.send(hal::Control::Selector, Kind::Turn, 1);
    fx.send(hal::Control::SelectorPush, Kind::Press); // PRESETS: the plug-in's presets
    REQUIRE(fx.browser() != nullptr);
    fx.settle();
    CHECK(fx.drew("SAVE AS\xE2\x80\xA6"));
    CHECK(fx.drew("Soft Pad"));
    fx.send(hal::Control::Back, Kind::Press);
    REQUIRE(fx.shell->popupDepth() == 0);
    fx.send(hal::Control::Shift, Kind::Press);
    fx.send(hal::Control::SelectorPush, Kind::Press);
    fx.send(hal::Control::Shift, Kind::Release);
    fx.send(hal::Control::Selector, Kind::Turn, 2);
    fx.send(hal::Control::SelectorPush, Kind::Press);
    CHECK(fx.value("plugin.bypass") == 1.0f);
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(fx.drew("BYPASSED"));
    fx.send(hal::Control::Shift, Kind::Press);
    fx.send(hal::Control::SelectorPush, Kind::Press);
    fx.send(hal::Control::Shift, Kind::Release);
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.drew("BYPASS: ON"));
    fx.send(hal::Control::SelectorPush, Kind::Press); // SELECT PLUGIN: the list of plug-ins
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.drew("Bass Station \xC2\xB7 Acme"));
}

TEST_CASE("plugin page: an instrument that hears the live input says LINE IN, on its own screen too",
          "[snapshot][plugin][clap-rules]")
{
    PageFixture fx;
    REQUIRE(fx.shell->open("track.plugin"));
    fx.settle();
    CHECK_FALSE(fx.drew("LINE IN"));
    fx.page.lineIn = true;
    ++fx.page.changes;
    fx.settle();
    CHECK(fx.drew("LINE IN"));
    CHECK(fx.drew("Acme")); // beside the vendor
    fx.send(hal::Control::Shift, Kind::Press);
    fx.send(hal::Control::SelectorPush, Kind::Press);
    fx.send(hal::Control::Shift, Kind::Release);
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.drew("PLUGIN \xC2\xB7 LINE IN")); // the PLUGIN menu, which also opens over a canvas
}

TEST_CASE("plugin page: no plug-in on the track: NO PLUGIN and SELECT PLUGIN; one that does not run says why",
          "[snapshot][plugin]")
{
    PageFixture fx;
    fx.page.status = PluginPageView::Status::None;
    REQUIRE(fx.shell->open("track.plugin"));
    fx.settle();
    CHECK(fx.drew("NO PLUGIN"));
    CHECK(fx.drew("SELECT PLUGIN"));
    CHECK(fx.column(0).spec == nullptr); // no parameters on the encoders
    fx.send(hal::Control::Knob1, Kind::Turn, 1);
    CHECK(std::none_of(fx.sent.begin(), fx.sent.end(), [](const auto& s) { return s.rfind("plugin.turn", 0) == 0; }));
    fx.send(hal::Control::SelectorPush, Kind::Press);
    REQUIRE(fx.list() != nullptr);
    fx.send(hal::Control::Back, Kind::Press);

    fx.page.status = PluginPageView::Status::Missing;
    fx.page.error = "NOT INSTALLED";
    ++fx.page.changes;
    fx.settle();
    CHECK(fx.drew("Bass Station"));
    CHECK(fx.drew("NOT INSTALLED"));
    fx.tap(640, 436);
    CHECK(fx.list() != nullptr);
}

TEST_CASE("plugin page: keeps its instrument: another kind of track's selection is refused; a PLUGIN track's moves it",
          "[snapshot][plugin]")
{
    PageFixture fx;
    fx.values.set("track.type", fx.shell->state().trackScope(5), 4); // track 5: another PLUGIN track
    REQUIRE(fx.shell->open("track.plugin"));
    fx.settle();
    REQUIRE(fx.shell->state().selectedTrack == 1);

    // A SAMPLE track's pad: the page, its instrument and the encoders stay (it used to show NO PLUGIN).
    fx.send(hal::Control::Pad3, Kind::Press);
    fx.send(hal::Control::Pad3, Kind::Release);
    CHECK(fx.shell->state().selectedTrack == 1);
    CHECK(fx.shell->current().id == "track.plugin");
    fx.shell->selectTrack(3); // the surface's pads (PadModes) ask the same way
    CHECK(fx.shell->state().selectedTrack == 1);
    REQUIRE(fx.column(0).spec != nullptr);
    CHECK(fx.column(0).spec->label == "Cutoff");

    // Another PLUGIN track's pad moves the page to that instrument.
    fx.send(hal::Control::Pad5, Kind::Press);
    CHECK(fx.shell->state().selectedTrack == 5);
    CHECK(fx.shell->current().id == "track.plugin");

    // Left: pads select as before.
    fx.send(hal::Control::Back, Kind::Press);
    REQUIRE(fx.shell->current().id != "track.plugin");
    fx.shell->selectTrack(3);
    CHECK(fx.shell->state().selectedTrack == 3);
}

TEST_CASE("plugin page: opened on a track without a plug-in, the pads select as before", "[snapshot][plugin]")
{
    PageFixture fx;
    fx.values.set("track.type", fx.shell->state().trackScope(), 0);
    fx.page.status = PluginPageView::Status::None;
    REQUIRE(fx.shell->open("track.plugin"));
    fx.settle();
    fx.shell->selectTrack(3);
    CHECK(fx.shell->state().selectedTrack == 3);
}

TEST_CASE("track menu: SET SCALE opens the pad map and the PLUGIN card opens the instrument",
          "[snapshot][plugin][trackmenu]")
{
    PageFixture fx;
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    CHECK_FALSE(fx.drew("OPEN UI"));
    CHECK(fx.drew("SET SCALE"));
    CHECK(fx.drew("SELECT PLUGIN"));
    // The seven-place row starts with NOTE and then PLUGIN. A title that shows whole inside
    // its card is one still, centred title. A longer one keeps its caption in place and the plug-in's name scrolls
    // inside the card after it (SCROLL NAMES, ON by default), as an effect's does on its FX card (test_track_menu).
    const auto pluginCard = gui::ModuleCard::rect(1, true);
    const auto stillTitle = [&](std::string_view title) {
        return std::any_of(fx.dl.commands().begin(), fx.dl.commands().end(), [&](const auto& c) {
            return c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == title && ! c.textClip.active() &&
                   c.rect.x == pluginCard.x + pluginCard.w / 2;
        });
    };
    const auto inCard = [&](std::string_view text) -> const gui::DrawCmd* { // a text drawn inside the PLUGIN card
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == text && c.rect.x >= pluginCard.x &&
                c.rect.x < pluginCard.right() && c.rect.y >= pluginCard.y && c.rect.y < pluginCard.bottom())
                return &c;
        return nullptr;
    };
    CHECK_FALSE(stillTitle("PLUGIN : Bass Station")); // does not fit whole
    const auto* caption = inCard("PLUGIN : ");
    const auto* name = inCard("Bass Station");
    REQUIRE(caption != nullptr);
    REQUIRE(name != nullptr); // the whole name, not a shortened one
    CHECK_FALSE(caption->marquee);
    CHECK(name->marquee);
    CHECK(name->textClip.active());
    CHECK(name->textClip.left == name->rect.x);
    CHECK(name->textClip.left > caption->rect.x);
    CHECK(name->textClip.right <= pluginCard.right());
    int nearest = 1 << 20, furthest = 0; // it scrolls: from its start to its end and back, over the next seconds
    for (int i = 0; i < 400; ++i)
    {
        fx.now += 50;
        fx.dl.clear();
        fx.shell->frame(fx.dl, fx.now);
        const auto* moving = inCard("Bass Station");
        REQUIRE(moving != nullptr);
        CHECK(inCard("PLUGIN : ")->rect.x == caption->rect.x); // the caption stays put
        nearest = std::min(nearest, moving->scrollPixels);
        furthest = std::max(furthest, moving->scrollPixels);
    }
    CHECK(nearest == 0);
    CHECK(furthest > 0);
    fx.values.set("ui.scrollNames", 0, 0); // SCROLL NAMES OFF: shortened in its room instead
    fx.settle();
    CHECK(inCard("Bass Station") == nullptr);
    CHECK(inCard("PLUGIN : ") != nullptr);
    fx.values.set("ui.scrollNames", 0, 1);
    fx.select.currentName = "Slink"; // the card names the track's plug-in
    ++fx.page.changes;
    fx.settle();
    CHECK(stillTitle("PLUGIN : Slink"));
    CHECK_FALSE(fx.drew("PLUGIN : "));
    CHECK(fx.drew("NOTE"));
    CHECK(fx.drew("PRESETS"));
    // Still (the focus on SELECT PLUGIN, whose strip has no encoders): nothing to draw until the plug-in's values move.
    CHECK_FALSE(fx.shell->dirty(fx.now + 1));
    ++fx.page.changes;
    CHECK(fx.shell->dirty(fx.now + 1));
    fx.settle();
    CHECK_FALSE(fx.shell->dirty(fx.now + 1));

    const auto noteCard = gui::ModuleCard::rect(0, true);
    fx.tap(noteCard.x + noteCard.w / 2, noteCard.y + noteCard.h / 2);
    REQUIRE(fx.shell->current().id == "track.menu");
    CHECK(fx.shell->strip().model().tab == "NOTE");
    fx.send(hal::Control::Selector, Kind::Turn, 1);
    CHECK(fx.shell->strip().model().tab == "Main");
    fx.send(hal::Control::Selector, Kind::Turn, -1);
    CHECK(fx.shell->strip().model().tab == "NOTE");

    // PRESETS (the second header action) lists the plug-in's presets.
    fx.tap(752 + 80, 168 + 36);
    REQUIRE(fx.browser() != nullptr);
    fx.settle();
    CHECK(fx.drew("SAVE AS\xE2\x80\xA6"));
    CHECK(fx.drew("My Bass"));
    fx.send(hal::Control::Back, Kind::Press);
    REQUIRE(fx.shell->popupDepth() == 0);
    REQUIRE(fx.shell->current().id == "track.menu");

    // The PLUGIN card: the first tap binds the plug-in's encoders, the second opens its page.
    const auto card = gui::ModuleCard::rect(1, true);
    fx.tap(card.x + card.w / 2, card.y + card.h / 2);
    CHECK(fx.shell->current().id == "track.menu");
    REQUIRE(fx.column(0).spec != nullptr);
    CHECK(fx.column(0).spec->label == "Cutoff");
    CHECK(fx.shell->strip().model().tab == "Main");
    fx.send(hal::Control::Knob6, Kind::Turn, 3);
    CHECK(fx.sentLast("plugin.turn 5 3 0"));
    fx.tap(card.x + card.w / 2, card.y + card.h / 2);
    CHECK(fx.shell->current().id == "track.plugin");
    fx.send(hal::Control::Back, Kind::Press);
    REQUIRE(fx.shell->current().id == "track.menu");

    // The fourth header action edits this instrument's pad map.
    fx.tap(1088 + 80, 168 + 36);
    CHECK(fx.shell->current().id == "track.setScaleMidi");
    fx.send(hal::Control::Back, Kind::Press);
    REQUIRE(fx.shell->current().id == "track.menu");

    // BYPASS mode: a tap on the PLUGIN card bypasses the plug-in.
    fx.shell->state().bypassMode = true;
    fx.settle();
    fx.tap(card.x + card.w / 2, card.y + card.h / 2);
    CHECK(fx.value("plugin.bypass") == 1.0f);
    CHECK(fx.shell->current().id == "track.menu");
    fx.shell->state().bypassMode = false;
    fx.settle();
    fx.tap(card.x + card.w / 2, card.y + card.h / 2);
    CHECK(fx.shell->current().id == "track.menu"); // a bypassed module's page does not open (the manual, p.36)

    // An empty PLUGIN card opens the list.
    fx.value("plugin.bypass");
    fx.values.set("plugin.bypass", fx.shell->state().trackScope(), 0);
    fx.select.current = -1;
    fx.select.currentName = {};
    fx.settle();
    fx.tap(card.x + card.w / 2, card.y + card.h / 2);
    if (fx.list() == nullptr)
        fx.tap(card.x + card.w / 2, card.y + card.h / 2);
    CHECK(fx.shell->current().id == "track.menu");
    CHECK(fx.list() != nullptr);
}

// A plug-in name too long for its card scrolls (SCROLL NAMES). The focused card's ring is drawn after the name and
// around it: the GPU backend must still redraw only the name while it scrolls (snapshot::namesOnTop).
TEST_CASE("track menu: a focused card's scrolling plug-in name is drawn over the stored screen",
          "[snapshot][plugin][trackmenu]")
{
    const auto skin = GENERATE(gui::theme::Skin::DriftOS, gui::theme::Skin::Dark, gui::theme::Skin::Classic);
    CAPTURE(static_cast<int>(skin));
    PageFixture fx;
    fx.shell->state().skin = skin;
    constexpr std::string_view name = "Bass Station Deluxe Stereo Edition Mk II";
    fx.select.currentName = name;
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    const auto card = gui::ModuleCard::rect(1, true); // after NOTE
    fx.tap(card.x + card.w / 2, card.y + card.h / 2); // the first tap puts the focus on the card
    REQUIRE(fx.shell->current().id == "track.menu");
    fx.shell->state().skin = skin;
    fx.settle();
    const auto title = std::find_if(fx.dl.commands().begin(), fx.dl.commands().end(), [&](const auto& c) {
        return c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == name;
    });
    REQUIRE(title != fx.dl.commands().end());
    CHECK(title->marquee);
    const auto names = snapshot::namesOnTop(fx.dl);
    REQUIRE(names.names >= 1);
    CHECK(names.outlined == (skin != gui::theme::Skin::Classic)); // the focus ring (Classic draws a cursor)
    CHECK(names.onTop == names.names);
}

TEST_CASE("track menu: a PLUGIN track's NOTE card has the track VELOCITY switch beside NOTE and LENGTH",
          "[snapshot][plugin][trackmenu][keyboard]")
{
    PageFixture fx;
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    const auto card = gui::ModuleCard::rect(0, true); // before the PLUGIN card
    fx.tap(card.x + card.w / 2, card.y + card.h / 2);
    if (fx.shell->current().id == "track.menu") // the first tap takes the focus
        fx.tap(card.x + card.w / 2, card.y + card.h / 2);
    REQUIRE(fx.shell->current().id == "track.note");
    fx.settle();
    const auto is = [&](int n, std::string_view key) { return fx.column(n).spec == fx.values.spec(key); };
    REQUIRE(fx.values.spec("midi.note") != nullptr);
    CHECK(is(0, "midi.note"));
    REQUIRE(is(1, "env.velocitySensitive"));
    CHECK(is(2, "midi.length"));
    CHECK(is(3, "midi.note2"));
    CHECK(is(4, "midi.note3"));
    CHECK(is(5, "midi.note4"));
    const float velocity = fx.value("midi.velocity");
    fx.send(hal::Control::Knob1, Kind::Turn, 2); // NOTE: the track's, for a step without one of its own
    CHECK(fx.value("midi.note") == 62.0f);
    REQUIRE(fx.value("env.velocitySensitive") == 1.0f);
    fx.send(hal::Control::Knob2, Kind::Turn, -1);
    CHECK(fx.value("env.velocitySensitive") == 0.0f);
    fx.send(hal::Control::Knob2, Kind::Turn, 1);
    CHECK(fx.value("env.velocitySensitive") == 1.0f);
    CHECK(fx.value("midi.velocity") == velocity);
    fx.send(hal::Control::Back, Kind::Press);
    CHECK(fx.shell->current().id == "track.menu");
}

TEST_CASE("track menu: SELECT PLUGIN opened while the scan runs lists the plug-ins once it has finished",
          "[snapshot][plugin][trackmenu][popup]")
{
    PageFixture fx;
    fx.select.plugins = {};
    fx.select.scanning = true;
    fx.select.current = -1;
    REQUIRE(fx.shell->open("plugin.select"));
    fx.settle();
    CHECK(fx.drew("SCANNING FOR PLUG-INS\xE2\x80\xA6"));
    CHECK(fx.shell->topPopup()->dirty(fx.now + 40));
    fx.shell->state().reduceMotion = true;
    fx.settle();
    CHECK_FALSE(fx.shell->topPopup()->dirty(fx.now + 40));
    fx.select.plugins = fx.choices;
    fx.select.scanning = false;
    fx.settle();
    CHECK_FALSE(fx.drew("SCANNING FOR PLUG-INS\xE2\x80\xA6"));
    CHECK(fx.drew("Bass Station \xC2\xB7 Acme"));
    fx.send(hal::Control::Selector, Kind::Turn, 1);
    fx.send(hal::Control::SelectorPush, Kind::Press);
    CHECK(fx.sentLast("plugin.select 0 0 0"));
}

TEST_CASE("track menu: SELECT PLUGIN opened while the scan runs shows the categories once it has finished",
          "[snapshot][plugin][trackmenu][popup][plugin-categories]")
{
    PageFixture fx;
    fx.choices = {{"org.acme.bass", "Bass Station", "Acme", "", "", gui::PluginCategory::Mono},
                  {"org.acme.kick", "Kick Station", "Acme", "", "", gui::PluginCategory::Drum}};
    fx.select.plugins = {};
    fx.select.scanning = true;
    fx.select.current = -1;
    REQUIRE(fx.shell->open("plugin.select"));
    fx.settle();
    CHECK(fx.drew("SCANNING FOR PLUG-INS\xE2\x80\xA6"));
    fx.select.plugins = fx.choices;
    fx.settle();
    CHECK_FALSE(fx.drew("DRUM SYNTH")); // still scanning
    fx.select.scanning = false;
    CHECK(fx.shell->topPopup()->dirty(fx.now));
    fx.settle();
    CHECK_FALSE(fx.drew("SCANNING FOR PLUG-INS\xE2\x80\xA6"));
    CHECK(fx.drew("MONO SYNTH"));
    CHECK(fx.drew("DRUM SYNTH"));
    fx.send(hal::Control::Selector, Kind::Turn, 1);
    fx.send(hal::Control::SelectorPush, Kind::Press);
    CHECK(fx.shell->popupDepth() == 1);
    CHECK(fx.drew("Kick Station \xC2\xB7 Acme"));
    CHECK_FALSE(fx.drew("Bass Station \xC2\xB7 Acme"));
    fx.send(hal::Control::Back, Kind::Press);
    CHECK(fx.drew("MONO SYNTH"));
    fx.send(hal::Control::SelectorPush, Kind::Press);
    fx.send(hal::Control::SelectorPush, Kind::Press);
    CHECK(fx.sentLast("plugin.select 0 0 1"));
    CHECK(fx.shell->popupDepth() == 0);
}

TEST_CASE("plugin page: PRESETS opens the browser: USER and FACTORY; turning or push loads; SAVE AS asks a name, an "
          "existing one asks REPLACE PRESET; RENAME and DELETE act on user presets",
          "[snapshot][plugin][presets]")
{
    using Action = gui::PresetBrowser::Action;
    PageFixture fx;
    REQUIRE(fx.shell->open("track.plugin"));
    fx.settle();
    CHECK(fx.drew("PRESET \xC2\xB7 DEMO")); // the PRESET card in the context bar
    fx.tap(748 + 76, 168 + 28);             // PRESETS
    auto* b = fx.browser();
    REQUIRE(b != nullptr);
    fx.settle();
    for (const char* t : {"PRESETS \xC2\xB7 DEMO", "USER", "My Bass", "FACTORY", "Init", "Soft Pad", "LOAD",
                          "SAVE AS\xE2\x80\xA6", "RENAME\xE2\x80\xA6", "DELETE\xE2\x80\xA6", "CURRENT PRESET"})
    {
        INFO(t);
        CHECK(fx.drew(t));
    }
    CHECK(b->selectedItem() == 2);           // the current preset (My Bass, Init, Soft Pad)
    CHECK_FALSE(b->enabled(Action::Rename)); // a factory preset
    fx.send(hal::Control::SelectorPush, Kind::Press);
    REQUIRE(fx.presets.calls.size() == 1);
    CHECK(fx.presets.calls.back() == "load 2 41");
    CHECK(fx.shell->popupDepth() == 1); // the browser stays: audition

    // Turning the rotary to the next preset loads it at once, with no push: a preset that does not load says why.
    fx.send(hal::Control::Selector, Kind::Turn, -1);
    CHECK(fx.presets.calls.back() == "load 1 42");
    CHECK(fx.drew("The plug-in could not load the preset"));
    // A push still loads the selected preset (the list was made again after the turn's load: token 43).
    fx.send(hal::Control::SelectorPush, Kind::Press);
    CHECK(fx.presets.calls.back() == "load 1 43");
    CHECK(fx.drew("The plug-in could not load the preset"));

    // SAVE AS…: the name dialog; a new name is saved for the plug-in the list was made for.
    b->act(Action::SaveAs);
    auto* dialog = dynamic_cast<gui::Dialog*>(fx.shell->topPopup());
    REQUIRE(dialog != nullptr);
    fx.settle();
    CHECK(fx.drew("SAVE PRESET"));
    CHECK(fx.drew("Available in all projects on this drive"));
    fx.shell->typeText("Lead/");
    CHECK_FALSE(dialog->valid()); // the source's name rule
    fx.shell->textKey(gui::TextKey::Backspace);
    fx.shell->textKey(gui::TextKey::Return);
    CHECK(fx.presets.calls.back() == "save Lead 44");
    fx.settle();
    CHECK(fx.drew("Saved Lead"));
    CHECK(fx.shell->popupDepth() == 1);

    // An existing name: REPLACE PRESET, CANCEL by default; REPLACE saves over it.
    for (int replace = 0; replace < 2; ++replace)
    {
        b->act(Action::SaveAs);
        REQUIRE(dynamic_cast<gui::Dialog*>(fx.shell->topPopup()) != nullptr);
        fx.shell->typeText("My Bass");
        fx.shell->textKey(gui::TextKey::Return);
        auto* confirm = dynamic_cast<gui::Message*>(fx.shell->topPopup());
        REQUIRE(confirm != nullptr);
        fx.settle();
        CHECK(fx.drew("REPLACE PRESET"));
        CHECK(fx.drew("Replace My Bass on the data drive?"));
        CHECK(confirm->focusedButton() == 0);
        if (replace == 0)
        {
            fx.send(hal::Control::SelectorPush, Kind::Press); // CANCEL
            CHECK(fx.presets.calls.back().rfind("save My Bass ", 0) == 0);
        }
        else
        {
            confirm->press(1);
            fx.settle();
            CHECK(fx.presets.calls.back().rfind("save My Bass replace ", 0) == 0);
            CHECK(fx.drew("Saved My Bass"));
        }
        fx.settle();
        CHECK(fx.shell->popupDepth() == 1);
    }

    // RENAME… and DELETE… on a user preset.
    b->select(0); // My Bass
    REQUIRE(b->enabled(Action::Rename));
    b->act(Action::Rename);
    REQUIRE(dynamic_cast<gui::Dialog*>(fx.shell->topPopup()) != nullptr);
    fx.settle();
    CHECK(fx.drew("RENAME PRESET"));
    fx.shell->textKey(gui::TextKey::End);
    fx.shell->typeText(" 2");
    fx.shell->textKey(gui::TextKey::Return);
    CHECK(fx.presets.calls.back().rfind("rename 0 My Bass 2 ", 0) == 0);
    fx.settle();
    CHECK(fx.drew("Renamed to My Bass 2"));
    b->select(0);
    b->act(Action::Delete);
    auto* sure = dynamic_cast<gui::Message*>(fx.shell->topPopup());
    REQUIRE(sure != nullptr);
    CHECK(sure->focusedButton() == 0); // CANCEL by default
    fx.settle();
    CHECK(fx.drew("DELETE PRESET"));
    sure->press(1);
    CHECK(fx.presets.calls.back().rfind("remove 0 ", 0) == 0);
    fx.send(hal::Control::Back, Kind::Press);
    CHECK(fx.shell->popupDepth() == 0);

    // The card's \xE2\x80\xBA steps to the next preset, with no toast of its name (the card names it).
    const auto next = gui::ContextBar::presetNextRect();
    const auto loaded = fx.presets.items.front().name;
    fx.touch(next.x + next.w / 2, next.y + next.h / 2, gui::touch::kDown);
    CHECK(fx.presets.calls.back().rfind("load 0 ", 0) == 0); // Soft Pad is current: wraps to the first
    CHECK_FALSE(fx.drew(loaded)); // (a toast would still show: its frames are inside its time)
    fx.touch(next.x + next.w / 2, next.y + next.h / 2, gui::touch::kUp);

    // No plug-in running in the slot: nothing to list.
    fx.presets.running = false;
    fx.tap(748 + 76, 168 + 28);
    REQUIRE(fx.browser() != nullptr);
    fx.settle();
    CHECK(fx.drew("Nothing here has presets"));
}

namespace
{
// A long list: two user presets and 20 factory ones, none current.
struct ManyPresets final : gui::PresetSource
{
    bool running = true;
    bool info(gui::PresetInfo& out) const override
    {
        out.target = "MANY";
        out.name = "INIT";
        out.origin = gui::PresetKind::Init;
        return true;
    }
    bool list(std::vector<gui::PresetItem>& out, std::uint64_t& token) override
    {
        if (! running)
            return false;
        out = {{"Mine A", gui::PresetKind::User, false}, {"Mine B", gui::PresetKind::User, false}};
        for (int i = 1; i <= 20; ++i)
            out.push_back({"Factory " + std::to_string(i), gui::PresetKind::Factory, false});
        token = 1;
        return true;
    }
    std::string validateName(std::string_view) const override { return {}; }
    Saved save(std::uint64_t, const std::string&, bool, std::string&) override { return Saved::Failed; }
    bool load(std::uint64_t, std::size_t, std::string&) override { return true; }
};

int rowOf(const gui::PresetBrowser& b, int item)
{
    for (std::size_t r = 0; r < b.rows().size(); ++r)
        if (b.rows()[r].item == item)
            return static_cast<int>(r);
    return -1;
}
} // namespace

TEST_CASE("preset browser: the list scrolls by lpx, a row of context flush with the edge it moves towards",
          "[snapshot][presets]")
{
    ManyPresets source;
    gui::PresetBrowser b(&source);
    const auto bounds = b.bounds();
    const float top = bounds.y + 72, bottom = top + 536;

    // Opens at the top: the USER header first.
    REQUIRE(b.selectedItem() == 0);
    CHECK(b.firstVisibleRow() == 0);
    CHECK(b.rowRect(0).y == Catch::Approx(top));

    // Down the list: the row after the selection ends on the bottom edge (the top row is cut).
    b.select(12);
    CHECK(b.rowRect(rowOf(b, 13)).bottom() == Catch::Approx(bottom));
    CHECK(b.rowRect(b.firstVisibleRow()).y < top);

    // The end: the last row on the bottom edge, never past it.
    b.select(21);
    const int last = static_cast<int>(b.rows().size()) - 1;
    CHECK(b.rowRect(last).bottom() == Catch::Approx(bottom));

    // Back up: the row before the selection starts on the top edge.
    b.select(5);
    CHECK(b.rowRect(rowOf(b, 4)).y == Catch::Approx(top));

    // The first preset of a group brings its header in.
    b.select(2);
    CHECK(b.rowRect(rowOf(b, 2) - 1).y == Catch::Approx(top));
    CHECK(b.rows()[static_cast<std::size_t>(rowOf(b, 2) - 1)].item < 0);
}

TEST_CASE("preset browser: SHIFT + turn keeps a factory preset with the same name as a user preset",
          "[snapshot][presets][fast-scroll]")
{
    DemoPresets source;
    source.items = {{"Echo", gui::PresetKind::User, true, "user/Echo"},
                    {"Echo", gui::PresetKind::Factory, false},
                    {"Wide", gui::PresetKind::Factory, false}};
    gui::PresetBrowser b(&source);
    gui::FocusState focus;
    gui::TextMeasure measure;
    gui::UiContext ctx {gui::theme::palette(), measure, 0, focus};
    gui::UiState state;
    b.state = &state;
    state.shift = true;
    REQUIRE(b.selectedItem() == 0);
    b.handle({Kind::Turn, hal::Control::Selector, 1}, ctx);
    REQUIRE(source.calls.size() == 1);
    CHECK(source.calls.back().starts_with("load 1 "));
    CHECK(b.selectedItem() == 1);
    CHECK_FALSE(b.enabled(gui::PresetBrowser::Action::Delete));
    b.handle({Kind::Turn, hal::Control::Selector, 1}, ctx);
    REQUIRE(source.calls.size() == 2);
    CHECK(source.calls.back().starts_with("load 2 "));
    CHECK(b.selectedItem() == 2);
    b.handle({Kind::Turn, hal::Control::Selector, -2}, ctx);
    CHECK(b.selectedItem() == 0);
    CHECK(b.enabled(gui::PresetBrowser::Action::Delete));
}

TEST_CASE("preset browser: SHIFT + turn jumps by group, and by the screenful in the last one",
          "[snapshot][presets][fast-scroll]")
{
    ManyPresets source;
    gui::PresetBrowser b(&source);
    gui::FocusState focus;
    gui::TextMeasure measure;
    gui::UiContext ctx {gui::theme::palette(), measure, 0, focus};
    gui::UiState state;
    b.state = &state;
    const auto turn = [&](int detents)
    { b.handle({Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(detents)}, ctx); };
    REQUIRE(b.selectedItem() == 0);
    state.shift = true;
    turn(1);
    CHECK(b.selectedItem() == 2); // the first FACTORY preset
    turn(1);
    constexpr int page = 12; // the rows the list shows
    CHECK(b.selectedItem() == 2 + page);
    turn(9);
    CHECK(b.selectedItem() == 21);
    turn(-1);
    CHECK(b.selectedItem() == 2); // back past all of them
    turn(-1);
    CHECK(b.selectedItem() == 0);
    state.shift = false;
    turn(1);
    CHECK(b.selectedItem() == 1);
    b.textKey(gui::TextKey::PageDown); // a keyboard's page keys go the same way
    CHECK(b.selectedItem() == 2);
    b.textKey(gui::TextKey::PageDown);
    CHECK(b.selectedItem() == 2 + page);
    b.textKey(gui::TextKey::PageUp);
    CHECK(b.selectedItem() == 2);
}

TEST_CASE("Track Menu Freeze is a one-tap toggle on instrument tracks", "[pluginfreeze][snapshot]")
{
    PageFixture fx;
    using State = gui::screens::PluginFreezeState;
    gui::screens::PluginFreezeView clip{State::Ready};
    auto& state = clip.state;
    fx.views["plugin.freeze"] = &clip;
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    REQUIRE(fx.drew("FREEZE"));
    fx.tap(355, 183);
    CHECK(fx.sentLast("plugin.freeze 0 0 0"));
    state = State::Printing;
    fx.settle();
    CHECK(fx.drew("CANCEL"));
    state = State::Frozen;
    fx.settle();
    CHECK(fx.drew("UNFREEZE"));
    fx.tap(355, 183);
    CHECK(fx.sentLast("plugin.freeze 0 0 0"));
    state = State::Missing;
    fx.settle();
    CHECK(fx.drew("DETACH"));
    fx.tap(355, 183);
    CHECK(fx.sentLast("plugin.freeze 0 0 0"));
    for (int type = 0; type < 4; ++type)
    {
        fx.values.set("track.type", fx.shell->state().trackScope(), static_cast<float>(type));
        fx.shell->home();
        REQUIRE(fx.shell->open("track.menu"));
        fx.settle();
        CHECK_FALSE(fx.drew("FREEZE"));
        CHECK_FALSE(fx.drew("UNFREEZE"));
        CHECK_FALSE(fx.drew("DETACH"));
    }
}

TEST_CASE("Track Menu: a frozen track's instrument and notes wait for UNFREEZE, drawn disabled; the rack and MIXER "
          "stay live",
          "[pluginfreeze][snapshot]")
{
    PageFixture fx;
    using State = gui::screens::PluginFreezeState;
    gui::screens::PluginFreezeView clip{State::Ready};
    gui::screens::MidiFxSlotsView midi;
    midi.takes = true;
    midi.slots[1].type = static_cast<int>(params::midifx::Type::Pitch); // MIDI FX2 holds an effect
    fx.views["plugin.freeze"] = &clip;
    fx.views["midiFx.slots"] = &midi;
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    const auto& palette = gui::theme::palette(fx.shell->state().skin);
    const auto ink = [&](std::string_view text) -> std::uint32_t
    {
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == text)
                return c.argb;
        return 0;
    };
    // A tap with the frame right after it (a toast is on screen for 2 s; tap() lets 4 s pass).
    const auto tapNow = [&](float x, float y)
    {
        for (const auto phase : {gui::touch::kDown, gui::touch::kUp})
        {
            hal::ControlEvent e;
            e.control = hal::Control::Screen;
            e.kind = Kind::Touch;
            e.value = phase;
            e.x = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
            e.y = static_cast<std::int16_t>(y / gui::touch::kToCanvas);
            fx.shell->dispatch(e, fx.now);
        }
        fx.now += 100;
        fx.dl.clear();
        fx.shell->frame(fx.dl, fx.now);
    };
    // The strips a full turn of the rotary binds, in focus order.
    const auto tabs = [&]
    {
        std::set<std::string> seen;
        for (int i = 0; i < 24; ++i)
        {
            fx.send(hal::Control::Selector, Kind::Turn, i < 12 ? 1 : -1);
            seen.insert(std::string(fx.shell->strip().model().tab));
        }
        return seen;
    };
    const auto card = gui::ModuleCard::rect(1, true);
    const auto chain = gui::ModuleCard::rect(2, true);
    const auto note = gui::ModuleCard::rect(0, true);
    const auto sequence = std::pair{48.0f + 280, 448.0f + 44}; // SEQUENCE beside the MIDI FX tiles
    const auto midiFx1 = std::pair{616.0f + 100, 448.0f + 44};
    const auto midiFx2 = std::pair{824.0f + 100, 448.0f + 44};

    // Live: as any PLUGIN track.
    CHECK(ink("PRESETS") == palette.text1);
    CHECK(ink("SEQUENCE") == palette.text1);
    CHECK(ink("MIDI FX1") == palette.text2);
    CHECK(ink("PLUGIN : ") == palette.text1);
    CHECK(ink("Bass Station") == palette.text1);
    CHECK(ink("NOTE") == palette.text1);
    CHECK(tabs().contains("SEQUENCE"));

    clip.state = State::Frozen;
    fx.settle();
    for (const auto* text : {"PRESETS", "SELECT PLUGIN", "SET SCALE", "NOTE", "SEQUENCE", "MIDI FX1", "MIDI FX3", "FROZEN : "})
    {
        INFO(text);
        CHECK(ink(text) == palette.text3);
    }
    CHECK(ink("MOTION RECORD") == palette.text1);
    CHECK(ink("UNFREEZE") == palette.text1);
    CHECK(ink("DEVICE CHAIN") == palette.text1);
    CHECK(ink("MIXER") == palette.text1);
    CHECK(ink("LFO") == palette.text1);
    // The focus left SELECT PLUGIN for UNFREEZE (no strip of its own: the screen's); the rotary passes what the print
    // holds.
    CHECK(fx.shell->strip().model().tab == "TRACK MENU");
    {
        const auto seen = tabs();
        for (const auto* tab : {"PRESETS", "SELECT PLUGIN", "SET SCALE", "Main", "NOTE", "SEQUENCE", "GENERATE"})
        {
            INFO(tab);
            CHECK_FALSE(seen.contains(tab));
        }
        CHECK(std::none_of(seen.begin(), seen.end(), [](const auto& t) { return t.starts_with("MIDI FX"); }));
        CHECK(seen.contains("DEVICE CHAIN"));
        CHECK(seen.contains("MIXER"));
        CHECK(seen.contains("MOTION RECORD"));
    }

    // A tap says why and opens nothing.
    tapNow(752 + 80, 168 + 36); // PRESETS
    CHECK(fx.browser() == nullptr);
    CHECK(fx.drew("Unfreeze to edit the instrument"));
    fx.settle();
    const auto sentBefore = fx.sent.size();
    fx.tap(card.x + card.w / 2, card.y + card.h / 2);
    fx.tap(card.x + card.w / 2, card.y + card.h / 2);
    CHECK(fx.shell->current().id == "track.menu");
    CHECK(fx.shell->strip().model().tab != "Main");
    fx.tap(1088 + 80, 168 + 36); // SET SCALE
    CHECK(fx.shell->current().id == "track.menu");
    tapNow(note.x + note.w / 2, note.y + note.h / 2);
    CHECK(fx.shell->current().id == "track.menu");
    CHECK(fx.drew("Unfreeze to edit the notes"));
    fx.settle();
    tapNow(sequence.first, sequence.second);
    CHECK(fx.shell->current().id == "track.menu");
    CHECK(fx.drew("Unfreeze to edit the notes"));
    fx.settle();
    tapNow(sequence.first + 200, sequence.second); // GENERATE beside it
    CHECK(fx.shell->current().id == "track.menu");
    CHECK(fx.drew("Unfreeze to edit the notes"));
    fx.settle();
    tapNow(note.x + note.w / 2, note.y + note.h / 2); // NOTE: the keys the steps play
    CHECK(fx.shell->current().id == "track.menu");
    CHECK(fx.drew("Unfreeze to edit the notes"));
    CHECK(fx.shell->strip().model().tab != "NOTE");
    fx.settle();
    fx.tap(midiFx1.first, midiFx1.second);
    CHECK(fx.shell->current().id == "track.menu");
    REQUIRE_FALSE(fx.drew("Unfreeze to edit the notes"));
    tapNow(midiFx2.first, midiFx2.second); // a tile with an effect
    CHECK(fx.drew("Unfreeze to edit the notes"));
    CHECK(fx.sent.size() == sentBefore); // no midiFx.select, no plugin.* command
    fx.settle();
    // BYPASS mode: the PLUGIN card and the tiles stay as they are.
    fx.shell->state().bypassMode = true;
    fx.settle();
    tapNow(card.x + card.w / 2, card.y + card.h / 2);
    CHECK(fx.drew("Unfreeze to edit the instrument"));
    CHECK(fx.value("plugin.bypass") == 0.0f);
    fx.settle();
    tapNow(midiFx2.first, midiFx2.second);
    CHECK(fx.drew("Unfreeze to edit the notes"));
    CHECK(fx.sent.size() == sentBefore); // no midiFx.toggleBypass
    fx.settle();
    fx.shell->state().bypassMode = false;
    fx.settle();
    // The rack remains interactive. Tapping its header opens the chain without adding a device.
    fx.tap(chain.x + 48, chain.y + 21);
    REQUIRE(fx.shell->current().id == "track.rack");
    fx.send(hal::Control::Back, Kind::Press);
    REQUIRE(fx.shell->current().id == "track.menu");

    // MISSING WAV holds them too, until DETACH; then they are live again.
    clip.state = State::Missing;
    fx.settle();
    CHECK(ink("PRESETS") == palette.text3);
    CHECK(ink("MISSING WAV : ") == palette.text3);
    CHECK(ink("NOTE") == palette.text3);
    clip.state = State::Ready;
    fx.settle();
    CHECK(ink("PRESETS") == palette.text1);
    CHECK(ink("SEQUENCE") == palette.text1);
    CHECK(ink("MIDI FX1") == palette.text2);
    CHECK(ink("PLUGIN : ") == palette.text1);
    CHECK(ink("Bass Station") == palette.text1);
    CHECK(ink("NOTE") == palette.text1);
    fx.tap(note.x + note.w / 2, note.y + note.h / 2);
    fx.tap(note.x + note.w / 2, note.y + note.h / 2);
    CHECK(fx.shell->current().id == "track.note");
}

TEST_CASE("preset browser: a re-list that fails while the list is shown keeps its rows and actions",
          "[snapshot][presets]")
{
    // Right after a preset load the slot is still replacing its instance and the source cannot list it for a frame
    // or two: the browser must keep the list it has instead of emptying under the user.
    ManyPresets source;
    gui::PresetBrowser b(&source);
    REQUIRE(b.items().size() == 22);
    b.select(3);
    REQUIRE(b.enabled(gui::PresetBrowser::Action::Load));
    source.running = false;
    b.refresh();
    CHECK(b.items().size() == 22);
    CHECK(b.rows().size() > 22);
    CHECK(b.selectedItem() == 3);
    CHECK(b.enabled(gui::PresetBrowser::Action::Load));
    // Once the source answers again the list follows it (and keeps the selection by name).
    source.running = true;
    b.refresh();
    CHECK(b.items().size() == 22);
    CHECK(b.selectedItem() == 3);
}
