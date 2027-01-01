#include "domain/FxEdits.h"

#include "domain/ModelSlots.h"
#include "edit/Command.h"
#include "edit/CommandBus.h"
#include "edit/DeepSize.h"
#include "edit/SetValue.h"
#include "engine/fx/FxModel.h"
#include "engine/fx/FxSlotState.h"
#include "fx/Knobs.h"

#include <algorithm>
#include <memory>

namespace domain
{
namespace
{
std::string_view idOf(model::EffectType t) noexcept
{
    return engine::fxbank::effectIdOf(t);
}

void applyDefaults(model::EffectSlot& s, model::EffectType type, std::uint8_t bit)
{
    s.params.fill(0.0);
    s.shiftParams.reset();
    s.extraParams.clear();
    s.sync = s.lookAhead = false;
    s.type1 = s.type2 = 0;
    const auto* set = fx::effectParams(idOf(type), bit);
    if (set == nullptr)
        return;
    for (const auto& d : set->params)
        if (d.k >= 0 && d.k < base::kKnobs)
            s.params[static_cast<std::size_t>(d.k)] = static_cast<double>(fx::defaultFor(d, bit));
    for (const auto& o : set->options)
    {
        const float v = bit == fx::kSlotSend ? o.defSend : (bit == fx::kSlotMaster ? o.defMaster : o.defInsert);
        if (o.key == "type1")
            s.type1 = static_cast<int>(v);
        else if (o.key == "type2")
            s.type2 = static_cast<int>(v);
        else if (o.key == "sync")
            s.sync = v >= 0.5f;
        else if (o.key == "lookAhead")
            s.lookAhead = v >= 0.5f;
    }
    // An effect whose SYNC starts on (TAPE ECHO): its time and rate knobs start on the SYNC grid, at the free
    // default's division at 120 BPM (FxKeys' default of the `.div` key).
    if (s.sync)
        for (const auto& d : set->params)
            if (fx::hasSync(d.family) && d.k >= 0 && d.k < base::kKnobs)
                s.params[static_cast<std::size_t>(d.k)] =
                    static_cast<double>(fx::convertSync(fx::defaultFor(d, bit), d.family, true, 120.0));
}

model::EffectSettings settingsOf(const model::EffectSlot& s)
{
    model::EffectSettings e;
    e.type = s.type;
    e.type1 = s.type1;
    e.type2 = s.type2;
    e.params = s.params;
    e.shiftParams = s.shiftParams;
    e.extraParams = s.extraParams;
    e.sync = s.sync;
    e.lookAhead = s.lookAhead;
    e.preset = s.preset;
    return e;
}

constexpr std::uint64_t kFxGestureSubkeyBit = std::uint64_t {1} << 63;

// edit::SetValue of a whole EffectSlot that, unless the edit is about the slot's plug-in, leaves its EffectSlot::plugin
// as it is when applied, undone and redone: the host records the plug-in's state into it between edits (no undo step),
// so undoing a MIX turn or a type change must not take the plug-in back to an older state.
class SetEffectSlot final : public edit::SetValueBase
{
public:
    SetEffectSlot(std::string_view label, edit::ExchangeSlot<model::EffectSlot> slot, model::EffectSlot value,
                  edit::Coalesce coalesce, bool ofPlugin, std::uint64_t subkey = 0)
        : SetValueBase(&kTag, coalesce, subkey), label_(label), slot_(slot), value_(std::move(value)),
          ofPlugin_(ofPlugin)
    {
    }
    std::string_view label() const override { return label_; }
    void apply(model::Project& p) override
    {
        auto& now = slot_.get(p, slot_.where);
        if (ofPlugin_)
        {
            now = value_;
            return;
        }
        auto plugin = std::move(now.plugin);
        now = value_;
        now.plugin = std::move(plugin);
    }
    std::unique_ptr<edit::Command> inverse(const model::Project& before) const override
    {
        auto& now = slot_.get(const_cast<model::Project&>(before), slot_.where); // only addresses
        auto inv = std::make_unique<SetEffectSlot>(label_, slot_, now, coalesce_, ofPlugin_, subkey_);
        inv->target_ = &now;
        return inv;
    }
    bool merge(edit::Command& newer, bool withinWindow) override
    {
        (void) withinWindow;
        return (subkey() & kFxGestureSubkeyBit) != 0 && absorbs(newer);
    }
    bool isNoOp(const model::Project& p) const override
    {
        const auto& now = slot_.get(const_cast<model::Project&>(p), slot_.where);
        if (ofPlugin_)
            return now == value_;
        return now.type == value_.type && now.params == value_.params && now.type1 == value_.type1 &&
               now.type2 == value_.type2 && now.sync == value_.sync && now.lookAhead == value_.lookAhead &&
               now.bypass == value_.bypass && now.shiftParams == value_.shiftParams && now.preset == value_.preset &&
               now.extraParams == value_.extraParams && now.memory == value_.memory && now.unknown == value_.unknown;
    }
    void collectChanges(edit::ChangeSet& c) const override { c.add(slot_.where); }
    std::size_t sizeBytes() const override { return sizeof(*this) + edit::heapBytes(value_); }
    static const SetEffectSlot* of(const edit::Command& c) noexcept
    {
        return c.kind() == edit::CommandKind::SetValue && static_cast<const SetValueBase&>(c).type() == &kTag
                   ? static_cast<const SetEffectSlot*>(&c)
                   : nullptr;
    }
    HeldFxSlot held() const noexcept { return {&value_, slot_.where}; }

private:
    static constexpr char kTag = 0;
    std::string_view label_;
    edit::ExchangeSlot<model::EffectSlot> slot_;
    model::EffectSlot value_;
    bool ofPlugin_;
};

// `ofPlugin`: the edit sets the slot's plug-in (SELECT EFFECT PLUGIN, a state loaded) and undoes to the old one.
bool commit(edit::CommandBus& bus, int slot, int scene, int track, model::EffectSlot next, std::string_view label,
            edit::Coalesce c, bool ofPlugin = false, std::uint64_t subkey = 0)
{
    const auto& old = fxSlotOf(bus.project(), slot, scene, track);
    if (next == old)
        return false;
    const int unit = base::insertFxUnit(static_cast<base::FxSlot>(slot));
    const bool removing = unit >= 0 && next.type == model::EffectType::Off && old.type != model::EffectType::Off;
    if (unit >= 0 && next.type != model::EffectType::Off && old.type == model::EffectType::Off)
    {
        const auto& t = bus.project().scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))]
                                     .tracks[static_cast<std::size_t>(track & (base::kTracks - 1))];
        const auto order = base::validInsertOrder(t.insertOrder);
        if (std::ranges::find(order, static_cast<std::uint8_t>(unit)) - order.begin() >= deviceRoom(t))
            return false;
    }
    auto change =
        std::make_unique<SetEffectSlot>(label, effectValue(slot, scene, track), std::move(next), c, ofPlugin, subkey);
    if (removing)
    {
        const auto& t = bus.project().scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))]
                                     .tracks[static_cast<std::size_t>(track & (base::kTracks - 1))];
        auto order = base::validInsertOrder(t.insertOrder);
        auto from = std::find(order.begin(), order.end(), static_cast<std::uint8_t>(unit));
        auto last = std::find_if(order.rbegin(), order.rend(), [&](auto i) { return t.insertFx[i].type != model::EffectType::Off; }).base();
        // Keep the surviving devices together without moving their parameters or automation to other addresses.
        if (from < last && last - from > 1)
        {
            for (auto i = from; i + 1 != last; ++i)
                std::iter_swap(i, i + 1);
            auto group = std::make_unique<edit::CommandGroup>("REMOVE DEVICE");
            group->add(std::move(change));
            group->add(edit::makeSetValue("DEVICE ORDER", insertOrderValue(scene, track), order, edit::Coalesce::No));
            return bus.execute(std::move(group));
        }
    }
    return bus.execute(std::move(change));
}

