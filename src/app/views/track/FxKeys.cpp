#include "app/SettingsValues.h"
#include "app/views/track/FxKeys.h"

#include "base/DynamicEq.h"
#include "base/FxSlot.h"

#include "app/EngineHost.h"
#include "app/views/track/TrackShared.h"
#include "domain/FxEdits.h"
#include "domain/StepEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/fx/FxModel.h"
#include "fx/EffectDescriptor.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/Knobs.h"
#include "model/LockEnds.h"
#include "model/Project.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

namespace app::track
{
namespace
{
using Entry = FxKeys::Entry;

// A bell can be narrower than a shelf. Start the encoder at the audible Q and
// preserve the stored bell width until the user actually changes the shelf.
float eqValue(const model::EffectSlot& slot, int k, float value) noexcept
{
    namespace d = base::deq;
    const float v = d::normalized(value);
    if (k >= base::kKnobs && (k - base::kKnobs) % d::Count == d::Q)
    {
        const int band = (k - base::kKnobs) / d::Count;
        if (d::choice(static_cast<float>(slot.knob(d::index(band, d::Shape), 0.5))) != d::Bell)
            return std::min(v, d::kShelfQSteps / d::kQSteps);
    }
    return v;
}

int formatKnob(const void* ctx, float v, char* buf, int size) noexcept
{
    const auto& e = *static_cast<const Entry*>(ctx);
    if (e.div)
        return fx::syncFormatter(e.def->family)(v, buf, size);
    if (e.def->format != nullptr)
        return e.def->format(v, buf, size);
    return fx::format(e.def->family, v, false, buf, size);
}

// The live coarse step of a time knob (fx::coarseMultiplier at the CURRENT value), as a fraction of the range.
// The entry's own grid: the sync form's grid is not the free grid, and the free DUCKER grids differ per param.
float liveCoarse(const void* ctx, float v) noexcept
{
    const auto& e = *static_cast<const Entry*>(ctx);
    const fx::Grid g = e.div ? (e.def->sync.span() > 0 ? e.def->sync : fx::syncGrid(e.def->family)) : e.def->free;
    const float span = static_cast<float>(g.span() > 0 ? g.span() : 1);
    return static_cast<float>(fx::coarseMultiplier(g, e.def->family, v, e.div, false)) / span;
}

int formatOption(const void* ctx, float v, char* buf, int size) noexcept
{
    const auto& e = *static_cast<const Entry*>(ctx);
    const int i = static_cast<int>(std::lround(v));
    std::string_view label;
    if (e.opt->enumLabels.empty())
        label = i != 0 ? "ON" : "OFF";
    else if (i >= 0 && i < static_cast<int>(e.opt->enumLabels.size()))
        label = e.opt->enumLabels[static_cast<std::size_t>(i)];
    const int n = std::snprintf(buf, static_cast<std::size_t>(size), "%.*s", static_cast<int>(label.size()), label.data());
    return n < 0 ? 0 : (n < size ? n : size - 1);
}

model::LockSlot lockSlotOf(int slot, int k) noexcept
{
    return model::fxLockSlot(base::insertFxUnit(static_cast<base::FxSlot>(slot)), k);
}
} // namespace

std::string_view FxKeys::knobLabel(const fx::EffectParamDef& d, bool sync) noexcept
{
    if (d.key == "attackCurve")
        return "ATK CURVE";
    if (d.key == "releaseCurve")
        return "REL CURVE";
    const bool ducker = d.family == fx::Family::DuckerAttack || d.family == fx::Family::DuckerRelease;
    return sync && fx::hasSync(d.family) && ! ducker ? std::string_view("DIV") : d.label;
}

FxKeys::FxKeys(Shared& shared) : shared_(shared)
{
    for (const auto* set : fx::effectParamSets())
    {
        if (set == nullptr || set->featureFlag == "fx.test")
            continue;
        for (int s = 0; s < base::kFxSlotCount; ++s)
        {
            const auto bit = domain::fxSlotBit(s);
            if ((set->slotMask & bit) == 0)
                continue;
            const std::string head = std::string(base::effectSlotPrefix(static_cast<base::FxSlot>(s))) + "." + std::string(set->effect) + ".";
            for (const auto& d : set->params)
            {
                for (int div = 0; div < (fx::hasSync(d.family) ? 2 : 1); ++div)
                {
                    const fx::Grid g = div ? (d.sync.span() > 0 ? d.sync : fx::syncGrid(d.family)) : d.free;
                    const float span = static_cast<float>(g.span() > 0 ? g.span() : 1);
                    Entry e;
                    e.slot = s;
                    e.bit = bit;
                    e.effect = set->effect;
                    e.def = &d;
                    e.div = div != 0;
                    const float def = fx::defaultFor(d, bit);
                    e.defaultValue = e.div ? fx::convertSync(def, d.family, true, 120.0) : def;
                    e.spec.label = set->effect == "eq2" && d.label.size() > 10 ? d.shortLabel : knobLabel(d, e.div);
                    e.spec.kind = gui::ColumnSpec::Kind::Continuous;
                    e.spec.minValue = 0;
                    e.spec.maxValue = 1;
                    e.spec.defaultValue = e.defaultValue;
                    e.spec.lockable = bit == fx::kSlotInsert && d.k >= 0 && d.k < base::kKnobs; // FX-078 / FX-094
                    e.spec.bipolar = d.bipolar && ! e.div;
                    e.spec.fineStep = 1.0f / span;
                    e.spec.coarseStep = d.discrete ? e.spec.fineStep :
                        static_cast<float>(fx::coarseMultiplier(g, d.family, e.defaultValue, e.div, false)) / span;
                    if (! d.discrete && ! e.div && fx::coarseIsLive(d.family))
                        e.spec.coarseFor = &liveCoarse; // time knobs re-size the step from the current value
                    e.spec.format = &formatKnob;
                    auto [it, fresh] = entries_.emplace(head + std::string(d.key) + (div ? ".div" : ""), e);
                    if (fresh)
                        it->second.spec.ctx = &it->second;
                }
            }
            for (const auto& o : set->options)
            {
                Entry e;
                e.slot = s;
                e.bit = bit;
                e.effect = set->effect;
                e.opt = &o;
                e.defaultValue = bit == fx::kSlotSend ? o.defSend : (bit == fx::kSlotMaster ? o.defMaster : o.defInsert);
                e.spec.label = o.label;
                e.spec.kind = o.enumLabels.empty() ? gui::ColumnSpec::Kind::Bool : gui::ColumnSpec::Kind::Enum;
                e.spec.minValue = 0;
                e.spec.maxValue = o.enumLabels.empty() ? 1.0f : static_cast<float>(o.enumLabels.size() - 1);
                e.spec.defaultValue = e.defaultValue;
                e.spec.format = &formatOption;
                auto [it, fresh] = entries_.emplace(head + std::string(o.key), e);
                if (fresh)
                    it->second.spec.ctx = &it->second;
            }
        }
    }
}

const Entry* FxKeys::find(std::string_view key) const
{
    const auto it = entries_.find(key);
    return it == entries_.end() ? nullptr : &it->second;
}

const gui::ColumnSpec* FxKeys::spec(std::string_view key) const
{
    const auto* e = find(key);
    return e != nullptr ? &e->spec : nullptr;
}

float FxKeys::defaultOf(std::string_view key) const
{
    const auto* e = find(key);
    return e != nullptr ? e->defaultValue : 0.0f;
}

int FxKeys::knobOf(std::string_view key) const
{
    const auto* e = find(key);
    return e != nullptr && e->def != nullptr && e->def->k < base::kKnobs ? e->def->k : -1;
}

std::string_view FxKeys::effectOf(std::string_view key) const
{
    const auto* e = find(key);
    return e != nullptr ? e->effect : std::string_view {};
}

int FxKeys::slotOf(std::string_view key) const
{
    const auto* e = find(key);
    return e != nullptr ? e->slot : -1;
}

float FxKeys::get(std::string_view key, std::uint16_t scope) const
{
    const auto* e = find(key);
    if (e == nullptr)
        return 0;
    const auto& s = domain::fxSlotOf(shared_.project(), e->slot, scope >> 4 & (base::kScenes - 1),
                                     scope & (base::kTracks - 1));
    if (engine::fxbank::effectIdOf(s.type) != e->effect)
        return e->defaultValue; // another effect holds the slot
    if (e->def != nullptr)
    {
        const float v = static_cast<float>(s.knob(e->def->k, static_cast<double>(e->defaultValue)));
        return s.type == model::EffectType::DynamicEq ? eqValue(s, e->def->k, v) : v;
    }
    return static_cast<float>(domain::fxOptionValue(s, e->opt->key));
}

void FxKeys::set(std::string_view key, std::uint16_t scope, float value)
{
    const auto* e = find(key);
    if (e == nullptr)
        return;
    const int scene = scope >> 4 & (base::kScenes - 1), track = scope & (base::kTracks - 1);
    const auto& s = domain::fxSlotOf(shared_.project(), e->slot, scene, track);
    if (engine::fxbank::effectIdOf(s.type) != e->effect)
        return;
    if (e->def != nullptr)
    {
        float target = e->spec.clamp(value);
        if (s.type == model::EffectType::DynamicEq)
        {
            target = eqValue(s, e->def->k, value);
            const float current = static_cast<float>(s.knob(e->def->k, static_cast<double>(e->defaultValue)));
            if (target == eqValue(s, e->def->k, current))
                return;
        }
        const double knobValue = static_cast<double>(target);
        const int unit = base::insertFxUnit(static_cast<base::FxSlot>(e->slot));
        if (e->spec.lockable && unit >= 0 && shared_.ctx.motionGesture)
            shared_.ctx.motionGesture(params::spec(params::fxParamId(unit, e->def->k)).key,
                                      base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track}), knobValue);
        domain::setFxKnob(shared_.bus(), e->slot, scene, track, e->def->k, knobValue);
    }
    else
        domain::setFxOption(shared_.bus(), e->slot, scene, track, e->opt->key,
                            static_cast<int>(std::lround(e->spec.clamp(value))),
                            playsAtProjectTempo(shared_.ctx.settings, shared_.project(), scene));
}

