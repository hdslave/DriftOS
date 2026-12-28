// FX1 / FX2 and the bus FX panel (effects/Commands.md, popups/Commands.md): view "fx.slots" (the selected track's
// inserts and the scene's SEND / MASTER), view "fx.select" (the SELECT FX lists), the commands fx.toggleBypass,
// fx.setMode, fx.optionLive, fx.select over domain/FxEdits, and a parameter layer for the effects' knob and option keys
// ("fx1.delay.time", "fx1.delay.time.div" while SYNC is on, "send.reverb.type1" …; fx::registerEffect's ids in v1):
// values from the model's slot when it holds that effect, written through domain/FxEdits; insert knobs lock through
// the FX lock slots (Fx1P1 … Fx2P6) of the current pattern. The panel's visual: command fx.meter picks the slot the
// engine meters (FxMeteredSlot), view "fx.live" reads its peaks / telemetry back from the engine's UiFeed. PLUGIN slots
// (SELECT EFFECT PLUGIN, the plug-in's knobs, page and EDITOR): app/views/track/PluginFx.h.
#include "app/EngineHost.h"
#include "app/FxPresetSource.h"
#include "app/PluginHost.h"
#include "app/views/track/EqSpectrum.h"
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
#include "gui/core/PluginLabel.h"
#include "gui/core/UiState.h"
#include "gui/popups/FxSelectView.h"
#include "gui/screens/effects/ChainScreens.h"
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

// Older projects can hold the insert processor on a bus. It shares the DELAY choice
// there, while the saved processor and its parameter layout stay intact.
model::EffectType pickerType(model::EffectType type, int kind) noexcept
{
    return kind != 0 && type == model::EffectType::InsertDelay ? model::EffectType::SendDelay : type;
}

