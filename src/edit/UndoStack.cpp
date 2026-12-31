#include "edit/UndoStack.h"

#include "edit/DeepSize.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <utility>

namespace edit
{
void UndoStack::push(std::unique_ptr<Command> inverse)
{
    if (! inverse)
        return;
    closeGroup(std::move(inverse), state_);
    touch();
}

void UndoStack::closeGroup(std::unique_ptr<Command> inverse, std::uint64_t restores)
{
    if (! inverse)
        return;
    clearRedo();
    pushEntry(undo_, std::move(inverse), restores, 0.0, true);
    enforceCap(true);
}

bool UndoStack::pushOrMerge(std::unique_ptr<Command> inverse, double nowMs, const model::Project* current)
{
    if (! inverse)
        return false;
    clearRedo();
    if (! undo_.empty())
    {
        Entry& top = undo_.back();
        if (! top.sealed)
        {
            const bool inWindow = nowMs - top.lastMs <= kCoalesceWindowMs;
            const bool absorbed = inWindow && top.cmd->absorbs(*inverse);
            const bool merged = ! absorbed && top.cmd->merge(*inverse, inWindow);
            if (absorbed || merged)
            {
                if (merged)
                {
                    const std::size_t after = top.cmd->sizeBytes();
                    bytes_ = bytes_ - top.bytes + after;
                    top.bytes = after;
                }
                if (current != nullptr && top.cmd->isNoOp(*current))
                {
                    bytes_ -= top.bytes;
                    forget(top);
                    state_ = top.restores;
                    undo_.pop_back();
                    return true;
                }
                top.lastMs = nowMs;
                ++top.id.joined;
                state_ = nextState_++; // the model changed: a checkpoint taken before this edit is left behind
                enforceCap(true);
                return true;
            }
        }
    }
    pushEntry(undo_, std::move(inverse), state_, nowMs, false);
    state_ = nextState_++;
    enforceCap(true);
    return false;
}

bool UndoStack::undo(const Runner& run) { return transfer(undo_, redo_, run); }

bool UndoStack::redo(const Runner& run) { return transfer(redo_, undo_, run); }

bool UndoStack::transfer(std::deque<Entry>& from, std::deque<Entry>& to, const Runner& run)
{
    if (from.empty())
        return false;
    Entry e = std::move(from.back());
    from.pop_back();
    bytes_ -= e.bytes;
    forget(e);
    if (! from.empty())
        from.back().sealed = true; // turn, undo, turn: the second turn is its own step
    const std::uint64_t before = state_;
    std::unique_ptr<Command> opposite = run(*e.cmd);
    e.cmd.reset(); // the files only it held go before the cap counts them
    state_ = e.restores;
    if (opposite)
        pushEntry(to, std::move(opposite), before, 0.0, true);
    enforceCap(&to == &undo_);
    return true;
}

std::string_view UndoStack::undoLabel() const noexcept
{
    return undo_.empty() ? std::string_view {} : undo_.back().cmd->label();
}

std::string_view UndoStack::redoLabel() const noexcept
{
    return redo_.empty() ? std::string_view {} : redo_.back().cmd->label();
}

void UndoStack::clear()
{
    dropAll(undo_);
    dropAll(redo_);
}

void UndoStack::clearRedo() { dropAll(redo_); }

void UndoStack::checkpoint() noexcept
{
    clean_ = state_;
    seal();
}

void UndoStack::seal() noexcept
{
    if (! undo_.empty())
        undo_.back().sealed = true;
}

void UndoStack::setCapBytes(std::size_t cap)
{
    cap_ = cap;
    enforceCap(! undo_.empty());
}

void UndoStack::setMaxEntries(std::size_t maxEntries)
{
    maxEntries_ = maxEntries;
    enforceCap(! undo_.empty());
}

void UndoStack::setMaxMemory(std::size_t bytes)
{
    maxMemory_ = bytes;
    enforceCap(! undo_.empty());
}

void UndoStack::pushEntry(std::deque<Entry>& stack, std::unique_ptr<Command> cmd, std::uint64_t restores,
                          double nowMs, bool sealed)
{
    std::vector<HeldFile> files;
    struct Collect
    {
        explicit Collect(std::vector<HeldFile>& to) noexcept { detail::heldFiles = &to; }
        ~Collect() { detail::heldFiles = nullptr; }
        Collect(const Collect&) = delete;
        Collect& operator= (const Collect&) = delete;
    };
    std::size_t bytes = 0;
    {
        const Collect collect(files);
        bytes = cmd->sizeBytes();
    }
    const std::uint64_t number = nextEntry_++;
    held_.reserve(held_.size() + files.size());
    for (auto& f : files)
        held_.push_back({number, f.key, std::move(f.file), f.bytes});
    if (! files.empty())
        std::ranges::sort(held_, std::less<> {}, &Held::key);
    bytes_ += bytes;
    stack.push_back(Entry {std::move(cmd), bytes, restores, nowMs, sealed, {.number = number}});
}

void UndoStack::forget(const Entry& e) noexcept
{
    if (! held_.empty())
        std::erase_if(held_, [&](const Held& h) { return h.entry == e.id.number; });
}

// Each file once, while every holder of it is an entry's value (the project, the clipboard, a take's copy of the
// project or an autosave snapshot may hold it too; an entry that shares another's value counts that holder twice).
std::size_t UndoStack::fileBytes() const noexcept
{
    std::size_t total = 0;
    for (auto file = held_.begin(); file != held_.end();)
    {
        const auto next = std::find_if(file, held_.end(), [&](const Held& h) { return h.key != file->key; });
        if (file->file.use_count() <= next - file)
            total += static_cast<std::size_t>(file->bytes);
        file = next;
    }
    return total;
}

void UndoStack::dropAll(std::deque<Entry>& stack) noexcept
{
    for (const Entry& e : stack)
    {
        bytes_ -= e.bytes;
        forget(e);
    }
    stack.clear();
}

// The side the step went to loses its farthest steps first, so going on in the same direction stays possible; the entry
// just recorded stays.
void UndoStack::enforceCap(bool newestOnUndo) noexcept
{
    if (maxEntries_ > 0)
    {
        for (auto* stack : {&undo_, &redo_})
            while (stack->size() > maxEntries_)
            {
                bytes_ -= stack->front().bytes;
                forget(stack->front());
                stack->pop_front();
                ++evicted_;
            }
    }
    auto* const newest = newestOnUndo ? &undo_ : &redo_;
    for (auto* stack : {newest, newestOnUndo ? &redo_ : &undo_})
        while (((maxMemory_ > 0 && bytes_ > maxMemory_) || bytes() > cap_) &&
               stack->size() > (stack == newest ? 1U : 0U))
        {
            bytes_ -= stack->front().bytes;
            forget(stack->front());
            stack->pop_front();
            ++evicted_;
        }
}
} // namespace edit