void FxKeys::setParams(std::uint16_t scope, std::span<const ParamEdit> edits, std::uint64_t gesture)
{
    if (edits.empty())
        return;
    if (edits.size() > base::kEffectKnobs || (gesture == 0 && edits.size() <= 1))
    {
        gui::ParamSource::setParams(scope, edits, gesture);
        return;
    }
    const int scene = scope >> 4 & (base::kScenes - 1), track = scope & (base::kTracks - 1);
    int slot = -1;
    std::array<const Entry*, base::kEffectKnobs> matched {};
    for (std::size_t i = 0; i < edits.size(); ++i)
    {
        const auto* e = find(edits[i].key);
        if (e == nullptr || e->def == nullptr)
        {
            gui::ParamSource::setParams(scope, edits, gesture);
            return;
        }
        const auto& s = domain::fxSlotOf(shared_.project(), e->slot, scene, track);
        if (engine::fxbank::effectIdOf(s.type) != e->effect || (slot >= 0 && slot != e->slot))
        {
            gui::ParamSource::setParams(scope, edits, gesture);
            return;
        }
        slot = e->slot;
        matched[i] = e;
    }
    std::array<domain::FxKnobEdit, base::kEffectKnobs> knobEdits {};
    std::string_view firstLabel;
    for (std::size_t i = 0; i < edits.size(); ++i)
    {
        const auto* e = matched[i];
        if (firstLabel.empty())
            firstLabel = e->def->label;
        const double target = static_cast<double>(e->spec.clamp(edits[i].value));
        const int unit = base::insertFxUnit(static_cast<base::FxSlot>(e->slot));
        if (e->spec.lockable && unit >= 0 && shared_.ctx.motionGesture)
            shared_.ctx.motionGesture(params::spec(params::fxParamId(unit, e->def->k)).key,
                                      base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track}), target);
        knobEdits[i] = {e->def->k, target};
    }
    if (gesture != 0)
    {
        // Both axes of a stroke share one undo label, regardless of which axis moved first.
        const auto id = matched[0]->effect;
        firstLabel = id == "trancegate" ? "TRANCE GATE" : "EQ";
        if (fx::isStockStyle(id))
            if (const auto* effect = fx::EffectRegistry::builtin().find(id))
                firstLabel = effect->name;
    }
    domain::setFxKnobs(shared_.bus(), slot, scene, track, {knobEdits.data(), edits.size()}, gesture,
                       firstLabel.empty() ? std::string_view("FX") : firstLabel);
}

