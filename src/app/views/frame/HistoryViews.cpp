// UNDO / REDO (gui/screens/history/HistoryView.h) over the bus's history: what each step is called, where it was made
// and what it changed.
//
// A step holds only the value it puts back. The one on its other side is what the next step towards NOW puts back in
// the same place, or what the project holds there now; where a step between them replaced the whole track, pattern or
// scene, the row shows the one value it knows ("FROM 64").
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
#include "params/Params.h"

#include <algorithm>
#include <bit>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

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

bool sameValue(const Command& a, const Command& b)
{
    if (a.kind() != b.kind())
        return false;
    switch (a.kind())
    {
    case CommandKind::SetParam:
        return as<SetParam>(a).id() == as<SetParam>(b).id() && as<SetParam>(a).scope() == as<SetParam>(b).scope();
    case CommandKind::SetStepCell:
        return as<SetStepCell>(a).at() == as<SetStepCell>(b).at();
    case CommandKind::SetStepLock:
        return as<SetStepLock>(a).at() == as<SetStepLock>(b).at() && as<SetStepLock>(a).slot() == as<SetStepLock>(b).slot();
    case CommandKind::SetValue:
    {
        const auto one = domain::heldFxSlot(a), other = domain::heldFxSlot(b);
        return one.value != nullptr && other.value != nullptr && one.where == other.where;
    }
    default:
        return false;
    }
}

// The catalogue parameter a value belongs to; null: a step's cell, an effect.
const params::ParamSpec* specOf(const Command& value)
{
    return value.kind() == CommandKind::SetParam      ? &params::spec(as<SetParam>(value).id())
           : value.kind() == CommandKind::SetStepLock ? params::forLock(as<SetStepLock>(value).slot())
                                                      : nullptr;
}

struct Place
{
    base::Scope scope;
    base::PatternIndex pattern; // a step's
    int effectSlot = -1;        // an effect's
};
Place placeOf(const Command& value)
{
    switch (value.kind())
    {
    case CommandKind::SetParam:
        return {as<SetParam>(value).scope(), {}, -1};
    case CommandKind::SetStepCell:
    case CommandKind::SetStepLock:
    {
        const auto& at = value.kind() == CommandKind::SetStepCell ? as<SetStepCell>(value).at() : as<SetStepLock>(value).at();
        return {base::Scope::ofTrack(at.scene, at.track), at.pattern, -1};
    }
    default:
    {
        const auto where = domain::heldFxSlot(value).where;
        return {where.scope, {}, where.effectSlot};
    }
    }
}

// `change` replaces something `value` is a part of, whole.
bool covers(const edit::StructuralChange& change, const Command& value)
{
    const auto at = placeOf(value);
    const bool sameScene = change.scope.scene == at.scope.scene;
    const bool sameTrack = ! change.scope.track.valid() || change.scope.track == at.scope.track;
    switch (change.kind)
    {
    case Structure::Project:
        return true;
    case Structure::Scene:
        return sameScene && at.scope.scene.valid();
    case Structure::Pattern:
    case Structure::Cells:
    case Structure::Locks:
        return at.pattern.valid() && sameScene && sameTrack &&
               (! change.pattern.valid() || change.pattern == at.pattern);
    case Structure::Effect:
        return at.effectSlot >= 0 && sameScene && sameTrack &&
               (change.effectSlot < 0 || change.effectSlot == at.effectSlot);
    default: // a track or one of its parts, a scene's or the project's settings: a parameter may be among them
        return ! at.pattern.valid() && sameScene && change.scope.track == at.scope.track &&
               (at.effectSlot < 0 || change.kind == Structure::Track);
    }
}

