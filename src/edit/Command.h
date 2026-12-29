// Commands (plan §4.3; v1 core/commands ported): every edit of the document is a Command the CommandBus applies on the
// message thread. Undo is "execute the inverse": the bus takes a command's inverse against the state just before it,
// applies it, and keeps the inverse on the UndoStack — small value commands, never model snapshots (large sub-trees go
// by exchange, Exchange<T>). Merging is dispatched on kind(), not dynamic_cast.
#pragma once

#include "edit/ChangeSet.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <utility>

namespace model
{
struct Project;
struct PluginInstrument;
}

namespace edit
{
enum class CommandKind : std::uint8_t
{
    SetParam,
    SetStepCell,
    SetStepLock,
    SetPluginClip,
    EditMotionClip,
    Exchange,
    Group,
    SetValue, // edit/SetValue.h: one model value replaced (a field or a small sub-struct)
    Other, // a domain command of its own
};

struct InstrumentTracks
{
    std::array<std::uint16_t, base::kScenes> masks{};
    std::array<std::array<const model::PluginInstrument*, base::kTracks>, base::kScenes> incoming{};
    bool history = false; // undo or redo: the edit brings back a state the project had
    // `source`: the instrument the edit brings to the track; none keeps one an earlier edit in a group brought.
    void require(int s, int t, const model::PluginInstrument* source = nullptr)
    {
        masks[s] |= static_cast<std::uint16_t>(1u << t);
        bring(s, t, source);
    }
    // An edit that brings an instrument it does not load (a frozen track): a later edit of the group may load it.
    void bring(int s, int t, const model::PluginInstrument* source)
    {
        if (source != nullptr)
            incoming[s][t] = source;
    }
};

class Command
{
public:
    explicit Command(CommandKind kind) noexcept : kind_(kind) {}
    virtual ~Command() = default;
    Command(const Command&) = delete;
    Command& operator= (const Command&) = delete;

    CommandKind kind() const noexcept { return kind_; }
    virtual std::string_view label() const = 0; // the undo label (manual wording)
    virtual void apply(model::Project&) = 0;
    // The command that undoes this one, taken against `before` = the state just before apply(); nullptr when the
    // command cannot be undone (or changes nothing undoable).
    virtual std::unique_ptr<Command> inverse(const model::Project& before) const = 0;
    // Coalescing (UndoStack, CommandGroup): `newer` is the inverse of a later edit, which would run before this one.
    // True when this one already restores everything `newer` restores (the same parameter, the same cell…), so
    // `newer` can be dropped.
    virtual bool absorbs(const Command& newer) const
    {
        (void) newer;
        return false;
    }
    // Gesture-scoped merge (UndoStack, CommandGroup): `newer` is the inverse of a later tick of the same continuous
    // gesture (or a matching window-coalesced parameter group). When merged into `this`, `this` drops any target it
    // already covers and adopts newly touched independent targets from `newer` so one gesture stays a single undo step.
    virtual bool merge(Command& newer, bool withinWindow = true)
    {
        (void) newer;
        (void) withinWindow;
        return false;
    }
    // True when applying this inverse command to `project` would leave the model unchanged (e.g. a coalesced knob turn
    // or drag that returned to its starting value).
    virtual bool isNoOp(const model::Project& project) const
    {
        (void) project;
        return false;
    }
    // Instrument slots that must be restorable before this edit can remove their recording.
    virtual void requiredInstruments(InstrumentTracks&) const {}
    virtual void collectChanges(ChangeSet&) const = 0;
    // Bytes this command keeps alive (for the UndoStack cap).
    virtual std::size_t sizeBytes() const = 0;

private:
    CommandKind kind_;
};

// RAII handle of an observer registration: destroying (or reset()) unsubscribes. Move-only.
class Subscription
{
public:
    Subscription() = default;
    explicit Subscription(std::function<void()> cancel) : cancel_(std::move(cancel)) {}
    Subscription(Subscription&& other) noexcept : cancel_(std::exchange(other.cancel_, {})) {}
    Subscription& operator= (Subscription&& other) noexcept
    {
        if (this != &other)
        {
            reset();
            cancel_ = std::exchange(other.cancel_, {});
        }
        return *this;
    }
    Subscription(const Subscription&) = delete;
    Subscription& operator= (const Subscription&) = delete;
    ~Subscription() { reset(); }
    void reset()
    {
        if (cancel_)
            std::exchange(cancel_, {})();
    }
    bool active() const noexcept { return static_cast<bool>(cancel_); }

private:
    std::function<void()> cancel_;
};
} // namespace edit