const model::StepLock* FxKeys::lockAt(const Entry& e, std::uint16_t scope, int step) const
{
    if (! e.spec.lockable || e.def == nullptr || step < 1 || step > base::kStepsPerPattern)
        return nullptr;
    const auto& pat = shared_.project().scenes[static_cast<std::size_t>(scope >> 4 & (base::kScenes - 1))]
                          .patterns[static_cast<std::size_t>(shared_.pattern())];
    return pat.lock(step - 1, scope & (base::kTracks - 1), lockSlotOf(e.slot, e.def->k));
}

bool FxKeys::lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const
{
    const auto* e = find(key);
    const auto* l = e != nullptr ? lockAt(*e, scope, step) : nullptr;
    if (l == nullptr)
        return false;
    value = static_cast<float>(l->value);
    return true;
}

std::string_view FxKeys::motionKey(std::string_view key, std::uint16_t scope) const
{
    const auto* e = find(key);
    if (e == nullptr || e->def == nullptr || ! e->spec.lockable || e->def->k < 0 || e->def->k >= base::kKnobs)
        return {};
    const int unit = base::insertFxUnit(static_cast<base::FxSlot>(e->slot));
    if (unit < 0)
        return {};
    const int scene = scope >> 4 & (base::kScenes - 1), track = scope & (base::kTracks - 1);
    const auto& s = domain::fxSlotOf(shared_.project(), e->slot, scene, track);
    if (engine::fxbank::effectIdOf(s.type) != e->effect)
        return {}; // another effect holds the slot
    return params::spec(params::fxParamId(unit, e->def->k)).key;
}