bool holdsDevice(const model::Project& p, base::FxSlot slot, int scene, int track) noexcept
{
    return fxSlotOf(p, static_cast<int>(slot), scene, track).type != model::EffectType::Off;
}

// Calls `f` with the chain `slot` belongs to: its slots, the order the model stores for them and the value an edit
// of that order sets.
template <class F>
bool onChain(const model::Project& p, base::FxSlot slot, int scene, int track, F f)
{
    const auto& s = p.scenes[static_cast<std::size_t>(scene)];
    switch (base::effectScope(slot))
    {
    case base::FxScope::Send: return f(base::kSendFxSlots, s.sendOrder, sendOrderValue(scene));
    case base::FxScope::Master: return f(base::kMasterFxSlots, s.masterOrder, masterOrderValue(scene));
    case base::FxScope::Track: break;
    }
    return f(base::kInsertFxSlots, s.tracks[static_cast<std::size_t>(track)].insertOrder, insertOrderValue(scene, track));
}

// Undo just the assignment, preserving later autosaves of the plug-in's sound.
class AssignFxAxis final : public edit::Command
{
public:
    AssignFxAxis(edit::ExchangeSlot<model::EffectSlot> slot, int axis, std::uint32_t id, std::string_view symbol)
        : Command(edit::CommandKind::Other), slot_(slot), axis_(axis), id_(id), symbol_(symbol) {}
    std::string_view label() const override { return "PLUGIN XY ASSIGN"; }
    void apply(model::Project& p) override
    {
        auto& plugin = slot_.get(p, slot_.where).plugin;
        const auto i = static_cast<std::size_t>(axis_);
        if (i < plugin.xySymbols.size() || ! symbol_.empty())
        {
            if (plugin.xySymbols.size() <= i)
                plugin.xySymbols.resize(i + 1);
            plugin.xySymbols[i] = symbol_;
            while (! plugin.xySymbols.empty() && plugin.xySymbols.back().empty())
                plugin.xySymbols.pop_back();
        }
        plugin.xyParams[i] = id_;
    }
    std::unique_ptr<edit::Command> inverse(const model::Project& p) const override
    {
        const auto& fx = slot_.get(const_cast<model::Project&>(p), slot_.where);
        return std::make_unique<AssignFxAxis>(slot_, axis_, fx.plugin.xyParams[axis_], fx.plugin.xySymbol(axis_));
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        auto where = slot_.where;
        where.kind = edit::Structure::PluginXy;
        c.add(where);
    }
    std::size_t sizeBytes() const override { return sizeof(*this) + symbol_.capacity(); }
private:
    edit::ExchangeSlot<model::EffectSlot> slot_;
    int axis_;
    std::uint32_t id_;
    std::string symbol_;
};

