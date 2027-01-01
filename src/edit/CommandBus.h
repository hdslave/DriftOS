// The command bus (plan §4.3; v1 CommandBus ported): owns the document and its undo history. Message thread only.
//
//   execute(cmd): inverse against the model before → apply → the apply hook (domain::EngineSync: engine messages or a
//   SceneImage rebuild) with what it touched → the batch for observers (flush(), once per UI-loop iteration) → the
//   dirty chunks for the saver → the inverse onto the UndoStack (coalescing), or into the open group.
//   undo()/redo() run the stored inverse through exactly the same path.
//
// A group (beginGroup/endGroup) is one undo step: a recording pass (SHIFT+REC undoes the last pass), a multi-cell
// edit. Inside it, consecutive inverses of the same target merge with no time window; undo() ends an open group first.
//
// The guard (setGuard) may refuse a command before it runs — a new one, or the history entry undo() / redo() would run
// next (that entry stays where it is) — e.g. a swap that would move a live take off its track.
#pragma once

#include "edit/ChangeSet.h"
#include "edit/Command.h"
#include "edit/UndoStack.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace model
{
struct Project;
struct SampleRef;
}

namespace edit
{
class CommandGroup;

struct SceneRevision
{
    std::uint64_t scene = 0;
    std::uint64_t allPatterns = 0;
    std::array<std::uint64_t, base::kPatterns> patterns {};

    std::uint64_t pattern(std::size_t index) const noexcept
    {
        return patterns[index] > allPatterns ? patterns[index] : allPatterns;
    }
};

class CommandBus
{
public:
    using ApplyHook = std::function<void(const ChangeSet&, const model::Project&)>;
    using Observer = std::function<void(const ChangeSet&)>;
    using Clock = std::function<double()>; // milliseconds, monotonic
    using Guard = std::function<bool(const Command&)>; // true: refused, it does not run

    explicit CommandBus(std::unique_ptr<model::Project> project = nullptr); // null: a new project
    ~CommandBus();
    CommandBus(const CommandBus&) = delete;
    CommandBus& operator= (const CommandBus&) = delete;

    const model::Project& project() const noexcept { return *project_; }
    // The document is replaced (open, new, import): the history is cleared, the state is clean, nothing is dirty,
    // observers and the hook hear Structure::Project. Returns the previous document.
    std::unique_ptr<model::Project> replaceProject(std::unique_ptr<model::Project> project);
    // +1 per replaceProject(): a part that keeps what belongs to the document (the plug-in host's states) can tell it
    // is another one before observers hear it at the next flush().
    std::uint64_t generation() const noexcept { return generation_; }
    // Moves with every change to the document (an edit, its undo and redo, another document), at once: what is worked
    // out from the project alone stays right while this stands still.
    std::uint64_t changes() const noexcept { return changes_; }
    // Updated synchronously, including undo and redo, so scene and pattern views can refresh before a flush.
    const auto& sceneRevisions() const noexcept { return sceneRevisions_; }

    bool execute(std::unique_ptr<Command> cmd); // false: null, or refused by the guard
    bool undo();                                // false: nothing to undo, or refused by the guard
    bool redo();
    bool canUndo() const noexcept { return history_.canUndo() || openGroupHasEdits(); }
    bool canRedo() const noexcept { return history_.canRedo(); }
    std::string_view undoLabel() const noexcept;
    std::string_view redoLabel() const noexcept { return history_.redoLabel(); }

    void beginGroup(std::string label); // ends an open one first
    void endGroup();
    bool inGroup() const noexcept { return group_ != nullptr; }
    // The open group's inverses so far, in the order its edits were made (null: none is open).
    const CommandGroup* openGroup() const noexcept { return group_.get(); }
    // history().mark() when the tempo last changed without a step (a scene with a BPM of its own was selected): what the
    // steps before it left is not what the ones after it found.
    std::uint64_t tempoMoved() const noexcept { return tempoMoved_; }