void FxKeys::setLock(std::string_view key, std::uint16_t scope, int step, float value)
{
    const auto* e = find(key);
    if (e == nullptr || ! e->spec.lockable || step < 1 || step > base::kStepsPerPattern)
        return;
    const edit::StepAt at {base::SceneIndex {scope >> 4 & (base::kScenes - 1)}, base::PatternIndex {shared_.pattern()},
                           base::TrackIndex {scope & (base::kTracks - 1)}, step - 1};
    edit::SetStepLock::Lock lock {};
    lock.value = static_cast<double>(e->spec.clamp(value));
    if (const auto* old = lockAt(*e, scope, step))
    {
        lock.change = old->change; // an edit keeps the lock's end mode
        if (old->value == lock.value)
            return;
    }
    shared_.bus().execute(std::make_unique<edit::SetStepLock>(at, lockSlotOf(e->slot, e->def->k), lock));
}

void FxKeys::setLocks(std::uint16_t scope, std::span<const LockEdit> edits, std::uint64_t gesture)
{
    std::vector<std::unique_ptr<edit::Command>> cmds;
    cmds.reserve(edits.size());
    const base::SceneIndex scene {scope >> 4 & (base::kScenes - 1)};
    const base::PatternIndex pattern {shared_.pattern()};
    const base::TrackIndex track {scope & (base::kTracks - 1)};
    for (const auto& item : edits)
    {
        const auto* e = find(item.key);
        if (e == nullptr || ! e->spec.lockable || item.step < 1 || item.step > base::kStepsPerPattern)
            continue;
        const edit::StepAt at {scene, pattern, track, item.step - 1};
        edit::SetStepLock::Lock lock {};
        lock.value = static_cast<double>(e->spec.clamp(item.value));
        if (const auto* old = lockAt(*e, scope, item.step))
        {
            lock.change = old->change; // an edit keeps the lock's end mode
            if (old->value == lock.value)
                continue;
        }
        auto point = std::make_unique<edit::SetStepLock>(at, lockSlotOf(e->slot, e->def->k), lock);
        if (item.automation)
            point->playOnRest(shared_.bus().project());
        cmds.push_back(std::move(point));
    }
    shared_.bus().execute(edit::asOne(std::move(cmds), edit::Coalesce::Yes, gesture));
}