// The autosave's record of a hosted plug-in's state: no undo step.
class RecordFxState final : public edit::Command
{
public:
    RecordFxState(edit::ExchangeSlot<model::EffectSlot> slot, std::string id)
        : Command(edit::CommandKind::Other), slot_(slot), id_(std::move(id))
    {
    }
    std::string_view label() const override { return "PLUG-IN STATE"; }
    void apply(model::Project& p) override { slot_.get(p, slot_.where).plugin.state = id_; }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; } // no undo step
    void collectChanges(edit::ChangeSet& c) const override { c.add(slot_.where); }
    std::size_t sizeBytes() const override { return sizeof(*this) + id_.capacity(); }

private:
    edit::ExchangeSlot<model::EffectSlot> slot_;
    std::string id_;
};

} // namespace

void applyFxDefaults(model::EffectSlot& s, model::EffectType type, int slot)
{
    applyDefaults(s, type, fxSlotBit(slot));
}

HeldFxSlot heldFxSlot(const edit::Command& step)
{
    const auto* slot = SetEffectSlot::of(step);
    return slot != nullptr ? slot->held() : HeldFxSlot {};
}

bool commitFxSlot(edit::CommandBus& bus, int slot, int scene, int track, model::EffectSlot next, std::string_view label)
{
    return commit(bus, slot, scene, track, std::move(next), label, edit::Coalesce::No);
}

namespace
{
double tempoOf(const model::Project& p, int scene) noexcept
{
    const auto& s = p.scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))];
    return s.bpm ? *s.bpm : p.settings.tempo;
}
} // namespace

std::uint8_t fxSlotBit(int slot) noexcept
{
    const auto kind = static_cast<base::FxSlot>(slot);
    if (base::insertFxUnit(kind) >= 0)
        return fx::kSlotInsert;
    return base::isFxSend(kind) ? fx::kSlotSend : fx::kSlotMaster;
}

