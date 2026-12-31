#include "edit/CommandBus.h"

#include "base/os/Time.h"
#include "edit/Commands.h"
#include "model/Project.h"

#include <algorithm>
#include <tuple>
#include <utility>

namespace edit
{
namespace
{
double monotonicMs() { return static_cast<double>(base::os::monotonicNs()) / 1.0e6; }
} // namespace

CommandBus::CommandBus(std::unique_ptr<model::Project> project)
    : project_(project ? std::move(project) : model::newProject()), clock_(monotonicMs),
      self_(std::make_shared<CommandBus*>(this))
{
}

CommandBus::~CommandBus() = default;

std::unique_ptr<model::Project> CommandBus::replaceProject(std::unique_ptr<model::Project> project)
{
    group_.reset();
    tempoMoved_ = std::min(tempoMoved_, history_.mark());
    adopted_.clear();
    elsewhere_.clear();
    auto old = std::exchange(project_, project ? std::move(project) : model::newProject());
    ++generation_;
    history_.clear();
    history_.touch();
    history_.markClean();
    scratch_.clear();
    scratch_.add(StructuralChange {Structure::Project, base::Scope::project(), {}});
    publish(scratch_);
    chunks_ = {};
    return old;
}

std::unique_ptr<Command> CommandBus::run(Command& cmd)
{
    auto inverse = applyAndInvert(cmd, *project_);
    scratch_.clear();
    cmd.collectChanges(scratch_);
    if ((! adopted_.empty() || ! elsewhere_.empty()) &&
        (scratch_.touches(Structure::Sample) || scratch_.touches(Structure::SamplePoolAppend)))
        (void) followAdopted();
    publish(scratch_);
    return inverse;
}

bool CommandBus::followAdopted() const
{
    bool any = false;
    for (auto& ref : project_->samples)
    {
        if (const auto it = adopted_.find({ref.id, ref.path}); it != adopted_.end())
        {
            ref.path = it->second;
            ref.elsewhere = false;
            any = true;
        }
        if (! ref.elsewhere && elsewhere_.contains(ref.id))
            ref.elsewhere = any = true;
    }
    return any;
}

void CommandBus::adoptSamplePaths(const std::vector<model::SampleRef>& before,
                                  const std::vector<model::SampleRef>& saved)
{
    for (std::size_t i = 0; i < before.size() && i < saved.size(); ++i)
    {
        const auto& [id, from, to] = std::tie(before[i].id, before[i].path, saved[i].path);
        if (id != saved[i].id)
            continue;
        if (saved[i].elsewhere)
            elsewhere_.insert(id);
        if (from == to)
            continue;
        if (! saved[i].elsewhere)
            elsewhere_.erase(id);
        for (auto& [key, path] : adopted_) // an earlier save's
            if (key.first == id && path == from)
                path = to;
        adopted_.erase({id, to});
        adopted_.insert_or_assign({id, from}, to);
    }
    if (! followAdopted())
        return;
    ++changes_;
    batch_.add(StructuralChange {Structure::Sample, base::Scope::project(), {}});
}

const std::string* CommandBus::adoptedFrom(const model::SampleRef& sample) const
{
    const std::string* from = nullptr; // the last one: "$Bundle/…", from a save after the first, comes before the others
    for (auto it = adopted_.lower_bound({sample.id, {}}); it != adopted_.end() && it->first.first == sample.id; ++it)
        if (it->second == sample.path)
            from = &it->first.second;
    return from;
}

void CommandBus::publish(const ChangeSet& changes)
{
    if (changes.empty())
        return;
    ++changes_;
    if (hook_)
        hook_(changes, *project_);
    recordDirty(changes.dirty(), &changes);
    batch_.merge(changes);
}

void CommandBus::recordDirty(const DirtyChunks& chunks, const ChangeSet* changes) noexcept
{
    chunks_.merge(chunks);
    if (! chunks.scenes.any())
        return;
    const auto revision = ++changeRevision_;
    const bool allPatterns = changes == nullptr || changes->touches(Structure::Project);
    for (std::size_t scene = 0; scene < sceneRevisions_.size(); ++scene)
        if (chunks.scenes[scene])
        {
            auto& r = sceneRevisions_[scene];
            r.scene = revision;
            if (allPatterns)
                r.allPatterns = revision;
        }

    if (allPatterns)
        return;
    for (const auto& change : changes->structural())
    {
        if (! change.scope.scene.valid())
            continue;
        auto& r = sceneRevisions_[static_cast<std::size_t>(change.scope.scene.value())];
        switch (change.kind)
        {
        case Structure::Scene:
            r.allPatterns = revision;
            break;
        case Structure::Pattern:
        case Structure::Cells:
        case Structure::Locks:
        case Structure::Masks:
        case Structure::PatternMidiProgram:
            if (change.pattern.valid())
                r.patterns[static_cast<std::size_t>(change.pattern.value())] = revision;
            else
                r.allPatterns = revision;
            break;
        default:
            break;
        }
    }
}

void CommandBus::record(std::unique_ptr<Command> inverse)
{
    if (! inverse)
        return;
    if (group_)
    {
        history_.clearRedo();
        group_->addOrMerge(std::move(inverse));
        history_.touch();
        return;
    }
    history_.pushOrMerge(std::move(inverse), clock_(), project_.get());
}

bool CommandBus::refused(const Command& cmd, bool history) const
{
    if (guard_ && guard_(cmd))
        return true;
    InstrumentTracks required{};
    required.history = history;
    cmd.requiredInstruments(required);
    if (std::none_of(required.masks.begin(), required.masks.end(), [](auto mask) { return mask != 0; }))
        return false;
    return ! instruments_ || ! instruments_(required);
}

bool CommandBus::execute(std::unique_ptr<Command> cmd)
{
    if (! cmd || refused(*cmd, false))
        return false;
    const double tempo = project_->settings.tempo;
    auto inverse = run(*cmd);
    if (! inverse && project_->settings.tempo != tempo)
        tempoMoved_ = history_.mark() + (group_ ? 1 : 0); // an open pass gets the next number when it ends
    record(std::move(inverse));
    return true;
}

bool CommandBus::mayStep(const Command* next)
{
    if (next == nullptr)
        return true;
    if (refused(*next, true))
        return false;
    return ! beforeHistory_ || beforeHistory_(*next);
}

bool CommandBus::undo()
{
    closeGroup(); // undo ends an open pass, then undoes it as one step
    if (! mayStep(history_.nextUndo()))
        return false;
    return history_.undo([this](Command& c) { return run(c); });
}

bool CommandBus::redo()
{
    closeGroup();
    if (! mayStep(history_.nextRedo()))
        return false;
    return history_.redo([this](Command& c) { return run(c); });
}

std::string_view CommandBus::undoLabel() const noexcept
{
    return openGroupHasEdits() ? group_->label() : history_.undoLabel();
}

void CommandBus::beginGroup(std::string label)
{
    closeGroup();
    group_ = std::make_unique<CommandGroup>(std::move(label));
    groupStart_ = history_.state();
}

void CommandBus::endGroup() { closeGroup(); }

void CommandBus::closeGroup()
{
    if (! group_)
        return;
    auto done = std::move(group_);
    if (done->empty())
    {
        tempoMoved_ = std::min(tempoMoved_, history_.mark()); // it took no number
        return;
    }
    done->reverse(); // recorded in execution order; the newest edit is undone first
    history_.closeGroup(std::move(done), groupStart_);
}

bool CommandBus::openGroupHasEdits() const noexcept { return group_ && ! group_->empty(); }

DirtyChunks CommandBus::takeDirtyChunks() noexcept { return std::exchange(chunks_, {}); }

void CommandBus::setClock(Clock clock) { clock_ = clock ? std::move(clock) : Clock(monotonicMs); }

Subscription CommandBus::subscribe(Observer observer)
{
    const auto id = nextObserver_++;
    observers_.push_back(std::make_unique<Entry>(Entry {id, std::move(observer)}));
    return Subscription(
        [weak = std::weak_ptr<CommandBus*>(self_), id]
        {
            if (auto alive = weak.lock())
                (*alive)->unsubscribe(id);
        });
}

void CommandBus::unsubscribe(std::uint64_t id)
{
    const auto it = std::find_if(observers_.begin(), observers_.end(), [id](const auto& o) { return o->id == id; });
    if (it == observers_.end())
        return;
    if (deliveringDepth_ > 0)
    {
        (*it)->live = false; // its function may be running right now
        needsCompact_ = true;
    }
    else
        observers_.erase(it);
}

void CommandBus::flush()
{
    if (batch_.empty() || deliveringDepth_ > 0)
        return;
    std::swap(delivering_, batch_);
    batch_.clear();
    delivering_.normalise();
    ++deliveringDepth_;
    const std::size_t n = observers_.size(); // added during delivery: the next batch
    for (std::size_t i = 0; i < n; ++i)
        if (observers_[i]->live)
            observers_[i]->fn(delivering_);
    if (--deliveringDepth_ == 0 && needsCompact_)
    {
        needsCompact_ = false;
        observers_.erase(std::remove_if(observers_.begin(), observers_.end(), [](const auto& o) { return ! o->live; }),
                         observers_.end());
    }
    delivering_.clear();
}
} // namespace edit
