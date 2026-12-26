#include "edit/Commands.h"
#include "model/LockEnds.h"

#include <algorithm>

namespace edit
{
namespace
{
std::size_t index(int v) noexcept { return static_cast<std::size_t>(v); }

model::Pattern& patternAt(model::Project& p, const StepAt& at) noexcept
{
    return p.scenes[index(at.scene.value())].patterns[index(at.pattern.value())];
}

const model::Pattern& patternAt(const model::Project& p, const StepAt& at) noexcept
{
    return p.scenes[index(at.scene.value())].patterns[index(at.pattern.value())];
}

StructuralChange stepChange(Structure kind, const StepAt& at) noexcept
{
    return {kind, base::Scope::ofTrack(at.scene, at.track), at.pattern};
}
} // namespace

// ---- SetParam
std::unique_ptr<SetParam> SetParam::raw(params::ParamId id, base::Scope scope, double modelValue, Coalesce coalesce)
{
    auto cmd = std::make_unique<SetParam>(id, scope, modelValue, coalesce);
    cmd->raw_ = true;
    return cmd;
}

void SetParam::apply(model::Project& project)
{
    if (raw_)
        params::setRaw(project, id_, scope_, value_);
    else
        params::set(project, id_, scope_, value_);
}

std::unique_ptr<Command> SetParam::inverse(const model::Project& before) const
{
    const auto old = params::getRaw(before, id_, scope_);
    if (! old)
        return nullptr; // the scope does not fit: apply() changes nothing
    return raw(id_, scope_, *old, coalesce_);
}

bool SetParam::absorbs(const Command& newer) const
{
    if (newer.kind() != CommandKind::SetParam || coalesce_ == Coalesce::No)
        return false;
    const auto& o = static_cast<const SetParam&>(newer);
    return o.coalesce_ == Coalesce::Yes && o.id_ == id_ && o.scope_ == scope_;
}

bool SetParam::isNoOp(const model::Project& p) const
{
    if (! raw_)
        return false;
    const auto cur = params::getRaw(p, id_, scope_);
    return cur && *cur == value_;
}

// ---- steps
bool StepAt::valid() const noexcept
{
    return scene.valid() && pattern.valid() && track.valid() && step >= 0 && step < base::kStepsPerPattern;
}

void SetStepCell::apply(model::Project& project)
{
    if (at_.valid())
        patternAt(project, at_).cells[index(at_.track.value())][index(at_.step)] = cell_;
}

std::unique_ptr<Command> SetStepCell::inverse(const model::Project& before) const
{
    if (! at_.valid())
        return nullptr;
    return std::make_unique<SetStepCell>(at_, patternAt(before, at_).cells[index(at_.track.value())][index(at_.step)],
                                         coalesce_);
}

bool SetStepCell::absorbs(const Command& newer) const
{
    if (newer.kind() != CommandKind::SetStepCell || coalesce_ == Coalesce::No)
        return false;
    const auto& o = static_cast<const SetStepCell&>(newer);
    return o.coalesce_ == Coalesce::Yes && o.at_ == at_;
}

void SetStepCell::collectChanges(ChangeSet& changes) const { changes.add(stepChange(Structure::Cells, at_)); }

void SetPluginClip::apply(model::Project& p)
{
    if (! at_.valid() || clip_.track != at_.track.value())
        return;
    auto& lanes = patternAt(p, at_).pluginClips;
    auto it = std::ranges::find_if(lanes, [&](const auto& l) { return l.matches(clip_); });
    if (it == lanes.end())
    {
        if (! clip_.points.empty())
            lanes.insert(lanes.begin() + static_cast<std::ptrdiff_t>(std::min(row_, lanes.size())), clip_);
    }
    else if (clip_.points.empty())
        lanes.erase(it);
    else
        *it = clip_;
}

std::unique_ptr<Command> SetPluginClip::inverse(const model::Project& p) const
{
    if (! at_.valid() || clip_.track != at_.track.value())
        return nullptr;
    const auto& lanes = patternAt(p, at_).pluginClips;
    const auto it = std::ranges::find_if(lanes, [&](const auto& l) { return l.matches(clip_); });
    auto old = it == lanes.end() ? clip_ : *it;
    if (it == lanes.end())
        old.points.clear();
    return std::make_unique<SetPluginClip>(at_, std::move(old), gesture_, static_cast<std::size_t>(it - lanes.begin()));
}

bool SetPluginClip::merge(Command& newer, bool withinWindow)
{
    if (! withinWindow && (gesture_ & (std::uint64_t{1} << 62)))
        return false; // the graph's VALUE encoder has no step release or touch lift
    if (! gesture_ || newer.kind() != kind())
        return false;
    const auto& o = static_cast<const SetPluginClip&>(newer);
    return gesture_ == o.gesture_ && at_ == o.at_ && clip_.matches(o.clip_);
}

bool SetPluginClip::isNoOp(const model::Project& p) const
{
    if (! at_.valid())
        return true;
    const auto& lanes = patternAt(p, at_).pluginClips;
    const auto it = std::ranges::find_if(lanes, [&](const auto& l) { return l.matches(clip_); });
    return it == lanes.end() ? clip_.points.empty() : *it == clip_;
}

void SetPluginClip::collectChanges(ChangeSet& changes) const { changes.add(stepChange(Structure::Locks, at_)); }

std::string_view SetStepLock::label() const
{
    const auto* spec = params::forLock(slot_);
    return spec != nullptr ? spec->label : std::string_view("LOCK");
}

void SetStepLock::playOnRest(const model::Project& project) noexcept
{
    if (! lock_ || ! at_.valid() || ! model::lockend::modes(slot_))
        return;
    const auto& pattern = patternAt(project, at_);
    const auto track = index(at_.track.value());
    if (! pattern.cells[track][index(at_.step)].empty())
        return;
    // GENERATE interprets PARAM steps as rhythm input. Leave its pattern alone.
    if (project.scenes[index(at_.scene.value())].tracks[track].seq.gen.enabled && ! pattern.generatorFrozen(track))
        return;
    // A PARAM step would also activate any unrelated locks stored on the rest.
    const model::StepLock key {static_cast<std::uint8_t>(at_.step), static_cast<std::uint8_t>(track)};
    const auto& locks = pattern.locks;
    auto it = std::lower_bound(locks.begin(), locks.end(), key, model::StepLock::before);
    for (; it != locks.end() && it->step == key.step && it->track == key.track; ++it)
        if (it->slot != slot_)
            return;
    trigger_ = model::Trig::Param;
}

void SetStepLock::apply(model::Project& project)
{
    if (! at_.valid() || slot_ >= model::LockSlot::Count_)
        return;
    auto& pattern = patternAt(project, at_);
    const auto step = static_cast<std::uint8_t>(at_.step), track = static_cast<std::uint8_t>(at_.track.value());
    if (trigger_)
        pattern.cells[track][step].trig = *trigger_;
    if (! lock_)
    {
        pattern.clearLock(step, track, slot_);
        return;
    }
    const double value = raw_ ? lock_->value : params::clampLock(slot_, lock_->value);
    pattern.setLock({step, track, slot_, value, lock_->change, lock_->rollShape, lock_->takeAt, lock_->takeStep});
}

std::unique_ptr<Command> SetStepLock::inverse(const model::Project& before) const
{
    if (! at_.valid() || slot_ >= model::LockSlot::Count_)
        return nullptr;
    std::optional<Lock> old;
    if (const auto* l = patternAt(before, at_).lock(at_.step, at_.track.value(), slot_))
        old = Lock {l->value, l->change, l->rollShape, l->takeAt, l->takeStep};
    auto cmd = std::make_unique<SetStepLock>(at_, slot_, old, coalesce_);
    if (trigger_)
        cmd->trigger_ = patternAt(before, at_).cells[index(at_.track.value())][index(at_.step)].trig;
    cmd->raw_ = true; // restores the stored value as it was
    return cmd;
}

bool SetStepLock::absorbs(const Command& newer) const
{
    if (newer.kind() != CommandKind::SetStepLock || coalesce_ == Coalesce::No)
        return false;
    const auto& o = static_cast<const SetStepLock&>(newer);
    return o.coalesce_ == Coalesce::Yes && o.at_ == at_ && o.slot_ == slot_ && (! o.trigger_ || trigger_);
}

bool SetStepLock::isNoOp(const model::Project& p) const
{
    if (! at_.valid() || slot_ >= model::LockSlot::Count_)
        return false;
    const auto& pattern = patternAt(p, at_);
    if (trigger_ && pattern.cells[index(at_.track.value())][index(at_.step)].trig != *trigger_)
        return false;
    const auto* cur = pattern.lock(at_.step, at_.track.value(), slot_);
    if (! cur)
        return ! lock_;
    return lock_ && *lock_ == Lock {cur->value, cur->change, cur->rollShape, cur->takeAt, cur->takeStep};
}

void SetStepLock::collectChanges(ChangeSet& changes) const
{
    changes.add(stepChange(Structure::Locks, at_));
    if (trigger_)
        changes.add(stepChange(Structure::Cells, at_));
}

// ---- exchange slots
ExchangeSlot<model::Scene> sceneSlot(base::SceneIndex scene) noexcept
{
    return {[](model::Project& p, const StructuralChange& w) noexcept -> model::Scene&
            { return p.scenes[index(w.scope.scene.value())]; },
            {Structure::Scene, base::Scope::ofScene(scene), {}}};
}

ExchangeSlot<model::Track> trackSlot(base::SceneIndex scene, base::TrackIndex track) noexcept
{
    return {[](model::Project& p, const StructuralChange& w) noexcept -> model::Track&
            { return p.scenes[index(w.scope.scene.value())].tracks[index(w.scope.track.value())]; },
            {Structure::Track, base::Scope::ofTrack(scene, track), {}}};
}

ExchangeSlot<model::Pattern> patternSlot(base::SceneIndex scene, base::PatternIndex pattern) noexcept
{
    return {[](model::Project& p, const StructuralChange& w) noexcept -> model::Pattern&
            { return p.scenes[index(w.scope.scene.value())].patterns[index(w.pattern.value())]; },
            {Structure::Pattern, base::Scope::ofScene(scene), pattern}};
}

ExchangeSlot<model::Arrangement> arrangementSlot() noexcept
{
    return {[](model::Project& p, const StructuralChange&) noexcept -> model::Arrangement& { return p.arrangement; },
            {Structure::Arrangement, base::Scope::project(), {}}};
}

// ---- CommandGroup
void CommandGroup::add(std::unique_ptr<Command> child)
{
    if (child)
        children_.push_back(std::move(child));
}

bool CommandGroup::addOrMerge(std::unique_ptr<Command> child)
{
    if (! child)
        return false;
    if (! children_.empty() && (children_.back()->absorbs(*child) || children_.back()->merge(*child)))
        return true;
    children_.push_back(std::move(child));
    return false;
}

void CommandGroup::reverse() noexcept { std::reverse(children_.begin(), children_.end()); }

void CommandGroup::apply(model::Project& project)
{
    for (auto& child : children_)
        child->apply(project);
}

std::unique_ptr<Command> CommandGroup::inverse(const model::Project& before) const
{
    auto inv = std::make_unique<CommandGroup>(label_, coalesce_, gesture_);
    inv->children_.reserve(children_.size());
    for (auto it = children_.rbegin(); it != children_.rend(); ++it)
        inv->add((*it)->inverse(before));
    if (inv->empty())
        return nullptr;
    return inv;
}

bool CommandGroup::allCoalescingScalars() const noexcept
{
    if (children_.empty())
        return false;
    for (const auto& child : children_)
        if (! child ||
            (child->kind() != CommandKind::SetStepLock && child->kind() != CommandKind::SetParam) ||
            ! child->absorbs(*child))
            return false;
    return true;
}

bool CommandGroup::allCoalescingParams() const noexcept
{
    if (children_.empty())
        return false;
    for (const auto& child : children_)
        if (! child || child->kind() != CommandKind::SetParam || ! child->absorbs(*child))
            return false;
    return true;
}

bool CommandGroup::absorbs(const Command& newer) const
{
    if (coalesce_ == Coalesce::No || ! allCoalescingScalars())
        return false;
    const auto covered = [this](const Command& target) {
        for (const auto& child : children_)
            if (child->absorbs(target))
                return true;
        return false;
    };
    if (newer.kind() == CommandKind::Group)
    {
        const auto& other = static_cast<const CommandGroup&>(newer);
        if (other.coalesce_ == Coalesce::No || other.gesture_ != gesture_ || ! other.allCoalescingScalars())
            return false;
        for (const auto& child : other.children_)
            if (! covered(*child))
                return false;
        return true;
    }
    return gesture_ == 0 && (newer.kind() == CommandKind::SetStepLock || newer.kind() == CommandKind::SetParam) &&
           covered(newer);
}

bool CommandGroup::merge(Command& newer, bool withinWindow)
{
    if (coalesce_ == Coalesce::No || newer.kind() != CommandKind::Group)
        return false;
    auto& other = static_cast<CommandGroup&>(newer);
    if (other.coalesce_ == Coalesce::No || other.gesture_ != gesture_)
        return false;
    if (gesture_ != 0)
    {
        if (! allCoalescingScalars() || ! other.allCoalescingScalars())
            return false;
    }
    else
    {
        if (! withinWindow || label_ != other.label_ || ! allCoalescingParams() || ! other.allCoalescingParams())
            return false;
        bool overlaps = false;
        for (std::size_t i = 0; ! overlaps && i < other.children_.size(); ++i)
            for (const auto& existing : children_)
                if (existing->absorbs(*other.children_[i]))
                {
                    overlaps = true;
                    break;
                }
        if (! overlaps)
            return false;
    }
    for (auto& nc : other.children_)
    {
        bool covered = false;
        for (const auto& existing : children_)
            if (existing->absorbs(*nc))
            {
                covered = true;
                break;
            }
        if (! covered)
            children_.push_back(std::move(nc));
    }
    other.children_.clear();
    return true;
}

bool CommandGroup::isNoOp(const model::Project& p) const
{
    if (coalesce_ == Coalesce::No || ! allCoalescingScalars())
        return false;
    return std::all_of(children_.begin(), children_.end(), [&](const auto& c) { return c->isNoOp(p); });
}

void CommandGroup::collectChanges(ChangeSet& changes) const
{
    for (const auto& child : children_)
        child->collectChanges(changes);
}

std::size_t CommandGroup::sizeBytes() const
{
    std::size_t bytes = sizeof(*this) + heapBytes(label_) + children_.capacity() * sizeof(children_[0]);
    for (const auto& child : children_)
        bytes += child->sizeBytes();
    return bytes;
}

std::unique_ptr<CommandGroup> CommandGroup::applyWithInverse(model::Project& project)
{
    std::vector<std::unique_ptr<Command>> inverses;
    inverses.reserve(children_.size());
    for (auto& child : children_)
        if (auto inv = applyAndInvert(*child, project))
            inverses.push_back(std::move(inv));
    if (inverses.empty())
        return nullptr;
    auto group = std::make_unique<CommandGroup>(label_, coalesce_, gesture_);
    group->children_.reserve(inverses.size());
    for (auto it = inverses.rbegin(); it != inverses.rend(); ++it)
        group->children_.push_back(std::move(*it));
    return group;
}

void collectExchanged(const Command& cmd, ChangeSet& out)
{
    if (cmd.kind() == CommandKind::Group)
    {
        for (const auto& child : static_cast<const CommandGroup&>(cmd).children())
            collectExchanged(*child, out);
        return;
    }
    if (cmd.kind() == CommandKind::Exchange)
        cmd.collectChanges(out); // an Exchange's change is its slot
}

std::unique_ptr<Command> asOne(std::vector<std::unique_ptr<Command>> edits, Coalesce coalesce, std::uint64_t gesture)
{
    if (edits.empty())
        return nullptr;
    if (edits.size() == 1 && gesture == 0)
        return std::move(edits.front());
    auto g = std::make_unique<CommandGroup>(std::string(edits.front()->label()), coalesce, gesture);
    for (auto& c : edits)
        g->add(std::move(c));
    return g;
}

std::unique_ptr<Command> applyAndInvert(Command& cmd, model::Project& project)
{
    if (cmd.kind() == CommandKind::Group)
        return static_cast<CommandGroup&>(cmd).applyWithInverse(project);
    auto inv = cmd.inverse(project);
    cmd.apply(project);
    return inv;
}
} // namespace edit