// What `step` puts where `value` stands.
struct Bearing
{
    bool any = false;
    const Command* value = nullptr; // null with `any`: something this cannot read
};
Bearing bearingOf(const Command& step, const Command& value)
{
    if (step.kind() == CommandKind::Group)
    {
        const auto& parts = as<CommandGroup>(step).children();
        for (auto part = parts.rbegin(); part != parts.rend(); ++part) // the last one's word counts
            if (const auto b = bearingOf(**part, value); b.any)
                return b;
        return {};
    }
    if (sameValue(step, value))
        return {true, &step};
    switch (step.kind())
    {
    case CommandKind::SetParam:
    {
        const auto& p = as<SetParam>(step); // an insert's knob is also a parameter of its track
        const int unit = params::fxParamUnit(p.id());
        const auto at = placeOf(value);
        return {unit >= 0 && at.effectSlot == static_cast<int>(base::insertFxSlot(unit)) && p.scope() == at.scope, nullptr};
    }
    case CommandKind::SetStepCell:
        return {};
    case CommandKind::SetStepLock:
        return {value.kind() == CommandKind::SetStepCell && as<SetStepLock>(step).setsTrigger() &&
                    as<SetStepLock>(step).at() == as<SetStepCell>(value).at(),
                nullptr};
    default:
        break;
    }
    edit::ChangeSet changes;
    step.collectChanges(changes);
    return {std::ranges::any_of(changes.structural(), [&](const auto& c) { return covers(c, value); }) ||
                (value.kind() == CommandKind::SetParam && changes.touches(as<SetParam>(value).id())),
            nullptr};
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

const model::EffectSlot& insertOf(const model::Project& p, base::Scope at, int unit)
{
    return domain::fxSlotOf(p, static_cast<int>(base::insertFxSlot(unit)), at.scene.value(), at.track.value());
}
// The knob an insert's catalogue parameter turns on the device that is there now; null: none, or no such parameter.
const fx::EffectParamDef* insertKnob(const model::Project& p, params::ParamId id, base::Scope at)
{
    const int unit = params::fxParamUnit(id);
    if (unit < 0 || ! at.isTrack())
        return nullptr;
    const auto* set = knobsOf(insertOf(p, at, unit), static_cast<int>(base::insertFxSlot(unit)));
    const int knob = static_cast<int>(id) - static_cast<int>(params::fxParamId(unit, 0));
    return set != nullptr ? fx::paramByK(*set, knob) : nullptr;
}

std::string paramText(const model::Project& p, params::ParamId id, base::Scope at, double v)
{
    if (const auto* knob = insertKnob(p, id, at))
        return knobText(*knob, static_cast<float>(v), insertOf(p, at, params::fxParamUnit(id)).sync);
    char buf[48] {};
    if (const auto* column = gui::columns::find(params::spec(id).key))
        column->formatValue(static_cast<float>(v), buf, sizeof buf);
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

// The value a step puts back (`held`) and the one on its other side: `other`'s, the project's now (`other` null), or
// not known. `undone`: the step's own value is the later one.
std::string changeText(const model::Project& p, const Command& held, const Command* other, bool known, bool undone)
{
    std::string mine, theirs;
    switch (held.kind())
    {
    case CommandKind::SetParam:
    {
        const auto& c = as<SetParam>(held);
        const auto unit = [](const SetParam& s) {
            return s.isRaw() ? s.value() / params::spec(s.id()).modelScale : s.value();
        };
        mine = paramText(p, c.id(), c.scope(), unit(c));
        if (known)
            theirs = paramText(p, c.id(), c.scope(),
                               other != nullptr ? unit(as<SetParam>(*other)) : params::get(p, c.id(), c.scope()).value_or(0.0));
        break;
    }
    case CommandKind::SetStepCell:
    {
        const auto& c = as<SetStepCell>(held);
        const auto& at = c.at();
        const auto& now = p.scenes[static_cast<std::size_t>(at.scene.value())]
                              .patterns[static_cast<std::size_t>(at.pattern.value())]
                              .cells[static_cast<std::size_t>(at.track.value())][static_cast<std::size_t>(at.step)];
        const auto& theirCell = other != nullptr ? as<SetStepCell>(*other).cell() : now;
        if (! known || theirCell == c.cell())
            return {};
        const auto [before, after] = undone ? cellTexts(theirCell, c.cell()) : cellTexts(c.cell(), theirCell);
        return before + std::string(kArrow) + after;
    }
    case CommandKind::SetStepLock:
    {
        const auto& c = as<SetStepLock>(held);
        const auto* spec = params::forLock(c.slot());
        if (spec == nullptr)
            return {};
        const auto& at = c.at();
        const auto name = [&](std::optional<double> v) {
            return v ? paramText(p, spec->id, base::Scope::ofTrack(at.scene, at.track), *v) : std::string("NO LOCK");
        };
        const auto lock = [](const SetStepLock& s) {
            return s.lock() ? std::optional<double>(s.lock()->value) : std::nullopt;
        };
        mine = name(lock(c));
        if (other != nullptr)
            theirs = name(lock(as<SetStepLock>(*other)));
        else if (known)
        {
            const auto* now = p.scenes[static_cast<std::size_t>(at.scene.value())]
                                  .patterns[static_cast<std::size_t>(at.pattern.value())]
                                  .lock(at.step, at.track.value(), c.slot());
            theirs = name(now != nullptr ? std::optional<double>(now->value) : std::nullopt);
        }
        break;
    }
    default:
    {
        const auto mineFx = domain::heldFxSlot(held);
        if (! known)
            return {};
        const auto& w = mineFx.where;
        const auto& theirFx = other != nullptr ? *domain::heldFxSlot(*other).value
                                               : domain::fxSlotOf(p, w.effectSlot, std::max(0, w.scope.scene.value()),
                                                                  std::max(0, w.scope.track.value()));
        return undone ? effectText(theirFx, *mineFx.value, w.effectSlot) : effectText(*mineFx.value, theirFx, w.effectSlot);
    }
    }
    if (! known)
        return (undone ? "TO " : "FROM ") + mine;
    if (undone)
        std::swap(mine, theirs);
    return mine == theirs ? mine : mine + std::string(kArrow) + theirs;
}

// A step without one value of its own: how many steps of a pattern it changed, else how many edits it is.
std::string sizeText(const Command& step)
{
    if (step.kind() != CommandKind::Group)
        return {};
    std::set<std::tuple<int, int, int, int>> steps;
    int edits = 0;
    bool others = false;
    const auto count = [&](const auto& self, const Command& c) -> void {
        if (c.kind() == CommandKind::Group)
        {
            for (const auto& part : as<CommandGroup>(c).children())
                self(self, *part);
            return;
        }
        ++edits;
        if (c.kind() != CommandKind::SetStepCell && c.kind() != CommandKind::SetStepLock)
        {
            others = true;
            return;
        }
        const auto& at = c.kind() == CommandKind::SetStepCell ? as<SetStepCell>(c).at() : as<SetStepLock>(c).at();
        steps.emplace(at.scene.value(), at.pattern.value(), at.track.value(), at.step);
    };
    count(count, step);
    if (! others)
        return text("%d STEP%s", static_cast<int>(steps.size()), steps.size() == 1 ? "" : "S");
    return edits > 1 ? text("%d CHANGES", edits) : std::string {};
}

std::string placeText(const model::Project& p, const Command& step, const Command* value)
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
    const auto also = [&out](const std::string& more) { (out += kDot) += more; };
    if (patterns != 0)
        also(std::popcount(patterns) > 1 ? text("%d PATTERNS", std::popcount(patterns))
                                         : text("PATTERN %02d", std::countr_zero(patterns) + 1));
    if (tracks != 0 && ! wholeScene)
        also(std::popcount(tracks) > 1 ? text("%d TRACKS", std::popcount(tracks))
                                       : text("TRACK %d", std::countr_zero(tracks) + 1));
    if (value == nullptr)
        return out;
    if (value->kind() == CommandKind::SetStepCell)
        also(text("STEP %d", as<SetStepCell>(*value).at().step + 1));
    else if (value->kind() == CommandKind::SetStepLock)
        also(text("STEP %d", as<SetStepLock>(*value).at().step + 1));
    // An effect: its place in the chain and the device.
    int slot = placeOf(*value).effectSlot;
    const auto* device = domain::heldFxSlot(*value).value;
    if (const auto* spec = specOf(*value))
        if (const int unit = params::fxParamUnit(spec->id); unit >= 0)
        {
            slot = static_cast<int>(base::insertFxSlot(unit));
            device = &insertOf(p, placeOf(*value).scope, unit);
        }
    if (base::validFxSlot(slot))
        also(std::string(base::effectSlotTab(static_cast<base::FxSlot>(slot))));
    if (device != nullptr && device->type != model::EffectType::Off)
        (out += ' ') += deviceName(*device);
    return out;
}

std::string nameText(const model::Project& p, const Command& step, const Command* value)
{
    std::string name(step.label());
    if (const auto* spec = value != nullptr ? specOf(*value) : nullptr)
        if (const auto* knob = insertKnob(p, spec->id, placeOf(*value).scope))
            name = knob->label;
    if (value != nullptr && value->kind() == CommandKind::SetStepLock)
        name += " LOCK";
    return name.empty() ? std::string("EDIT") : name;
}

class HistoryPart
{
public:
    explicit HistoryPart(AppContext& c) : ctx_(c) {}

    const HistoryView& view()
    {
        const auto& bus = *ctx_.bus;
        const auto& h = bus.history();
        const auto seen = std::tuple {bus.changes(), h.mark(), h.undoDepth(), h.redoDepth(), bus.inGroup()};
        if (seen_ == seen)
            return view_;
        seen_ = seen;
        HistoryView next;
        next.undone = static_cast<int>(h.redoDepth());
        next.recording = bus.inGroup();
        for (auto i = h.redoDepth(); i-- > 0;)
            next.steps.push_back(step(i, true));
        for (std::size_t i = 0; i < h.undoDepth(); ++i)
            next.steps.push_back(step(i, false));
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
            ok = steps < 0 ? bus.undo() : bus.redo();
        if (! ok && steps != 0 && ctx_.host != nullptr)
            ctx_.host->showToast(steps < 0 ? "UNDO UNAVAILABLE" : "REDO UNAVAILABLE");
        return ok;
    }

private:
    HistoryView::Step step(std::size_t i, bool undone) const
    {
        const auto& p = ctx_.bus->project();
        const auto& h = ctx_.bus->history();
        const auto at = [&](std::size_t n) -> const Command& { return undone ? h.redoAt(n) : h.undoAt(n); };
        const auto& c = at(i);
        const auto* value = valueOf(c);
        HistoryView::Step out {nameText(p, c, value), placeText(p, c, value), {}};
        if (value == nullptr)
        {
            out.change = sizeText(c);
            return out;
        }
        Bearing other;
        for (auto n = i; n-- > 0 && ! other.any;) // towards NOW
            other = bearingOf(at(n), *value);
        out.change = changeText(p, *value, other.value, ! other.any || other.value != nullptr, undone);
        return out;
    }

    AppContext& ctx_;
    HistoryView view_;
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
