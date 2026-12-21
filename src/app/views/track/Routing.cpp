// A single owner for the quick controls and both views in Automation. All resolution and edits are on the UI thread.
#include "app/views/track/FxKeys.h"
#include "app/views/track/PluginFx.h"
#include "app/views/track/PluginParam.h"
#include "app/views/track/TrackShared.h"
#include "base/FxSlot.h"
#include "domain/ModelSlots.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/motion/MatrixView.h"
#include "gui/screens/plugin/PluginKnobs.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

namespace app::track
{
namespace
{
using namespace gui::screens;
using Link = model::ModLink;
using Lfo = model::Lfo;
constexpr std::array<int, 4> legacySource{1, 1, 2, 0};
constexpr std::array depths{&Lfo::depth, &Lfo::depth2, &Lfo::envelopeDepth, &Lfo::aftertouchDepth};
constexpr std::array<const char*, 4> lists{"lfo.targets", "lfo.targets2", "lfo.envelopeTargets",
                                           "lfo.aftertouchTargets"};

std::string address(const Link& link)
{
    if (link.pluginId.empty())
        return link.key;
    return std::to_string(link.insert) + "/" + std::to_string(link.pluginId.size()) + "/" + link.pluginId + "/" +
           (link.symbol.empty() ? std::to_string(link.paramId) : link.symbol);
}

std::string number(float v)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.2f", static_cast<double>(v));
    return buf;
}

Link legacy(const Lfo& l, unsigned n)
{
    Link a;
    a.source = legacySource[n];
    a.key = l.*model::kTrackModDestinations[n];
    a.depth = l.*depths[n];
    a.enabled = ! (l.mutedRoutes & (1 << n));
    a.via = n == 0 ? l.via : n == 1 ? l.via2 : -1;
    return a;
}

struct Binding
{
    Link link;
    int slot = -1, extra = -1;
};

struct Routing final : QuickRoutes, MatrixView
{
    explicit Routing(Shared& s) : sh(s) {}
    Shared& sh;
    mutable std::vector<MatrixRow> data;
    mutable std::vector<Binding> bindings;
    const model::Scene& scene() const { return sh.project().scenes[static_cast<unsigned>(sh.scene())]; }
    const Lfo& lfo() const { return scene().tracks[static_cast<unsigned>(sh.track())].lfo; }

    bool eligible(unsigned slot, params::ParamId id, std::string* label = nullptr) const
    {
        const auto* view = sh.ctx.host->viewAs<LfoTargetsView>(lists[slot]);
        if (view)
            for (const auto& target : view->targets)
                if (target.id == static_cast<int>(id))
                {
                    if (label)
                        *label = target.name;
                    return true;
                }
        return false;
    }

    bool room(const Link& target) const
    {
        const auto& links = lfo().links;
        unsigned count = 0;
        for (auto i = links.begin(); i != links.end(); ++i)
        {
            if (i->sameTarget(target))
                return true;
            if (std::none_of(links.begin(), i, [&](const auto& a) { return i->sameTarget(a); }))
                ++count;
        }
        return count < base::kMatrixTargets;
    }

    void save(Lfo next, std::string_view label, int gesture = -1) const
    {
        if (next == lfo())
            return;
        sh.bus().execute(edit::makeSetValue(label, domain::modRouting(sh.scene(), sh.track()), std::move(next),
                                            gesture < 0 ? edit::Coalesce::No : edit::Coalesce::Yes,
                                            static_cast<std::uint64_t>(gesture + 100)));
    }

    // Keep the original slots addressable from LFO SET, including old duplicate destinations.
    void change(Binding b, Action action, int value) const
    {
        auto next = lfo();
        auto& a = b.link;
        int gesture = -1;
        const int index = b.slot >= 0 ? b.slot : 4 + b.extra;
        if (action == Depth)
        {
            a.depth = value;
            gesture = index;
        }
        else if (action == Mute)
            a.enabled = ! a.enabled;
        else if (action == Via)
            a.via = a.via >= 0 ? -1 : 100;
        else if (action == ViaAmount)
        {
            a.via = std::clamp(value, 0, 100);
            gesture = index + 64;
        }
        if (b.slot >= 0)
        {
            const auto n = static_cast<unsigned>(b.slot);
            if (action == Details)
                (next.*model::kTrackModDestinations[n]).clear();
            else
            {
                next.*model::kTrackModDestinations[n] = a.key;
                next.*depths[n] = a.depth;
            }
            if (a.enabled || action == Details)
                next.mutedRoutes &= ~(1 << n);
            else
                next.mutedRoutes |= 1 << n;
            if (n < 2)
                (n == 0 ? next.via : next.via2) = action == Details ? -1 : a.via;
        }
        else if (b.extra >= 0 && static_cast<unsigned>(b.extra) < next.links.size())
        {
            if (action == Details)
                next.links.erase(next.links.begin() + b.extra);
            else
                next.links[static_cast<unsigned>(b.extra)] = a;
        }
        else if (action != Details && room(a))
        {
            next.links.push_back(a);
            gesture = -1;
        }
        else
            return;
        save(std::move(next), action == Details ? "UNLINK" : "MOD MATRIX", gesture);
    }

