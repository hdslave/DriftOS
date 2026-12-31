// The undo history (v1 core/commands/UndoStack, ported; plan §4.3): two stacks of small inverse commands — never model
// snapshots — with a cap on what they hold (256 MB with recordings' files; in the app also 16 steps and 64 MB in RAM),
// coalescing (the same target within 1 s) and a save checkpoint for the dirty state. Message thread only; the
// CommandBus is its only writer.
//
// Undo is "execute the inverse": undo()/redo() hand the entry to a runner (the bus applies it, publishes the changes
// and returns the inverse of what it just did), and the runner's result becomes the opposite stack's entry.
//
// Dirty tracking uses state ids: every recorded edit produces a new id, an entry remembers the id it restores, and
// checkpoint() remembers the current id. dirty() is "current id != checkpoint id", so undoing past a save marks the
// document dirty again and redoing back to it marks it clean — eviction and redo truncation need no index arithmetic.
#pragma once

#include "edit/Command.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace edit
{
class UndoStack
{
public:
    static constexpr std::size_t kDefaultCapBytes = std::size_t {256} << 20;
    static constexpr std::size_t kAppMaxEntries = 16;
    // What the app's steps may hold in RAM. A whole scene is 0.25 MB, one with eight locks on every step of every track
    // 6.5 MB: only steps like that are fewer than kAppMaxEntries.
    static constexpr std::size_t kAppMaxMemory = std::size_t {64} << 20;
    static constexpr double kCoalesceWindowMs = 1000.0;
    static constexpr std::uint64_t kUnclean = std::numeric_limits<std::uint64_t>::max();

    // Applies the command and returns its inverse (nullptr: the entry is consumed without a counterpart).
    using Runner = std::function<std::unique_ptr<Command>(Command&)>;

    explicit UndoStack(std::size_t capBytes = kDefaultCapBytes) : cap_(capBytes) {}

    // Records the inverse of a new edit: clears the redo stack, then evicts the oldest entries beyond the cap (the
    // newest entry is always kept, even when it alone exceeds the cap). It never coalesces with the next edit.
    void push(std::unique_ptr<Command> inverse);
    // Records an already-applied group's inverse. Its edits each called touch(), so the state id stays the same.
    void closeGroup(std::unique_ptr<Command> inverse, std::uint64_t restores);
    // As push(), but first tries to coalesce: when the top entry is not sealed, was recorded or last merged at most
    // kCoalesceWindowMs ago and absorbs the new inverse, the new one is dropped (the older one already restores the
    // state before both edits). When `current` is supplied and the coalesced top entry is now a no-op, the dead entry
    // is popped and the state id restored to before that gesture. True when it merged.
    bool pushOrMerge(std::unique_ptr<Command> inverse, double nowMs, const model::Project* current = nullptr);

    bool undo(const Runner& run); // false when there is nothing to undo
    bool redo(const Runner& run);

    bool canUndo() const noexcept { return ! undo_.empty(); }
    bool canRedo() const noexcept { return ! redo_.empty(); }
    // The entry undo() / redo() would run next (null: none).
    const Command* nextUndo() const noexcept { return undo_.empty() ? nullptr : undo_.back().cmd.get(); }
    const Command* nextRedo() const noexcept { return redo_.empty() ? nullptr : redo_.back().cmd.get(); }
    // Any of them, 0 = the next one (UNDO / REDO's list).
    const Command& undoAt(std::size_t i) const noexcept { return *undo_[undo_.size() - 1 - i].cmd; }
    const Command& redoAt(std::size_t i) const noexcept { return *redo_[redo_.size() - 1 - i].cmd; }
    // Which entry that is, as long as no other edit joins it. One that is undone or redone comes back as another.
    struct Id
    {
        std::uint64_t number = 0; // mark() when it was recorded
        std::uint32_t joined = 0; // the later edits it took in
        friend bool operator== (const Id&, const Id&) = default;
    };
    Id undoId(std::size_t i) const noexcept { return undo_[undo_.size() - 1 - i].id; }
    Id redoId(std::size_t i) const noexcept { return redo_[redo_.size() - 1 - i].id; }
    std::string_view undoLabel() const noexcept; // "" when empty
    std::string_view redoLabel() const noexcept;
    std::size_t undoDepth() const noexcept { return undo_.size(); }
    std::size_t redoDepth() const noexcept { return redo_.size(); }
    // Entries are numbered as either stack records them: mark() is the next number. redoSince(mark): the entry redo()
    // would run next was recorded since then (an undo made since `mark`, which a new edit would drop).
    std::uint64_t mark() const noexcept { return nextEntry_; }
    bool redoSince(std::uint64_t mark) const noexcept { return ! redo_.empty() && redo_.back().id.number >= mark; }

    void clear();     // both stacks (project open); dirty() unchanged
    void clearRedo(); // a new edit that bypasses push() (an open group)
    // Marks an edit that bypasses push() (recorded into an open group): the state changed.
    void touch() noexcept { state_ = nextState_++; }
    // Non-undoable document modification (e.g. autosaved plug-in state, restored autosave):
    // advances state, seals the top entry, and invalidates clean_ so undoing an older entry
    // can never falsely report dirty() == false.
    void markModified() noexcept
    {
        state_ = nextState_++;
        clean_ = kUnclean;
        seal();
    }
    std::uint64_t state() const noexcept { return state_; }
    void checkpoint() noexcept; // on save: the current state is clean; seals the top entry
    void markClean() noexcept { clean_ = state_; }
    // A save that wrote state id `state` finished (a background save: edits may have come since).
    void markCleanAt(std::uint64_t state) noexcept { clean_ = state; }
    bool dirty() const noexcept { return state_ != clean_; }
    void seal() noexcept; // the top entry no longer coalesces with the next edit

    // The entries' memory, plus each recording's working file (FreezeAudio) while nothing but the history holds it:
    // the file stays on the data volume for as long as an entry does.
    std::size_t bytes() const noexcept { return bytes_ + fileBytes(); }
    std::size_t capBytes() const noexcept { return cap_; }
    void setCapBytes(std::size_t cap); // evicts at once when lowered
    std::size_t maxEntries() const noexcept { return maxEntries_; }
    void setMaxEntries(std::size_t maxEntries); // 0 = unlimited; evicts oldest beyond maxEntries
    void setMaxMemory(std::size_t bytes);       // the entries' memory alone, without files; 0 = capBytes() only
    void setAppLimits()
    {
        setMaxMemory(kAppMaxMemory);
        setMaxEntries(kAppMaxEntries);
    }
    std::uint64_t evicted() const noexcept { return evicted_; }

private:
    struct Entry
    {
        std::unique_ptr<Command> cmd;
        std::size_t bytes = 0;
        std::uint64_t restores = 0; // the state id the model is in after running cmd
        double lastMs = 0;          // recorded or last merged
        bool sealed = false;        // never coalesces again (undo/redo/checkpoint boundary)
        Id id {};
    };

    // A working file an entry holds (edit::HeldFile, collected when the entry is recorded).
    struct Held
    {
        std::uint64_t entry = 0; // Entry::id's number
        const void* key = nullptr;
        std::weak_ptr<const std::string> file;
        std::uint64_t bytes = 0;
    };

    void pushEntry(std::deque<Entry>& stack, std::unique_ptr<Command> cmd, std::uint64_t restores, double nowMs,
                   bool sealed);
    void forget(const Entry& e) noexcept; // its files
    std::size_t fileBytes() const noexcept;
    bool transfer(std::deque<Entry>& from, std::deque<Entry>& to, const Runner& run);
    void dropAll(std::deque<Entry>& stack) noexcept;
    void enforceCap(bool newestOnUndo) noexcept;

    std::deque<Entry> undo_, redo_; // back() = next to undo / redo
    std::size_t cap_;
    std::size_t maxEntries_ = 0; // 0 = unlimited
    std::size_t maxMemory_ = 0;  // 0 = unlimited
    std::size_t bytes_ = 0;      // the entries' memory
    std::vector<Held> held_;     // the working files the entries hold, by key
    std::uint64_t state_ = 0, clean_ = 0, nextState_ = 1;
    std::uint64_t nextEntry_ = 0;
    std::uint64_t evicted_ = 0;
};
} // namespace edit