struct EffectsPart
{
    explicit EffectsPart(Shared& s) : sh(s), keys(sh), plugins(sh) {}
    Shared& sh;
    FxKeys keys;
    PluginFx plugins;
    gui::screens::FxSlotsView slots;
    gui::screens::MasterFxView master;
    gui::FixedText<48> analogOwnerText;
    gui::popups::FxSelectView select;
    // SELECT FX lists per slot kind (insert, send, master): NONE, built-in effects in catalog order, PLUGIN; each
    // effect marked for SELECT FX's STOCK or NEW group in that slot kind.
    std::array<std::vector<const fx::EffectDescriptor*>, 3> lists;
    std::array<std::vector<gui::popups::FxChoice>, 3> choices;
    gui::screens::FxLiveView live;
    EqSpectrum analyzer;
    double frameMs = 0;
    int eqSlot = -1; // visible Dynamic EQ address, distinct from the engine slot index
    std::array<int, kSlots> selectedBand{}; // editing focus, never a project edit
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
            auto effects = fx::listFor(reg, slotKind(k));
            std::stable_partition(effects.begin(), effects.end(), [](const auto* d) { return ! fx::isPluginEffect(*d); });
            for (const auto* d : effects)
            {
                const auto type = engine::fxbank::effectTypeOf(d->id);
                if (type == model::EffectType::Off || pickerType(type, k) != type)
                    continue;
                l.push_back(d);
                c.push_back({d->name, gui::iconIdFor(d->id), fx::isPluginEffect(*d), fx::stockStyleRank(d->id)});
            }
        }
        select.insert = choices[0];
        select.send = choices[1];
        select.master = choices[2];
    }

    const fx::EffectDescriptor* descriptorOf(model::EffectType type) const noexcept
    {
        const auto id = engine::fxbank::effectIdOf(type);
        return id.empty() ? nullptr : fx::EffectRegistry::builtin().find(id);
    }

    // What a slot's view takes from its effect's descriptor and the key table alone (names, visual, knob and option
    // keys, whether MIX defaults to 0) follows from the slot, the effect and SYNC. "fx.slots" is looked up on every UI
    // tick of an effect page or the Device Rack, and building these keys was most of a lookup's cost, so they are kept
    // per slot and built again only when the effect or SYNC changes. Bypass, the plug-in's name and controls, the MIX
    // hint and the analog status are read on every lookup, as before.
    struct SlotParts
    {
        bool built = false, sync = false;
        model::EffectType type = model::EffectType::Off;
        const fx::EffectDescriptor* descriptor = nullptr;
        std::array<std::string_view, base::kEffectKnobs> knobs{};
        FxSlotView view; // its bypass, sync, mixHint and status stay at their defaults
        bool mixDefaultZero = false; // knob 6 has a key and defaults to 0
    };
    std::array<SlotParts, kSlots> parts;

    const SlotParts& partsFor(int slot, const model::EffectSlot& s)
    {
        auto& c = parts[static_cast<std::size_t>(slot)];
        if (! c.built || c.type != s.type || c.sync != s.sync)
            buildParts(c, slot, s.type, s.sync);
        return c;
    }

    // The DJS lamp refresh and LEVEL knob need only MASTER 1. Avoid building the rack, plug-in pages and meters.
    const gui::screens::MasterFxView* fillMaster()
    {
        using namespace gui::screens;
        const auto& scene = sh.project().scenes[static_cast<std::size_t>(sh.scene())];
        const auto& slot = scene.masterFx;
        const auto& v = partsFor(static_cast<int>(FxSlot::Master), slot).view;
        master.assigned = ! fxIsNone(v.effect);
        master.active = master.assigned && ! slot.bypass &&
                        fxActive(FxSlot::Master, static_cast<FxMode>(scene.routing.fxMode));
        master.mixKey = v.pluginMixKey.empty() ? v.columns.back() : v.pluginMixKey;
        if (v.effect == "dynamiceq")
            master.mixKey = v.allKnobs[base::deq::kMix];
        if (! master.mixKey.ends_with(".mix"))
            master.mixKey = {};
        return &master;
    }

    void fillSlot(FxSlotView& v, int slot, int scene, int track)
    {
        const auto& s = domain::fxSlotOf(sh.project(), slot, scene, track);
        const auto& c = partsFor(slot, s);
        v = c.view;
        v.bypass = s.bypass;
        v.sync = s.sync;
        const auto* d = c.descriptor;
        if (d == nullptr)
            return;
        if (fx::isPluginEffect(*d))
        {
            if (! s.plugin.id.empty())
                v.name = gui::pluginName(s.plugin.id, s.plugin.name);
            v.shiftFine = plugins.columns(slot, v.pluginMixKey, v.columns, v.shiftColumns);
            return;
        }
        if (s.type == model::EffectType::DynamicEq)
        {
            v.eqBand = selectedBand[static_cast<std::size_t>(slot)];
            const auto page = base::deq::page(v.eqBand);
            for (std::size_t n = 0; n < v.columns.size(); ++n)
            {
                v.columns[n] = v.allKnobs[page[n]];
                v.shiftColumns[n] = v.allKnobs[page[n + base::kKnobs]];
            }
            return;
        }
        // UID-837: knob 6 (MIX) defaults to 0 and is 0 now.
        if (c.mixDefaultZero)
            v.mixHint = keys.get(v.columns[base::kKnobs - 1], sh.ctx.state() ? sh.ctx.state()->trackScope() : 0) ==
                        0.0f;
    }

    void buildParts(SlotParts& c, int slot, model::EffectType type, bool sync)
    {
        c = {};
        c.built = true;
        c.type = type;
        c.sync = sync;
        auto& v = c.view;
        const auto* d = descriptorOf(type);
        c.descriptor = d;
        if (d == nullptr)
            return;
        v.effect = d->id;
        v.name = d->name;
        v.icon = gui::iconIdFor(d->id);
        if (fx::isPluginEffect(*d))
        {
            v.pluginMixKey = keys.knobKey(slot, *d, d->params[base::kKnobs - 1], false);
            return;
        }
        v.stock = fx::isStockStyle(d->id);
        v.visual = d->visual;
        if (type == model::EffectType::DynamicEq)
        {
            for (std::size_t n = 0; n < c.knobs.size(); ++n)
                c.knobs[n] = keys.knobKey(slot, *d, d->params[n], false);
            v.allKnobs = c.knobs;
        }
        for (std::size_t n = 0; n < v.columns.size(); ++n)
        {
            v.columns[n] = keys.knobKey(slot, *d, d->params[n], sync);
            v.shiftColumns[n] = keys.knobKey(slot, *d, d->params[n + base::kKnobs], sync);
        }
        v.shiftFine = shiftFallback(v.columns, v.shiftColumns); // CHANNEL EQ's SHIFT page has four knobs of its own
        const int count = std::min<int>(static_cast<int>(d->options.size()), base::kKnobs);
        for (int i = 0; i < count; ++i)
        {
            auto& o = v.options[static_cast<std::size_t>(i)];
            o.key = keys.optionKey(slot, d->options[static_cast<std::size_t>(i)]);
            const auto* spec = keys.spec(o.key);
            if (spec == nullptr)
                continue;
            o.cell = i;
            o.momentary = keys.optionMomentary(slot, d->options[static_cast<std::size_t>(i)]);
            o.control = spec->kind == gui::ColumnSpec::Kind::Bool ? FxOptionView::Control::Toggle
                        : spec->maxValue <= 3                     ? FxOptionView::Control::Segmented
                                                                  : FxOptionView::Control::Selector;
        }
        const auto mix = v.columns[base::kKnobs - 1];
        c.mixDefaultZero = keys.spec(mix) != nullptr && keys.defaultOf(mix) == 0.0f;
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
        const auto& current = sh.project().scenes[static_cast<std::size_t>(scene)];
        slots.trackOrder = base::inOrder(base::kInsertFxSlots, current.tracks[static_cast<std::size_t>(track)].insertOrder);
        slots.sendOrder = base::inOrder(base::kSendFxSlots, current.sendOrder);
        slots.masterOrder = base::inOrder(base::kMasterFxSlots, current.masterOrder);
        const auto hashOrder = [&h](const auto& chain) {
            for (const auto slot : chain)
                h = (h ^ static_cast<std::uint32_t>(slot)) * 16777619u;
        };
        hashOrder(slots.trackOrder);
        slots.trackRoom = static_cast<std::size_t>(domain::deviceRoom(current.tracks[static_cast<std::size_t>(track)]));
        h = (h ^ static_cast<std::uint32_t>(slots.trackRoom)) * 16777619u;
        hashOrder(slots.sendOrder);
        hashOrder(slots.masterOrder);
        h = (h ^ static_cast<std::uint32_t>(current.routing.fxMode)) * 16777619u;
        for (int s = 0; s < kSlots; ++s)
        {
            fillSlot(slots.slots[static_cast<std::size_t>(s)], s, scene, track);
            const auto& m = domain::fxSlotOf(sh.project(), s, scene, track);
            h = (h ^ (static_cast<std::uint32_t>(m.type) << 2 | (m.bypass ? 2u : 0u) | (m.sync ? 1u : 0u))) * 16777619u;
            if (m.type == model::EffectType::DynamicEq)
                h = (h ^ static_cast<std::uint32_t>(selectedBand[static_cast<std::size_t>(s)])) * 16777619u;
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

    // fx.optionLive: a=slot, b=scene|track<<4, c=option index<<1 | on. A momentary option of the slot's effect (the
    // panel's press-and-hold) reaches the active engine instance now without touching the model (a tap's latch edit is
    // the caller's parameter set). The slot must still hold an effect whose descriptor marks that option momentary.
    bool liveOption(const gui::UiCommand& c)
    {
        if (! base::validFxSlot(c.a) || sh.ctx.engine == nullptr || c.c < 0 || c.b < 0)
            return false;
        const int scene = c.b >> 4 & (base::kScenes - 1), track = c.b & (base::kTracks - 1);
        const int option = c.c >> 1;
        const bool on = (c.c & 1) != 0;
        if (option >= engine::fxbank::kSlotOptions)
            return false;
        const int slot = c.a;
        const auto& s = domain::fxSlotOf(sh.project(), slot, scene, track);
        const auto* d = descriptorOf(s.type);
        if (d == nullptr || static_cast<std::size_t>(option) >= d->options.size() ||
            ! keys.optionMomentary(slot, d->options[static_cast<std::size_t>(option)]))
            return false;
        const int engineSlot = domain::fxEngineSlot(slot, track);
        const auto kind = engine::fxbank::FxSlotBank::kindOf(engineSlot);
        const int type = fx::typeIndexOf(sh.ctx.engine->engine().fx().types(kind), d->id);
        if (type < 0)
            return false;
        return sh.ctx.engine->bridge().control(engine::bridge::ControlId::FxOptionLive,
                                               static_cast<float>(engineSlot), on, scene | option << 4, type);
    }

    // fx.meter: a = FxSlot, b = scene, c = track (0-based). The engine meters one slot; the panel asks on every rebind.
    bool meter(const gui::UiCommand& c)
    {
        if (! base::validFxSlot(c.a) || c.b < 0 || c.b >= base::kScenes || c.c < 0 || c.c >= base::kTracks)
            return false;
        const int index = domain::fxEngineSlot(c.a, c.c);
        if (sh.ctx.engine == nullptr)
            return false;
        const bool eq = domain::fxSlotOf(sh.project(), c.a, c.b, c.c).type == model::EffectType::DynamicEq;
        if (index != metered && ! sh.ctx.engine->bridge().control(engine::bridge::ControlId::FxMeteredSlot,
                                                                  static_cast<float>(index)))
            return false;
        if (eq && (eqSlot != c.a || index != metered))
            analyzer.reset(sh.ctx.engine->engine().fx().eqInput());
        eqSlot = eq ? c.a : -1;
        metered = index;
        return true;
    }

    void frame(double nowMs)
    {
        frameMs = nowMs;
        keys.frame(nowMs);
        // Leaving the chain or selecting an empty device does not issue a new fx.meter.
        // Stop copying audio into the spectrum ring. Retry next frame if the queue was full.
        auto* host = sh.ctx.host;
        if (eqSlot < 0 || ! host || ! sh.ctx.engine)
            return;
        const auto page = host->current().id;
        const auto slot = static_cast<base::FxSlot>(eqSlot);
        const bool visible = gui::screens::isDeviceChain(page) ? host->state().rackSlot == slot
                                                               : page == base::effectSlotPage(slot);
        if (visible && domain::fxSlotOf(sh.project(), eqSlot, sh.scene(), sh.track()).type == model::EffectType::DynamicEq)
            return;
        if (sh.ctx.engine->bridge().control(engine::bridge::ControlId::FxMeteredSlot, -1))
            eqSlot = metered = -1;
    }

    const gui::screens::FxLiveView* fillLive()
    {
        live = {};
        if (sh.ctx.engine == nullptr || metered < 0)
            return nullptr;
        const auto& feed = sh.ctx.engine->shownFeed(); // the one whose peaks the frame took
        if (feed.fx.meteredSlot != metered)
            return &live; // the engine has not switched yet
        if (eqSlot >= 0)
        {
            const auto& bank = sh.ctx.engine->engine().fx();
            const auto* d = bank.slot(metered).descriptor(feed.fx.current[static_cast<std::size_t>(metered)]);
            if (! d || d->id != "dynamiceq")
                return &live;
            live.spectrum = analyzer.read(bank.eqInput(), frameMs);
        }
        live.valid = true;
        live.in = {feed.fx.inPeak[0], feed.fx.inPeak[1]};
        live.out = {feed.fx.outPeak[0], feed.fx.outPeak[1]};
        if (eqSlot >= 0)
            live.telemetry = feed.fx.dynamicEq;
        else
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
            const auto kind = kindOf(s);
            const auto& l = lists[static_cast<std::size_t>(kind)];
            const auto& saved = domain::fxSlotOf(sh.project(), s, scene, track);
            const auto* d = descriptorOf(pickerType(saved.type, kind));
            const auto it = std::find(l.begin(), l.end(), d);
            select.current[static_cast<std::size_t>(s)] = it == l.end() ? -1 : static_cast<int>(it - l.begin());
        }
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
        if (pickerType(domain::fxSlotOf(sh.project(), slot, scene, track).type, kindOf(slot)) == type)
            return true;
        return selectType(slot, scene, track, type);
    }

    bool selectType(int slot, int scene, int track, model::EffectType type)
    {
        const auto& current = domain::fxSlotOf(sh.project(), slot, scene, track);
        if (auto* host = sh.ctx.plugins; host != nullptr && type == model::EffectType::Plugin &&
                                         current.type != type && ! current.plugin.id.empty())
            if (auto allowed = host->checkSelection(scene, false); ! allowed)
            {
                sh.toast(allowed.error().message);
                return false;
            }
        if (current.type == model::EffectType::Plugin && type != current.type && sh.ctx.plugins)
            sh.ctx.plugins->keepFxState(scene, slot, track);
        return domain::selectFxType(sh.bus(), slot, scene, track, type);
    }

};
} // namespace

