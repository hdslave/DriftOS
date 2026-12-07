// FX1 / FX2 and the bus FX panel (effects/Commands.md, popups/Commands.md): view "fx.slots" (the selected track's
// inserts and the scene's SEND / MASTER), view "fx.select" (the SELECT FX lists), the commands fx.toggleBypass,
// fx.setMode, fx.select over domain/FxEdits, and a parameter layer for the effects' knob and option keys
// ("fx1.delay.time", "fx1.delay.time.div" while SYNC is on, "send.reverb.type1" …; fx::registerEffect's ids in v1):
// values from the model's slot when it holds that effect, written through domain/FxEdits; insert knobs lock through
// the FX lock slots (Fx1P1 … Fx2P6) of the current pattern. The panel's visual: command fx.meter picks the slot the
// engine meters (FxMeteredSlot), view "fx.live" reads its peaks / telemetry back from the engine's UiFeed. PLUGIN slots
// (SELECT EFFECT PLUGIN, the plug-in's knobs, page and EDITOR): app/views/track/PluginFx.h.
#include "app/EngineHost.h"
#include "app/FxPresetSource.h"
#include "app/PluginHost.h"
#include "app/views/track/FxKeys.h"
#include "app/views/track/PluginFx.h"
#include "app/views/track/TrackShared.h"