bool placeFxDevice(edit::CommandBus& bus, int scene, int track, base::FxSlot slot, base::FxSlot destination)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return false;
    return onChain(bus.project(), slot, scene, track, [&](const auto& slots, const auto& stored, const auto& value) {
        const auto before = base::validOrder(stored);
        auto order = before;
        const auto placeOf = [&](base::FxSlot s) { return std::ranges::find(order, s, [&](auto i) { return slots[i]; }); };
        const auto occupied = [&](std::uint8_t i) { return holdsDevice(bus.project(), slots[i], scene, track); };
        const auto from = placeOf(slot), to = placeOf(destination);
        if (from == order.end() || to == order.end() || from == to || ! occupied(*from))
            return false; // only a device moves, and only within its chain
        const int direction = from < to ? 1 : -1;
        for (auto position = from; position != to; position += direction)
            std::iter_swap(position, position + direction);
        // Empty places (an imported FX1 left OFF) go behind the devices, so a move never leaves a gap in the chain.
        std::stable_partition(order.begin(), order.end(), occupied);
        if (order == before)
            return false;
        return bus.execute(edit::makeSetValue("MOVE DEVICE", value, order, edit::Coalesce::No));
    });
}

int deviceRoom(const model::Track& t) noexcept
{
    return t.type == model::TrackType::Deck ? model::DeckTrack::kMaxDevices : base::kInsertsPerTrack;
}

std::unique_ptr<edit::Command> trimDevices(const model::Project& p, int scene, int track, int room, int& removed)
{
    removed = 0;
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return {};
    const auto& t = p.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    const auto before = base::validInsertOrder(t.insertOrder);
    auto order = before;
    // Empty places go behind the devices first: only a device too many is one too many.
    std::stable_partition(order.begin(), order.end(),
                          [&](std::uint8_t i) { return t.insertFx[i].type != model::EffectType::Off; });
    auto group = std::make_unique<edit::CommandGroup>("DEVICE CHAIN");
    for (auto at = order.begin() + std::clamp(room, 0, base::kInsertsPerTrack); at != order.end(); ++at)
        if (const auto& fx = t.insertFx[*at]; fx.type != model::EffectType::Off)
        {
            const int slot = static_cast<int>(base::insertFxSlot(*at));
            group->add(std::make_unique<SetEffectSlot>("REMOVE DEVICE", effectValue(slot, scene, track),
                                                       withFxType(fx, model::EffectType::Off, slot, track),
                                                       edit::Coalesce::No, false));
            ++removed;
        }
    if (order != before)
        group->add(edit::makeSetValue("DEVICE ORDER", insertOrderValue(scene, track), order, edit::Coalesce::No));
    else if (removed == 0)
        return {};
    return group;
}

bool moveFxDevice(edit::CommandBus& bus, int scene, int track, base::FxSlot slot, int direction)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks || (direction != -1 && direction != 1))
        return false;
    return onChain(bus.project(), slot, scene, track, [&](const auto& slots, const auto& stored, const auto&) {
        const auto chain = base::inOrder(slots, stored);
        const auto size = static_cast<std::ptrdiff_t>(chain.size());
        // The neighbouring device, past any empty place: a device never moves behind the end of the chain.
        for (auto to = std::ranges::find(chain, slot) - chain.begin() + direction; to >= 0 && to < size; to += direction)
            if (const auto other = chain[static_cast<std::size_t>(to)]; holdsDevice(bus.project(), other, scene, track))
                return placeFxDevice(bus, scene, track, slot, other);
        return false;
    });
}

const model::EffectSlot& fxSlotOf(const model::Project& p, int slot, int scene, int track) noexcept
{
    return effectValue(slot, scene, track).get(const_cast<model::Project&>(p), effectValue(slot, scene, track).where);
}

bool fxTypeAllowed(int slot, model::EffectType t) noexcept
{
    if (t == model::EffectType::Off)
        return true;
    const auto id = idOf(t);
    return ! id.empty() && fx::effectParams(id, fxSlotBit(slot)) != nullptr;
}