void registerEffects(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<EffectsPart>(sh);
    r.addValues(&part->keys);
    r.addFrame([part](double nowMs) { part->frame(nowMs); });
    part->plugins.registerWith(r);
    sh.fx = &part->keys;
    r.addView("fx.slots", [part] { return static_cast<const void*>(part->fillSlots()); });
    r.addView("fx.master", [part] { return static_cast<const void*>(part->fillMaster()); });
    r.addView("fx.select", [part] { return static_cast<const void*>(part->fillSelect()); });
    r.addView("fx.presets", [part] { return static_cast<const void*>(part->fillPresets()); });
    r.addView("fx.live", [part] { return static_cast<const void*>(part->fillLive()); });
    r.addCommand("fx.eqBand", [part](const gui::UiCommand& c) {
        if (! base::validFxSlot(c.a) || c.b < 0 || c.b >= base::deq::kBands)
            return false;
        part->selectedBand[static_cast<std::size_t>(c.a)] = c.b;
        return true;
    });
    r.addCommand("fx.meter", [part](const gui::UiCommand& c) { return part->meter(c); });
    r.addCommand("fx.optionLive", [part](const gui::UiCommand& c) { return part->liveOption(c); });
    r.addCommand("fx.select", [part](const gui::UiCommand& c) { return part->choose(c); });
    r.addCommand("fx.placeDevice", [part](const gui::UiCommand& c) {
        if (! base::validFxSlot(c.a) || ! base::validFxSlot(c.b))
            return false;
        return domain::placeFxDevice(part->sh.bus(), part->sh.scene(), part->sh.track(),
                                     static_cast<base::FxSlot>(c.a), static_cast<base::FxSlot>(c.b));
    });
    r.addCommand("fx.moveDevice", [part](const gui::UiCommand& c) {
        if (! base::validFxSlot(c.a))
            return false;
        return domain::moveFxDevice(part->sh.bus(), part->sh.scene(), part->sh.track(),
                                    static_cast<base::FxSlot>(c.a), c.b);
    });
    r.addCommand("fx.removeDevice", [part](const gui::UiCommand& c) {
        return base::validFxSlot(c.a) && part->selectType(c.a, part->sh.scene(), part->sh.track(), model::EffectType::Off);
    });
    r.addCommand("fx.toggleBypass", [part](const gui::UiCommand& c) {
        if (! base::validFxSlot(c.a))
            return false;
        const int slot = c.a, scene = c.b & (base::kScenes - 1), track = c.c & (base::kTracks - 1);
        const bool on = domain::fxSlotOf(part->sh.project(), slot, scene, track).bypass;
        return domain::setFxBypass(part->sh.bus(), slot, scene, track, ! on);
    });
    r.addCommand("fx.setMode", [part](const gui::UiCommand& c) {
        const auto scope = base::Scope::ofScene(base::SceneIndex {c.a & (base::kScenes - 1)});
        const double target = static_cast<double>(std::clamp(c.b, 0, 2));
        if (const auto now = params::get(part->sh.project(), params::ParamId::RoutingFxMode, scope);
            now && *now == target)
            return true;
        part->sh.bus().execute(
            std::make_unique<edit::SetParam>(params::ParamId::RoutingFxMode, scope, target, edit::Coalesce::No));
        return true;
    });
}
} // namespace app::track
