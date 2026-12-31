// The general commands (plan §4.3). Domain operations (paste, clear, copy track, recording…) are built from these:
//
//   SetParam      one parameter of the catalogue at a scope — the whole knob/lock/MIDI/LFO path; its inverse holds
//                 the model's raw value, so undo is exact even for values between the knob's steps
//   SetStepCell   one step cell of a pattern
//   SetStepLock   set or clear one step lock
//   Exchange<T>   undo by exchange: a sub-tree (scene, track, pattern…) prepared anywhere (a worker) is swapped into
//                 the model; the inverse swaps it back. Undo and redo are bit-exact and copy nothing on the message
//                 thread; the UndoStack charges the held sub-tree's deep size.
//   CommandGroup  many commands as one undo step (a recording pass, a multi-cell edit)
#pragma once

#include "base/Types.h"
#include "edit/Command.h"
#include "edit/DeepSize.h"
#include "model/Project.h"
#include "params/Params.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace edit
{
enum class Coalesce : bool
{
    No = false,
    Yes = true,
};

class SetParam final : public Command
{
public:
    // `value` in the parameter's unit; apply() clamps it (params::set).
    SetParam(params::ParamId id, base::Scope scope, double value, Coalesce coalesce = Coalesce::Yes) noexcept
        : Command(CommandKind::SetParam), id_(id), scope_(scope), value_(value), coalesce_(coalesce)
    {
    }
    // A value in the model's own unit, written as is (what an inverse holds).
    static std::unique_ptr<SetParam> raw(params::ParamId id, base::Scope scope, double modelValue, Coalesce coalesce);

    params::ParamId id() const noexcept { return id_; }
    base::Scope scope() const noexcept { return scope_; }
    double value() const noexcept { return value_; }
    bool isRaw() const noexcept { return raw_; }

    std::string_view label() const override { return params::spec(id_).label; }
    void apply(model::Project&) override;
    std::unique_ptr<Command> inverse(const model::Project& before) const override;
    bool absorbs(const Command& newer) const override;
    bool isNoOp(const model::Project&) const override;
    void collectChanges(ChangeSet& changes) const override { changes.add(ParamChange {id_, scope_}); }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    params::ParamId id_;
    base::Scope scope_;
    double value_;
    Coalesce coalesce_;
    bool raw_ = false;
};

// Where a step lives.
struct StepAt
{
    base::SceneIndex scene {};
    base::PatternIndex pattern {};
    base::TrackIndex track {};
    int step = 0; // 0 … kStepsPerPattern − 1
    friend bool operator== (const StepAt&, const StepAt&) = default;
    bool valid() const noexcept;
};

class SetStepCell final : public Command
{
public:
    SetStepCell(StepAt at, model::StepCell cell, Coalesce coalesce = Coalesce::Yes) noexcept
        : Command(CommandKind::SetStepCell), at_(at), cell_(cell), coalesce_(coalesce)
    {
    }
    const StepAt& at() const noexcept { return at_; }
    const model::StepCell& cell() const noexcept { return cell_; }
    std::string_view label() const override { return "STEP"; }
    void apply(model::Project&) override;
    std::unique_ptr<Command> inverse(const model::Project& before) const override;
    bool absorbs(const Command& newer) const override;
    void collectChanges(ChangeSet&) const override;
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    StepAt at_;
    model::StepCell cell_;
    Coalesce coalesce_;
};

// Sets a lock (a value) or clears it (nullopt). The value is the locked parameter's (ParamSpec unit, clamped).
// One lane per parameter. An empty payload removes it. Keeping the index makes undo restore row order.
class SetPluginClip final : public Command
{
public:
    SetPluginClip(StepAt at, model::PluginClip clip, std::uint64_t gesture = 0, std::size_t row = SIZE_MAX)
        : Command(CommandKind::SetPluginClip), at_(at), clip_(std::move(clip)), gesture_(gesture), row_(row) {}
    std::string_view label() const override { return "PLUGIN CLIP"; }
    void apply(model::Project&) override;
    std::unique_ptr<Command> inverse(const model::Project&) const override;
    bool merge(Command&, bool) override;
    bool isNoOp(const model::Project&) const override;
    void collectChanges(ChangeSet&) const override;
    std::size_t sizeBytes() const override { return sizeof(*this) + heapBytes(clip_); }
private:
    StepAt at_;
    model::PluginClip clip_;
    std::uint64_t gesture_;
    std::size_t row_;
};

class SetStepLock final : public Command
{
public:
    struct Lock
    {
        double value = 0.0;
        model::LockChange change = model::LockChange::Revert;
        std::uint8_t rollShape = 0;
        std::int16_t takeAt = model::StepLock::kNoTake, takeStep = 0;
        friend bool operator== (const Lock&, const Lock&) = default;
    };
    SetStepLock(StepAt at, model::LockSlot slot, std::optional<Lock> lock, Coalesce coalesce = Coalesce::Yes) noexcept
        : Command(CommandKind::SetStepLock), at_(at), slot_(slot), lock_(lock), coalesce_(coalesce)
    {
    }
    const StepAt& at() const noexcept { return at_; }
    model::LockSlot slot() const noexcept { return slot_; }
    const std::optional<Lock>& lock() const noexcept { return lock_; }
    bool setsTrigger() const noexcept { return trigger_.has_value(); } // playOnRest()'s, or its inverse
    // AUTOMATION only. Keep a new PARAM trigger with its point through stroke coalescing, undo and redo.
    void playOnRest(const model::Project&) noexcept;
    std::string_view label() const override;
    void apply(model::Project&) override;
    std::unique_ptr<Command> inverse(const model::Project& before) const override;
    bool absorbs(const Command& newer) const override;
    bool isNoOp(const model::Project&) const override;
    void collectChanges(ChangeSet&) const override;
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    StepAt at_;
    model::LockSlot slot_;
    std::optional<Lock> lock_;
    Coalesce coalesce_;
    std::optional<model::Trig> trigger_;
    bool raw_ = false; // an inverse: the stored value as it was, not clamped
};

// A slot of the model a sub-tree can be exchanged with, and the change that exchanging it is.
template <typename T>
struct ExchangeSlot
{
    T& (*get)(model::Project&, const StructuralChange& where) noexcept;
    StructuralChange where;
};

ExchangeSlot<model::Scene> sceneSlot(base::SceneIndex scene) noexcept;
ExchangeSlot<model::Track> trackSlot(base::SceneIndex scene, base::TrackIndex track) noexcept;
ExchangeSlot<model::Pattern> patternSlot(base::SceneIndex scene, base::PatternIndex pattern) noexcept;
ExchangeSlot<model::Arrangement> arrangementSlot() noexcept;

template <typename T>
class Exchange final : public Command
{
public:
    // `check`: the instrument check (requiredInstruments) of a track exchanged (non-zero) or of a scene's tracks (one
    // bit each), for an edit that may thaw a frozen track there.
    Exchange(std::string_view label, ExchangeSlot<T> slot, std::unique_ptr<T> value, std::uint16_t check = 0)
        : Exchange(label, slot, std::shared_ptr<T>(std::move(value)), check)
    {
    }

    std::string_view label() const override { return label_; }
    void apply(model::Project& project) override
    {
        using std::swap;
        swap(slot_.get(project, slot_.where), *held_);
    }
    // Shares the holder: after apply() it holds what the model had, and applying the inverse swaps it back.
    std::unique_ptr<Command> inverse(const model::Project&) const override
    {
        return std::unique_ptr<Command>(new Exchange(label_, slot_, held_, check_));
    }
    void collectChanges(ChangeSet& changes) const override { changes.add(slot_.where); }
    std::size_t sizeBytes() const override { return sizeof(*this) + deepSize(*held_); }
    const T& held() const noexcept { return *held_; }
    void requiredInstruments(InstrumentTracks& slots) const override
    {
        const auto one = [&slots](int s, int t, const model::Track& incoming)
        {
            if (incoming.type != model::TrackType::Plugin || incoming.plugin.id.empty())
                return;
            if (incoming.isFrozen())
                slots.bring(s, t, &incoming.plugin); // an Unfreeze later in the group loads this one
            else
                slots.require(s, t, &incoming.plugin);
        };
        if constexpr (std::is_same_v<T, model::Track>)
        {
            if (check_ != 0)
                one(slot_.where.scope.scene.value(), slot_.where.scope.track.value(), *held_);
        }
        else if constexpr (std::is_same_v<T, model::Scene>)
            for (auto mask = check_; mask != 0; mask &= static_cast<std::uint16_t>(mask - 1))
            {
                const int t = __builtin_ctz(mask);
                one(slot_.where.scope.scene.value(), t, held_->tracks[static_cast<std::size_t>(t)]);
            }
    }

private:
    Exchange(std::string_view label, ExchangeSlot<T> slot, std::shared_ptr<T> held, std::uint16_t check)
        : Command(CommandKind::Exchange), label_(label), slot_(slot), held_(std::move(held)), check_(check)
    {
    }
    std::string_view label_; // a literal (outlives the command)
    ExchangeSlot<T> slot_;
    std::shared_ptr<T> held_;
    std::uint16_t check_;
};

template <typename T>
std::unique_ptr<Command> makeExchange(std::string_view label, ExchangeSlot<T> slot, std::unique_ptr<T> value)
{
    return std::make_unique<Exchange<T>>(label, slot, std::move(value));
}

// A scene replaced whole (PASTE SCENE, IMPORT SCENE): a track frozen on either side is checked as PASTE TRACK's is,
// so one the edit thaws must be restorable, under the DSP and active instrument limits, both ways in the history.
inline std::unique_ptr<Command> makeSceneExchange(std::string_view label, ExchangeSlot<model::Scene> slot,
                                                  const model::Scene& now, std::unique_ptr<model::Scene> value)
{
    static_assert(base::kTracks <= 8 * sizeof(std::uint16_t), "frozen holds one bit per track");
    std::uint16_t frozen = 0;
    for (std::size_t t = 0; t < now.tracks.size(); ++t)
        if (now.tracks[t].isFrozen() || value->tracks[t].isFrozen())
            frozen = static_cast<std::uint16_t>(frozen | 1u << t);
    return std::make_unique<Exchange<model::Scene>>(label, slot, std::move(value), frozen);
}

// The only command of kind Group (applyAndInvert() relies on it).
class CommandGroup final : public Command
{
public:
    // `coalesce == Coalesce::Yes` is for batches of independent coalescing SetStepLock commands (such as a multi-axis
    // or multi-step touch drag); a nonzero `gesture` scopes merging strictly to consecutive ticks of that one gesture.
    explicit CommandGroup(std::string label = "RECORD", Coalesce coalesce = Coalesce::No, std::uint64_t gesture = 0)
        : Command(CommandKind::Group), label_(std::move(label)), coalesce_(coalesce), gesture_(gesture)
    {
    }

    void add(std::unique_ptr<Command> child);
    // add(), unless the last child absorbs `child`: within one undo step merging consecutive inverses of the same
    // target is always exact, so no time window applies. True when it merged.
    bool addOrMerge(std::unique_ptr<Command> child);
    // The bus records a pass's inverses in execution order and reverses them when the pass ends.
    void reverse() noexcept;

    void requiredInstruments(InstrumentTracks& slots) const override
    {
        for (const auto& child : children_)
            child->requiredInstruments(slots);
    }

    bool empty() const noexcept { return children_.empty(); }
    std::size_t size() const noexcept { return children_.size(); }
    const std::vector<std::unique_ptr<Command>>& children() const noexcept { return children_; }

    std::string_view label() const override { return label_; }
    void apply(model::Project&) override;
    // Every child's inverse against `before`, reversed: exact for value-setting children. The bus instead applies a
    // group with applyAndInvert(), which takes each child's inverse just before that child (exact for any children).
    std::unique_ptr<Command> inverse(const model::Project& before) const override;
    bool absorbs(const Command& newer) const override;
    bool merge(Command& newer, bool withinWindow = true) override;
    bool isNoOp(const model::Project&) const override;
    void collectChanges(ChangeSet&) const override;
    std::size_t sizeBytes() const override;

    // Applies the children in order, each inverse taken just before its child; the group that undoes it all
    // (children reversed), or nullptr when no child had an inverse.
    std::unique_ptr<CommandGroup> applyWithInverse(model::Project&);

private:
    bool allCoalescingScalars() const noexcept;
    bool allCoalescingParams() const noexcept;

    std::string label_;
    std::vector<std::unique_ptr<Command>> children_;
    Coalesce coalesce_ = Coalesce::No;
    std::uint64_t gesture_ = 0;
};

// Edits made by one gesture as one undo step: null for none, the edit itself for one (unless a nonzero `gesture`
// keeps it grouped for gesture-scoped merging), else a group under the first one's label.
std::unique_ptr<Command> asOne(std::vector<std::unique_ptr<Command>> edits, Coalesce coalesce = Coalesce::No,
                               std::uint64_t gesture = 0);

// What the bus does with every command: its inverse against the state before it, then apply (groups child by child).
std::unique_ptr<Command> applyAndInvert(Command&, model::Project&);

// The sub-trees `cmd` exchanges whole (its Exchange commands, also inside groups): each one's slot change
// (Structure::Scene for a scene, Structure::Track for a track, …) is added to `out`. A paste, a swap, a reset, an
// import and their inverses replace a scene or a track this way; value edits (SetValue, SetParam) do not.
void collectExchanged(const Command& cmd, ChangeSet& out);
} // namespace edit
