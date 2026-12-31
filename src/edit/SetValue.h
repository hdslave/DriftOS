// SetValue<T> (plan §4.3): one model value — a field or a small sub-struct (an FX slot, an LFO, the slice settings, a
// track's playback) — replaced by a new one. The inverse holds the value as it was, so undo is exact; consecutive edits
// of the same target coalesce (the older inverse absorbs the newer one: a knob turn, a slice point dragged, one undo
// step within the bus's window). The target is named by an ExchangeSlot accessor (the same addressing Exchange<T>
// uses), so domain code adds new editable values without new command classes.
//
// For large sub-trees (a whole track, a pattern) prefer Exchange<T>: it copies nothing on the message thread.
#pragma once

#include "edit/Commands.h"

namespace edit
{
// The kind-SetValue base: what absorbs() compares without knowing T.
class SetValueBase : public Command
{
public:
    // The model object the value lives in, as found when the inverse was taken (identity within one document; the
    // history is cleared when the document is replaced), and the value type's tag.
    const void* target() const noexcept { return target_; }
    const void* type() const noexcept { return type_; }
    std::uint64_t subkey() const noexcept { return subkey_; }

protected:
    SetValueBase(const void* type, Coalesce coalesce, std::uint64_t subkey = 0, bool gesture = false) noexcept
        : Command(CommandKind::SetValue), type_(type), coalesce_(coalesce), gesture_(gesture), subkey_(subkey)
    {
    }
    const void* target_ = nullptr;
    const void* type_;
    Coalesce coalesce_;
    bool gesture_ = false; // the subkey numbers a gesture: its edits join however long it pauses
    std::uint64_t subkey_ = 0;

public:
    bool absorbs(const Command& newer) const override
    {
        if (coalesce_ == Coalesce::No || target_ == nullptr || newer.kind() != CommandKind::SetValue)
            return false;
        const auto& o = static_cast<const SetValueBase&>(newer); // kind SetValue ⇒ a SetValueBase
        return o.coalesce_ == Coalesce::Yes && o.target_ == target_ && o.type_ == type_ && o.subkey_ == subkey_ &&
               o.gesture_ == gesture_;
    }
    bool merge(Command& newer, bool withinWindow) override
    {
        (void) withinWindow;
        return gesture_ && absorbs(newer);
    }
};

namespace detail
{
template <typename T>
inline constexpr char kValueTag = 0; // one address per value type
}

template <typename T>
class SetValue final : public SetValueBase
{
public:
    // `label`: a literal (outlives the command).
    SetValue(std::string_view label, ExchangeSlot<T> slot, T value, Coalesce coalesce = Coalesce::Yes,
             std::uint64_t subkey = 0, bool gesture = false)
        : SetValueBase(&detail::kValueTag<T>, coalesce, subkey, gesture), label_(label), slot_(slot),
          value_(std::move(value))
    {
    }

    const T& value() const noexcept { return value_; }
    std::string_view label() const override { return label_; }
    void apply(model::Project& p) override { slot_.get(p, slot_.where) = value_; }
    std::unique_ptr<Command> inverse(const model::Project& before) const override
    {
        // The accessor only addresses: reading through it does not modify `before`.
        T& now = slot_.get(const_cast<model::Project&>(before), slot_.where);
        auto inv = std::make_unique<SetValue>(label_, slot_, now, coalesce_, subkey_, gesture_);
        inv->target_ = &now;
        return inv;
    }
    bool isNoOp(const model::Project& p) const override
    {
        if constexpr (requires(const T& a, const T& b) { a == b; })
            return slot_.get(const_cast<model::Project&>(p), slot_.where) == value_;
        else
            return false;
    }
    void collectChanges(ChangeSet& changes) const override { changes.add(slot_.where); }
    std::size_t sizeBytes() const override { return sizeof(*this) + heapBytes(value_); }

private:
    std::string_view label_;
    ExchangeSlot<T> slot_;
    T value_;
};

template <typename T>
std::unique_ptr<Command> makeSetValue(std::string_view label, ExchangeSlot<T> slot, T value,
                                      Coalesce coalesce = Coalesce::Yes, std::uint64_t subkey = 0)
{
    return std::make_unique<SetValue<T>>(label, slot, std::move(value), coalesce, subkey);
}

// The edits of one gesture, which the caller numbers: one undo step however long it pauses.
template <typename T>
std::unique_ptr<Command> makeGestureValue(std::string_view label, ExchangeSlot<T> slot, T value, std::uint64_t gesture)
{
    return std::make_unique<SetValue<T>>(label, slot, std::move(value), Coalesce::Yes, gesture, true);
}
} // namespace edit
