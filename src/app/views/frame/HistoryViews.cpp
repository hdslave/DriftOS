// UNDO / REDO (gui/screens/history/HistoryView.h) over the bus's history: what each step is called, where it was made
// and what it changed.
//
// A step holds only the value it puts back. The one on its other side is what the next step towards NOW puts back in
// the same place, or what the project holds there; where a step between them replaced the whole track, pattern or
// scene, the row shows the one value it knows ("FROM 64"). The device in an effect slot and the SYNC that a value reads
// with are found the same way, as they were when the step was made. A row that knows all of this is kept as it is.
#include "app/UiRouter.h"
#include "app/views/frame/FrameParts.h"
#include "base/Compiler.h"
#include "base/FxSlot.h"
#include "domain/FrameOps.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/fx/FxModel.h"
#include "fx/Knobs.h"
#include "gui/core/Columns.h"
#include "gui/screens/history/HistoryView.h"
#include "model/Project.h"
#include "params/Display.h"
#include "params/Params.h"

#include <algorithm>
#include <bit>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace app::frame
{
namespace
{
using edit::Command;
using edit::CommandGroup;
using edit::CommandKind;
using edit::SetParam;
using edit::SetStepCell;
using edit::SetStepLock;
using edit::Structure;
using gui::screens::HistoryView;

constexpr std::string_view kDot = " \xC2\xB7 ", kArrow = " \xE2\x86\x92 ";

template <typename T>
const T& as(const Command& c) noexcept // its kind() says so
{
    return static_cast<const T&>(c);
}

// The one value a step is about: the step itself, the only edit in a group, or the cell in a group that also clears
// the cell's own locks. Null: more than one, or an edit of another kind.
const Command* valueOf(const Command& step)
{
    switch (step.kind())
    {
    case CommandKind::SetParam:
    case CommandKind::SetStepCell:
    case CommandKind::SetStepLock:
        return &step;
    case CommandKind::SetValue:
        return domain::heldFxSlot(step).value != nullptr ? &step : nullptr;
    case CommandKind::Group:
    {
        const auto& parts = as<CommandGroup>(step).children();
        if (parts.size() == 1)
            return valueOf(*parts.front());
        const auto cell = std::ranges::find(parts, CommandKind::SetStepCell, [](const auto& c) { return c->kind(); });
        if (cell == parts.end())
            return nullptr;
        const auto& at = as<SetStepCell>(**cell).at();
        for (const auto& part : parts)
            if (part != *cell && (part->kind() != CommandKind::SetStepLock || as<SetStepLock>(*part).at() != at))
                return nullptr;
        return cell->get();
    }
    default:
        return nullptr;
    }
}

// Where in the project one value stands.
struct Target
{
    CommandKind kind {}; // SetParam, SetStepCell, SetStepLock; SetValue: an effect
    base::Scope scope {};
    base::PatternIndex pattern {}; // a step's
    int step = -1;
    int effectSlot = -1; // an effect's, and that of an insert's knob
    params::ParamId param {};
    model::LockSlot lock {};
    friend bool operator== (const Target&, const Target&) = default;
};
Target paramTarget(params::ParamId id, base::Scope at)
{
    const int unit = at.isTrack() ? params::fxParamUnit(id) : -1;
    return {.kind = CommandKind::SetParam,
            .scope = at,
            .effectSlot = unit >= 0 ? static_cast<int>(base::insertFxSlot(unit)) : -1,
            .param = id};
}
Target effectTarget(base::Scope at, int slot)
{
    return {.kind = CommandKind::SetValue, .scope = at, .effectSlot = slot};
}
Target stepTarget(const edit::StepAt& at)
{
    return {.kind = CommandKind::SetStepCell,
            .scope = base::Scope::ofTrack(at.scene, at.track),
            .pattern = at.pattern,
            .step = at.step};
}
std::optional<Target> targetOf(const Command& c)
{
    switch (c.kind())
    {
    case CommandKind::SetParam:
        return paramTarget(as<SetParam>(c).id(), as<SetParam>(c).scope());
    case CommandKind::SetStepCell:
        return stepTarget(as<SetStepCell>(c).at());
    case CommandKind::SetStepLock:
    {
        auto t = stepTarget(as<SetStepLock>(c).at());
        t.kind = CommandKind::SetStepLock;
        t.lock = as<SetStepLock>(c).slot();
        return t;
    }
    case CommandKind::SetValue:
        if (const auto held = domain::heldFxSlot(c); held.value != nullptr)
            return effectTarget(held.where.scope, held.where.effectSlot);
        return std::nullopt;
    default:
        return std::nullopt;
    }
}

// `change` replaces something the value at `t` is a part of, whole.
bool covers(const edit::StructuralChange& change, const Target& t)
{
    const bool sameScene = change.scope.scene == t.scope.scene;
    const bool sameTrack = ! change.scope.track.valid() || change.scope.track == t.scope.track;
    switch (change.kind)
    {
    case Structure::Project:
        return true;
    case Structure::Scene:
        return sameScene && t.scope.scene.valid();
    case Structure::Pattern:
    case Structure::Cells:
    case Structure::Locks:
        return t.pattern.valid() && sameScene && sameTrack &&
               (! change.pattern.valid() || change.pattern == t.pattern);
    case Structure::Effect:
        return t.effectSlot >= 0 && sameScene && sameTrack &&
               (change.effectSlot < 0 || change.effectSlot == t.effectSlot);
    case Structure::Name: // no parameter is among these
    case Structure::SamplePoolAppend:
    case Structure::Arrangement:
    case Structure::MidiLearn:
    case Structure::Motion:
    case Structure::InsertOrder:
        return false;
    case Structure::Sample:
        if (! change.scope.track.valid()) // the pool
            return false;
        [[fallthrough]];
    default: // a track or one of its parts, a scene's or the project's settings: a parameter may be among them
        return ! t.pattern.valid() && sameScene && change.scope.track == t.scope.track &&
               (t.effectSlot < 0 || change.kind == Structure::Track);
    }
}

// What `step` puts where a value stands.
struct Bearing
{
    bool any = false;
    const Command* value = nullptr; // null with `any`: something this cannot read
};
constexpr Bearing kUnknown {true, nullptr};

// `device`: only which device an effect slot has and its SYNC count, not where its knobs are.
Bearing bearingOf(const Command& step, const Target& t, bool device)
{
    if (step.kind() == CommandKind::Group)
    {
        const auto& parts = as<CommandGroup>(step).children();
        for (auto part = parts.rbegin(); part != parts.rend(); ++part) // the last one's word counts
            if (const auto b = bearingOf(**part, t, device); b.any)
                return b;
        return {};
    }
    const auto own = targetOf(step);
    if (own && *own == t)
        return {true, &step};
    switch (step.kind())
    {
    case CommandKind::SetParam: // an insert's knob is a parameter of its track too
        if (t.kind == CommandKind::SetValue && ! device && own->effectSlot == t.effectSlot && own->scope == t.scope)
            return kUnknown;
        return {};
    case CommandKind::SetStepCell:
        return {};
    case CommandKind::SetStepLock:
        if (as<SetStepLock>(step).setsTrigger() && stepTarget(as<SetStepLock>(step).at()) == t)
            return kUnknown;
        return {};
    default:
        break;
    }
    edit::ChangeSet changes;
    step.collectChanges(changes);
    return std::ranges::any_of(changes.structural(), [&](const auto& c) { return covers(c, t); }) ||
                   (t.kind == CommandKind::SetParam && changes.touches(t.param))
               ? kUnknown
               : Bearing {};
}

// ---- texts
APP_PRINTF_FORMAT(1, 2) std::string text(const char* format, ...)
{
    char buf[96];
    std::va_list args;
    va_start(args, format);
    const int n = std::vsnprintf(buf, sizeof buf, format, args);
    va_end(args);
    return {buf, static_cast<std::size_t>(std::clamp(n, 0, static_cast<int>(sizeof buf) - 1))};
}

std::string_view deviceName(const model::EffectSlot& s)
{
    return s.type == model::EffectType::Plugin && ! s.plugin.name.empty() ? std::string_view(s.plugin.name)
                                                                          : domain::frame::effectName(s.type);
}
const fx::EffectParamSet* knobsOf(const model::EffectSlot& s, int slot)
{
    return fx::effectParams(engine::fxbank::effectIdOf(s.type), domain::fxSlotBit(slot));
}
std::string knobText(const fx::EffectParamDef& d, float v, bool sync)
{
    char buf[32] {};
    if (sync && fx::hasSync(d.family))
        fx::syncFormatter(d.family)(v, buf, sizeof buf);
    else if (d.format != nullptr)
        d.format(v, buf, sizeof buf);
    else
        fx::format(d.family, v, false, buf, sizeof buf);
    return buf;
}

std::pair<std::string, std::string> cellTexts(const model::StepCell& a, const model::StepCell& b)
{
    if (a.trig != b.trig)
    {
        const auto name = [](model::Trig t, model::Trig other) -> std::string {
            constexpr std::string_view names[] = {"OFF", "FULL", "HALF", "PARAM"};
            return t == model::Trig::Full && other == model::Trig::Off
                       ? std::string("ON")
                       : std::string(names[static_cast<std::size_t>(t)]);
        };
        return {name(a.trig, b.trig), name(b.trig, a.trig)};
    }
    if (a.velocity != b.velocity)
        return {text("VEL %d", a.velocity), text("%d", b.velocity)};
    if (a.offset != b.offset)
        return {text("OFFSET %+d", a.offset), text("%+d", b.offset)};
    return {text("RETRIG %d", a.retrig), text("%d", b.retrig)};
}

std::string effectText(const model::EffectSlot& a, const model::EffectSlot& b, int slot)
{
    const auto pair = [](std::string_view from, std::string_view to) {
        return std::string(from) + std::string(kArrow) + std::string(to);
    };
    if (a.type != b.type || a.plugin.id != b.plugin.id)
        return pair(deviceName(a), deviceName(b));
    if (a.bypass != b.bypass)
        return b.bypass ? "BYPASS ON" : "BYPASS OFF";
    const auto* set = knobsOf(a, slot);
    if (set == nullptr)
        return {};
    for (const auto& o : set->options)
        if (const int from = domain::fxOptionValue(a, o.key), to = domain::fxOptionValue(b, o.key); from != to)
        {
            const auto name = [&](int v) {
                return o.enumLabels.empty() ? std::string_view(v != 0 ? "ON" : "OFF")
                       : v >= 0 && v < static_cast<int>(o.enumLabels.size()) ? o.enumLabels[static_cast<std::size_t>(v)]
                                                                             : std::string_view {};
            };
            return pair(name(from), name(to));
        }
    int turned = 0;
    std::string one;
    for (const auto& d : set->params)
    {
        const auto byDefault = static_cast<double>(fx::defaultFor(d, domain::fxSlotBit(slot)));
        const auto from = static_cast<float>(a.knob(d.k, byDefault)), to = static_cast<float>(b.knob(d.k, byDefault));
        if (from != to && ++turned == 1)
            one = pair(knobText(d, from, a.sync), knobText(d, to, b.sync));
    }
    return turned > 1 ? text("%d KNOBS", turned) : one;
}

// A step without one value of its own: how many steps of a pattern it changed, else how many edits it is. "" for one
// that puts something back whole (PASTE TRACK): its name says it.
std::string sizeText(const Command& step)
{
    if (step.kind() != CommandKind::Group)
        return {};
    std::vector<std::uint32_t> steps;
    int edits = 0;
    bool others = false, whole = false;
    const auto count = [&](const auto& self, const Command& c) -> void {
        if (c.kind() == CommandKind::Group)
        {
            for (const auto& part : as<CommandGroup>(c).children())
                self(self, *part);
            return;
        }
        ++edits;
        whole = whole || c.kind() == CommandKind::Exchange;
        if (c.kind() != CommandKind::SetStepCell && c.kind() != CommandKind::SetStepLock)
        {
            others = true;
            return;
        }
        const auto& at = c.kind() == CommandKind::SetStepCell ? as<SetStepCell>(c).at() : as<SetStepLock>(c).at();
        const int place = (at.scene.value() * base::kPatterns + at.pattern.value()) * base::kTracks + at.track.value();
        steps.push_back(static_cast<std::uint32_t>(place * base::kStepsPerPattern + at.step));
    };
    count(count, step);
    if (whole)
        return {};
    if (others)
        return edits > 1 ? text("%d CHANGES", edits) : std::string {};
    std::ranges::sort(steps);
    const auto n = static_cast<int>(std::ranges::unique(steps).begin() - steps.begin());
    return text("%d STEP%s", n, n == 1 ? "" : "S");
}

// The scenes, patterns and tracks a step touches.
std::string placeText(const Command& step)
{
    edit::ChangeSet changes;
    step.collectChanges(changes);
    unsigned scenes = 0, tracks = 0, patterns = 0;
    bool wholeScene = false, whole = false, arranger = false, samples = false;
    const auto add = [&](base::Scope s) {
        if (! s.scene.valid())
            return;
        scenes |= 1u << s.scene.value();
        if (s.track.valid())
            tracks |= 1u << s.track.value();
        else
            wholeScene = true;
    };
    for (const auto& c : changes.params())
        add(c.scope);
    for (const auto& c : changes.structural())
    {
        add(c.scope);
        if (c.pattern.valid())
            patterns |= 1u << c.pattern.value();
        whole = whole || c.kind == Structure::Project;
        arranger = arranger || c.kind == Structure::Arrangement;
        samples = samples || c.kind == Structure::Sample || c.kind == Structure::SamplePoolAppend;
    }
    if (whole || scenes == 0)
        return whole ? "PROJECT" : arranger ? "ARRANGER" : samples ? "SAMPLES" : "PROJECT";
    if (std::popcount(scenes) > 1)
        return text("%d SCENES", std::popcount(scenes));
    auto out = text("SCENE %02d", std::countr_zero(scenes) + 1);
    if (patterns != 0)
        (out += kDot) += std::popcount(patterns) > 1 ? text("%d PATTERNS", std::popcount(patterns))
                                                     : text("PATTERN %02d", std::countr_zero(patterns) + 1);
    if (tracks != 0 && ! wholeScene)
        (out += kDot) += std::popcount(tracks) > 1 ? text("%d TRACKS", std::popcount(tracks))
                                                   : text("TRACK %d", std::countr_zero(tracks) + 1);
    return out;
}

// What is known of an entry of the history for as long as it stays as it is.
struct Known
{
    edit::UndoStack::Id id;
    edit::ChangeSet touched {};             // a group's: a long pass is walked only for what it holds
    std::optional<HistoryView::Step> row {}; // read with everything it depends on: no later step changes it
};

// One step of the history, `index` steps from NOW, read with what lies between them. `known`: the undone steps and the
// others, the newest first.
class Reader
{
public:
    Reader(const edit::CommandBus& bus, const std::vector<Known>& known, std::size_t index, bool undone)
        : bus_(bus), known_(known), index_(index), undone_(undone)
    {
    }

    HistoryView::Step read()
    {
        const auto& c = at(index_);
        const auto* value = valueOf(c);
        HistoryView::Step out {std::string(c.label()), placeText(c),
                               value != nullptr ? changeText(*value) : sizeText(c)};
        if (value != nullptr)
            nameValue(*value, out);
        if (out.name.empty())
            out.name = "EDIT";
        return out;
    }
    bool complete() const noexcept { return complete_; } // see Known::row

private:
    const model::Project& project() const { return bus_.project(); }
    const Command& at(std::size_t i) const { return undone_ ? bus_.history().redoAt(i) : bus_.history().undoAt(i); }
    const Known& known(std::size_t i) const
    {
        const auto undone = bus_.history().redoDepth();
        return known_[undone_ ? undone - 1 - i : undone + i];
    }
    // The group `i` steps from NOW may put something where `t` is.
    bool mayBear(std::size_t i, const Target& t, bool device) const
    {
        const auto& touched = known(i).touched;
        return std::ranges::any_of(touched.structural(), [&](const auto& c) { return covers(c, t); }) ||
               std::ranges::any_of(touched.params(), [&](const auto& c) {
                   return t.kind == CommandKind::SetParam   ? c.id == t.param
                          : t.kind == CommandKind::SetValue ? ! device && c.scope == t.scope
                                                            : false;
               });
    }

    // Who says what stood at `t` on this step's side towards NOW; not `any`: the project does.
    Bearing beside(const Target& t, bool device = false)
    {
        // Selecting a scene with a BPM of its own sets the tempo to it, and that is no step.
        auto b = t.kind == CommandKind::SetParam && t.param == params::ParamId::ProjectTempo &&
                         known(index_).id.number < bus_.tempoMoved()
                     ? kUnknown
                     : Bearing {};
        for (auto i = index_; i-- > 0 && ! b.any;)
            if (at(i).kind() != CommandKind::Group || mayBear(i, t, device))
                b = bearingOf(at(i), t, device);
        if (const auto* pass = bus_.openGroup(); pass != nullptr && ! b.any)
            for (const auto& c : pass->children()) // in the order they were made: the first puts back what NOW has
                if (b = bearingOf(*c, t, device); b.any)
                    break;
        complete_ = complete_ && (! b.any || b.value != nullptr);
        return b;
    }
    static double valueIn(const Command& c)
    {
        const auto& s = as<SetParam>(c);
        return s.isRaw() ? s.value() / params::spec(s.id()).modelScale : s.value();
    }
    std::optional<double> paramBeside(params::ParamId id, base::Scope at)
    {
        const auto b = beside(paramTarget(id, at));
        return ! b.any ? params::get(project(), id, at).value_or(0.0)
                       : b.value != nullptr ? std::optional(valueIn(*b.value)) : std::nullopt;
    }
    const model::EffectSlot& effectNow(base::Scope at, int slot) const
    {
        return domain::fxSlotOf(project(), slot, std::max(0, at.scene.value()), std::max(0, at.track.value()));
    }
    // The device in a slot; null: not known.
    const model::EffectSlot* deviceBeside(base::Scope at, int slot)
    {
        const auto b = beside(effectTarget(at, slot), true);
        return ! b.any ? &effectNow(at, slot) : b.value != nullptr ? domain::heldFxSlot(*b.value).value : nullptr;
    }

    // A parameter's value as its page shows it; "": not known.
    std::string valueText(params::ParamId id, base::Scope at, double value)
    {
        const auto v = static_cast<float>(value);
        char buf[48] {};
        if (const int unit = at.isTrack() ? params::fxParamUnit(id) : -1; unit >= 0)
        {
            const int slot = static_cast<int>(base::insertFxSlot(unit));
            const auto* device = deviceBeside(at, slot);
            if (device == nullptr)
                return {};
            if (const auto* knob = knobOf(*device, slot, id))
                return knobText(*knob, v, device->sync);
        }
        if (id == params::ParamId::SceneMasterVolume && v < 0)
            return "PROJECT"; // no level of its own yet
        namespace env = params::display::ampenv;
        const auto stage = id == params::ParamId::EnvAttack    ? std::optional(env::EnvStage::Attack)
                           : id == params::ParamId::EnvHold    ? std::optional(env::EnvStage::Hold)
                           : id == params::ParamId::EnvRelease ? std::optional(env::EnvStage::Release)
                                                               : std::nullopt;
        if (stage && at.isTrack())
        {
            const auto& p = project();
            const auto sync = paramBeside(params::ParamId::EnvSync, at);
            const auto type = paramBeside(params::ParamId::TrackType, at);
            const auto old = paramBeside(params::ParamId::ProjectMode2000, base::Scope::project());
            const auto asStock = paramBeside(params::ParamId::ProjectStockPlayback, base::Scope::project());
            if (! sync || ! type || ! old || ! asStock ||
                (*old >= 0.5 && *type == static_cast<double>(model::TrackType::Sample))) // 2000 MODE has its own times
                return {};
            const bool stock = (*asStock >= 0.5 && *old < 0.5) || p.stockEnvelopeTiming(at.scene.value());
            env::formatEnvTime(*stage, env::clampIndex(*stage, v), *sync >= 0.5, buf, sizeof buf, stock,
                               p.settings.tempo);
            return buf;
        }
        if (id == params::ParamId::LfoSpeed)
        {
            namespace lfo = params::display::lfo;
            const auto sync = paramBeside(params::ParamId::LfoSync, at);
            if (! sync)
                return {};
            if (*sync >= 0.5)
                return std::string(
                    lfo::divisions(lfo::SyncTable::Steps)[static_cast<std::size_t>(lfo::syncDivisionIndex(v))].label);
        }
        if (const auto* column = gui::columns::find(params::spec(id).key))
            column->formatValue(v, buf, sizeof buf);
        return buf;
    }
    static const fx::EffectParamDef* knobOf(const model::EffectSlot& device, int slot, params::ParamId id)
    {
        const auto* set = knobsOf(device, slot);
        const int knob = static_cast<int>(id) - static_cast<int>(params::fxParamId(params::fxParamUnit(id), 0));
        return set != nullptr ? fx::paramByK(*set, knob) : nullptr;
    }

    // The value a step puts back (`held`) and the one on its other side, the earlier one first.
    std::string changeText(const Command& held)
    {
        const auto target = *targetOf(held);
        const auto b = beside(target);
        const bool known = ! b.any || b.value != nullptr;
        const auto patternNow = [&]() -> const model::Pattern& {
            return project().scenes[static_cast<std::size_t>(target.scope.scene.value())]
                .patterns[static_cast<std::size_t>(target.pattern.value())];
        };
        std::string mine, theirs;
        switch (held.kind())
        {
        case CommandKind::SetParam:
        {
            const auto now = [&] { return params::get(project(), target.param, target.scope).value_or(0.0); };
            mine = valueText(target.param, target.scope, valueIn(held));
            if (known)
                theirs = valueText(target.param, target.scope, b.any ? valueIn(*b.value) : now());
            break;
        }
        case CommandKind::SetStepLock:
        {
            const auto* spec = params::forLock(target.lock);
            if (spec == nullptr)
                return {};
            const auto name = [&](std::optional<double> v) {
                return v ? valueText(spec->id, target.scope, *v) : std::string("NO LOCK");
            };
            const auto lock = [](const Command& c) {
                const auto& l = as<SetStepLock>(c).lock();
                return l ? std::optional(l->value) : std::nullopt;
            };
            mine = name(lock(held));
            if (b.value != nullptr)
                theirs = name(lock(*b.value));
            else if (known)
            {
                const auto* now = patternNow().lock(target.step, target.scope.track.value(), target.lock);
                theirs = name(now != nullptr ? std::optional(now->value) : std::nullopt);
            }
            break;
        }
        case CommandKind::SetStepCell:
        {
            const auto& cell = as<SetStepCell>(held).cell();
            const auto& cells = patternNow().cells[static_cast<std::size_t>(target.scope.track.value())];
            const auto& other = b.value != nullptr ? as<SetStepCell>(*b.value).cell()
                                                   : cells[static_cast<std::size_t>(target.step)];
            if (! known || other == cell)
                return {};
            std::tie(mine, theirs) = cellTexts(undone_ ? other : cell, undone_ ? cell : other);
            return mine + std::string(kArrow) + theirs;
        }
        default:
        {
            if (! known)
                return {};
            const auto& effect = *domain::heldFxSlot(held).value;
            const auto& other =
                b.any ? *domain::heldFxSlot(*b.value).value : effectNow(target.scope, target.effectSlot);
            return effectText(undone_ ? other : effect, undone_ ? effect : other, target.effectSlot);
        }
        }
        if (mine.empty() || (known && theirs.empty()))
            return {};
        if (! known)
            return (undone_ ? "TO " : "FROM ") + mine;
        if (undone_)
            std::swap(mine, theirs);
        return mine == theirs ? mine : mine + std::string(kArrow) + theirs;
    }

    // What only the value says: its step, the device it belongs to and that device's name for the knob.
    void nameValue(const Command& value, HistoryView::Step& out)
    {
        const auto target = *targetOf(value);
        if (target.step >= 0)
            (out.place += kDot) += text("STEP %d", target.step + 1);
        const auto* spec = value.kind() == CommandKind::SetParam      ? &params::spec(target.param)
                           : value.kind() == CommandKind::SetStepLock ? params::forLock(target.lock)
                                                                      : nullptr;
        const int unit = spec != nullptr && target.scope.isTrack() ? params::fxParamUnit(spec->id) : -1;
        const int slot = unit >= 0 ? static_cast<int>(base::insertFxSlot(unit)) : target.effectSlot;
        if (base::validFxSlot(slot))
        {
            const auto* device = unit >= 0 ? deviceBeside(target.scope, slot) : domain::heldFxSlot(value).value;
            (out.place += kDot) += base::effectSlotTab(static_cast<base::FxSlot>(slot));
            if (device != nullptr && device->type != model::EffectType::Off)
                (out.place += ' ') += deviceName(*device);
            if (const auto* knob = unit >= 0 && device != nullptr ? knobOf(*device, slot, spec->id) : nullptr)
                out.name = knob->label;
        }
        if (value.kind() == CommandKind::SetStepLock)
            out.name += " LOCK";
    }

    const edit::CommandBus& bus_;
    const std::vector<Known>& known_;
    std::size_t index_;
    bool undone_, complete_ = true;
};

class HistoryPart
{
public:
    explicit HistoryPart(AppContext& c) : ctx_(c) {}

    const HistoryView& view()
    {
        const auto& bus = *ctx_.bus;
        const auto& h = bus.history();
        // A pass being recorded is not a step yet, and until it is, what it writes changes no row.
        const auto seen = std::tuple {bus.inGroup() ? 0 : bus.changes(), h.mark(), h.undoDepth(), h.redoDepth(),
                                      bus.inGroup()};
        if (seen_ == seen)
            return view_;
        seen_ = seen;
        const auto undone = h.redoDepth(), all = undone + h.undoDepth();
        std::vector<Known> known;
        known.reserve(all);
        for (std::size_t n = 0; n < all; ++n)
        {
            const auto id = n < undone ? h.redoId(undone - 1 - n) : h.undoId(n - undone);
            if (const auto old = std::ranges::find(known_, id, &Known::id); old != known_.end())
            {
                known.push_back(std::move(*old));
                continue;
            }
            auto& k = known.emplace_back(Known {id});
            const auto& c = n < undone ? h.redoAt(undone - 1 - n) : h.undoAt(n - undone);
            if (c.kind() == CommandKind::Group)
            {
                c.collectChanges(k.touched);
                k.touched.normalise();
            }
        }
        known_ = std::move(known);
        HistoryView next;
        next.undone = static_cast<int>(undone);
        next.recording = bus.inGroup();
        for (std::size_t n = 0; n < all; ++n)
        {
            auto& row = known_[n].row;
            if (row)
            {
                next.steps.push_back(*row);
                continue;
            }
            Reader reader(bus, known_, n < undone ? undone - 1 - n : n - undone, n < undone);
            next.steps.push_back(reader.read());
            if (reader.complete())
                row = next.steps.back();
        }
        if (next.steps == view_.steps && next.undone == view_.undone && next.recording == view_.recording)
            return view_;
        next.changes = view_.changes + 1;
        view_ = std::move(next);
        return view_;
    }

    bool go(int steps)
    {
        auto& bus = *ctx_.bus;
        bool ok = steps != 0 && ! bus.inGroup();
        for (int left = steps < 0 ? -steps : steps; ok && left > 0; --left)
            ok = steps < 0 ? bus.undo() : bus.redo(); // refused: whoever keeps what it would replace has said why
        return ok;
    }

private:
    AppContext& ctx_;
    HistoryView view_;
    std::vector<Known> known_; // the rows' entries, as view_.steps
    std::optional<std::tuple<std::uint64_t, std::uint64_t, std::size_t, std::size_t, bool>> seen_;
};
} // namespace

void registerHistoryViews(UiRouter& router, AppContext& context)
{
    auto part = std::make_shared<HistoryPart>(context);
    router.addView(gui::screens::kHistoryView, [part] { return static_cast<const void*>(&part->view()); });
    router.addCommand(gui::screens::kHistoryGo, [part](const gui::UiCommand& c) { return part->go(c.a); });
}
} // namespace app::frame