    // Saved: the current state is clean.
    void checkpoint() noexcept { history_.checkpoint(); }
    // A background save: the state it snapshots (the top entry sealed: no later edit merges into it), and once written,
    // that state is the clean one (edits made meanwhile stay unsaved).
    std::uint64_t beginCheckpoint() noexcept
    {
        history_.seal();
        return history_.state();
    }
    void checkpointAt(std::uint64_t state) noexcept { history_.markCleanAt(state); }
    // The document differs from its bundle without an edit (an autosave copy restored at start-up):
    // dirty, with these chunks to write.
    void markModified(const DirtyChunks& chunks) noexcept
    {
        history_.markModified();
        recordDirty(chunks);
    }
    bool dirty() const noexcept { return history_.dirty(); }
    // The bundle chunks changed since the last call (autosave and save write only these).
    DirtyChunks takeDirtyChunks() noexcept;
    // A save has put samples into the project's folder: the pool it was given names them where `saved` does, not where
    // `before` does (the same samples, in the same order). No edit: nothing is to save and there is no step to undo, and
    // a pool that an undo or a redo brings back names them there too. So for SampleRef::elsewhere. The engine is not told:
    // it plays what is loaded.
    void adoptSamplePaths(const std::vector<model::SampleRef>& before, const std::vector<model::SampleRef>& saved);
    // Where a sample of the open project was before a save put it into the project's folder; null: not since it was opened.
    const std::string* adoptedFrom(const model::SampleRef& sample) const;
    void restoreDirtyChunks(const DirtyChunks& chunks) noexcept { chunks_.merge(chunks); }
    const DirtyChunks& dirtyChunks() const noexcept { return chunks_; }

    void setApplyHook(ApplyHook hook) { hook_ = std::move(hook); }
    void setGuard(Guard guard) { guard_ = std::move(guard); } // null: everything runs
    // Resource checks also run on grouped edits and history replay, before any model mutation.
    using InstrumentCheck = std::function<bool(const InstrumentTracks&)>;
    void setInstrumentCheck(InstrumentCheck check) { instruments_ = std::move(check); }
    // Told of the step an undo or a redo is about to take, before the document changes: a part that holds newer values
    // than the document (the plug-in host) records them, so that the way back has them.
    // False leaves the step in place when its current state could not be recorded.
    using BeforeHistory = std::function<bool(const Command&)>;
    void setBeforeHistory(BeforeHistory hook) { beforeHistory_ = std::move(hook); }
    void setClock(Clock clock);
    // Observers hear the normalised batch of everything applied since the last flush(); ones added during a delivery
    // hear the next batch, ones removed during it are skipped at once.
    Subscription subscribe(Observer observer);
    void flush();
    bool pending() const noexcept { return ! batch_.empty(); }

    UndoStack& history() noexcept { return history_; }
    const UndoStack& history() const noexcept { return history_; }

private:
    struct Entry
    {
        std::uint64_t id;
        Observer fn;
        bool live = true;
    };

    std::unique_ptr<Command> run(Command& cmd);
    bool followAdopted() const; // the project's pool: true when a path in it was an old one
    void publish(const ChangeSet& changes);
    void recordDirty(const DirtyChunks& chunks, const ChangeSet* changes = nullptr) noexcept;
    void record(std::unique_ptr<Command> inverse);
    void closeGroup();
    bool openGroupHasEdits() const noexcept;
    void unsubscribe(std::uint64_t id);

    std::unique_ptr<model::Project> project_;
    UndoStack history_;
    Clock clock_;
    ApplyHook hook_;
    bool refused(const Command&, bool history) const;
    bool mayStep(const Command* next); // the next step of the history: true when it may run (or there is none)
    Guard guard_;
    InstrumentCheck instruments_;
    BeforeHistory beforeHistory_;
    ChangeSet scratch_, batch_, delivering_;
    std::map<std::pair<std::string, std::string>, std::string> adopted_; // (sample id, its path before) → its path
    std::set<std::string> elsewhere_; // the ids of those a save marked so
    DirtyChunks chunks_ {};
    std::array<SceneRevision, base::kScenes> sceneRevisions_ {};
    std::uint64_t changeRevision_ = 0;
    std::uint64_t changes_ = 0;
    std::unique_ptr<CommandGroup> group_;
    std::uint64_t groupStart_ = 0; // the state id before the open group's first edit
    std::vector<std::unique_ptr<Entry>> observers_;
    std::uint64_t nextObserver_ = 1;
    std::uint64_t generation_ = 0;
    std::uint64_t tempoMoved_ = 0;
    int deliveringDepth_ = 0;
    bool needsCompact_ = false;
    std::shared_ptr<CommandBus*> self_; // last: destroyed first, so subscriptions see the bus gone
};
} // namespace edit