int FxKeys::clearLocks(std::string_view key, std::uint16_t scope, base::StepMask steps, bool apply)
{
    const auto* e = find(key);
    if (e == nullptr || ! e->spec.lockable || e->def == nullptr)
        return 0;
    return domain::clearLocks(shared_.bus(),
                              {scope >> 4 & (base::kScenes - 1), shared_.pattern(), scope & (base::kTracks - 1)},
                              static_cast<int>(lockSlotOf(e->slot, e->def->k)), steps, apply);
}

int FxKeys::lockEndOf(std::string_view key, std::uint16_t scope, int step) const
{
    const auto* e = find(key);
    const auto* l = e != nullptr ? lockAt(*e, scope, step) : nullptr;
    return l != nullptr ? model::lockend::of(l->change) : -1;
}

unsigned FxKeys::lockEnds(std::string_view key) const
{
    const auto* e = find(key);
    return e != nullptr && e->spec.lockable && e->def != nullptr ? model::lockend::modes(lockSlotOf(e->slot, e->def->k))
                                                                 : 0;
}

void FxKeys::setLockEnd(std::string_view key, std::uint16_t scope, int step, int mode)
{
    if (step >= 1 && step <= base::kStepsPerPattern)
        setLockEnds(key, scope, base::stepBit(step - 1), mode);
}

void FxKeys::setLockEnds(std::string_view key, std::uint16_t scope, base::StepMask steps, int mode)
{
    const auto* e = find(key);
    if (e == nullptr || ((lockEnds(key) >> mode) & 1u) == 0)
        return;
    std::vector<std::unique_ptr<edit::Command>> edits;
    for (int i = 0; i < base::kStepsPerPattern; ++i)
    {
        if (! steps[i])
            continue;
        const int step = i + 1;
        const auto* l = lockAt(*e, scope, step);
        if (l == nullptr || model::lockend::of(l->change) == mode)
            continue;
        const edit::StepAt at {base::SceneIndex {scope >> 4 & (base::kScenes - 1)},
                               base::PatternIndex {shared_.pattern()}, base::TrackIndex {scope & (base::kTracks - 1)},
                               step - 1};
        edits.push_back(std::make_unique<edit::SetStepLock>(
            at, lockSlotOf(e->slot, e->def->k), edit::SetStepLock::Lock {l->value, model::lockend::change(mode)},
            edit::Coalesce::No));
    }
    shared_.bus().execute(edit::asOne(std::move(edits))); // one undo step for the tap
}

namespace
{
bool sameLive(const engine::fxbank::FxInsertLive& a, const engine::fxbank::FxInsertLive& b) noexcept
{
    return a.track == b.track && a.type == b.type && a.value == b.value && a.moved == b.moved;
}
} // namespace

void FxKeys::pollLive() const
{
    if (shared_.ctx.engine == nullptr)
        return;
    if (polledMs_ >= 0.0 && frameMs_ >= polledMs_ && frameMs_ - polledMs_ < kLivePollMs)
        return;
    polledMs_ = frameMs_;
    const auto feed = shared_.ctx.engine->feed();
    if (sameLive(feed.fxInserts, live_) && static_cast<int>(feed.scene) == liveScene_)
        return;
    const auto& n = feed.fxInserts;
    const bool all = n.track != live_.track || static_cast<int>(feed.scene) != liveScene_;
    for (std::size_t u = 0; u < unitSerial_.size(); ++u) // an LFO on FX2 leaves the FX1 page
        if (all || n.type[u] != live_.type[u] || n.value[u] != live_.value[u] || n.moved[u] != live_.moved[u])
            ++unitSerial_[u];
    live_ = n;
    liveScene_ = feed.scene;
    ++liveSerial_;
}