    Result route(std::string_view key, bool pressure, int delta) const override
    {
        return editRoute(key, pressure, delta, false);
    }

    void unlink(std::string_view key, bool pressure) const override
    {
        editRoute(key, pressure, 0, true);
    }

    Result editRoute(std::string_view key, bool pressure, int delta, bool removeLink) const
    {
        if (! sh.ctx.host || ! sh.ctx.state())
            return {};
        const auto& l = lfo();
        Binding b;
        auto& a = b.link;
        a.source = pressure ? 0 : 1;
        int slot = -1, control = -1;
        const bool instrument = PluginKnobs::isKey(key);
        const params::ParamSpec* spec = nullptr;
        if (instrument || PluginFx::parse(key, slot, control))
        {
            a.insert = instrument ? -1 : base::insertFxUnit(static_cast<base::FxSlot>(slot));
            if (! instrument && a.insert < 0)
                return {};
            auto* inst = livePlugin(sh.ctx, sh.scene(), sh.track(), slot);
            if (! inst)
                return {};
            bool fine = false;
            std::string_view group;
            const auto* p = visibleControl(sh, *inst, slot, instrument ? key.back() - '1' : control, group, fine);
            if (! assignable(p) || p->stepped())
                return {};
            a.pluginId = inst->info().id;
            if (const auto* desc = inst->lv2Description())
            {
                a.symbol = portSymbol(*desc, p->id);
                if (a.symbol.empty())
                    return {};
            }
            else
                a.paramId = p->id;
            a.low = p->minValue;
            a.high = p->maxValue;
            a.device = inst->info().name;
            a.name = p->name;
            a.group = group.empty() ? std::string_view(p->module) : group;
        }
        else
        {
            spec = params::find(key);
            if (! spec && sh.fx)
            {
                slot = sh.fx->slotOf(key);
                const int unit = base::validFxSlot(slot) ? base::insertFxUnit(static_cast<base::FxSlot>(slot)) : -1;
                const int k = sh.fx->knobOf(key);
                if (unit >= 0 && k >= 0 && k < base::kKnobs)
                    spec = &params::spec(params::fxParamId(unit, k));
            }
            if (! spec || ! spec->has(params::kLfoTarget) || spec->scope != params::ParamScope::Track ||
                ! eligible(pressure ? 3 : 0, spec->id))
                return {};
            a.key = spec->key;
            for (unsigned n = 0; n < 4; ++n)
                if (legacySource[n] == a.source && l.*model::kTrackModDestinations[n] == a.key)
                {
                    b.slot = static_cast<int>(n);
                    a = legacy(l, n);
                    break;
                }
        }
        if (b.slot < 0)
            for (unsigned n = 0; n < l.links.size(); ++n)
                if (l.links[n].source == a.source && l.links[n].sameTarget(a))
                {
                    if (! removeLink && ! spec && (a.low != l.links[n].low || a.high != l.links[n].high))
                        return {};
                    b.extra = static_cast<int>(n);
                    a = l.links[n];
                    break;
                }
        const bool linked = b.slot >= 0 || b.extra >= 0;
        if (removeLink)
        {
            if (! linked)
                return {Free};
            auto next = l;
            for (unsigned n = 0; n < model::kTrackModDestinations.size(); ++n)
                if (! a.key.empty() && legacySource[n] == a.source && next.*model::kTrackModDestinations[n] == a.key)
                {
                    (next.*model::kTrackModDestinations[n]).clear();
                    next.mutedRoutes &= ~(1 << n);
                    if (n < 2)
                        (n == 0 ? next.via : next.via2) = -1;
                }
            std::erase_if(next.links, [&](const auto& link) { return link.source == a.source && link.sameTarget(a); });
            save(std::move(next), "UNLINK");
            return {Free};
        }
        if (! linked && spec)
        {
            if (pressure && l.aftertouchDestination.empty())
                b.slot = 3;
            else if (! pressure && l.destination.empty() && delta >= 0)
                b.slot = 0;
            else if (! pressure && l.destination2.empty() && eligible(1, spec->id))
                b.slot = 1;
            else if (params::isStepLfoTarget(spec->id) || (! pressure && ! eligible(1, spec->id)))
                return {Full};
        }
        if (! linked && b.slot < 0 && ! room(a))
            return {Full};
        const int lo = b.slot == 0 ? 0 : b.slot < 0 ? -100 : -64;
        const int hi = b.slot == 0 ? 127 : b.slot < 0 ? 100 : 63;
        a.depth = std::clamp(a.depth, lo, hi);
        const int amount = std::clamp(a.depth + delta, lo, hi);
        if (delta && amount != a.depth)
        {
            const bool muted = ! a.enabled;
            change(std::move(b), Depth, amount);
            return {Linked, amount, muted, lo, hi};
        }
        return {linked ? Linked : Free, a.depth, ! a.enabled, lo, hi};
    }