model::EffectSlot withFxType(const model::EffectSlot& now, model::EffectType type, int slot, int track)
{
    model::EffectSlot s = now;
    if (s.type == type || ! fxTypeAllowed(slot, type))
        return s;
    auto& mem = s.memory;
    if (s.type != model::EffectType::Off) // FX-007: remember the settings this type leaves with
    {
        auto it = std::find_if(mem.begin(), mem.end(), [&](const auto& e) { return e.type == s.type; });
        if (it != mem.end())
            *it = settingsOf(s);
        else
            mem.push_back(settingsOf(s));
    }
    auto it = std::find_if(mem.begin(), mem.end(), [&](const auto& e) { return e.type == type; });
    s.preset = {}; // the new type's own preset comes back with its settings, else none
    if (type == model::EffectType::Off)
    {
        s.params.fill(0.0); // FX-091
        s.shiftParams.reset();
        s.extraParams.clear();
        s.sync = s.lookAhead = false;
        s.type1 = s.type2 = 0;
    }
    else if (it != mem.end()) // FX-006: the type's last values in this slot
    {
        s.type1 = it->type1;
        s.type2 = it->type2;
        s.params = it->params;
        s.shiftParams = it->shiftParams;
        s.extraParams = it->extraParams;
        s.sync = it->sync;
        s.lookAhead = it->lookAhead;
        s.preset = it->preset;
        mem.erase(it);
    }
    else
    {
        applyDefaults(s, type, fxSlotBit(slot)); // FX-092
        if (type == model::EffectType::Ducker && fxSlotBit(slot) == fx::kSlotInsert)
            s.type1 = track & (base::kTracks - 1); // FX-1262: a new Ducker's SOURCE is its own track
    }
    s.type = type;
    return s;
}

bool selectFxType(edit::CommandBus& bus, int slot, int scene, int track, model::EffectType type)
{
    if (! fxTypeAllowed(slot, type))
        return false;
    return commit(bus, slot, scene, track, withFxType(fxSlotOf(bus.project(), slot, scene, track), type, slot, track),
                  "FX TYPE", edit::Coalesce::No);
}

bool setFxBypass(edit::CommandBus& bus, int slot, int scene, int track, bool on)
{
    auto next = fxSlotOf(bus.project(), slot, scene, track);
    next.bypass = on;
    return commit(bus, slot, scene, track, std::move(next), "FX BYPASS", edit::Coalesce::No);
}

bool writeFxKnob(model::EffectSlot& s, const fx::EffectParamSet* set, std::uint8_t bit, int k, double value)
{
    if (k < 0 || k >= base::kEffectKnobs)
        return false;
    if (k < base::kKnobs)
    {
        s.params[static_cast<std::size_t>(k)] = value;
        return true;
    }
    const auto* param = set ? fx::paramByK(*set, k) : nullptr;
    if (! param || s.knob(k, static_cast<double>(fx::defaultFor(*param, bit))) == value)
        return false;
    if (k < base::kEffectPage)
    {
        if (! s.shiftParams)
        {
            s.shiftParams.emplace();
            for (const auto& d : set->params)
                if (d.k >= base::kKnobs && d.k < base::kEffectPage)
                    (*s.shiftParams)[static_cast<std::size_t>(d.k - base::kKnobs)] =
                        static_cast<double>(fx::defaultFor(d, bit));
        }
        (*s.shiftParams)[static_cast<std::size_t>(k - base::kKnobs)] = value;
    }
    else
    {
        const auto old = s.extraParams.size();
        if (old < base::kEffectKnobs - base::kEffectPage)
        {
            s.extraParams.resize(base::kEffectKnobs - base::kEffectPage);
            for (const auto& d : set->params)
                if (d.k >= base::kEffectPage && d.k < base::kEffectKnobs &&
                    static_cast<std::size_t>(d.k - base::kEffectPage) >= old)
                    s.extraParams[static_cast<std::size_t>(d.k - base::kEffectPage)] =
                        static_cast<double>(fx::defaultFor(d, bit));
        }
        s.extraParams[static_cast<std::size_t>(k - base::kEffectPage)] = value;
    }
    return true;
}

bool setFxKnob(edit::CommandBus& bus, int slot, int scene, int track, int k, double value01)
{
    if (k < 0 || k >= base::kEffectKnobs)
        return false;
    auto next = fxSlotOf(bus.project(), slot, scene, track);
    const auto bit = fxSlotBit(slot);
    const auto* set = fx::effectParams(idOf(next.type), bit);
    const auto* param = set != nullptr ? fx::paramByK(*set, k) : nullptr;
    if (! writeFxKnob(next, set, bit, k, std::clamp(value01, 0.0, 1.0)))
        return false;
    const std::string_view label = param != nullptr && ! param->label.empty() ? param->label : std::string_view("FX");
    return commit(bus, slot, scene, track, std::move(next), label, edit::Coalesce::Yes, false,
                  static_cast<std::uint64_t>(k) + 1);
}

