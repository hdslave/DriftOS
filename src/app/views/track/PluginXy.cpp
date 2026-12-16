#include "app/views/track/PluginFx.h"
#include "app/PluginHost.h"
#include "app/views/track/TrackShared.h"

#include "domain/FxEdits.h"
#include "model/Project.h"
#include "plugin/clap/RemoteControls.h"
#include "plugin/lv2/Metadata.h"

#include <algorithm>
#include <cmath>

namespace app::track
{
namespace
{
bool assignable(const plugin::clap::ParamInfo* p)
{
    return p && ! p->hidden() && ! p->readOnly() && std::isfinite(p->minValue) &&
           std::isfinite(p->maxValue) && p->maxValue > p->minValue;
}

std::string_view portSymbol(const plugin::lv2::Description& desc, std::uint32_t id)
{
    const auto it = std::ranges::lower_bound(desc.ports, id, {}, &plugin::lv2::Port::index);
    if (it != desc.ports.end() && it->index == id && it->input && it->type == plugin::lv2::PortType::Control)
        return it->symbol;
    return {};
}

// CLAP's ID is persistent. An LV2 control's symbol is persistent even when a new bundle renumbers it.
// Projects saved before symbols were recorded keep using their numeric assignments.
std::array<std::uint32_t, 2> currentIds(const plugin::clap::Instance& inst, const model::PluginFx& fx)
{
    auto ids = fx.xyParams;
    const auto* desc = inst.lv2Description();
    if (! desc || fx.xySymbols.empty())
        return ids;
    for (std::size_t i = 0; i < ids.size(); ++i)
    {
        const auto symbol = fx.xySymbol(i);
        if (symbol.empty() || symbol == portSymbol(*desc, ids[i]))
            continue;
        const auto it = std::ranges::find_if(desc->ports, [symbol](const plugin::lv2::Port& port) {
            return port.input && port.type == plugin::lv2::PortType::Control && port.symbol == symbol;
        });
        ids[i] = it != desc->ports.end() ? it->index : CLAP_INVALID_ID;
    }
    return ids;
}

}

plugin::clap::Instance* PluginFx::xyInstance(XyTarget t, bool requireSelected) const
{
    if (! base::validFxSlot(t.slot))
        return nullptr;
    const auto slot = static_cast<base::FxSlot>(t.slot);
    if (requireSelected && (sh_.scene() != t.scene ||
        (base::insertFxUnit(slot) >= 0 && sh_.track() != t.track) ||
        (sh_.ctx.host && sh_.ctx.host->state().rackSlot != slot)))
        return nullptr;
    const auto l = live(t.slot, t.scene, t.track);
    return l.generation == t.generation ? l.instance : nullptr;
}

std::uint64_t PluginFx::revision(XyTarget t) const
{
    const auto* inst = xyInstance(t);
    if (! inst)
        return 0;
    const auto& fx = domain::fxSlotOf(sh_.project(), t.slot, t.scene, t.track).plugin;
    const auto ids = currentIds(*inst, fx);
    const std::uint64_t axes = (static_cast<std::uint64_t>(ids[0]) << 32) | ids[1];
    const auto missing = static_cast<std::uint64_t>(ids[0] == CLAP_INVALID_ID && ! fx.xySymbol(0).empty()) |
                         (static_cast<std::uint64_t>(ids[1] == CLAP_INVALID_ID && ! fx.xySymbol(1).empty()) << 1);
    return axes ^ (0x9e3779b97f4a7c15ULL * (inst->paramsChanged() + 1ULL)) ^ missing;
}

gui::screens::PluginXyState PluginFx::read(XyTarget t) const
{
    gui::screens::PluginXyState out;
    const auto* inst = xyInstance(t);
    if (! inst)
        return out;
    out.plugin = inst->info().name.empty() ? inst->info().id : inst->info().name;
    const auto& fx = domain::fxSlotOf(sh_.project(), t.slot, t.scene, t.track).plugin;
    const auto ids = currentIds(*inst, fx);
    for (std::size_t i = 0; i < ids.size(); ++i)
    {
        auto& axis = out.axes[i];
        axis.id = ids[i];
        const auto* p = inst->param(axis.id);
        if (! assignable(p))
        {
            axis.unavailable = fx.xyParams[i] != CLAP_INVALID_ID || ! fx.xySymbol(i).empty();
            axis.id = CLAP_INVALID_ID;
            continue;
        }
        axis.name = p->name.empty() ? std::string_view{"Parameter"} : std::string_view{p->name};
        const double v = inst->value(p->id);
        axis.position = std::isfinite(v) ? static_cast<float>(std::clamp((v - p->minValue) /
            (p->maxValue - p->minValue), 0.0, 1.0)) : 0.5f;
        axis.value = inst->valueText(p->id, v);
    }
    return out;
}

std::vector<gui::screens::PluginXyChoice> PluginFx::choices(XyTarget t) const
{
    std::vector<gui::screens::PluginXyChoice> out;
    if (const auto* inst = xyInstance(t))
        for (const auto& p : inst->params())
            if (assignable(&p))
                out.push_back({p.id, p.name.empty() ? "Parameter " + std::to_string(p.id) : p.name, p.module});
    return out;
}

bool PluginFx::assign(XyTarget t, int axis, std::uint32_t id)
{
    const auto* inst = xyInstance(t);
    if (! inst || axis < 0 || axis > 1)
        return false;
    const auto& fx = domain::fxSlotOf(sh_.project(), t.slot, t.scene, t.track).plugin;
    if (id != CLAP_INVALID_ID && (! assignable(inst->param(id)) || currentIds(*inst, fx)[1 - axis] == id))
        return false;
    endPadGesture();
    const auto* desc = inst->lv2Description();
    const auto symbol = desc && id != CLAP_INVALID_ID ? portSymbol(*desc, id) : std::string_view{};
    return domain::assignFxPluginAxis(sh_.bus(), t.slot, t.scene, t.track, axis, id, symbol);
}

void PluginFx::endPadGesture()
{
    const auto t = padGesture_.target;
    if (base::validFxSlot(t.slot) && sh_.ctx.plugins)
    {
        auto& slots = sh_.ctx.plugins->fx();
        const int e = domain::fxEngineSlot(t.slot, t.track);
        if (slots.generation(t.scene, e) == t.generation)
            if (auto* controls = slots.controls(t.scene, e))
                controls->releasePad();
    }
    padGesture_ = {};
}

void PluginFx::touchPad(XyTarget t, int phase, float x, float y)
{
    auto* inst = xyInstance(t);
    if (! inst || ! std::isfinite(x) || ! std::isfinite(y))
    {
        if (t == padGesture_.target)
            endPadGesture();
        return;
    }
    const auto& fx = domain::fxSlotOf(sh_.project(), t.slot, t.scene, t.track).plugin;
    auto ids = currentIds(*inst, fx);
    for (auto& id : ids)
        if (! assignable(inst->param(id)))
            id = CLAP_INVALID_ID;
    if (ids[0] == ids[1])
        ids[1] = CLAP_INVALID_ID;
    if (phase == 0)
    {
        endPadGesture();
        padGesture_ = {t, ids, touchOrigin()};
    }
    if (padGesture_.target != t)
        return;
    if (padGesture_.ids != ids || touchInterrupted(padGesture_.origin))
    {
        endPadGesture();
        return;
    }
    const std::array<float, 2> norm{x, y};
    std::array<double, 2> values{};
    for (std::size_t i = 0; i < ids.size(); ++i)
        if (const auto* p = inst->param(ids[i]))
        {
            values[i] = std::lerp(p->minValue, p->maxValue, std::clamp(static_cast<double>(norm[i]), 0.0, 1.0));
            if (p->stepped())
                values[i] = std::round(values[i]);
        }
    auto* controls = live(t.slot, t.scene, t.track).controls;
    if (controls)
        controls->movePad(ids, values);
    if (phase == 2)
        endPadGesture();
}
} // namespace app::track
