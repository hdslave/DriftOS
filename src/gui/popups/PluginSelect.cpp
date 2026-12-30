// SELECT PLUGIN, a PLUGIN track's instrument (freesp16 PR #16's plugin.select): first the categories of the instruments
// the scan found (gui/core/PluginCategory.h) and ALL, in a grid like SELECT FX's groups, opening on the category of the
// track's plug-in. Each card says how many plug-ins it holds, and a category without any is hidden. A card opens its
// plug-ins in a list, NONE first, then A to Z ("name · vendor", what it is and the version). BACK in the list returns
// to the categories; BACK there cancels. With one category or nothing to list the picker is that list alone, which
// also has the row while the scan runs (ScanList builds the picker again when it has finished) or finds nothing.
#include "gui/core/Layout.h"
#include "gui/core/PluginLabel.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/popups/PickerCell.h"
#include "gui/popups/PluginSelectView.h"
#include "gui/popups/Popups.h"
#include "gui/popups/ScanList.h"
#include "gui/widgets/GridPopup.h"
#include "gui/widgets/ListPopup.h"

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace gui::popups
{
namespace
{
constexpr float kNoteX = 210; // the note after the Title-style "SELECT PLUGIN"

// The grid's cards: the categories, then every plug-in.
constexpr int kAll = kPluginCategories, kCards = kPluginCategories + 1;
constexpr int kNoCard = -1; // the list alone, without categories to return to
struct CardSpec
{
    std::string_view label, icon, listTitle;
};
constexpr CardSpec kCardSpecs[kCards] = {{"MONO SYNTH", "mono", "SELECT PLUGIN \xC2\xB7 MONO SYNTH"},
                                         {"POLY SYNTH", "poly", "SELECT PLUGIN \xC2\xB7 POLY SYNTH"},
                                         {"DRUM SYNTH", "drum", "SELECT PLUGIN \xC2\xB7 DRUM SYNTH"},
                                         {"SYNTH + FX", "synthfx", "SELECT PLUGIN \xC2\xB7 SYNTH + FX"},
                                         {"OTHER", "ext", "SELECT PLUGIN \xC2\xB7 OTHER"},
                                         {"ALL", "all", "SELECT PLUGIN \xC2\xB7 ALL"}};
using Counts = std::array<int, kCards>;

Counts countsOf(const PluginSelectView* view) noexcept
{
    Counts counts {};
    if (view != nullptr)
        for (const auto& p : view->plugins)
        {
            ++counts[static_cast<std::size_t>(p.category)];
            ++counts[static_cast<std::size_t>(kAll)];
        }
    return counts;
}

// One opening of SELECT PLUGIN: the track it is for. The grid and its lists share it, so BACK and a choice stay with
// that track.
struct Pick
{
    int scene0 = 0, track0 = 0;
    int current = -1; // the track's plug-in in the view's list, −1 = none listed
    std::string note; // "TRACK 5"
};
using PickRef = std::shared_ptr<const Pick>;

PickRef pickFor(ScreenHost& h)
{
    const auto* view = h.viewAs<PluginSelectView>("plugin.select");
    auto pick = std::make_shared<Pick>();
    pick->scene0 = (h.state().scene - 1) & (base::kScenes - 1);
    pick->track0 = (h.state().selectedTrack - 1) & (base::kTracks - 1);
    pick->current = view != nullptr ? view->current : -1;
    pick->note = "TRACK " + std::to_string(pick->track0 + 1);
    return pick;
}

// A card's plug-ins (kNoCard: all of them, with the scan's own rows). The labels are owned by the request's onChoose,
// which lives as long as the list.
ListRequest pluginList(ScreenHost& h, const PickRef& pick, int card, std::function<void()> onBack)
{
    const auto* view = h.viewAs<PluginSelectView>("plugin.select");
    auto labels = std::make_shared<std::vector<std::string>>();
    const std::size_t n = view != nullptr ? view->plugins.size() : 0;
    labels->reserve(3 * n + 1); // the items view them: never moved
    ListRequest req;
    req.title = card == kNoCard ? std::string_view("SELECT PLUGIN") : kCardSpecs[card].listTitle;
    req.width = layout::pluginPopupW;
    req.fitDetail = true;
    req.items.push_back({"NONE", {}, {}, -1});
    req.current = pick->current >= 0 ? -1 : 0;
    for (std::size_t i = 0; i < n; ++i)
    {
        const auto& p = view->plugins[i];
        if (card >= 0 && card < kPluginCategories && static_cast<int>(p.category) != card)
            continue;
        if (static_cast<int>(i) == pick->current)
            req.current = static_cast<int>(req.items.size());
        const std::size_t text = labels->size();
        labels->push_back(pluginLabel(p.id, p.name, p.vendor));
        labels->push_back(pluginDetail(p.version, {}));
        labels->emplace_back(p.description);
        req.items.push_back(
            {(*labels)[text], {}, {}, static_cast<int>(i), true, (*labels)[text + 1], false, (*labels)[text + 2]});
    }
    if (view == nullptr)
        req.items.push_back({"NO PLUG-IN HOST", {}, {}, -2, false});
    else if (view->scanning)
        req.items.push_back({"SCANNING FOR PLUG-INS\xE2\x80\xA6", {}, {}, -2, false});
    else if (n == 0)
    {
        labels->push_back("NO PLUG-INS IN " + std::string(view->folder.empty() ? "Plugins/" : view->folder));
        req.items.push_back({labels->back(), {}, {}, -2, false});
    }
    // A category is opened for one of its plug-ins: it opens on the first of them unless the track's is there.
    if (card != kNoCard && req.current <= 0 && req.items.size() > 1)
        req.focus = 1;
    req.onChoose = [&h, labels, pick](int, const ListItem& it)
    {
        if (it.value >= -1)
            h.command({"plugin.select", pick->scene0, pick->track0, it.value});
    };
    req.onBack = std::move(onBack);
    return req;
}

// The categories, opening on the one of the track's plug-in, or on `focus` (the card BACK returned from).
GridRequest categoryGrid(ScreenHost& h, const PickRef& pick, int focus = -1)
{
    const auto* view = h.viewAs<PluginSelectView>("plugin.select");
    const auto counts = countsOf(view);
    GridRequest r;
    r.title = "SELECT PLUGIN";
    for (int c = 0; c < kCards; ++c)
        r.items.push_back({kCardSpecs[c].label, kCardSpecs[c].icon, counts[static_cast<std::size_t>(c)] > 0});
    if (view != nullptr && pick->current >= 0 && pick->current < static_cast<int>(view->plugins.size()))
        r.current = static_cast<int>(view->plugins[static_cast<std::size_t>(pick->current)].category);
    r.focus = focus;
    r.hint = "Turn to move \xC2\xB7 push or tap to open \xC2\xB7 BACK cancels";
    r.drawCell = [pick, counts](DrawList& dl, const GridCell& c)
    {
        FixedText<24> caption;
        if (c.item >= 0 && c.item < kCards)
            pluginCount(caption, counts[static_cast<std::size_t>(c.item)]);
        drawPickerCell(dl, c, kNoteX, pick->note, caption.view());
    };
    r.onChoose = [&h, pick](int card)
    {
        if (card >= 0 && card < kCards)
            h.showList(pluginList(h, pick, card, [&h, pick, card] { h.showGrid(categoryGrid(h, pick, card)); }));
    };
    return r;
}

// The picker as the view gives it now: the categories when there are two or more and the scan is done, else the list.
std::unique_ptr<PopupWidget> picker(ScreenHost& h)
{
    const auto* view = h.viewAs<PluginSelectView>("plugin.select");
    const auto counts = countsOf(view);
    const auto used = std::count_if(counts.begin(), counts.begin() + kPluginCategories, [](int n) { return n > 0; });
    const auto pick = pickFor(h);
    if (used > 1 && ! view->scanning)
        return std::make_unique<GridPopup>(categoryGrid(h, pick));
    return std::make_unique<ListPopup>(pluginList(h, pick, kNoCard, {}));
}

std::unique_ptr<PopupWidget> makeSelectPlugin(const PopupSpec&, ScreenHost& h)
{
    h.command({"plugin.scan"});
    const auto scanning = [&h]
    {
        const auto* v = h.viewAs<PluginSelectView>("plugin.select");
        return v != nullptr && v->scanning;
    };
    if (! scanning())
        return picker(h);
    return std::make_unique<ScanList>([&h] { return picker(h); }, scanning);
}
} // namespace

void registerPluginSelect(PopupRegistry& r)
{
    r.add({.kind = PopupSpec::Kind::List, .id = "plugin.select", .title = "SELECT PLUGIN", .create = &makeSelectPlugin});
}
} // namespace gui::popups