bool setFxKnobs(edit::CommandBus& bus, int slot, int scene, int track, std::span<const FxKnobEdit> edits,
                std::uint64_t gesture, std::string_view label)
{
    if (edits.empty())
        return false;
    auto next = fxSlotOf(bus.project(), slot, scene, track);
    const auto bit = fxSlotBit(slot);
    const auto* set = fx::effectParams(idOf(next.type), bit);
    bool any = false;
    for (const auto& e : edits)
        any |= writeFxKnob(next, set, bit, e.k, std::clamp(e.value01, 0.0, 1.0));
    if (! any)
        return false;
    const std::uint64_t subkey = gesture != 0 ? (kFxGestureSubkeyBit | gesture) : 0;
    return commit(bus, slot, scene, track, std::move(next), label.empty() ? std::string_view("FX") : label,
                  edit::Coalesce::Yes, false, subkey);
}

int fxOptionValue(const model::EffectSlot& s, std::string_view key) noexcept
{
    if (key == "type1")
        return s.type1;
    if (key == "type2")
        return s.type2;
    if (key == "sync")
        return s.sync ? 1 : 0;
    if (key == "lookAhead")
        return s.lookAhead ? 1 : 0;
    return 0;
}

bool setFxOption(edit::CommandBus& bus, int slot, int scene, int track, std::string_view key, int value,
                 bool ignoreSceneBpm)
{
    const auto& now = fxSlotOf(bus.project(), slot, scene, track);
    auto next = now;
    if (key == "type1")
        next.type1 = value;
    else if (key == "type2")
        next.type2 = value;
    else if (key == "lookAhead")
        next.lookAhead = value != 0;
    else if (key == "sync")
    {
        next.sync = value != 0;
        if (next.sync != now.sync) // FX-073: the time / rate knobs move to the other grid
            if (const auto* set = fx::effectParams(idOf(now.type), fxSlotBit(slot)))
            {
                const double bpm = ignoreSceneBpm ? bus.project().settings.tempo : tempoOf(bus.project(), scene);
                for (const auto& d : set->params)
                    if (fx::hasSync(d.family) && d.k >= 0 && d.k < base::kKnobs)
                    {
                        auto& v = next.params[static_cast<std::size_t>(d.k)];
                        v = static_cast<double>(fx::convertSync(static_cast<float>(v), d.family, next.sync, bpm));
                    }
            }
    }
    else
        return false; // the effect's own options are not in the model yet
    const auto* set = fx::effectParams(idOf(now.type), fxSlotBit(slot));
    const fx::EffectOptionDef* opt = nullptr;
    if (set != nullptr)
        for (const auto& o : set->options)
            if (o.key == key)
            {
                opt = &o;
                break;
            }
    const std::string_view label = opt != nullptr && ! opt->label.empty() ? opt->label : std::string_view("FX");
    const bool enumCoalesce = opt != nullptr && ! opt->enumLabels.empty();
    const std::uint64_t subkey = enumCoalesce ? (key == "type1" ? 0x201ULL : 0x202ULL) : 0;
    return commit(bus, slot, scene, track, std::move(next), label,
                  enumCoalesce ? edit::Coalesce::Yes : edit::Coalesce::No, false, subkey);
}
bool selectFxPlugin(edit::CommandBus& bus, int slot, int scene, int track, const std::string& id,
                    const std::string& name, const std::string& path)
{
    if (id.empty())
        return selectFxType(bus, slot, scene, track, model::EffectType::Off);
    const auto& now = fxSlotOf(bus.project(), slot, scene, track);
    if (now.type == model::EffectType::Plugin && now.plugin.id == id)
        return false;
    auto next = withFxType(now, model::EffectType::Plugin, slot, track);
    if (next.type != model::EffectType::Plugin)
        return false;         // the slot kind cannot hold it
    if (next.plugin.id != id) // the plug-in this slot hosted before comes back with its state (FX-007's rule)
        next.plugin = {};
    next.plugin.id = id;
    next.plugin.name = name;
    next.plugin.path = path;
    return commit(bus, slot, scene, track, std::move(next), "SELECT PLUGIN", edit::Coalesce::No, true);
}