std::uint32_t FxKeys::liveSerial() const
{
    pollLive();
    return liveSerial_;
}

std::uint32_t FxKeys::liveSerialOf(std::string_view key) const
{
    const auto* e = find(key); // the keys liveOf can answer: an insert's knob
    if (e == nullptr || e->def == nullptr || e->def->k < 0 || e->def->k >= base::kKnobs)
        return 0;
    const int unit = base::insertFxUnit(static_cast<base::FxSlot>(e->slot));
    if (unit < 0)
        return 0;
    pollLive();
    return unitSerial_[static_cast<std::size_t>(unit)]; // its unit's: another insert's LFO does not redraw it
}

bool FxKeys::liveOf(std::string_view key, std::uint16_t scope, float& value) const
{
    const auto* e = find(key);
    if (e == nullptr || e->def == nullptr || e->def->k < 0 || e->def->k >= base::kKnobs ||
        shared_.ctx.engine == nullptr)
        return false;
    const int unit = base::insertFxUnit(static_cast<base::FxSlot>(e->slot));
    if (unit < 0)
        return false; // SEND and MASTER: no track's modulation or locks reach them
    pollLive();
    const int scene = scope >> 4 & (base::kScenes - 1), track = scope & (base::kTracks - 1);
    if (live_.track != track || liveScene_ != scene)
        return false;
    const auto& s = domain::fxSlotOf(shared_.project(), e->slot, scene, track);
    if (engine::fxbank::effectIdOf(s.type) != e->effect)
        return false;
    const auto types = shared_.ctx.engine->engine().fx().types(::fx::SlotKind::Insert);
    if (::fx::typeIndexOf(types, e->effect) != live_.type[static_cast<std::size_t>(unit)])
        return false; // the engine has not taken the new effect yet
    const auto u = static_cast<std::size_t>(unit);
    const int k = e->def->k;
    // Not moved (no lock, no modulation): the knob's own value (get's, for this knob 1–6 of this slot's effect), so a
    // knob being turned shows no stale marker while the engine catches up.
    value = ((live_.moved[u] >> k) & 1u) != 0 ? live_.value[u][static_cast<std::size_t>(k)]
                                               : static_cast<float>(s.params[static_cast<std::size_t>(k)]);
    return true;
}

std::string_view FxKeys::knobKey(int slot, const fx::EffectDescriptor& d, std::string_view param, bool sync) const
{
    if (param.substr(0, 3) != "fx.")
        return {};
    std::string k = std::string(base::effectSlotPrefix(static_cast<base::FxSlot>(slot))) + "." + std::string(param.substr(3));
    if (sync)
        if (const auto it = entries_.find(k + ".div"); it != entries_.end())
            return it->first;
    (void) d;
    const auto it = entries_.find(k);
    return it == entries_.end() ? std::string_view {} : std::string_view(it->first);
}

std::string_view FxKeys::keyOfKnob(int slot, std::string_view effect, int k, bool sync) const
{
    std::string_view plain;
    for (const auto& [key, e] : entries_)
        if (e.slot == slot && e.def != nullptr && e.def->k == k && e.effect == effect)
        {
            if (e.div == sync)
                return key;
            if (! e.div)
                plain = key;
        }
    return plain;
}

std::string_view FxKeys::optionKey(int slot, std::string_view option) const
{
    if (option.substr(0, 3) != "fx.")
        return {};
    const auto it = entries_.find(std::string(base::effectSlotPrefix(static_cast<base::FxSlot>(slot))) + "." + std::string(option.substr(3)));
    return it == entries_.end() ? std::string_view {} : std::string_view(it->first);
}

bool FxKeys::optionMomentary(int slot, std::string_view option) const
{
    const auto key = optionKey(slot, option);
    const auto* e = key.empty() ? nullptr : find(key);
    return e != nullptr && e->opt != nullptr && e->opt->momentary;
}
} // namespace app::track
