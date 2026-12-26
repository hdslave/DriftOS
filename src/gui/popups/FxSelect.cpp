// SELECT FX (v1 ui/widgets/FxGrid.cpp + EffectPanel.cpp makeSelectFx; screens/effects.md "SELECT FX (grid popup)";
// UID-831…833, UI-262, FX-011): first the slot's three groups, STOCK (the recreations of the instrument's own effects,
// the same list in every slot), NEW (every other effect) and PLUGIN (SELECT EFFECT PLUGIN), opening on the group of
// the current effect; each group's card says what it holds ("11 EFFECTS", "3 PLUG-INS"). STOCK and NEW open the
// group's effects, NONE first (STOCK in its own order, NEW by name with the EQs first), five cells per row, three rows
// per page, on the current effect; one tap or turn + push selects and closes. BACK (the key, or the BACK key at a
// group grid's foot) in a group's grid or in the plug-in list returns to the groups; BACK in the groups cancels. The
// popups are GridPopups; this file builds their requests and draws, through the request's cell hook, what GridPopup
// does not know: the icons, the groups' captions and the note after the title ("FX1 · TRACK 5", "STOCK · SEND FX").
// GridPopup owns page navigation and the BACK key. A list with nothing to group (NONE alone) opens as one grid.
//
// By id (open("fx.select"), a rail item or TRACK MENU's FX card): the slot shown — FX2 on its page, the bus page last
// shown under MASTER/SEND FX, else FX1 of the selected track.
#include "gui/core/PluginLabel.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/popups/FxSelectView.h"
#include "gui/popups/Popups.h"
#include "gui/popups/ScanList.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/effects/ChainScreens.h"
#include "gui/screens/effects/FxView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/EffectIcon.h"
#include "gui/widgets/GridPopup.h"
#include "gui/widgets/ListPopup.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace gui::popups
{
namespace
{
// Popup-relative geometry of the mockup (_tools/screens/effects.py select_fx, popup at 48, 48): the note after the
// title (after the Title-style "SELECT FX", 113 lpx).
constexpr float kNoteX = 152, kNoteY = 29;
constexpr float kCaptionY = 134; // a group's caption, under the cell's label (cell-relative, its capitals' middle)

constexpr FxChoice kNoneOnly[] = {{"NONE", "none", false}};

// SELECT FX's groups, in the order it shows them.
enum Group : int
{
    kStock,
    kNew,
    kPlugin,
    kGroups
};
struct GroupSpec
{
    std::string_view label, icon;
};
constexpr GroupSpec kGroupSpecs[kGroups] = {{"STOCK", "stock"}, {"NEW", "new"}, {"PLUGIN", "ext"}};

// One opening of SELECT FX: the slot, its list and current entry, the note after the title. The group grid, a group's
// effect grid and the plug-in list share it, so BACK returns to the same slot.
struct Pick
{
    FxSlot slot = FxSlot::Fx1;
    int scope = 0;
    std::span<const FxChoice> list;
    int current = -1; // index into list, −1 = none listed
    std::string note; // "FX1 · TRACK 5"
};
using PickRef = std::shared_ptr<const Pick>;

// The group of list[index]; NONE (always first) and indices outside the list: −1.
int groupOf(std::span<const FxChoice> list, int index) noexcept
{
    if (index <= 0 || index >= static_cast<int>(list.size()))
        return -1;
    const auto& c = list[static_cast<std::size_t>(index)];
    return c.picker ? kPlugin : (c.stock >= 0 ? kStock : kNew);
}

int countOf(std::span<const FxChoice> list, int group) noexcept
{
    int n = 0;
    for (int i = 1; i < static_cast<int>(list.size()); ++i)
        n += groupOf(list, i) == group ? 1 : 0;
    return n;
}

bool listsAny(std::span<const FxChoice> list, int group) noexcept
{
    return countOf(list, group) > 0;
}

PickRef pickFor(ScreenHost& h, FxSlot slot)
{
    const auto* view = h.viewAs<FxSelectView>("fx.select");
    auto pick = std::make_shared<Pick>();
    pick->slot = slot;
    pick->scope = h.state().trackScope();
    const auto kind = view == nullptr          ? std::span<const FxChoice>(kNoneOnly)
                      : isInsert(slot)          ? view->insert
                      : base::isFxSend(slot)    ? view->send
                                                : view->master;
    pick->list = kind.empty() ? std::span<const FxChoice>(kNoneOnly) : kind;
    pick->current = view != nullptr ? view->current[static_cast<std::size_t>(slot)] : 0;
    const int track = h.state().selectedTrack;
    char note[48];
    const auto tab = slotTab(slot);
    if (screens::isDeviceChain(h.current().id))
    {
        // The device's place in the playback order, as the chain numbers it.
        const auto scope = base::effectScope(slot);
        const auto chain = screens::deviceChain(h.viewAs<screens::FxSlotsView>("fx.slots"), scope);
        const int place = static_cast<int>(std::find(chain.begin(), chain.end(), slot) - chain.begin()) + 1;
        if (scope == base::FxScope::Track)
            std::snprintf(note, sizeof note, "DEVICE %d · TRACK %d", place, track);
        else
            std::snprintf(note, sizeof note, "DEVICE %d · %s", place, scope == base::FxScope::Send ? "SEND" : "MASTER");
    }
    else if (isInsert(slot))
        std::snprintf(note, sizeof note, "%.*s \xC2\xB7 TRACK %d", static_cast<int>(tab.size()), tab.data(), track);
    else
        std::snprintf(note, sizeof note, "%.*s", static_cast<int>(tab.size()), tab.data());
    pick->note = note;
    return pick;
}

// A cell's icon, the EXT badge of the plug-in picker, a caption under the label (a group's contents), and once per page
// (with its first cell) the note after the title.
void drawCell(DrawList& dl, const GridCell& c, bool extBadge, std::string_view note, std::string_view caption = {})
{
    EffectIcon::draw(dl, c.icon, c.icon48.x, c.icon48.y, 48, c.ink);
    const auto& p = c.palette != nullptr ? *c.palette : theme::palette(true);
    const float cx = c.cell.x, cy = c.cell.y;
    if (extBadge)
    {
        dl.fill({cx + 12, cy + 10, 40, 22}, p.surface3, 4);
        dl.text(cx + 32, CapMid{cy + 21}, Align::Centre, TextStyleId::Caption, p.text2, "EXT");
    }
    if (! caption.empty())
        dl.text(cx + c.cell.w / 2, CapMid{cy + kCaptionY}, Align::Centre, TextStyleId::Caption, p.text3, caption);
    if (c.slotOnPage != 0)
        return;
    const float bx = c.popup.x, by = c.popup.y; // the popup's top-left (follows its open animation)
    dl.text(bx + kNoteX, by + kNoteY, Align::Left, TextStyleId::Caption, p.text2, note);
}

// A group's caption: how many effects it holds; PLUGIN's, the effect plug-ins found, read as it is drawn (the scan may
// finish while the groups are shown). "fx.pluginSelect.peek" never starts a scan. Opening PLUGIN requests one
// only if discovery hasn't run yet. No caption before any scan or without a plug-in host.
void groupCaption(FixedText<24>& out, ScreenHost& h, int group, int count)
{
    if (group != kPlugin)
    {
        if (count == 1)
            out.set("1 EFFECT");
        else
            out.format("%d EFFECTS", count);
        return;
    }
    const auto* v = h.viewAs<FxPluginSelectView>("fx.pluginSelect.peek");
    if (v == nullptr)
        return;
    const int found = static_cast<int>(v->plugins.size());
    if (v->scanning)
        out.set("SCANNING\xE2\x80\xA6");
    else if (! v->scanned)
        return;
    else if (found == 0)
        out.set("NO PLUG-INS");
    else if (found == 1)
        out.set("1 PLUG-IN");
    else
        out.format("%d PLUG-INS", found);
}

std::unique_ptr<PopupWidget> pluginList(ScreenHost& h, FxSlot slot, int scope, std::function<void()> onBack);
GridRequest effectGrid(ScreenHost& h, const PickRef& pick, int group);
GridRequest groupGrid(ScreenHost& h, const PickRef& pick, int focus = -1);

// SELECT FX: STOCK, NEW and PLUGIN, opening on the group of the slot's effect, or on `focus` (the group BACK returned
// from). A group with nothing to list is hidden. Each card says what it holds; PLUGIN needs no EXT badge here.
GridRequest groupGrid(ScreenHost& h, const PickRef& pick, int focus)
{
    GridRequest r;
    r.title = "SELECT FX";
    std::array<int, kGroups> counts{};
    for (int g = 0; g < kGroups; ++g)
    {
        counts[static_cast<std::size_t>(g)] = countOf(pick->list, g);
        r.items.push_back({kGroupSpecs[g].label, kGroupSpecs[g].icon, counts[static_cast<std::size_t>(g)] > 0});
    }
    r.current = groupOf(pick->list, pick->current);
    r.focus = focus;
    r.hint = "Turn to move \xC2\xB7 push or tap to open \xC2\xB7 BACK cancels";
    r.drawCell = [&h, pick, counts](DrawList& dl, const GridCell& c)
    {
        FixedText<24> caption;
        if (c.item >= 0 && c.item < kGroups)
            groupCaption(caption, h, c.item, counts[static_cast<std::size_t>(c.item)]);
        drawCell(dl, c, false, pick->note, caption.view());
    };
    r.onChoose = [&h, pick](int group)
    {
        const auto back = [&h, pick, group] { h.showGrid(groupGrid(h, pick, group)); };
        if (group == kPlugin)
            h.showPopup(pluginList(h, pick->slot, pick->scope, back)); // the plug-in is the choice
        else if (group >= 0 && group < kGroups)
            h.showGrid(effectGrid(h, pick, group));
    };
    return r;
}

// NEW's order, by the names shown: the EQs (a name ending in "EQ": CHANNEL EQ, PARAM EQ) together first, then the rest
// A to Z.
bool isEq(std::string_view label) noexcept
{
    return label == "EQ" || label.ends_with(" EQ");
}
bool newBefore(const FxChoice& a, const FxChoice& b) noexcept
{
    const bool eqA = isEq(a.label), eqB = isEq(b.label);
    return eqA != eqB ? eqA : a.label < b.label;
}

// A group's effects: NONE, then the group's entries, STOCK's in its own order (the same in every slot), NEW's by name:
// the EQs first, then A to Z (newBefore). BACK, the key or the grid's BACK key, returns to the groups. group −1: the
// whole list in SELECT FX order, with no groups to return to (SELECT FX without its view: NONE only).
GridRequest effectGrid(ScreenHost& h, const PickRef& pick, int group)
{
    struct State
    {
        std::vector<int> entries; // indices into pick->list
        std::string note;         // "STOCK · FX1 · TRACK 5"
    };
    auto state = std::make_shared<State>();
    const int n = static_cast<int>(pick->list.size());
    for (int i = 0; i < n; ++i)
        if (group < 0 || i == 0 || groupOf(pick->list, i) == group)
            state->entries.push_back(i);
    const auto at = [&](int i) -> const FxChoice& { return pick->list[static_cast<std::size_t>(i)]; };
    if (group == kStock && state->entries.size() > 1)
        std::stable_sort(state->entries.begin() + 1, state->entries.end(),
                         [&](int a, int b) { return at(a).stock < at(b).stock; });
    else if (group == kNew && state->entries.size() > 1)
        std::stable_sort(state->entries.begin() + 1, state->entries.end(),
                         [&](int a, int b) { return newBefore(at(a), at(b)); });
    state->note = group < 0 ? pick->note : std::string(kGroupSpecs[group].label) + " \xC2\xB7 " + pick->note;

    GridRequest r;
    r.title = "SELECT FX";
    for (std::size_t k = 0; k < state->entries.size(); ++k)
    {
        const auto& c = pick->list[static_cast<std::size_t>(state->entries[k])];
        r.items.push_back({c.label, c.icon, true});
        if (state->entries[k] == pick->current)
            r.current = static_cast<int>(k);
    }
    r.drawCell = [pick, state](DrawList& dl, const GridCell& c)
    {
        const auto k = static_cast<std::size_t>(c.item);
        const bool picker =
            c.item >= 0 && k < state->entries.size() && pick->list[static_cast<std::size_t>(state->entries[k])].picker;
        drawCell(dl, c, picker, state->note);
    };
    r.onChoose = [&h, pick, state](int k)
    {
        if (k < 0 || k >= static_cast<int>(state->entries.size()))
            return;
        const int index = state->entries[static_cast<std::size_t>(k)];
        if (pick->list[static_cast<std::size_t>(index)].picker)
            h.showPopup(pluginList(h, pick->slot, pick->scope, {}));
        else
            h.command({"fx.select", static_cast<int>(pick->slot), pick->scope, index});
    };
    if (group >= 0)
        r.onBack = [&h, pick, group] { h.showGrid(groupGrid(h, pick, group)); };
    return r;
}

// The slot shown: the device a DEVICE CHAIN (or its DEVICE PANEL) has open, FX2 on its page, else FX1 of the selected
// track.
FxSlot shownSlot(ScreenHost& h)
{
    const auto id = h.current().id;
    if (screens::showsRackSlot(id))
        return h.state().rackSlot;
    for (int address = 0; address < base::kFxSlotCount; ++address)
    {
        const auto slot = static_cast<FxSlot>(address);
        if (id == base::effectSlotPage(slot))
            return slot;
    }
    return FxSlot::Fx1;
}

std::unique_ptr<PopupWidget> makeSelectFx(const PopupSpec&, ScreenHost& h)
{
    const auto pick = pickFor(h, shownSlot(h));
    bool grouped = false;
    for (int g = 0; g < kGroups; ++g)
        grouped = grouped || listsAny(pick->list, g);
    return std::make_unique<GridPopup>(grouped ? groupGrid(h, pick) : effectGrid(h, pick, -1));
}

// SELECT EFFECT PLUGIN (v1 PluginScreen's effect picker): NONE, then the effect plug-ins ("name · vendor", what it
// is, then "version · format"); a row while the scan runs (the list is built again when it has finished: ScanList) or
// finds none. The labels live as long as the list (its onChoose owns them). Opened from SELECT FX's PLUGIN, BACK
// returns to SELECT FX (onBack).
ListRequest selectFxPluginList(ScreenHost& h, FxSlot slot, int scope, const std::function<void()>& onBack)
{
    const auto* view = h.viewAs<FxPluginSelectView>("fx.pluginSelect");
    auto labels = std::make_shared<std::vector<std::string>>();
    const std::size_t n = view != nullptr ? view->plugins.size() : 0;
    labels->reserve(3 * n + 1); // the items view them: never moved
    for (std::size_t i = 0; i < n; ++i)
    {
        const auto& p = view->plugins[i];
        labels->push_back(pluginLabel(p.id, p.name, p.vendor));
        labels->push_back(pluginDetail(p.version, p.format));
        labels->emplace_back(p.description);
    }
    ListRequest req;
    req.title = "SELECT EFFECT PLUGIN";
    req.width = layout::pluginPopupW;
    req.fitDetail = true;
    req.items.push_back({"NONE", {}, {}, -1});
    for (std::size_t i = 0; i < n; ++i)
    {
        const std::string* text = &(*labels)[3 * i];
        req.items.push_back({text[0], {}, {}, static_cast<int>(i), true, text[1], false, text[2]});
    }
    if (view == nullptr)
        req.items.push_back({"NO PLUG-IN HOST", {}, {}, -2, false});
    else if (view->scanning)
        req.items.push_back({"SCANNING FOR PLUG-INS\xE2\x80\xA6", {}, {}, -2, false});
    else if (n == 0)
    {
        labels->push_back("NO EFFECT PLUG-INS IN " + std::string(view->folder.empty() ? "Plugins/" : view->folder));
        req.items.push_back({labels->back(), {}, {}, -2, false});
    }
    const int current = view != nullptr ? view->current[static_cast<std::size_t>(slot)] : -1;
    req.current = current >= 0 ? current + 1 : 0;
    req.onChoose = [&h, labels, slot, scope](int, const ListItem& it)
    {
        if (it.value >= -1)
            h.command({"fx.pluginSelect", static_cast<int>(slot), scope, it.value});
    };
    req.onBack = onBack;
    return req;
}

std::unique_ptr<PopupWidget> pluginList(ScreenHost& h, FxSlot slot, int scope, std::function<void()> onBack)
{
    const auto scanning = [&h]
    {
        const auto* v = h.viewAs<FxPluginSelectView>("fx.pluginSelect");
        return v != nullptr && v->scanning;
    };
    const auto make = [&h, slot, scope, onBack = std::move(onBack)] {
        return selectFxPluginList(h, slot, scope, onBack);
    };
    if (! scanning())
        return std::make_unique<ListPopup>(make());
    return std::make_unique<ScanList>(make, scanning);
}

std::unique_ptr<PopupWidget> makeSelectFxPlugin(const PopupSpec&, ScreenHost& h)
{
    return pluginList(h, shownSlot(h), h.state().trackScope(), {});
}

std::unique_ptr<PopupWidget> makeDuckerSource(const PopupSpec& spec, ScreenHost& h)
{
    const auto scope = h.state().trackScope();
    ListRequest req;
    req.title = spec.title;
    req.current = static_cast<int>(std::lround(h.values().get(spec.id, scope)));
    // ListItem holds string views. Keep the displayed names through project edits and the popup's closing fade.
    auto names = std::make_shared<std::array<std::string, base::kTracks>>();
    for (int i = 0; i < base::kTracks; ++i)
    {
        const int track = i + 1;
        const auto& summary = h.state().tracks[static_cast<std::size_t>(i)];
        auto& name = (*names)[static_cast<std::size_t>(i)];
        name = summary.name.empty() ? "TRACK " + std::to_string(track) : std::string(summary.name);
        req.items.push_back({name, {}, {}, i});
        req.chips.push_back({track, screens::padColour(h, track), !summary.hasContent, summary.muted});
    }
    req.onChoose = [&h, names, key = spec.id, scope](int, const ListItem& item) {
        h.values().set(key, scope, static_cast<float>(item.value));
    };
    return std::make_unique<ListPopup>(std::move(req));
}
} // namespace

void registerFxSelect(PopupRegistry& r)
{
    r.add({.kind = PopupSpec::Kind::Grid, .id = "fx.select", .title = "SELECT FX", .create = &makeSelectFx});
    r.add({.kind = PopupSpec::Kind::List,
           .id = "fx.pluginSelect",
           .title = "SELECT EFFECT PLUGIN",
           .create = &makeSelectFxPlugin});
    for (const std::string_view key : {"fx1.ducker.type1", "fx2.ducker.type1", "fx3.ducker.type1",
                                       "send.ducker.type1", "master.ducker.type1"})
        r.add({.kind = PopupSpec::Kind::List, .id = key, .title = "SOURCE", .create = &makeDuckerSource});
}
} // namespace gui::popups