#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxModel.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Plugin.h"
#include "gui/core/UiState.h"
#include "gui/popups/FxSelectView.h"
#include "gui/screens/effects/FxView.h"
#include "gui/widgets/EffectIcon.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace app::track
{
namespace
{
using gui::screens::FxOptionView;
using gui::screens::FxSlotView;

constexpr int kSlots = base::kFxSlotCount;

std::string_view effectName(const fx::EffectDescriptor& d, int kind) noexcept
{
    return kind != 0 && d.id == "delay" ? "TRACK DELAY" : d.name;
}

struct EffectsPart : std::enable_shared_from_this<EffectsPart>
{
    explicit EffectsPart(Shared& s) : sh(s), keys(sh), plugins(sh) {}
    Shared& sh;
    FxKeys keys;
    PluginFx plugins;
    gui::screens::FxSlotsView slots;
    gui::FixedText<48> analogOwnerText;
    gui::popups::FxSelectView select;
    // SELECT FX lists per slot kind (insert, send, master): NONE, built-in effects in catalog order, PLUGIN.
    std::array<std::vector<const fx::EffectDescriptor*>, 3> lists;
    std::array<std::vector<gui::popups::FxChoice>, 3> choices;
    gui::popups::FxSlot busPage = gui::popups::FxSlot::Send;
    gui::screens::FxLiveView live;
    // PRESETS of the FX slots (FxPresetSource; a PLUGIN slot's through the plug-in's source).
    std::array<std::unique_ptr<FxPresetSource>, kSlots> presetSources;
    gui::screens::FxPresetsView presetsView;
    int metered = -1; // the engine slot fx.meter asked for (engine::fxbank slot index), −1 = none

    static int kindOf(int slot) noexcept
    {
        const auto kind = static_cast<base::FxSlot>(slot);
        return base::insertFxUnit(kind) >= 0 ? 0 : (base::isFxSend(kind) ? 1 : 2);
    }
    static fx::SlotKind slotKind(int kind) noexcept
    {
        return kind == 0 ? fx::SlotKind::Insert : (kind == 1 ? fx::SlotKind::Send : fx::SlotKind::Master);
    }

    void buildLists()
    {
        const auto& reg = fx::EffectRegistry::builtin();
        for (int k = 0; k < 3; ++k)
        {
            auto& l = lists[static_cast<std::size_t>(k)];
            auto& c = choices[static_cast<std::size_t>(k)];
            l.clear();
            c.clear();
            l.push_back(nullptr); // NONE
            c.push_back({"NONE", "none", false});
            const auto order = fx::referenceOrder(slotKind(k));
            auto effects = fx::listFor(reg, slotKind(k));
            std::stable_partition(effects.begin(), effects.end(), [](const auto* d) { return ! fx::isPluginEffect(*d); });
            for (const auto* d : effects)
            {
                if (d == nullptr || d->id == "none" || engine::fxbank::effectTypeOf(d->id) == model::EffectType::Off)
                    continue; // the model cannot keep an effect without a model type (yet)
                l.push_back(d);
                const bool extension = d->id != "vpitch" && std::find(order.begin(), order.end(), d->id) == order.end();
                c.push_back({effectName(*d, k), gui::iconIdFor(d->id), extension, fx::isPluginEffect(*d)});
            }
        }
        select.insert = choices[0];
        select.send = choices[1];
        select.master = choices[2];
    }

    const fx::EffectDescriptor* descriptorOf(const model::EffectSlot& s) const noexcept
    {
        const auto id = engine::fxbank::effectIdOf(s.type);
        return id.empty() ? nullptr : fx::EffectRegistry::builtin().find(id);
    }

    void fillSlot(FxSlotView& v, int slot, int scene, int track)
    {
        v = {};
        const auto& s = domain::fxSlotOf(sh.project(), slot, scene, track);
        v.bypass = s.bypass;
        v.sync = s.sync;
        const auto* d = descriptorOf(s);
        if (d == nullptr)
            return;
        v.effect = d->id;
        v.name = effectName(*d, kindOf(slot));
        v.icon = gui::iconIdFor(d->id);
        if (fx::isPluginEffect(*d))
        {
            if (! s.plugin.name.empty())
                v.name = s.plugin.name;
            v.pluginMixKey = keys.knobKey(slot, *d, d->params[base::kKnobs - 1], false);
            v.shiftFine = plugins.columns(slot, v.pluginMixKey, v.columns, v.shiftColumns);
            return;
        }
        v.visual = d->visual;
        for (std::size_t n = 0; n < v.columns.size(); ++n)
        {
            v.columns[n] = keys.knobKey(slot, *d, d->params[n], s.sync);
            v.shiftColumns[n] = keys.knobKey(slot, *d, d->params[n + base::kKnobs], s.sync);
        }
        const int count = std::min<int>(static_cast<int>(d->options.size()), base::kKnobs);
        for (int i = 0; i < count; ++i)
        {
            auto& o = v.options[static_cast<std::size_t>(i)];
            o.key = keys.optionKey(slot, d->options[static_cast<std::size_t>(i)]);
            const auto* spec = keys.spec(o.key);
            if (spec == nullptr)
                continue;
            o.cell = i;
            o.control = spec->kind == gui::ColumnSpec::Kind::Bool ? FxOptionView::Control::Toggle
                        : spec->maxValue <= 3                     ? FxOptionView::Control::Segmented
                                                                  : FxOptionView::Control::Selector;
        }
        // UID-837: knob 6 (MIX) defaults to 0 and is 0 now.
        if (const auto* mix = keys.spec(v.columns[base::kKnobs - 1]))
        {
            const float now = keys.get(v.columns[base::kKnobs - 1], sh.ctx.state() ? sh.ctx.state()->trackScope() : 0);
            v.mixHint = keys.defaultOf(v.columns[base::kKnobs - 1]) == 0.0f && now == 0.0f && mix != nullptr;
        }
    }

    void fillAnalogStatus(int scene, int track)
    {
        const auto enabled = [](const FxSlotView& v) { return v.effect == "afsControl" && ! v.bypass; };
        if (sh.ctx.engine == nullptr || std::none_of(slots.slots.begin(), slots.slots.end(), enabled))
            return;
        const auto feed = sh.ctx.engine->feed();
        if (feed.blocks == 0)
            return;
        const int owner = feed.afsFx.slot;
        if (owner >= 0)
        {
            int ownerSlot, ownerTrack;
            domain::fxSlotOfEngine(owner, ownerSlot, ownerTrack);
            const auto tab = base::effectSlotTab(static_cast<base::FxSlot>(ownerSlot));
            analogOwnerText.format("CONTROLLED BY TRACK %d · %.*s", ownerTrack + 1, static_cast<int>(tab.size()),
                                   tab.data());
        }
        for (int s = 0; s < kSlots; ++s)
        {
            auto& v = slots.slots[static_cast<std::size_t>(s)];
            if (! enabled(v))
                continue;
            if (feed.scene != scene)
                v.status = "SCENE INACTIVE";
            else if (owner < 0)
                v.status = "CONTROLLER INACTIVE";
            else if (owner != domain::fxEngineSlot(s, track))
                v.status = analogOwnerText.view();
            else
                v.status = feed.afsLoop ? "CONTROLLING ANALOG FILTER" : "NO ANALOG LOOP";
        }
    }

    const gui::screens::FxSlotsView* fillSlots()
    {
        const int scene = sh.scene(), track = sh.track();
        std::uint32_t h = 2166136261u;
        for (int s = 0; s < kSlots; ++s)
        {
            fillSlot(slots.slots[static_cast<std::size_t>(s)], s, scene, track);
            const auto& m = domain::fxSlotOf(sh.project(), s, scene, track);
            h = (h ^ (static_cast<std::uint32_t>(m.type) << 1 | (m.sync ? 1u : 0u))) * 16777619u;
            if (m.type == model::EffectType::Plugin)
            {
                h = (h ^ static_cast<std::uint32_t>(std::hash<std::string_view>{}(m.plugin.id))) * 16777619u;
                h = (h ^ plugins.changes(s)) * 16777619u;
            }
        }
        fillAnalogStatus(scene, track);
        h = (h ^ static_cast<std::uint32_t>(scene << 4 | track)) * 16777619u;
        slots.changes = h;
        slots.mode =
            static_cast<gui::screens::FxMode>(sh.project().scenes[static_cast<std::size_t>(scene)].routing.fxMode);
        return &slots;
    }

    // fx.meter: a = FxSlot, b = scene, c = track (0-based). The engine meters one slot; the panel asks on every rebind.
    bool meter(const gui::UiCommand& c)
    {
        if (! base::validFxSlot(c.a))
            return false;
        const int index = domain::fxEngineSlot(c.a, c.c);
        if (sh.ctx.engine == nullptr)
            return false;
        if (index != metered &&
            sh.ctx.engine->bridge().control(engine::bridge::ControlId::FxMeteredSlot, static_cast<float>(index)))
            metered = index;
        return true;
    }

    const gui::screens::FxLiveView* fillLive()
    {
        live = {};
        if (sh.ctx.engine == nullptr || metered < 0)
            return nullptr;
        const auto feed = sh.ctx.engine->feed();
        if (feed.fx.meteredSlot != metered)
            return &live; // the engine has not switched yet
        live.valid = true;
        live.in = {feed.fx.inPeak, feed.fx.inPeak};
        live.out = {feed.fx.outPeak, feed.fx.outPeak};
        live.telemetry = {feed.fx.telemetry[0], feed.fx.telemetry[1]};
        live.triggerMask = feed.fx.triggerFlash;
        return &live;
    }

    const gui::screens::FxPresetsView* fillPresets()
    {
        for (int s = 0; s < kSlots; ++s)
        {
            auto& src = presetSources[static_cast<std::size_t>(s)];
            if (src == nullptr)
                src = std::make_unique<FxPresetSource>(
                    sh.bus(), sh.ctx.fxPresetsFolder, s,
                    [this](int& scene, int& track)
                    {
                        scene = sh.scene();
                        track = sh.track();
                    },
                    plugins.presets(s));
            presetsView.slots[static_cast<std::size_t>(s)] = src.get();
        }
        return &presetsView;
    }

    const gui::popups::FxSelectView* fillSelect()
    {
        if (choices[0].empty())
            buildLists();
        const int scene = sh.scene(), track = sh.track();
        for (int s = 0; s < kSlots; ++s)
        {
            const auto& l = lists[static_cast<std::size_t>(kindOf(s))];
            const auto* d = descriptorOf(domain::fxSlotOf(sh.project(), s, scene, track));
            const auto it = std::find(l.begin(), l.end(), d);
            select.current[static_cast<std::size_t>(s)] = it == l.end() ? -1 : static_cast<int>(it - l.begin());
        }
        select.busPage = busPage;
        return &select;
    }

    bool choose(const gui::UiCommand& c)
    {
        if (choices[0].empty())
            buildLists();
        if (! base::validFxSlot(c.a))
            return false;
        const int slot = c.a, scene = (c.b >> 4) & (base::kScenes - 1), track = c.b & (base::kTracks - 1);
        const auto& l = lists[static_cast<std::size_t>(kindOf(slot))];
        if (c.c < 0 || c.c >= static_cast<int>(l.size()))
            return false;
        const auto type = l[static_cast<std::size_t>(c.c)] == nullptr
                              ? model::EffectType::Off
                              : engine::fxbank::effectTypeOf(l[static_cast<std::size_t>(c.c)]->id);
        const auto& current = domain::fxSlotOf(sh.project(), slot, scene, track);
        if (auto* host = sh.ctx.plugins; host != nullptr && type == model::EffectType::Plugin &&
                                         current.type != type && ! current.plugin.id.empty())
            if (auto allowed = host->checkSelection(scene, false); ! allowed)
            {
                sh.toast(allowed.error().message);
                return false;
            }
        domain::selectFxType(sh.bus(), slot, scene, track, type);
        return true;
    }

    bool rackTarget(int scene, int track, std::uint64_t generation) const
    {
        return sh.ctx.host != nullptr && sh.scene() == scene && sh.track() == track &&
               sh.bus().generation() == generation;
    }

    bool showRack(base::FxScope scope = base::FxScope::Track)
    {
        auto* host = sh.ctx.host;
        if (host == nullptr)
            return false;
        const int scene = sh.scene(), track = sh.track();
        const auto generation = sh.bus().generation();
        const auto& t = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        const auto order = base::validInsertOrder(t.insertOrder);
        auto names = std::make_shared<std::array<std::string, base::kInsertsPerTrack>>();
        gui::ListRequest list;
        list.title = "DEVICE RACK";
        std::span<const base::FxSlot> bus;
        switch (scope)
        {
            case base::FxScope::Rack: list.title = "SCENE RACK"; bus = base::kRackFxSlots; break;
            case base::FxScope::SendA: list.title = "SEND A"; bus = base::kSendAFxSlots; break;
            case base::FxScope::SendB: list.title = "SEND B"; bus = base::kSendBFxSlots; break;
            case base::FxScope::Master: list.title = "MASTER"; bus = base::kMasterFxSlots; break;
            case base::FxScope::Track: break;
        }
        const bool tracks = bus.empty();
        for (std::size_t i = 0; i < (tracks ? order.size() : bus.size()); ++i)
        {
            const auto slot = tracks ? base::insertFxSlot(order[i]) : bus[i];
            const auto& state = domain::fxSlotOf(sh.project(), static_cast<int>(slot), scene, track);
            const auto* descriptor = descriptorOf(state);
            auto& name = (*names)[i];
            name = std::to_string(i + 1) + "  ";
            name += descriptor == nullptr ? "ADD DEVICE" :
                    state.type == model::EffectType::Plugin && ! state.plugin.name.empty() ? state.plugin.name :
                    std::string(effectName(*descriptor, kindOf(static_cast<int>(slot))));
            list.items.push_back({name, {}, {}, static_cast<int>(slot), true, state.bypass ? "BYPASSED" : ""});
        }
        constexpr int kScopeOffset = base::kFxSlotCount, kAmount = kScopeOffset + 5;
        if (tracks)
        {
            list.items.push_back({"SCENE RACK", {}, {}, kScopeOffset + static_cast<int>(base::FxScope::Rack)});
            list.items.push_back({"SEND A", {}, {}, kScopeOffset + static_cast<int>(base::FxScope::SendA)});
            list.items.push_back({"SEND B", {}, {}, kScopeOffset + static_cast<int>(base::FxScope::SendB)});
            list.items.push_back({"MASTER", {}, {}, kScopeOffset + static_cast<int>(base::FxScope::Master)});
        }
        else
        {
            list.onBack = [weak = weak_from_this()] {
                if (const auto part = weak.lock())
                    part->showRack();
            };
            if (scope == base::FxScope::SendB)
                list.items.push_back({"TRACK SEND B AMOUNT", {}, {}, kAmount});
        }
        list.onChoose = [weak = weak_from_this(), names, scene, track, generation, scope](int position, const gui::ListItem& item) {
            (void) names; // the list rows borrow these labels
            if (const auto part = weak.lock(); part && part->rackTarget(scene, track, generation))
            {
                if (item.value == kAmount)
                    part->sendBLevel();
                else if (item.value >= kScopeOffset)
                    part->showRack(static_cast<base::FxScope>(item.value - kScopeOffset));
                else
                    part->deviceActions(static_cast<base::FxSlot>(item.value), position, scope);
            }
        };
        host->showList(std::move(list));
        return true;
    }

    void sendBLevel()
    {
        constexpr std::string_view key = "track.sendB";
        auto* host = sh.ctx.host;
        const auto scope = host->state().trackScope();
        gui::SettingRequest request;
        request.title = "TRACK SEND B AMOUNT";
        request.rows.push_back({"AMOUNT", {}, 0, host->values().spec(key), host->values().get(key, scope)});
        request.onCommit = [host, scope, key](int, int, float value) { host->values().set(key, scope, value); };
        host->showSetting(std::move(request));
    }

    void openDevice(base::FxSlot slot, bool choose)
    {
        auto* host = sh.ctx.host;
        if (slot == base::FxSlot::Send || slot == base::FxSlot::Master)
            host->command({"mixer.busPage", slot == base::FxSlot::Master ? 1 : 0});
        if (host->open(base::effectSlotPage(slot)) && choose)
            host->open("fx.select");
    }

    void deviceActions(base::FxSlot slot, int position, base::FxScope scope)
    {
        auto* host = sh.ctx.host;
        const int scene = sh.scene(), track = sh.track();
        const auto generation = sh.bus().generation();
        const int address = static_cast<int>(slot);
        const auto& state = domain::fxSlotOf(sh.project(), address, scene, track);
        if (state.type == model::EffectType::Off)
        {
            openDevice(slot, true);
            return;
        }
        gui::ListRequest list;
        list.title = "DEVICE";
        list.items = {{"EDIT", {}, {}, 0}, {state.bypass ? "ENABLE" : "BYPASS", {}, {}, 1}};
        if (scope == base::FxScope::Track)
        {
            list.items.push_back({"MOVE EARLIER", {}, {}, 2, position > 0});
            list.items.push_back({"MOVE LATER", {}, {}, 3, position + 1 < base::kInsertsPerTrack});
        }
        list.items.push_back({"REMOVE", {}, {}, 4});
        list.onBack = [weak = weak_from_this(), scope] {
            if (const auto part = weak.lock())
                part->showRack(scope);
        };
        list.onChoose = [weak = weak_from_this(), slot, address, scene, track, generation, scope](int, const gui::ListItem& item) {
            const auto part = weak.lock();
            if (! part || ! part->rackTarget(scene, track, generation))
                return;
            if (item.value == 0)
            {
                part->openDevice(slot, false);
                return;
            }
            if (item.value == 1)
            {
                const auto& now = domain::fxSlotOf(part->sh.project(), address, scene, track);
                domain::setFxBypass(part->sh.bus(), address, scene, track, ! now.bypass);
            }
            else if (item.value == 4)
                domain::selectFxType(part->sh.bus(), address, scene, track, model::EffectType::Off);
            else
                domain::moveFxDevice(part->sh.bus(), scene, track, base::insertFxUnit(slot), item.value == 2 ? -1 : 1);
            part->showRack(scope);
        };
        host->showList(std::move(list));
    }
};
} // namespace

void registerEffects(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<EffectsPart>(sh);
    r.addValues(&part->keys);
    r.addFrame([part](double nowMs) { part->keys.frame(nowMs); }); // the live knob values' poll clock
    part->plugins.registerWith(r);
    sh.fx = &part->keys;
    r.addView("fx.slots", [part] { return static_cast<const void*>(part->fillSlots()); });
    r.addView("fx.select", [part] { return static_cast<const void*>(part->fillSelect()); });
    r.addView("fx.presets", [part] { return static_cast<const void*>(part->fillPresets()); });
    r.addView("fx.live", [part] { return static_cast<const void*>(part->fillLive()); });
    r.addCommand("fx.meter", [part](const gui::UiCommand& c) { return part->meter(c); });
    r.addCommand("fx.select", [part](const gui::UiCommand& c) { return part->choose(c); });
    r.addCommand("fx.rack", [part](const gui::UiCommand&) { return part->showRack(); });
    r.addCommand("fx.toggleBypass", [part](const gui::UiCommand& c) {
        if (! base::validFxSlot(c.a))
            return false;
        const int slot = c.a, scene = c.b & (base::kScenes - 1), track = c.c & (base::kTracks - 1);
        const bool on = domain::fxSlotOf(part->sh.project(), slot, scene, track).bypass;
        return domain::setFxBypass(part->sh.bus(), slot, scene, track, ! on);
    });
    r.addCommand("fx.setMode", [part](const gui::UiCommand& c) {
        const auto scope = base::Scope::ofScene(base::SceneIndex {c.a & (base::kScenes - 1)});
        part->sh.bus().execute(
            std::make_unique<edit::SetParam>(params::ParamId::RoutingFxMode, scope, std::clamp(c.b, 0, 2),
                                             edit::Coalesce::No));
        return true;
    });
    if (! r.hasCommand("mixer.busPage")) // the MIXER part may own it: SELECT FX then lists SEND unless told
        r.addCommand("mixer.busPage",
                     [part](const gui::UiCommand& c)
                     {
                         part->busPage = c.a == 1 ? gui::popups::FxSlot::Master : gui::popups::FxSlot::Send;
                         return true;
                     });
}
} // namespace app::track