    std::span<const MatrixRow> rows() const override;
    void edit(std::string id, Action action, int value) const override;
};

std::span<const MatrixRow> Routing::rows() const
{
    data.clear();
    bindings.clear();
    const auto& l = lfo();
    const auto& project = sh.project();
    const auto& clips = scene().patterns[static_cast<unsigned>(sh.pattern())].pluginClips;
    auto append = [&](Binding b, std::string id, bool readOnly = false) -> MatrixRow&
    {
        auto& a = b.link;
        auto& row = data.emplace_back();
        row.target = address(a);
        row.id = row.target + "|" + std::move(id);
        row.source = a.source;
        row.amount = a.depth;
        row.via = a.source == 1 ? std::clamp(a.via, -1, 100) : -1;
        row.readOnly = readOnly;
        row.muted = ! a.enabled;
        row.canScale = a.source == 1;
        if (b.slot >= 0)
        {
            row.low = b.slot == 0 ? 0 : -64;
            row.high = b.slot == 0 ? 127 : 63;
        }
        row.amount = std::clamp(row.amount, row.low, row.high);
        const int percent = QuickRoutes::percent(row.amount, row.low, row.high);
        row.label = (percent >= 0 ? "+" : "") + std::to_string(percent) + "%";
        if (a.pluginId.empty())
        {
            row.path = row.name = a.key;
            row.device = "TRACK";
            if (const auto* spec = params::find(a.key))
            {
                row.name = spec->label;
                row.device = spec->group;
                const int unit = params::fxParamUnit(spec->id);
                if (unit >= 0)
                    row.device = "FX" + std::to_string(unit + 1);
                const bool step = params::isStepLfoTarget(spec->id);
                row.canScale &= ! step;
                if (! step && eligible(1, spec->id))
                    row.eligible |= 2;
                if (eligible(3, spec->id))
                    row.eligible |= 1 | 4 | 8;
                if (! readOnly)
                    row.available = eligible(b.slot >= 0     ? static_cast<unsigned>(b.slot)
                                             : a.source == 1 ? 1u
                                                             : 3u,
                                             spec->id, spec->group == "FX" ? &row.name : nullptr);
                if (sh.ctx.host->values().spec(a.key))
                {
                    const auto scope = sh.ctx.state()->trackScope();
                    auto& values = sh.ctx.host->values();
                    const float base = values.get(a.key, scope);
                    float now = base;
                    values.liveOf(a.key, scope, now);
                    row.base = number(base);
                    row.now = number(now);
                }
            }
            else
                row.available = readOnly;
        }
        else
        {
            auto* inst = a.insert < -1 || a.insert >= base::kInsertsPerTrack
                             ? nullptr
                             : livePlugin(sh.ctx, sh.scene(), sh.track(),
                                          a.insert < 0 ? -1 : static_cast<int>(base::insertFxSlot(a.insert)));
            row.name = a.name.empty() ? (a.symbol.empty() ? "ID " + std::to_string(a.paramId) : a.symbol) : a.name;
            row.device = a.device.empty() ? a.pluginId : a.device;
            row.available = false;
            if (inst && inst->info().id == a.pluginId)
            {
                const auto idNow = inst->lv2Description() ? portId(*inst->lv2Description(), a.symbol) : a.paramId;
                const auto* p = inst->param(idNow);
                if (assignable(p) && (readOnly || (p->minValue == a.low && p->maxValue == a.high)))
                {
                    row.available = true;
                    row.name = a.name = p->name;
                    row.device = a.device = inst->info().name;
                    a.low = p->minValue;
                    a.high = p->maxValue;
                    if (! p->stepped())
                        row.eligible = 15;
                    else if (! readOnly && a.source >= 0)
                        row.available = false;
                    row.base = inst->valueText(idNow, inst->value(idNow));
                    row.now = inst->valueText(idNow, inst->effectiveValue(idNow));
                }
            }
            if (a.insert >= 0)
                row.device = "FX" + std::to_string(a.insert + 1) + " " + row.device;
            row.path = row.device + " / " + (a.group.empty() ? "" : a.group + " / ") + row.name;
            int n = 0;
            for (const auto& c : clips)
                if (c.track == sh.track())
                {
                    if (c.pluginId == a.pluginId && c.insert == a.insert && c.paramId == a.paramId &&
                        c.symbol == a.symbol)
                    {
                        row.clip = n;
                        row.locks = static_cast<int>(c.points.size());
                        break;
                    }
                    ++n;
                }
        }
        if (a.source == 1 && l.bypass)
        {
            row.bypassed = true;
            row.detail = "LFO BYPASSED";
        }
        if (! row.available)
            row.detail = "OFFLINE";
        bindings.push_back(std::move(b));
        return row;
    };

    for (unsigned i = 0; i < 4; ++i)
        if (! (l.*model::kTrackModDestinations[i]).empty())
            append({legacy(l, i), static_cast<int>(i)}, "legacy" + std::to_string(i));
    for (unsigned i = 0; i < l.links.size(); ++i)
    {
        const auto& a = l.links[i];
        if (a.source >= 0 && a.source < 4)
            append({a, -1, static_cast<int>(i)}, "mod" + std::to_string(a.source));
    }
    for (const auto& m : project.midiLearn)
    {
        if (m.track >= 0 && m.track != sh.track())
            continue;
        Link a;
        a.source = 4;
        if (! m.pluginId.empty())
        {
            a.pluginId = m.pluginId;
            if (m.param != "plugin")
            {
                for (int unit = 0; unit < base::kInsertsPerTrack; ++unit)
                    if (m.param == std::string(base::effectSlotPrefix(base::insertFxSlot(unit))) + ".plugin")
                        a.insert = unit;
                if (a.insert < 0)
                    continue;
            }
            if (a.pluginId.starts_with("lv2:"))
                a.symbol = m.pluginParam;
            else
            {
                const char* end = m.pluginParam.data() + m.pluginParam.size();
                const auto result = std::from_chars(m.pluginParam.data(), end, a.paramId);
                if (result.ec != std::errc{} || result.ptr != end)
                    continue;
            }
        }
        else
        {
            a.key = m.param;
            const auto* spec = params::find(a.key);
            if (m.track < 0 && (! spec || spec->scope != params::ParamScope::Track))
                continue;
        }
        auto& row =
            append({a}, "cc" + std::to_string(m.channel) + "/" + std::to_string(m.controller) + "/" + m.port, true);
        row.label = "CC " + std::to_string(m.controller);
        row.detail = "CH " + std::to_string(m.channel) + " " + (m.port.empty() ? "ANY" : m.port);
    }
    for (int bank = 0; bank <= model::kAftertouchMappings; ++bank)
    {
        const bool pad = bank == model::kAftertouchMappings;
        if (pad && (! l.useAftertouchMappings ||
                    scene().tracks[static_cast<unsigned>(sh.track())].type != model::TrackType::Sample))
            continue;
        int index = 0;
        for (const auto& item : project.ribbon.mappings(bank))
        {
            ++index;
            if (item.target.empty())
                continue;
            Link a;
            a.key = item.target;
            a.source = pad ? 0 : 5;
            a.enabled = ! item.disabled;
            auto& row = append({a}, "bank" + std::to_string(bank) + "/" + std::to_string(index), true);
            row.label = pad ? "BANK" : "USER " + std::to_string(bank + 1);
            row.detail = "SLOT " + std::to_string(index);
        }
    }
    for (const auto& c : clips)
        if (c.track == sh.track())
        {
            Link a;
            a.source = -1;
            a.pluginId = c.pluginId;
            a.device = c.device;
            a.group = c.group;
            a.name = c.name;
            a.symbol = c.symbol;
            a.paramId = c.paramId;
            a.insert = c.insert;
            a.low = c.low;
            a.high = c.high;
            if (std::ranges::none_of(bindings, [&](const auto& b) { return b.link.sameTarget(a); }))
                append({a}, "clip");
        }
    return data;
}

void Routing::edit(std::string id, Action action, int value) const
{
    if (action == Undo)
    {
        sh.bus().undo();
        return;
    }
    rows();
    const auto it = std::ranges::find(data, id, &MatrixRow::id);
    if (it == data.end())
        return;
    const MatrixRow row = *it;
    auto b = bindings[static_cast<unsigned>(it - data.begin())];
    if (action != Add && action != Details)
    {
        if (row.readOnly || row.source < 0 || ((action == Via || action == ViaAmount) && ! row.canScale))
            return;
        change(b, action, action == Depth ? std::clamp(value, row.low, row.high) : value);
        return;
    }

    const bool add = action == Add;
    if (add)
    {
        if (value < 0 || value >= 4 || ! (row.eligible & (1u << value)) ||
            std::ranges::any_of(
                data, [&](const auto& other) { return other.target == row.target && other.source == value; }))
            return;
        if (! room(b.link))
        {
            sh.toast("MATRIX FULL");
            return;
        }
        b.extra = b.slot = -1;
        b.link.source = value;
        b.link.depth = 20;
        b.link.via = -1;
        b.link.enabled = true;
    }
    const bool removable = ! row.readOnly && row.source >= 0;
    const auto generation = sh.bus().generation();
    const int sc = sh.scene(), tr = sh.track();
    const auto valid = [this, generation, sc, tr, previous = lfo()]
    { return sh.bus().generation() == generation && sc == sh.scene() && tr == sh.track() && lfo() == previous; };
    const auto source = b.link.source >= 0 ? kMatrixNames[static_cast<unsigned>(b.link.source)] : "CLIP";
    const std::string title = std::string(source) + "  /  " + row.name;
    gui::MessageRequest m;
    m.title = add ? "ADD LINK" : title;
    m.lines.push_back(row.path);
    m.defaultButton = 0;
    if (add)
    {
        m.lines.push_back(title + "   +20%");
        m.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"ADD LINK", gui::ButtonStyle::Plain}};
        m.onResult = [this, valid, b](int button)
        {
            if (button == 1 && valid())
                change(b, Add, 0);
        };
    }
    else
    {
        if (! row.base.empty())
            m.lines.push_back("Base " + row.base + "     Now " + row.now);
        std::string links;
        for (const auto& other : data)
            if (other.target == row.target && other.source >= 0)
            {
                if (! links.empty())
                    links += "    ";
                links += std::string(kMatrixNames[static_cast<unsigned>(other.source)]) + " " + other.label;
                if (other.muted)
                    links += " OFF";
            }
        if (! links.empty())
            m.lines.push_back(links);
        if (row.locks)
            m.lines.push_back(std::to_string(row.locks) + " locks in this pattern");
        if (! row.detail.empty())
            m.lines.push_back(row.detail);
        if (row.readOnly)
            m.lines.push_back(row.source == 4 ? "Edit with MIDI Learn" : "Edit in the mapping settings");
        m.buttons = {{"CLOSE", gui::ButtonStyle::Plain}};
        if (removable)
        {
            m.buttons.push_back({"UNLINK", gui::ButtonStyle::Destructive});
            m.onResult = [this, valid, b, title, path = row.path](int button)
            {
                if (button != 1 || ! valid())
                    return;
                gui::MessageRequest confirm;
                confirm.title = "UNLINK";
                confirm.lines = {title, path, "Keep all other links and step locks."};
                confirm.defaultButton = 0;
                confirm.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"UNLINK", gui::ButtonStyle::Destructive}};
                confirm.onResult = [this, valid, b](int answer)
                {
                    if (answer == 1 && valid())
                        change(b, Details, 0);
                };
                sh.ctx.host->showMessage(std::move(confirm));
            };
        }
    }
    sh.ctx.host->showMessage(std::move(m));
}
} // namespace

void registerRouting(UiRouter& r, Shared& sh)
{
    auto routing = std::make_shared<Routing>(sh);
    r.addView("mod.quick", [routing] { return static_cast<const QuickRoutes*>(routing.get()); });
    r.addView("mod.matrix", [routing] { return static_cast<const MatrixView*>(routing.get()); });
}
} // namespace app::track