bool assignFxPluginAxis(edit::CommandBus& bus, int slot, int scene, int track, int axis, std::uint32_t id,
                        std::string_view symbol)
{
    if (! base::validFxSlot(slot) || axis < 0 || axis > 1)
        return false;
    const auto& fx = fxSlotOf(bus.project(), slot, scene, track);
    const auto& axes = fx.plugin.xyParams;
    const auto otherSymbol = fx.plugin.xySymbol(1 - axis);
    const bool sameOther = ! symbol.empty() && ! otherSymbol.empty() ? otherSymbol == symbol : axes[1 - axis] == id;
    if (fx.type != model::EffectType::Plugin || fx.plugin.id.empty() ||
        (axes[axis] == id && fx.plugin.xySymbol(axis) == symbol) || (id != UINT32_MAX && sameOther))
        return false;
    return bus.execute(std::make_unique<AssignFxAxis>(effectValue(slot, scene, track), axis, id, symbol));
}

std::unique_ptr<edit::Command> clearFxPluginAxis(const model::Project& project, int slot, int scene, int track, int axis,
                                                 std::uint32_t id)
{
    if (! base::validFxSlot(slot) || axis < 0 || axis > 1)
        return nullptr;
    const auto& plugin = fxSlotOf(project, slot, scene, track).plugin;
    if (id == UINT32_MAX || plugin.xyParams[static_cast<std::size_t>(axis)] != id ||
        ! plugin.xySymbol(static_cast<std::size_t>(axis)).empty())
        return nullptr;
    return std::make_unique<AssignFxAxis>(effectValue(slot, scene, track), axis, UINT32_MAX, std::string_view {});
}

bool recordFxPluginState(edit::CommandBus& bus, int slot, int scene, int track, const std::string& stateId)
{
    const auto& now = fxSlotOf(bus.project(), slot, scene, track);
    if (now.plugin.id.empty() || now.plugin.state == stateId)
        return false;
    bus.execute(std::make_unique<RecordFxState>(effectValue(slot, scene, track), stateId));
    bus.markModified({}); // dirty without an undo step (the chunk itself came with the change)
    return true;
}

bool setFxPluginState(edit::CommandBus& bus, int slot, int scene, int track, const std::string& stateId,
                      const std::string& presetRef, std::string_view label, const model::PresetMark* mark)
{
    const auto& now = fxSlotOf(bus.project(), slot, scene, track);
    if (now.type != model::EffectType::Plugin || now.plugin.id.empty())
        return false;
    auto next = now;
    next.plugin.state = stateId;
    next.plugin.preset = presetRef;
    if (mark != nullptr)
        next.plugin.mark = *mark;
    return commit(bus, slot, scene, track, std::move(next), label, edit::Coalesce::No, true);
}

bool setFxPluginMark(edit::CommandBus& bus, int slot, int scene, int track, const model::PresetMark& mark,
                     std::string_view label)
{
    const auto& now = fxSlotOf(bus.project(), slot, scene, track);
    if (now.type != model::EffectType::Plugin || now.plugin.id.empty() || now.plugin.mark == mark)
        return false;
    return setFxPluginState(bus, slot, scene, track, now.plugin.state, now.plugin.preset, label, &mark);
}

int fxEngineSlot(int slot, int track) noexcept
{
    const auto kind = static_cast<base::FxSlot>(slot);
    const int unit = base::insertFxUnit(kind);
    if (unit >= 0)
        return engine::fxbank::insertSlot(track & (base::kTracks - 1), unit);
    return engine::fxbank::busSlot(kind);
}

void fxSlotOfEngine(int engineSlot, int& slot, int& track) noexcept
{
    if (engineSlot >= 0 && engineSlot < engine::fxbank::kInsertSlots)
    {
        slot = static_cast<int>(base::insertFxSlot(engineSlot % engine::fxbank::kInsertUnits));
        track = engineSlot / engine::fxbank::kInsertUnits;
        return;
    }
    slot = static_cast<int>(engine::fxbank::busAddress(engineSlot));
    track = 0;
}
} // namespace domain
