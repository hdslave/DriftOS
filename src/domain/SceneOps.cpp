#include "domain/SceneOps.h"

#include "base/PluginClips.h"
#include "base/NoteRouting.h"
#include "base/Sha256.h"
#include "domain/FxEdits.h"
#include "domain/ModelSlots.h"
#include "domain/NoteSteps.h"
#include "domain/StepEdits.h"
#include "model/MusicTime.h"
#include "edit/ChangeSet.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "model/BarMode.h"
#include "model/FollowRule.h"
#include "model/Generative.h"
#include "model/StepCondition.h"
#include "model/TrackLoop.h"
#include "params/MidiFx.h"
#include "services/store/ModelCodec.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>

namespace domain::scenes
{
namespace
{
using model::Pattern;
using model::Project;
using model::Scene;
using model::Track;

std::size_t at(int i) noexcept { return static_cast<std::size_t>(i); }
bool sceneOk(int s) noexcept { return s >= 0 && s < base::kScenes; }
bool patternOk(int p) noexcept { return p >= 0 && p < base::kPatterns; }
bool trackOk(int t) noexcept { return t >= 0 && t < base::kTracks; }
base::SceneIndex sceneIx(int s) noexcept { return base::SceneIndex {s}; }

const Pattern& patternOf(const Project& p, int s, int pat) noexcept { return p.scenes[at(s)].patterns[at(pat)]; }

// Every sample and song a track refers to is in the project's pool (EDT-011: a clip from another project is refused).
bool samplesKnown(const Project& p, const Track& t) noexcept
{
    const auto known = [&p](const std::string& id) { return id.empty() || p.sample(id) != nullptr; };
    return known(t.playback.sample) && known(t.deck.song);
}

// Re-announces a change without changing anything (its own inverse): what an exchange does not name, e.g. the motion
// lanes a pasted track brings along.
class Touch final : public edit::Command
{
public:
    explicit Touch(edit::StructuralChange change) noexcept : Command(edit::CommandKind::Other), change_(change) {}
    std::string_view label() const override { return "TOUCH"; }
    void apply(Project&) override {}
    std::unique_ptr<edit::Command> inverse(const Project&) const override { return std::make_unique<Touch>(change_); }
    void collectChanges(edit::ChangeSet& c) const override { c.add(change_); }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    edit::StructuralChange change_;
};

class SetName final : public edit::Command
{
public:
    SetName(int scene, std::string name) : Command(edit::CommandKind::Other), scene_(scene), name_(std::move(name)) {}
    std::string_view label() const override { return "SCENE NAME"; }
    void apply(Project& p) override { p.scenes[at(scene_)].name = name_; }
    std::unique_ptr<edit::Command> inverse(const Project& before) const override
    {
        return std::make_unique<SetName>(scene_, before.scenes[at(scene_)].name);
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange {edit::Structure::Name, base::Scope::ofScene(sceneIx(scene_)), {}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this) + name_.capacity(); }

private:
    int scene_;
    std::string name_;
};

class SetXfadeGroup final : public edit::Command
{
public:
    SetXfadeGroup(int scene, int pattern, int track, bool b)
        : Command(edit::CommandKind::Other), scene_(scene), pattern_(pattern), track_(track), b_(b)
    {
    }
    std::string_view label() const override { return "XFADER GROUP"; }
    void apply(Project& p) override { p.scenes[at(scene_)].patterns[at(pattern_)].xfadeB[at(track_)] = b_; }
    std::unique_ptr<edit::Command> inverse(const Project&) const override
    {
        return std::make_unique<SetXfadeGroup>(scene_, pattern_, track_, ! b_);
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange {edit::Structure::Pattern, base::Scope::ofScene(sceneIx(scene_)),
                                      base::PatternIndex {pattern_}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int scene_, pattern_, track_;
    bool b_;
};

class SetTrackName final : public edit::Command
{
public:
    SetTrackName(int scene, int track, std::string name)
        : Command(edit::CommandKind::Other), scene_(scene), track_(track), name_(std::move(name))
    {
    }
    std::string_view label() const override { return "TRACK NAME"; }
    void apply(Project& p) override { p.scenes[at(scene_)].tracks[at(track_)].name = name_; }
    std::unique_ptr<edit::Command> inverse(const Project& before) const override
    {
        return std::make_unique<SetTrackName>(scene_, track_, before.scenes[at(scene_)].tracks[at(track_)].name);
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange {edit::Structure::Name,
                                      base::Scope::ofTrack(sceneIx(scene_), base::TrackIndex {track_}), {}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this) + name_.capacity(); }

private:
    int scene_, track_;
    std::string name_;
};

// The record of a track exchange (edit::TrackExchange) for the engine and the hosts; changes nothing in the model and
// is its own inverse (an exchange undone is the same exchange again).
class ExchangeMark final : public edit::Command
{
public:
    ExchangeMark(int scene, int a, int b) noexcept : Command(edit::CommandKind::Other), scene_(scene), a_(a), b_(b) {}
    std::string_view label() const override { return "SWAP TRACK"; }
    void apply(Project&) override {}
    std::unique_ptr<edit::Command> inverse(const Project&) const override
    {
        return std::make_unique<ExchangeMark>(scene_, a_, b_);
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::TrackExchange {sceneIx(scene_), base::TrackIndex {a_}, base::TrackIndex {b_}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int scene_, a_, b_;
};

// A scene's own analog filter settings (none = the project's), one undo step; the scene's image carries them.
class SetSceneAfs final : public edit::Command
{
public:
    SetSceneAfs(int scene, std::optional<model::AfsSettings> value)
        : Command(edit::CommandKind::Other), scene_(scene), value_(std::move(value))
    {
    }
    std::string_view label() const override { return "ANALOG FILTER"; }
    void apply(Project& p) override { p.scenes[at(scene_)].afs = value_; }
    std::unique_ptr<edit::Command> inverse(const Project& before) const override
    {
        return std::make_unique<SetSceneAfs>(scene_, before.scenes[at(scene_)].afs);
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange {edit::Structure::AnalogFilter, base::Scope::ofScene(sceneIx(scene_)), {}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int scene_;
    std::optional<model::AfsSettings> value_;
};

// Selecting a pattern of a scene with a SCENE BPM sets the tempo to it (manual addendum 1.6, 2.3 SCENE BPM), unless
// UTILITY's SCENE BPM keeps the tempo.
class SetCurrent final : public edit::Command
{
public:
    SetCurrent(int scene, int pattern, std::optional<double> tempo) noexcept
        : Command(edit::CommandKind::Other), scene_(scene), pattern_(pattern), tempo_(tempo)
    {
    }
    std::string_view label() const override { return "SELECT"; }
    void apply(Project& p) override
    {
        p.settings.currentScene = scene_;
        p.settings.currentPattern = pattern_;
        p.settings.tempo = tempo_.value_or(p.settings.tempo);
    }
    std::unique_ptr<edit::Command> inverse(const Project&) const override { return nullptr; }
    void collectChanges(edit::ChangeSet& c) const override
    {
        if (tempo_)
            c.add(edit::ParamChange {params::ParamId::ProjectTempo, base::Scope::project()});
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int scene_, pattern_;
    std::optional<double> tempo_;
};

// A track's motion lanes, one undo step (SWAP / PASTE / DELETE PATTERN carry the lanes of the pattern they move).
class SetMotion final : public edit::Command
{
public:
    SetMotion(int scene, int track, std::vector<model::MotionLane> lanes, base::PatternIndex pattern = {})
        : Command(edit::CommandKind::Other), scene_(scene), track_(track), lanes_(std::move(lanes)), pattern_(pattern)
    {
    }
    std::string_view label() const override { return "MOTION"; }
    void apply(Project& p) override { p.scenes[at(scene_)].tracks[at(track_)].motion = lanes_; }
    std::unique_ptr<edit::Command> inverse(const Project& before) const override
    {
        return std::make_unique<SetMotion>(scene_, track_, before.scenes[at(scene_)].tracks[at(track_)].motion, pattern_);
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange {edit::Structure::Motion, base::Scope::ofTrack(sceneIx(scene_), base::TrackIndex {track_}), pattern_});
    }
    std::size_t sizeBytes() const override
    {
        std::size_t n = sizeof(*this);
        for (const auto& l : lanes_)
            n += sizeof(l) + l.param.capacity() + l.device.capacity() + l.name.capacity() +
                 l.points.capacity() * sizeof(model::MotionPoint);
        return n;
    }

private:
    int scene_, track_;
    std::vector<model::MotionLane> lanes_;
    base::PatternIndex pattern_;
};

PatternPrints patternPrints(const Project& project, int scene, int pattern)
{
    PatternPrints prints;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& track = project.scenes[at(scene)].tracks[at(t)];
        if (track.isFrozen())
        {
            const auto& clip = *track.plugin.frozen;
            prints[at(t)] = {clip.audio.id, clip.start[at(pattern)], clip.length[at(pattern)]};
        }
    }
    return prints;
}

using Lanes = std::vector<model::MotionLane>;
constexpr double kMotionSubsteps = 8.0;

auto findLane(auto& lanes, int pattern, std::string_view key)
{
    return std::find_if(lanes.begin(), lanes.end(), [&](const auto& lane) { return lane.pattern == pattern && lane.param == key; });
}

auto findMotionPoint(auto& points, double bucket)
{
    return std::find_if(points.begin(), points.end(), [bucket](const auto& point) {
        return point.position >= bucket && point.position < bucket + 1.0 / kMotionSubsteps;
    });
}

// A clip edit is independent of MOTION RECORD arming. Keep all sub-step points outside the edited step.
class EditMotionClip final : public edit::Command
{
public:
    EditMotionClip(int scene, int track, std::size_t index, model::MotionLane lane, std::uint64_t gesture)
        : Command(edit::CommandKind::EditMotionClip), scene_(scene), track_(track), index_(index),
          lane_(std::move(lane)), gesture_(gesture) {}
    std::string_view label() const override { return "MOTION CLIP"; }
    void apply(Project& p) override { p.scenes[at(scene_)].tracks[at(track_)].motion[index_] = lane_; }
    std::unique_ptr<edit::Command> inverse(const Project& p) const override
    {
        return std::make_unique<EditMotionClip>(scene_, track_, index_,
            p.scenes[at(scene_)].tracks[at(track_)].motion[index_], gesture_);
    }
    bool merge(edit::Command& newer, bool withinWindow) override
    {
        if (! gesture_ || newer.kind() != kind() || (! withinWindow && (gesture_ >> 63) == 0))
            return false;
        const auto& other = static_cast<const EditMotionClip&>(newer);
        return scene_ == other.scene_ && track_ == other.track_ && index_ == other.index_ &&
               gesture_ == other.gesture_ && lane_.pattern == other.lane_.pattern && lane_.param == other.lane_.param;
    }
    bool isNoOp(const Project& p) const override
    {
        return p.scenes[at(scene_)].tracks[at(track_)].motion[index_] == lane_;
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange {edit::Structure::Motion, base::Scope::ofTrack(sceneIx(scene_), base::TrackIndex {track_}),
                                       base::PatternIndex {lane_.pattern}});
    }
    std::size_t sizeBytes() const override
    {
        return sizeof(*this) + lane_.points.capacity() * sizeof(model::MotionPoint) +
               lane_.param.capacity() + lane_.device.capacity() + lane_.name.capacity();
    }

private:
    int scene_, track_;
    std::size_t index_;
    model::MotionLane lane_;
    std::uint64_t gesture_;
};

class SetMotionPoint final : public edit::Command
{
public:
    // `plugin`: what a plug-in parameter's lane says of it (null: one of the app's own).
    SetMotionPoint(int scene, int pattern, int track, std::string_view key, double bucket,
                   std::optional<model::MotionPoint> point, std::optional<bool> enabled,
                   std::shared_ptr<const model::pluginmotion::Target> plugin)
        : Command(edit::CommandKind::Other), scene_(scene), pattern_(pattern), track_(track), key_(key),
          bucket_(bucket), point_(std::move(point)), enabled_(enabled), plugin_(std::move(plugin))
    {
    }

    std::string_view label() const override { return "MOTION POINT"; }
    void apply(Project& p) override
    {
        auto& lanes = p.scenes[at(scene_)].tracks[at(track_)].motion;
        const auto found = findLane(lanes, pattern_, key_);
        if (! enabled_)
        {
            if (found != lanes.end())
                lanes.erase(found);
            return;
        }
        auto& lane = found == lanes.end() ? lanes.emplace_back() : *found;
        lane.param = key_;
        lane.pattern = pattern_;
        lane.enabled = *enabled_;
        if (plugin_)
            model::pluginmotion::describe(lane, *plugin_);
        const auto point = findMotionPoint(lane.points, bucket_);
        if (point == lane.points.end())
        {
            if (point_)
                lane.points.push_back(*point_);
        }
        else if (point_)
            *point = *point_;
        else
            lane.points.erase(point);
    }

    std::unique_ptr<edit::Command> inverse(const Project& p) const override
    {
        const auto& lanes = p.scenes[at(scene_)].tracks[at(track_)].motion;
        std::optional<bool> enabled;
        std::optional<model::MotionPoint> oldPoint;
        auto plugin = plugin_;
        const auto lane = findLane(lanes, pattern_, key_);
        if (lane != lanes.end())
        {
            enabled = lane->enabled;
            if (plugin)
                if (auto before = model::pluginmotion::targetOf(*lane); before != *plugin)
                    plugin = std::make_shared<const model::pluginmotion::Target>(std::move(before));
            const auto found = findMotionPoint(lane->points, bucket_);
            if (found != lane->points.end())
                oldPoint = *found;
        }
        return std::make_unique<SetMotionPoint>(scene_, pattern_, track_, key_, bucket_, std::move(oldPoint), enabled,
                                                std::move(plugin));
    }

    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange {edit::Structure::Motion, base::Scope::ofTrack(sceneIx(scene_), base::TrackIndex {track_}),
                                      base::PatternIndex {pattern_}});
    }

    std::size_t sizeBytes() const override { return sizeof(*this) + key_.capacity(); } // (the points of a move share plugin_)

private:
    int scene_, pattern_, track_;
    std::string key_;
    double bucket_;
    std::optional<model::MotionPoint> point_;
    std::optional<bool> enabled_;
    std::shared_ptr<const model::pluginmotion::Target> plugin_;
};

// A lane's points with a position in [from, to), with their places in the list: what EraseMotionSpan took out and
// PutMotionPoints puts back.
using PlacedPoints = std::vector<std::pair<std::size_t, model::MotionPoint>>;

bool inSpan(const model::MotionPoint& point, double from, double to) noexcept
{
    return point.position >= from && point.position < to;
}

class PutMotionPoints;

// MOTION RECORD's move over old points: the lane's points in [from, to) go (one undo step with the pass).
class EraseMotionSpan final : public edit::Command
{
public:
    EraseMotionSpan(int scene, int pattern, int track, std::string_view key, double from, double to)
        : Command(edit::CommandKind::Other), scene_(scene), pattern_(pattern), track_(track), key_(key), from_(from), to_(to)
    {
    }
    std::string_view label() const override { return "MOTION POINT"; }
    void apply(Project& p) override
    {
        auto& lanes = p.scenes[at(scene_)].tracks[at(track_)].motion;
        if (const auto lane = findLane(lanes, pattern_, key_); lane != lanes.end())
            std::erase_if(lane->points, [this](const model::MotionPoint& point) { return inSpan(point, from_, to_); });
    }
    std::unique_ptr<edit::Command> inverse(const Project& before) const override;
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange {edit::Structure::Motion, base::Scope::ofTrack(sceneIx(scene_), base::TrackIndex {track_}),
                                      base::PatternIndex {pattern_}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this) + key_.capacity(); }

private:
    int scene_, pattern_, track_;
    std::string key_;
    double from_, to_;
};

// EraseMotionSpan's inverse: the points back at their places (the span holds none of them before).
class PutMotionPoints final : public edit::Command
{
public:
    PutMotionPoints(int scene, int pattern, int track, std::string_view key, double from, double to, PlacedPoints points)
        : Command(edit::CommandKind::Other), scene_(scene), pattern_(pattern), track_(track), key_(key), from_(from),
          to_(to), points_(std::move(points))
    {
    }
    std::string_view label() const override { return "MOTION POINT"; }
    void apply(Project& p) override
    {
        auto& lanes = p.scenes[at(scene_)].tracks[at(track_)].motion;
        const auto lane = findLane(lanes, pattern_, key_);
        if (lane == lanes.end())
            return;
        for (const auto& [index, point] : points_) // ascending places: each lands where it was
            lane->points.insert(lane->points.begin() + static_cast<std::ptrdiff_t>(std::min(index, lane->points.size())),
                                point);
    }
    std::unique_ptr<edit::Command> inverse(const Project&) const override
    {
        return std::make_unique<EraseMotionSpan>(scene_, pattern_, track_, key_, from_, to_);
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange {edit::Structure::Motion, base::Scope::ofTrack(sceneIx(scene_), base::TrackIndex {track_}),
                                      base::PatternIndex {pattern_}});
    }
    std::size_t sizeBytes() const override
    {
        return sizeof(*this) + key_.capacity() + points_.capacity() * sizeof(PlacedPoints::value_type);
    }

private:
    int scene_, pattern_, track_;
    std::string key_;
    double from_, to_;
    PlacedPoints points_;
};

std::unique_ptr<edit::Command> EraseMotionSpan::inverse(const Project& before) const
{
    const auto& lanes = before.scenes[at(scene_)].tracks[at(track_)].motion;
    PlacedPoints taken;
    if (const auto lane = findLane(lanes, pattern_, key_); lane != lanes.end())
        for (std::size_t i = 0; i < lane->points.size(); ++i)
            if (inSpan(lane->points[i], from_, to_))
                taken.emplace_back(i, lane->points[i]);
    return std::make_unique<PutMotionPoints>(scene_, pattern_, track_, key_, from_, to_, std::move(taken));
}

// The lanes of `pattern` on a track.
Lanes lanesOf(const Track& t, int pattern)
{
    Lanes out;
    for (const auto& l : t.motion)
        if (l.pattern == pattern)
            out.push_back(l);
    return out;
}

// `all` with the lanes of `pattern` replaced by `lanes` (re-tagged to it), the others kept in their order.
Lanes withLanes(const Lanes& all, int pattern, const Lanes& lanes)
{
    Lanes out;
    for (const auto& l : all)
        if (l.pattern != pattern)
            out.push_back(l);
    for (auto l : lanes)
    {
        l.pattern = pattern;
        out.push_back(std::move(l));
    }
    return out;
}

void addMotion(edit::CommandGroup& g, const Project& p, int scene, int track, Lanes next)
{
    if (next != p.scenes[at(scene)].tracks[at(track)].motion)
        g.add(std::make_unique<SetMotion>(scene, track, std::move(next)));
}

// The same lanes, whichever pattern they are tagged with.
bool sameLanes(const Lanes& a, const Lanes& b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const model::MotionLane& x, const model::MotionLane& y) {
        return x.param == y.param && x.points == y.points && x.enabled == y.enabled && x.unknown == y.unknown &&
               x.device == y.device && x.name == y.name && x.low == y.low && x.high == y.high && x.stepped == y.stepped;
    });
}

// Every track's lanes of (scene, pattern) replaced by `lanes[track]` (missing = none), when they differ.
void putPatternMotion(edit::CommandGroup& g, const Project& p, int scene, int pattern, const std::vector<Lanes>& lanes)
{
    static const Lanes kNone;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& track = p.scenes[at(scene)].tracks[at(t)];
        const Lanes& want = at(t) < lanes.size() ? lanes[at(t)] : kNone;
        if (! sameLanes(lanesOf(track, pattern), want))
            addMotion(g, p, scene, t, withLanes(track.motion, pattern, want));
    }
}

std::vector<Lanes> patternMotion(const Project& p, int scene, int pattern)
{
    std::vector<Lanes> out;
    for (const auto& t : p.scenes[at(scene)].tracks)
        out.push_back(lanesOf(t, pattern));
    return out;
}

void putPatternPrints(edit::CommandGroup& group, const Project& project, int scene, int pattern,
                      PatternPrints source = {}, const Pattern* notes = nullptr, const std::vector<Lanes>& motion = {})
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& track = project.scenes[at(scene)].tracks[at(t)];
        if (! track.isFrozen())
            continue;
        const auto& clip = *track.plugin.frozen;
        auto& incoming = source[at(t)];
        if (notes && incoming.audioId != clip.audio.id)
        {
            // A pattern copied from a different instrument brings its notes: the part of this instrument's WAV
            // recorded from the same notes plays them, else the pattern keeps the part it plays (a frozen track
            // stays as it is until UNFREEZE, whatever its notes do).
            const auto signature =
                printSignature(project.scenes[at(scene)], *notes, t, motion[at(t)], project.settings.swing,
                               project.settings.retriggerSwing);
            const auto match = std::find_if(clip.phrases.begin(), clip.phrases.end(),
                                            [&](const auto& phrase) { return phrase.signature == signature; });
            if (match == clip.phrases.end())
                continue;
            incoming = {clip.audio.id, match->start, match->length};
        }
        edit::StructuralChange where{edit::Structure::Pattern,
                                     base::Scope::ofTrack(sceneIx(scene), base::TrackIndex{t}),
                                     base::PatternIndex{pattern}};
        const edit::ExchangeSlot<int> start{[](Project& p, const edit::StructuralChange& w) noexcept -> int& {
                                                return slots::trackOf(p, w).plugin.frozen->start[at(w.pattern.value())];
                                            },
                                            where};
        const edit::ExchangeSlot<int> length{
            [](Project& p, const edit::StructuralChange& w) noexcept -> int&
            { return slots::trackOf(p, w).plugin.frozen->length[at(w.pattern.value())]; }, where};
        if (clip.start[at(pattern)] != incoming.start)
            group.add(edit::makeSetValue("PRINT START", start, incoming.start, edit::Coalesce::No));
        if (clip.length[at(pattern)] != incoming.length)
            group.add(edit::makeSetValue("PRINT LENGTH", length, incoming.length, edit::Coalesce::No));
    }
}

std::unique_ptr<edit::Command> exchangePattern(std::string_view label, int s, int pat, Pattern value)
{
    return edit::makeExchange(label, edit::patternSlot(sceneIx(s), base::PatternIndex {pat}),
                              std::make_unique<Pattern>(std::move(value)));
}

// The group, or null when it holds nothing.
std::unique_ptr<edit::Command> finish(std::unique_ptr<edit::CommandGroup> g)
{
    if (g->empty())
        return nullptr;
    return g;
}

// EDT-005 / EDT-006: paste uses the active length or the corresponding four- or eight-bar edit grid.
int pasteWrapLength(int first, int count, int length, int maxSteps) noexcept
{
    const int len = model::playedSteps(length, maxSteps);
    if (count <= len && first < len)
        return len;
    constexpr int kFourBarSteps = base::kStockBarsPerPattern * base::kStepsPerBar;
    return len <= kFourBarSteps && first < kFourBarSteps && count <= kFourBarSteps
               ? kFourBarSteps
               : model::playedSteps(base::kStepsPerPattern, maxSteps);
}

auto firstLockAt(const std::vector<model::StepLock>& locks, int step)
{
    return std::lower_bound(locks.begin(), locks.end(), step,
                            [](const model::StepLock& lock, int target) { return lock.step < target; });
}

bool hasLocksInRange(const Pattern& pattern, int first, int end, int firstTrack, int endTrack)
{
    return std::any_of(firstLockAt(pattern.locks, first), firstLockAt(pattern.locks, end),
                       [=](const model::StepLock& lock) { return lock.track >= firstTrack && lock.track < endTrack; });
}

struct StepRange
{
    int firstTrack, endTrack;
    int first, firstCount, wrappedCount = 0;

    int cellCount() const { return (endTrack - firstTrack) * (firstCount + wrappedCount); }
    bool includesTrack(int track) const { return track >= firstTrack && track < endTrack; }
    bool includesLock(const model::StepLock& lock) const
    {
        return includesTrack(lock.track) && (lock.step < wrappedCount || (lock.step >= first && lock.step < first + firstCount));
    }
    bool hasLocks(const Pattern& pattern) const
    {
        return hasLocksInRange(pattern, first, first + firstCount, firstTrack, endTrack) ||
               (wrappedCount != 0 && hasLocksInRange(pattern, 0, wrappedCount, firstTrack, endTrack));
    }
    bool coversPattern() const
    {
        return firstTrack == 0 && endTrack == base::kTracks && firstCount + wrappedCount == base::kStepsPerPattern;
    }
    template <class P> auto cellsFor(P& pattern, int track) const
    {
        const auto cells = std::span(pattern.cells[at(track)]);
        return std::array {cells.subspan(at(first), at(firstCount)), cells.first(at(wrappedCount))};
    }
};

// Clip-only ranges also count as content. A paste replaces only the covered points and leaves an
// existing destination lane's mute state alone. Retain unavailable device identities for later recovery.
using Clips = std::vector<model::PluginClip>;
Clips replaceClips(const Pattern& p, StepRange range, const Clips& incoming, bool single)
{
    auto lanes = p.pluginClips;
    for (auto& c : lanes)
        if (range.includesTrack(c.track))
            std::erase_if(c.points, [&](const auto& point) {
                return point.step < range.wrappedCount ||
                       (point.step >= range.first && point.step < range.first + range.firstCount);
            });
    for (auto source : incoming)
    {
        if (single)
            source.track = range.firstTrack;
        auto it = std::ranges::find_if(lanes, [&](const auto& c) { return c.matches(source); });
        if (it == lanes.end())
        {
            lanes.push_back(source);
            it = std::prev(lanes.end());
            it->points.clear();
        }
        for (auto point : source.points)
        {
            point.step += point.step < range.firstCount ? range.first : -range.firstCount;
            it->put(point);
        }
    }
    std::erase_if(lanes, [](const auto& c) { return c.points.empty(); });
    return lanes;
}

struct StepRangeValues
{
    std::vector<model::StepCell> cells; // track-major, first span followed by the wrapped span
    std::vector<model::StepLock> locks; // destination steps and tracks, in pattern lock order
    std::optional<Clips> clips;
};

// Like edit::Exchange, the command and its inverse share a holder. After swapping, it contains exactly what undo needs.
class ExchangeStepRange final : public edit::Command
{
public:
    ExchangeStepRange(std::string_view label, edit::ExchangeSlot<Pattern> slot, StepRange range,
                      std::shared_ptr<StepRangeValues> values)
        : Command(edit::CommandKind::Other), label_(label), slot_(slot), range_(range), values_(std::move(values))
    {
    }

    std::string_view label() const override { return label_; }
    void apply(Project& project) override
    {
        auto& pattern = slot_.get(project, slot_.where);
        exchangeLocks(pattern);
        if (values_->clips)
            pattern.pluginClips.swap(*values_->clips);
        static_assert(std::is_trivially_copyable_v<model::StepCell>);
        std::array<std::byte, sizeof(model::TrackSteps)> previous;
        auto* held = values_->cells.data();
        for (int track = range_.firstTrack; track < range_.endTrack; ++track)
            for (const auto cells : range_.cellsFor(pattern, track))
            {
                if (cells.empty())
                    continue;
                std::memcpy(previous.data(), cells.data(), cells.size_bytes());
                std::memcpy(cells.data(), held, cells.size_bytes());
                std::memcpy(held, previous.data(), cells.size_bytes());
                held += cells.size();
            }
    }
    std::unique_ptr<edit::Command> inverse(const Project&) const override
    {
        return std::make_unique<ExchangeStepRange>(label_, slot_, range_, values_);
    }
    void collectChanges(edit::ChangeSet& changes) const override
    {
        // A range edit leaves length and masks alone. Reinstall just the pattern, even on repeated SHIFT pastes.
        const auto& where = slot_.where;
        const auto scope = range_.endTrack == range_.firstTrack + 1
                               ? base::Scope::ofTrack(where.scope.scene, base::TrackIndex {range_.firstTrack})
                               : where.scope;
        changes.add({edit::Structure::Cells, scope, where.pattern});
        changes.add({edit::Structure::Locks, scope, where.pattern});
    }
    std::size_t sizeBytes() const override
    {
        return sizeof(*this) + sizeof(StepRangeValues) + values_->cells.capacity() * sizeof(model::StepCell) +
               values_->locks.capacity() * sizeof(model::StepLock) + edit::heapBytes(values_->clips);
    }

private:
    void exchangeLocks(Pattern& pattern)
    {
        auto& current = pattern.locks;
        auto& incoming = values_->locks;
        if (range_.coversPattern() && (current.empty() || current.back().step < base::kStepsPerPattern) &&
            std::all_of(current.cbegin(), current.cend(), [](const auto& lock) { return lock.track < base::kTracks; }))
        {
            current.swap(incoming);
            return;
        }
        if (incoming.empty() && ! range_.hasLocks(pattern))
            return;

        const auto wrapEnd = firstLockAt(current, range_.wrappedCount);
        const auto start = firstLockAt(current, range_.first);
        const auto end = firstLockAt(current, range_.first + range_.firstCount);
        const auto incomingStart = firstLockAt(incoming, range_.first);
        const auto wrappedCount = wrapEnd - current.cbegin();
        const auto startOffset = start - current.cbegin();
        const auto forwardCount = end - start;

        std::vector<model::StepLock> replaced;
        // Prepare both replacements before changing the pattern. The unaffected gaps stay in the pattern.
        const auto mergeSpan = [&](auto old, auto oldEnd, auto fresh, auto freshEnd) {
            std::vector<model::StepLock> merged;
            merged.reserve(static_cast<std::size_t>((oldEnd - old) + (freshEnd - fresh)));
            for (; old != oldEnd; ++old)
            {
                if (range_.includesTrack(old->track))
                {
                    replaced.push_back(*old);
                    continue;
                }
                while (fresh != freshEnd && model::StepLock::before(*fresh, *old))
                    merged.push_back(*fresh++);
                merged.push_back(*old);
            }
            merged.insert(merged.end(), fresh, freshEnd);
            return merged;
        };
        const auto wrapped = mergeSpan(current.cbegin(), wrapEnd, incoming.cbegin(), incomingStart);
        const auto forward = mergeSpan(start, end, incomingStart, incoming.cend());
        const auto forwardSize = static_cast<std::ptrdiff_t>(forward.size());
        const auto wrappedSize = static_cast<std::ptrdiff_t>(wrapped.size());
        const auto afterForward = static_cast<std::ptrdiff_t>(current.size()) - forwardCount + forwardSize;
        const auto finalSize = afterForward - wrappedCount + wrappedSize;
        current.reserve(static_cast<std::size_t>(std::max(afterForward, finalSize)));

        const auto replaceSpan = [&](auto offset, auto count, const auto& merged, auto size) {
            const auto begin = current.begin() + offset;
            std::copy_n(merged.begin(), std::min(count, size), begin);
            if (size > count)
                current.insert(begin + count, merged.begin() + count, merged.end());
            else if (size < count)
                current.erase(begin + size, begin + count);
        };
        // Resize the later span first so the offsets of the earlier one still apply.
        replaceSpan(startOffset, forwardCount, forward, forwardSize);
        replaceSpan(std::ptrdiff_t {0}, wrappedCount, wrapped, wrappedSize);
        incoming.swap(replaced);
    }

    std::string_view label_;
    edit::ExchangeSlot<Pattern> slot_;
    StepRange range_;
    std::shared_ptr<StepRangeValues> values_;
};

std::unique_ptr<edit::Command> exchangeStepRange(std::string_view label, int scene, int pattern, const Pattern& original,
                                                StepRange range, std::span<const model::StepCell> replacement,
                                                std::vector<model::StepLock> locks, Clips clips)
{
    // A full, lock-free matrix costs about the same space as a pattern. Keep the direct whole-pattern exchange there.
    if (range.coversPattern() && original.locks.empty() && locks.empty() && clips == original.pluginClips)
    {
        Pattern next = original;
        if (replacement.empty())
        {
            for (auto& cells : next.cells)
                std::fill(cells.begin(), cells.end(), model::StepCell {});
        }
        else
        {
            const auto* from = replacement.data();
            for (auto& cells : next.cells)
            {
                std::copy_n(from, range.firstCount, cells.begin() + range.first);
                std::copy_n(from + range.firstCount, range.wrappedCount, cells.begin());
                from += base::kStepsPerPattern;
            }
        }
        return exchangePattern(label, scene, pattern, std::move(next));
    }

    auto cells = replacement.empty() ? std::vector<model::StepCell>(at(range.cellCount()))
                                     : std::vector<model::StepCell>(replacement.begin(), replacement.end());
    auto held = std::make_shared<StepRangeValues>(StepRangeValues {std::move(cells), std::move(locks), {}});
    if (clips != original.pluginClips)
        held->clips = std::move(clips);
    return std::make_unique<ExchangeStepRange>(label, edit::patternSlot(sceneIx(scene), base::PatternIndex {pattern}),
                                               range, std::move(held));
}
} // namespace

Scene defaultScene(int scene)
{
    Scene s;
    s.colour = scene % model::kPaletteColours;
    for (int t = 0; t < base::kTracks; ++t)
        s.tracks[at(t)].colour = t % model::kPaletteColours;
    return s;
}

Track defaultTrack(int track)
{
    Track t;
    t.colour = track % model::kPaletteColours;
    return t;
}

bool hasContent(const Pattern& p) noexcept
{
    if (! p.pluginClips.empty())
        return true;
    for (const auto& col : p.cells)
        for (const auto& c : col)
            if (! c.empty())
                return true;
    return false;
}

bool hasContent(const Project& p, int scene) noexcept
{
    return sceneOk(scene) && hasContent(p.scenes[at(scene)]);
}

bool hasContent(const Scene& s) noexcept
{
    if (! s.name.empty())
        return true;
    for (const auto& t : s.tracks)
        if (! t.playback.sample.empty() || t.type != model::TrackType::Sample)
            return true;
    return std::any_of(s.patterns.begin(), s.patterns.end(), [](const Pattern& x) { return hasContent(x); });
}

namespace
{
bool ownGrid(int length, const Column& c) noexcept
{
    namespace loops = model::trackloop;
    return loops::ownGrid(length, loops::effectiveLoop(length, c.loopStart, c.loopLength), c.rate, c.direction);
}

// When a column's steps play besides the steps themselves: its own loop and RATE with the pattern's RESET
// (POLYMETER), its FOLLOW rule, and the pattern's MIDI FX OFF for it. Defaults add nothing but MIDI FX OFF.
services::store::cbor::Array timingOf(const Pattern& p, const Column& c)
{
    namespace loops = model::trackloop;
    services::store::cbor::Array out;
    if (ownGrid(p.length, c))
    {
        const auto loop = loops::effectiveLoop(p.length, c.loopStart, c.loopLength);
        out = {loop.start, loop.length, static_cast<int>(c.rate), static_cast<int>(p.loops.reset)};
        if (c.direction != model::TrackDirection::Forward)
            out.push_back(static_cast<int>(c.direction));
    }
    if (const auto rule = model::normalisedRule(c.follow); rule.on())
        out.push_back(services::store::cbor::Array{static_cast<int>(rule.action), static_cast<int>(rule.count),
                                                   static_cast<int>(rule.chance), static_cast<int>(rule.target)});
    out.push_back(c.midiFxOff);
    return out;
}

// The chance a step of track `t` plays (Sequencer::chanceOf): its PROBABILITY lock, or the track's PROBABILITY.
int chanceOf(const Pattern& p, const model::Track& tr, int step, int t)
{
    if (const auto* lock = p.lock(step, t, model::LockSlot::Probability))
    {
        const auto v = static_cast<float>(lock->value); // the sequencer reads the installed float
        return v == v ? static_cast<int>(std::lround(std::clamp(v, 0.0f, 100.0f))) : 100;
    }
    return std::clamp(tr.seq.probability, 0, 100);
}

bool conditional(const Pattern& p, const Track& tr, int step, int t)
{
    if (tr.isFrozen())
        return false; // the print reopens on every recorded hit
    if (const auto* lock = p.lock(step, t, model::LockSlot::Condition))
        return model::condition::fromLock(static_cast<double>(static_cast<float>(lock->value))) != model::condition::kAlways;
    return model::condition::checked(tr.seq.condition) != model::condition::kAlways;
}
} // namespace

std::string printSignature(const Scene& scene, const Pattern& p, int track, Lanes lanes, int swing, bool retriggerSwing)
{
    using namespace services::store;
    const auto encoded = []<typename T>(const T& value) { return codec::encodeValue(value, codec::defaultOf<T>()); };
    // Move nested cells, locks and automation into the signature. An initializer list copies each CBOR tree.
    const auto fields = [](auto... values)
    {
        cbor::Array row;
        row.reserve(sizeof...(values));
        (row.emplace_back(std::move(values)), ...);
        return row;
    };
    for (auto& lane : lanes)
        lane.pattern = 0;
    const auto column = columnOf(p, track);
    // SWING as % of a step, as earlier builds recorded it (their SWING counted it): a whole number as they wrote it,
    // the exact third otherwise (the unit's % is three times as many: model::musictime::kSwingPerStep).
    constexpr int kPerStepPercent = model::musictime::kSwingPerStep / 100;
    const int sw = std::clamp(swing, 0, model::musictime::kMaxSwing);
    auto swingValue = sw % kPerStepPercent == 0 ? cbor::Value(sw / kPerStepPercent)
                                                : cbor::Value(static_cast<double>(sw) / kPerStepPercent);
    auto inputs = fields(p.length, encoded(column.cells), encoded(column.locks), encoded(lanes), timingOf(p, column),
                         std::move(swingValue));
    if (retriggerSwing && sw > 0)
        inputs.emplace_back(true); // The original signature still applies to straight retriggers.
    if (! column.pluginClips.empty())
        inputs.emplace_back(encoded(column.pluginClips));
    const auto group = scene.tracks[at(track)].chokeGroup;
    if (group)
    {
        // Mute/solo decide whether a peer can send a choke, even when it has no sample loaded. Of a peer's place only
        // its side counts: on a frame both play, the later track's note chokes the earlier one (NoteRouter). So the
        // peers are sorted, and moving one to another track on the same side keeps the phrase.
        const bool solo = std::any_of(scene.tracks.begin(), scene.tracks.end(), [](const auto& t) { return t.solo; });
        const bool patternSolo = std::any_of(p.trackSolos.begin(), p.trackSolos.end(), [](bool v) { return v; });
        std::vector<std::pair<cbor::Bytes, cbor::Value>> peers;
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto& peer = scene.tracks[at(t)];
            if (t == track || peer.chokeGroup != group)
                continue;
            const auto other = columnOf(p, t);
            cbor::Value entry = fields(t > track, encoded(other.cells), encoded(other.locks), encoded(peer.seq),
                                       peer.mute, solo && ! peer.solo, peer.muteMode == model::MuteMode::Steps,
                                       other.mute, patternSolo && ! other.solo, timingOf(p, other));
            auto bytes = cbor::encode(entry);
            peers.emplace_back(std::move(bytes), std::move(entry));
        }
        // Bytewise, shorter first on a common prefix (vector's <). Not vector's <=>: GCC 13 -O3 on 32-bit targets sees
        // an unbounded memcmp in it (-Wstringop-overread), as in Cbor.cpp.
        std::sort(peers.begin(), peers.end(),
                  [](const auto& a, const auto& b)
                  {
                      const std::size_t n = std::min(a.first.size(), b.first.size());
                      for (std::size_t i = 0; i < n; ++i)
                          if (a.first[i] != b.first[i])
                              return a.first[i] < b.first[i];
                      return a.first.size() < b.first.size();
                  });
        for (auto& [bytes, entry] : peers)
            inputs.emplace_back(std::move(entry));
    }
    return base::Sha256::hex(base::Sha256::of(cbor::encode(cbor::Value(std::move(inputs)))));
}

std::string printSignature(const Scene& scene, int pattern, int track, int swing, int maxSteps, bool retriggerSwing)
{
    const auto& p = scene.patterns[at(pattern)];
    auto lanes = lanesOf(scene.tracks[at(track)], pattern);
    if (p.length <= maxSteps)
        return printSignature(scene, p, track, std::move(lanes), swing, retriggerSwing);
    auto played = p;
    played.length = model::playedSteps(p.length, maxSteps);
    return printSignature(scene, played, track, std::move(lanes), swing, retriggerSwing);
}

std::string_view freezeRefusal(const Scene& scene, int track, int maxSteps)
{
    if (track < 0 || track >= base::kTracks)
        return {};
    const auto& self = scene.tracks[at(track)];
    const bool midiFx = std::any_of(self.midiFx.begin(), self.midiFx.end(), [](const model::MidiFxSlot& slot)
                                    { return params::midifx::def(slot.type) != nullptr && ! slot.bypass; });
    for (const auto& p : scene.patterns)
    {
        const int length = model::playedSteps(p.length, maxSteps);
        for (int t = 0; t < base::kTracks; ++t)
        {
            const bool peer = t != track;
            const auto& tr = scene.tracks[at(t)];
            if (peer && (self.chokeGroup == 0 || tr.chokeGroup != self.chokeGroup))
                continue;
            // GENERATE can play an empty step and change its rhythm on each pass.
            if (tr.seq.gen.enabled && ! tr.isFrozen())
                return peer ? "Turn off GENERATE on the choke group to freeze" : "Turn off GENERATE to freeze";
            const auto lane = at(t);
            if (model::normalisedRule(p.trackFollow[lane]).on()) // it would play another pattern's steps
                return peer ? "Turn off the choke group's FOLLOW ACTIONS to freeze"
                            : "Turn off the track's FOLLOW ACTIONS to freeze";
            // A peer's notes choke the track; the track's own steps also carry its locks.
            bool steps = false, notes = false;
            for (int s = 0; s < length; ++s)
            {
                const auto trig = p.cells[lane][at(s)].trig;
                const bool note = trig == model::Trig::Full || trig == model::Trig::Half;
                if (trig == model::Trig::Off || (peer && ! note))
                    continue;
                steps = true;
                notes = notes || note;
                if (conditional(p, tr, s, t))
                    return peer ? "Set the choke group's CONDITION to ALWAYS to freeze"
                                : "Set the track's CONDITION to ALWAYS to freeze";
                if (chanceOf(p, tr, s, t) < 100)
                    return peer ? "Set the choke group's PROBABILITY to 100 to freeze"
                                : "Set the track's PROBABILITY to 100 to freeze";
            }
            if (steps && p.loops.grid(length, lane).independent)
                return peer ? "Clear the choke group's POLYMETER to freeze" : "Clear the track's POLYMETER to freeze";
            if (! peer && notes && midiFx && ! p.midiFxOff[lane]) // the steps the recording plays from are not the notes
                return "Bypass the track's MIDI FX to freeze";
        }
    }
    return {};
}

namespace
{
Column columnValues(const Pattern& p, int track)
{
    Column c;
    c.cells = p.cells[at(track)];
    for (auto& clip : p.pluginClips)
        if (clip.track == track)
        {
            c.pluginClips.push_back(clip);
            c.pluginClips.back().track = 0;
        }
    c.mute = p.trackMutes[at(track)];
    c.solo = p.trackSolos[at(track)];
    c.xfadeB = p.xfadeB[at(track)];
    c.loopStart = p.loops.start[at(track)];
    c.loopLength = p.loops.length[at(track)];
    c.conditionLength = p.loops.conditionLength[at(track)];
    c.rate = p.loops.rate[at(track)];
    c.direction = p.loops.direction[at(track)];
    c.follow = p.trackFollow[at(track)];
    c.midiFxOff = p.midiFxOff[at(track)];
    c.printedGenerator = p.printedGenerator[at(track)];
    c.printedStepLfo = p.printedStepLfo[at(track)];
    c.midiProgram = p.midiPrograms[at(track)];
    return c;
}

void putColumnValues(Pattern& p, int track, const Column& c)
{
    p.cells[at(track)] = c.cells;
    std::erase_if(p.pluginClips, [track](const auto& clip) { return clip.track == track; });
    for (const auto& clip : c.pluginClips)
    {
        p.pluginClips.push_back(clip);
        p.pluginClips.back().track = track;
    }
    p.trackMutes[at(track)] = c.mute;
    p.trackSolos[at(track)] = c.solo;
    p.xfadeB[at(track)] = c.xfadeB;
    p.loops.start[at(track)] = c.loopStart;
    p.loops.length[at(track)] = c.loopLength;
    p.loops.conditionLength[at(track)] = c.conditionLength;
    p.loops.rate[at(track)] = c.rate;
    p.loops.direction[at(track)] = c.direction;
    p.trackFollow[at(track)] = c.follow;
    p.midiFxOff[at(track)] = c.midiFxOff;
    p.printedGenerator[at(track)] = c.printedGenerator;
    p.printedStepLfo[at(track)] = c.printedStepLfo;
    p.midiPrograms[at(track)] = c.midiProgram;
}

void appendColumns(const Pattern& pattern, int first, int count, std::vector<Column>& columns)
{
    const auto start = columns.size();
    for (int t = first; t < first + count; ++t)
        columns.push_back(columnValues(pattern, t));
    for (auto lock : pattern.locks)
        if (lock.track >= first && lock.track < first + count)
        {
            auto& col = columns[start + at(lock.track - first)];
            lock.track = 0;
            col.locks.push_back(lock);
        }
}

void clearTrackLocks(Pattern& pattern, int first, int count)
{
    std::erase_if(pattern.locks, [=](const model::StepLock& lock) {
        return lock.track >= first && lock.track < first + count;
    });
}

void putColumns(Pattern& pattern, int first, const Column* columns, int count)
{
    clearTrackLocks(pattern, first, count);
    const auto remaining = pattern.locks.size();
    for (int i = 0; i < count; ++i)
    {
        const int track = first + i;
        putColumnValues(pattern, track, columns[i]);
        for (auto lock : columns[i].locks)
        {
            lock.track = static_cast<std::uint8_t>(track);
            pattern.locks.push_back(lock);
        }
    }
    if (pattern.locks.size() != remaining)
        std::sort(pattern.locks.begin(), pattern.locks.end(), model::StepLock::before);
}
} // namespace

Column columnOf(const Pattern& p, int track)
{
    auto column = columnValues(p, track);
    for (auto lock : p.locks)
        if (lock.track == track)
        {
            lock.track = 0;
            column.locks.push_back(lock);
        }
    return column;
}

void putColumn(Pattern& p, int track, const Column& c)
{
    putColumnValues(p, track, c);
    clearTrackLocks(p, track, 1);
    for (auto lock : c.locks)
    {
        lock.track = static_cast<std::uint8_t>(track);
        p.setLock(lock);
    }
}

// ---- the clipboard
void Clipboard::clear()
{
    kind_ = Kind::None;
    scene_.reset();
    pattern_.reset();
    tracks_.clear();
    prints_ = {};
    columns_.clear();
    motion_.clear();
    stepCells_.clear();
    stepLocks_.clear();
    stepClips_.clear();
}

bool Clipboard::copyScene(const Project& p, int scene)
{
    if (! sceneOk(scene))
        return false;
    clear();
    scene_ = std::make_unique<Scene>(p.scenes[at(scene)]);
    kind_ = Kind::Scene;
    return true;
}

bool Clipboard::copyPattern(const Project& p, int scene, int pattern)
{
    if (! sceneOk(scene) || ! patternOk(pattern))
        return false;
    clear();
    pattern_ = std::make_unique<Pattern>(patternOf(p, scene, pattern));
    motion_ = patternMotion(p, scene, pattern);
    prints_ = patternPrints(p, scene, pattern);
    kind_ = Kind::Pattern;
    return true;
}

bool Clipboard::copySteps(const Project& p, int scene, int pattern, int track, int first, int count)
{
    if (! sceneOk(scene) || ! patternOk(pattern) || (track != -1 && ! trackOk(track)) || first < 0 ||
        first >= base::kStepsPerPattern || count < 1 || count > base::kStepsPerPattern - first)
        return false;
    clear();
    const auto& src = patternOf(p, scene, pattern);
    const int firstTrack = std::max(track, 0);
    const int trackCount = track < 0 ? base::kTracks : 1;
    stepCells_.reserve(at(trackCount * count));
    for (int t = firstTrack; t < firstTrack + trackCount; ++t)
    {
        const auto begin = src.cells[at(t)].begin() + first;
        stepCells_.insert(stepCells_.end(), begin, begin + count);
    }
    const auto end = firstLockAt(src.locks, first + count);
    for (auto it = firstLockAt(src.locks, first); it != end; ++it)
        if (it->track >= firstTrack && it->track < firstTrack + trackCount)
        {
            auto lock = *it;
            lock.step = static_cast<std::uint8_t>(lock.step - first);
            stepLocks_.push_back(lock);
        }
    for (const auto& lane : src.pluginClips)
        if (lane.track >= firstTrack && lane.track < firstTrack + trackCount)
        {
            auto selected = lane;
            std::erase_if(selected.points, [=](const auto& point) {
                return point.step < first || point.step >= first + count;
            });
            for (auto& point : selected.points)
                point.step -= first;
            if (! selected.points.empty())
                stepClips_.push_back(std::move(selected));
        }
    stepsTrack_ = track;
    stepsCount_ = count;
    kind_ = Kind::Steps;
    return true;
}

bool Clipboard::copyTrack(const Project& p, int scene, int track, bool withSequence)
{
    if (! sceneOk(scene) || (track != -1 && ! trackOk(track)))
        return false;
    clear();
    const auto& src = p.scenes[at(scene)];
    const int first = std::max(track, 0);
    const int count = track < 0 ? base::kTracks : 1;
    tracks_.assign(src.tracks.begin() + first, src.tracks.begin() + first + count);
    withSequence_ = withSequence;
    if (withSequence)
    {
        columns_.reserve(at(base::kPatterns * count));
        for (const auto& pat : src.patterns)
            appendColumns(pat, first, count, columns_);
    }
    kind_ = Kind::Track;
    return true;
}

namespace
{
std::unique_ptr<edit::Command> replaceScene(const Project& p, int scene, const Scene& source, std::string_view label)
{
    if (! sceneOk(scene) || source == p.scenes[at(scene)])
        return nullptr;
    for (const auto& t : source.tracks)
        if (! samplesKnown(p, t))
            return nullptr;
    return edit::makeSceneExchange(label, edit::sceneSlot(sceneIx(scene)), p.scenes[at(scene)],
                                   std::make_unique<Scene>(source));
}
} // namespace

std::unique_ptr<edit::Command> Clipboard::pasteScene(const Project& p, int scene) const
{
    return kind_ == Kind::Scene ? replaceScene(p, scene, *scene_, "PASTE SCENE") : nullptr;
}

std::unique_ptr<edit::Command> copySceneTo(const Project& p, int from, int to)
{
    if (from == to || ! sceneOk(from))
        return nullptr;
    return replaceScene(p, to, p.scenes[at(from)], "COPY SCENE");
}

std::unique_ptr<edit::Command> Clipboard::pastePattern(const Project& p, int scene, int pattern) const
{
    if (kind_ != Kind::Pattern || ! sceneOk(scene) || ! patternOk(pattern))
        return nullptr;
    auto g = std::make_unique<edit::CommandGroup>("PASTE PATTERN");
    if (*pattern_ != patternOf(p, scene, pattern))
        g->add(exchangePattern("PASTE PATTERN", scene, pattern, *pattern_));
    putPatternMotion(*g, p, scene, pattern, motion_);
    putPatternPrints(*g, p, scene, pattern, prints_, pattern_.get(), motion_);
    return finish(std::move(g));
}

std::unique_ptr<edit::Command> Clipboard::pasteSteps(const Project& p, int scene, int pattern, int track, int first,
                                                     int maxSteps) const
{
    maxSteps = model::playedSteps(maxSteps, base::kStepsPerPattern);
    if (kind_ != Kind::Steps || ! sceneOk(scene) || ! patternOk(pattern) || (track != -1 && ! trackOk(track)) ||
        first < 0 || first >= maxSteps || stepsCount_ > maxSteps)
        return nullptr;
    const auto& original = patternOf(p, scene, pattern);
    const int firstTrack = stepsTrack_ < 0 ? 0 : (track >= 0 ? track : stepsTrack_);
    const int trackCount = stepsTrack_ < 0 ? base::kTracks : 1;
    const int endTrack = firstTrack + trackCount;
    const int firstSpan = std::min(stepsCount_, pasteWrapLength(first, stepsCount_, original.length, maxSteps) - first);
    const int wrappedSpan = stepsCount_ - firstSpan;
    const StepRange range {firstTrack, endTrack, first, firstSpan, wrappedSpan};
    const auto cellsMatch = [&] {
        for (int t = 0; t < trackCount; ++t)
        {
            const auto src = stepCells_.begin() + t * stepsCount_;
            const auto& cells = original.cells[at(firstTrack + t)];
            if (! std::equal(src, src + firstSpan, cells.begin() + first) ||
                ! std::equal(src + firstSpan, src + stepsCount_, cells.begin()))
                return false;
        }
        return true;
    };
    auto clips = replaceClips(original, range, stepClips_, stepsTrack_ >= 0);
    const bool unchangedCells = cellsMatch() && clips == original.pluginClips;
    if (unchangedCells && stepLocks_.empty() && ! range.hasLocks(original))
        return nullptr;

    std::vector<model::StepLock> locks;
    if (! stepLocks_.empty())
    {
        locks.reserve(stepLocks_.size());
        const auto pivot = firstLockAt(stepLocks_, firstSpan);
        const auto append = [&](auto begin, auto end, int offset)
        {
            for (; begin != end; ++begin)
            {
                auto lock = *begin;
                lock.step = static_cast<std::uint8_t>(lock.step + offset);
                if (stepsTrack_ >= 0)
                    lock.track = static_cast<std::uint8_t>(firstTrack);
                locks.push_back(lock);
            }
        };
        // The wrapped portion comes first in destination step order.
        append(pivot, stepLocks_.end(), -firstSpan);
        append(stepLocks_.begin(), pivot, first);
        const auto locksMatch = [&] {
            auto wanted = locks.cbegin();
            for (const auto& lock : original.locks)
                if (range.includesLock(lock))
                {
                    if (wanted == locks.cend() || *wanted != lock)
                        return false;
                    ++wanted;
                }
            return wanted == locks.cend();
        };
        if (unchangedCells && locksMatch())
            return nullptr;
    }
    return exchangeStepRange("PASTE STEPS", scene, pattern, original, range, stepCells_, std::move(locks), std::move(clips));
}

std::unique_ptr<edit::Command> Clipboard::pasteTrack(const Project& p, int scene, int track, bool withSequence) const
{
    if (kind_ != Kind::Track || ! sceneOk(scene) || (track != -1 && ! trackOk(track)))
        return nullptr;
    const int first = std::max(track, 0);
    const int count = track < 0 ? base::kTracks : 1;
    if (tracks_.size() != at(count) ||
        ! std::all_of(tracks_.begin(), tracks_.end(), [&](const Track& t) { return samplesKnown(p, t); }))
        return nullptr;
    const bool sequences = withSequence && withSequence_;
    const auto& destination = p.scenes[at(scene)];
    auto g = std::make_unique<edit::CommandGroup>("PASTE TRACK");
    // A peer pasted in the same edit can choke the print. Match against the entire resulting scene.
    std::unique_ptr<Scene> after;
    if (std::any_of(tracks_.begin(), tracks_.end(), [](const Track& t) { return t.isFrozen(); }))
    {
        after = std::make_unique<Scene>(destination);
        for (int i = 0; i < count; ++i)
        {
            auto& incoming = after->tracks[at(first + i)];
            incoming = tracks_[at(i)];
            if (! sequences)
                incoming.motion = destination.tracks[at(first + i)].motion;
        }
        if (sequences)
            for (int pat = 0; pat < base::kPatterns; ++pat)
                putColumns(after->patterns[at(pat)], first, columns_.data() + pat * count, count);
    }
    for (int i = 0; i < count; ++i)
    {
        const int t = first + i;
        const auto& old = destination.tracks[at(t)];
        auto next = std::make_unique<Track>(tracks_[at(i)]);
        if (! sequences)
        {
            next->motion = old.motion; // the lanes belong to the patterns
            if (*next == old)
                continue; // the track onto itself: a frozen one's print stays as it is until UNFREEZE
        }
        // GENERATE: a part of notes joins the harmony of the scene's others. A frozen one is a recording.
        if (auto& gen = next->seq.gen; track >= 0 && ! next->isFrozen() && model::kit::melodic(gen.kitRole))
            if (const auto* leader = harmonyLeader(destination, t))
            {
                gen.key = leader->key;
                gen.scale = leader->scale;
                gen.chords = leader->chords;
            }
        if (next->isFrozen())
        {
            auto& clip = *next->plugin.frozen;
            // On the recording the destination plays already, a pattern whose notes the paste leaves as they are
            // keeps its part, whatever its notes did since FREEZE (the track onto itself, with its sequence or after
            // another edit).
            const auto* playing = old.isFrozen() && old.plugin.frozen->audio.id == clip.audio.id
                                      ? &*old.plugin.frozen
                                      : nullptr;
            for (int pat = 0; pat < base::kPatterns; ++pat)
            {
                const auto signature = printSignature(*after, pat, t, p.settings.swing, base::kStepsPerPattern,
                                                      p.settings.retriggerSwing);
                if (playing && signature == printSignature(destination, pat, t, p.settings.swing, base::kStepsPerPattern,
                                                           p.settings.retriggerSwing))
                {
                    clip.start[at(pat)] = playing->start[at(pat)];
                    clip.length[at(pat)] = playing->length[at(pat)];
                    continue;
                }
                const auto match = std::find_if(clip.phrases.begin(), clip.phrases.end(),
                                                [&](const auto& phrase) { return phrase.signature == signature; });
                if (match != clip.phrases.end())
                {
                    clip.start[at(pat)] = match->start;
                    clip.length[at(pat)] = match->length;
                }
            }
        }
        if (*next != old)
        {
            const bool motionChanged = next->motion != old.motion;
            const bool frozen = old.isFrozen() || next->isFrozen();
            if (frozen)
                g->add(std::make_unique<Touch>(slots::sceneChange(edit::Structure::Scene, scene)));
            g->add(std::make_unique<edit::Exchange<Track>>("PASTE TRACK",
                                                           edit::trackSlot(sceneIx(scene), base::TrackIndex {t}),
                                                           std::move(next), frozen));
            if (motionChanged)
                g->add(std::make_unique<Touch>(edit::StructuralChange {
                    edit::Structure::Motion, base::Scope::ofTrack(sceneIx(scene), base::TrackIndex {t}), {}}));
        }
    }
    if (sequences)
        for (int pat = 0; pat < base::kPatterns; ++pat)
        {
            const auto& old = destination.patterns[at(pat)];
            Pattern next = old;
            putColumns(next, first, columns_.data() + pat * count, count);
            if (next != old)
                g->add(exchangePattern("PASTE TRACK", scene, pat, std::move(next)));
        }
    return finish(std::move(g));
}

// ---- swaps and resets
std::unique_ptr<edit::Command> swapScenes(const Project& p, int a, int b)
{
    if (! sceneOk(a) || ! sceneOk(b) || a == b || p.scenes[at(a)] == p.scenes[at(b)])
        return nullptr;
    auto g = std::make_unique<edit::CommandGroup>("SWAP SCENE");
    g->add(edit::makeExchange("SWAP SCENE", edit::sceneSlot(sceneIx(a)), std::make_unique<Scene>(p.scenes[at(b)])));
    g->add(edit::makeExchange("SWAP SCENE", edit::sceneSlot(sceneIx(b)), std::make_unique<Scene>(p.scenes[at(a)])));
    return g;
}

std::unique_ptr<edit::Command> swapPatterns(const Project& p, int sa, int pa, int sb, int pb)
{
    if (! sceneOk(sa) || ! sceneOk(sb) || ! patternOk(pa) || ! patternOk(pb) || (sa == sb && pa == pb))
        return nullptr;
    auto g = std::make_unique<edit::CommandGroup>("SWAP PATTERN");
    if (patternOf(p, sa, pa) != patternOf(p, sb, pb))
    {
        g->add(exchangePattern("SWAP PATTERN", sa, pa, patternOf(p, sb, pb)));
        g->add(exchangePattern("SWAP PATTERN", sb, pb, patternOf(p, sa, pa)));
    }
    const auto aPrints = patternPrints(p, sa, pa), bPrints = patternPrints(p, sb, pb);
    const auto ma = patternMotion(p, sa, pa), mb = patternMotion(p, sb, pb);
    putPatternPrints(*g, p, sa, pa, bPrints, &patternOf(p, sb, pb), mb);
    putPatternPrints(*g, p, sb, pb, aPrints, &patternOf(p, sa, pa), ma);
    if (sa == sb)
    {
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto& all = p.scenes[at(sa)].tracks[at(t)].motion;
            if (sameLanes(ma[at(t)], mb[at(t)]))
                continue;
            addMotion(*g, p, sa, t, withLanes(withLanes(all, pa, mb[at(t)]), pb, ma[at(t)]));
        }
    }
    else
    {
        putPatternMotion(*g, p, sa, pa, mb);
        putPatternMotion(*g, p, sb, pb, ma);
    }
    return finish(std::move(g));
}

std::unique_ptr<edit::Command> exchangeTracks(const Project& p, int scene, int a, int b)
{
    if (! sceneOk(scene) || ! trackOk(a) || ! trackOk(b) || a == b)
        return nullptr;
    const auto& sc = p.scenes[at(scene)];
    auto g = std::make_unique<edit::CommandGroup>("SWAP TRACK");
    // Move the destination as well as its source. Fixed capture follows its track; channel splits do not.
    const auto move = [a, b](int t) { return t == a + 1 ? b + 1 : t == b + 1 ? a + 1 : t; };
    const auto routed = [&](int t) {
        auto m = sc.tracks[at(t)].midi;
        if (const int target = base::partTrack(m.notesTo))
            m.notesTo = base::part(move(target), base::partChannel(m.notesTo));
        m.pluginThru = move(m.pluginThru);
        m.captureTo = move(m.captureTo);
        return m;
    };
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto source = move(t + 1) - 1;
        auto next = routed(source);
        if (source != t && sc.tracks[at(a)] != sc.tracks[at(b)])
        {
            auto track = std::make_unique<Track>(sc.tracks[at(source)]);
            track->midi = std::move(next);
            g->add(edit::makeExchange("SWAP TRACK", edit::trackSlot(sceneIx(scene), base::TrackIndex {t}), std::move(track)));
        }
        else if (next != sc.tracks[at(t)].midi)
            g->add(edit::makeSetValue("SWAP TRACK", midiControlsValue(scene, t), std::move(next), edit::Coalesce::No));
    }
    if (sc.tracks[at(a)] != sc.tracks[at(b)])
    {
        const auto ta = base::TrackIndex {a}, tb = base::TrackIndex {b};
        if (! sameLanes(sc.tracks[at(a)].motion, sc.tracks[at(b)].motion))
            for (const auto t : {ta, tb})
                g->add(std::make_unique<Touch>(
                    edit::StructuralChange {edit::Structure::Motion, base::Scope::ofTrack(sceneIx(scene), t), {}}));
    }
    for (int pat = 0; pat < base::kPatterns; ++pat)
    {
        const Pattern& old = patternOf(p, scene, pat);
        Pattern np = old;
        putColumn(np, a, columnOf(old, b));
        putColumn(np, b, columnOf(old, a));
        if (np != old)
            g->add(exchangePattern("SWAP TRACK", scene, pat, std::move(np)));
    }
    if (g->empty())
        return nullptr; // two identical tracks: nothing moves
    // The analog filter's INSERT TRACK follows its track. The project's settings are shared by every scene without
    // its own: rather than re-point the other scenes' filter, the scene takes its own copy, re-pointed.
    const auto swapped = [&](int t) { return t == a ? b : (t == b ? a : t); };
    if (sc.afs && (sc.afs->sendTrack == a || sc.afs->sendTrack == b))
    {
        auto next = *sc.afs;
        next.sendTrack = swapped(next.sendTrack);
        g->add(std::make_unique<SetSceneAfs>(scene, next));
    }
    else if (! sc.afs && p.settings.afs.enabled && p.settings.afs.route() != model::AfsRouteMode::Master &&
             (p.settings.afs.sendTrack == a || p.settings.afs.sendTrack == b))
    {
        auto next = p.settings.afs;
        next.sendTrack = swapped(next.sendTrack);
        g->add(std::make_unique<SetSceneAfs>(scene, next));
    }
    g->add(std::make_unique<ExchangeMark>(scene, a, b));
    return g;
}

std::unique_ptr<edit::Command> resetScene(const Project& p, int scene)
{
    if (! sceneOk(scene))
        return nullptr;
    auto fresh = std::make_unique<Scene>(defaultScene(scene));
    if (*fresh == p.scenes[at(scene)])
        return nullptr;
    return edit::makeExchange("DELETE SCENE", edit::sceneSlot(sceneIx(scene)), std::move(fresh));
}

std::unique_ptr<edit::Command> resetPattern(const Project& p, int scene, int pattern)
{
    if (! sceneOk(scene) || ! patternOk(pattern))
        return nullptr;
    auto g = std::make_unique<edit::CommandGroup>("DELETE PATTERN");
    if (patternOf(p, scene, pattern) != Pattern {})
        g->add(exchangePattern("DELETE PATTERN", scene, pattern, Pattern {}));
    putPatternMotion(*g, p, scene, pattern, {});
    putPatternPrints(*g, p, scene, pattern);
    return finish(std::move(g));
}

std::unique_ptr<edit::Command> clearSteps(const Project& p, int scene, int pattern, int track, int first, int count)
{
    if (! sceneOk(scene) || ! patternOk(pattern) || (track != -1 && ! trackOk(track)) || first < 0 ||
        first >= base::kStepsPerPattern || count < 1 || count > base::kStepsPerPattern - first)
        return nullptr;
    const auto& original = patternOf(p, scene, pattern);
    const int firstTrack = std::max(track, 0);
    const int endTrack = track < 0 ? base::kTracks : track + 1;
    const int end = first + count;
    const bool cellsMatch = std::all_of(original.cells.begin() + firstTrack, original.cells.begin() + endTrack,
                                       [=](const model::TrackSteps& cells) {
                                           return std::all_of(cells.begin() + first, cells.begin() + end,
                                                              [](const model::StepCell& cell) {
                                                                  return cell == model::StepCell {};
                                                              });
                                       });
    const StepRange range {firstTrack, endTrack, first, count};
    auto clips = replaceClips(original, range, {}, false);
    if (cellsMatch && ! range.hasLocks(original) && clips == original.pluginClips)
        return nullptr;

    return exchangeStepRange("DELETE STEPS", scene, pattern, original, range, {}, {}, std::move(clips));
}

std::unique_ptr<edit::Command> resetTrack(const Project& p, int scene, int track, bool withSequence)
{
    if (! sceneOk(scene) || (track != -1 && ! trackOk(track)))
        return nullptr;
    auto g = std::make_unique<edit::CommandGroup>("DELETE TRACK");
    const auto& destination = p.scenes[at(scene)];
    const int first = std::max(track, 0);
    const int end = track < 0 ? base::kTracks : track + 1;
    for (int t = first; t < end; ++t)
    {
        const auto& old = destination.tracks[at(t)];
        auto fresh = std::make_unique<Track>(defaultTrack(t));
        if (! withSequence)
            fresh->motion = old.motion;
        if (*fresh != old)
        {
            if (old.isFrozen())
                g->add(std::make_unique<Touch>(slots::sceneChange(edit::Structure::Scene, scene)));
            const bool motionChanged = fresh->motion != old.motion;
            g->add(edit::makeExchange("DELETE TRACK", edit::trackSlot(sceneIx(scene), base::TrackIndex {t}), std::move(fresh)));
            if (motionChanged)
                g->add(std::make_unique<Touch>(edit::StructuralChange {
                    edit::Structure::Motion, base::Scope::ofTrack(sceneIx(scene), base::TrackIndex {t}), {}}));
        }
    }
    if (withSequence)
        for (int pat = 0; pat < base::kPatterns; ++pat)
        {
            const auto& old = destination.patterns[at(pat)];
            Pattern next = old;
            for (int t = first; t < end; ++t)
            {
                Column cleared;
                cleared.xfadeB = t >= base::kTracks / 2;
                putColumnValues(next, t, cleared);
            }
            clearTrackLocks(next, first, end - first);
            if (next != old)
                g->add(exchangePattern("DELETE TRACK", scene, pat, std::move(next)));
        }
    return finish(std::move(g));
}

std::unique_ptr<edit::Command> renameScene(const Project& p, int scene, std::string_view name)
{
    if (! sceneOk(scene))
        return nullptr;
    if (name.size() > kMaxSceneName)
    {
        std::size_t n = kMaxSceneName;
        while (n > 0 && (static_cast<unsigned char>(name[n]) & 0xC0u) == 0x80u) // lint-ok: UTF-8 continuation bits
            --n;                                                                 // not inside a UTF-8 sequence
        name = name.substr(0, n);
    }
    if (p.scenes[at(scene)].name == name)
        return nullptr;
    return std::make_unique<SetName>(scene, std::string(name));
}

std::string normalizeTrackName(std::string_view s)
{
    while (! s.empty() && s.front() == ' ')
        s.remove_prefix(1);
    while (! s.empty() && s.back() == ' ')
        s.remove_suffix(1);
    std::size_t end = 0;
    int chars = 0;
    while (end < s.size() && chars < kMaxTrackName) // whole code points: a lead byte and its continuation bytes
    {
        ++end;
        while (end < s.size() && (static_cast<unsigned char>(s[end]) & 0xC0u) == 0x80u) // lint-ok: UTF-8 bits
            ++end;
        ++chars;
    }
    s = s.substr(0, end);
    while (! s.empty() && s.back() == ' ') // the cut may end on a space
        s.remove_suffix(1);
    return std::string(s);
}

std::unique_ptr<edit::Command> renameTrack(const Project& p, int scene, int track, std::string_view name)
{
    if (! sceneOk(scene) || ! trackOk(track))
        return nullptr;
    auto n = normalizeTrackName(name);
    if (p.scenes[at(scene)].tracks[at(track)].name == n)
        return nullptr;
    return std::make_unique<SetTrackName>(scene, track, std::move(n));
}

std::unique_ptr<edit::Command> setXfadeGroup(const Project& p, int scene, int pattern, int track, bool groupB)
{
    if (! sceneOk(scene) || ! patternOk(pattern) || ! trackOk(track))
        return nullptr;
    if (p.scenes[at(scene)].patterns[at(pattern)].xfadeB[at(track)] == groupB)
        return nullptr;
    return std::make_unique<SetXfadeGroup>(scene, pattern, track, groupB);
}

std::unique_ptr<edit::Command> setCurrent(const Project& p, int scene, int pattern, bool sceneTempo)
{
    if (! sceneOk(scene) || ! patternOk(pattern) ||
        (p.settings.currentScene == scene && p.settings.currentPattern == pattern))
        return nullptr;
    return std::make_unique<SetCurrent>(scene, pattern, sceneTempo ? p.scenes[at(scene)].bpm : std::nullopt);
}

bool roomForPluginLane(const Track& track, int pattern, std::string_view key) noexcept
{
    int lanes = 0;
    for (const auto& lane : track.motion)
        if (lane.pattern == pattern && model::pluginmotion::isKey(lane.param))
        {
            if (lane.param == key)
                return true;
            ++lanes;
        }
    return lanes < base::kPluginLanes;
}

std::unique_ptr<edit::Command> recordMotionPoint(const Project& p, int scene, int pattern, int track,
                                                std::string_view key, double step, double value, bool turnOn,
                                                std::shared_ptr<const model::pluginmotion::Target> plugin)
{
    if (scene < 0 || scene >= base::kScenes || pattern < 0 || pattern >= base::kPatterns ||
        track < 0 || track >= base::kTracks || ! std::isfinite(step) || ! std::isfinite(value))
        return {};
    const auto& s = p.scenes[at(scene)];
    const auto& t = s.tracks[at(track)];
    if (! t.motionRec)
        return {};
    const auto* spec = params::find(key);
    if (plugin != nullptr ? plugin->key != key || ! model::pluginmotion::parse(key) || ! roomForPluginLane(t, pattern, key)
                          : spec == nullptr || (spec->lockSlot && stepNoteLock(*spec->lockSlot)))
        return {};
    const double length = std::clamp(s.patterns[at(pattern)].length, 1, base::kStepsPerPattern);
    const double position = std::floor(std::clamp(step, 0.0, length - 1.0 / kMotionSubsteps) * kMotionSubsteps) /
                            kMotionSubsteps;
    value = plugin != nullptr ? plugin->clamp(value) : spec->clamp(value);
    model::MotionPoint next {position, value};
    bool enabled = true; // a new lane is ON
    if (const auto lane = findLane(t.motion, pattern, key); lane != t.motion.end())
    {
        enabled = lane->enabled || turnOn;
        const auto point = findMotionPoint(lane->points, position);
        if (point != lane->points.end())
        {
            if (point->value == value && point->position == position && lane->enabled == enabled)
                return {};
            next.unknown = point->unknown;
        }
    }
    return std::make_unique<SetMotionPoint>(scene, pattern, track, key, position, std::move(next), enabled, std::move(plugin));
}

std::unique_ptr<edit::Command> editMotionStep(const Project& p, int scene, int pattern, int track,
                                              std::string_view key, int step, std::optional<double> value,
                                              std::uint64_t gesture)
{
    if (! sceneOk(scene) || ! patternOk(pattern) || ! trackOk(track) || step < 0 ||
        step >= p.scenes[at(scene)].patterns[at(pattern)].length || (value && ! std::isfinite(*value)))
        return {};
    const auto& lanes = p.scenes[at(scene)].tracks[at(track)].motion;
    const auto lane = findLane(lanes, pattern, key);
    if (lane == lanes.end())
        return {};
    auto next = *lane;
    if (value)
    {
        if (const auto* spec = params::find(key))
            *value = spec->clamp(*value);
        else if (model::pluginmotion::parse(key) && lane->low < lane->high)
            *value = model::pluginmotion::targetOf(*lane).clamp(*value);
        else
            return {};
    }
    auto& points = next.points;
    auto here = [step](const model::MotionPoint& point) { return inSpan(point, step, step + 1); };
    const auto old = std::ranges::find_if(points, here);
    if (old == points.end() && ! value)
        return {};
    model::MotionPoint point;
    if (old != points.end())
        point.unknown = old->unknown;
    std::erase_if(points, here);
    if (value)
    {
        point.position = step;
        point.value = *value;
        points.push_back(std::move(point));
    }
    if (points.empty())
        return setMotionLane(p, scene, pattern, track, key, true);
    return std::make_unique<EditMotionClip>(scene, track, static_cast<std::size_t>(lane - lanes.begin()),
                                            std::move(next), gesture);
}

std::unique_ptr<edit::Command> eraseMotionSpan(const Project& p, int scene, int pattern, int track, std::string_view key,
                                              double from, double to)
{
    if (! sceneOk(scene) || ! patternOk(pattern) || ! trackOk(track) || ! (to > from))
        return {};
    const auto& t = p.scenes[at(scene)].tracks[at(track)];
    if (! t.motionRec)
        return {};
    const auto lane = findLane(t.motion, pattern, key);
    if (lane == t.motion.end() ||
        std::none_of(lane->points.begin(), lane->points.end(), [&](const auto& point) { return inSpan(point, from, to); }))
        return {}; // nothing there: no command
    return std::make_unique<EraseMotionSpan>(scene, pattern, track, key, from, to);
}

std::unique_ptr<edit::Command> setMotionLane(const Project& p, int scene, int pattern, int track, std::string_view key,
                                            bool clear)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return {};
    auto lanes = p.scenes[at(scene)].tracks[at(track)].motion;
    const auto lane = findLane(lanes, pattern, key);
    if (lane == lanes.end())
        return {};
    if (clear)
        lanes.erase(lane);
    else
        lane->enabled = ! lane->enabled;
    return std::make_unique<SetMotion>(scene, track, std::move(lanes), base::PatternIndex {pattern});
}

// ---- FOLLOW ACTIONS ----
namespace
{
// The rule a SetValue replaces. The engine reads the scene's rule from its scene image and a pattern's from its
// pattern data, so every rule is reported as a pattern change of its scene (both are rebuilt; samples stay).
edit::ExchangeSlot<model::FollowRule> followSlot(int scene, int pattern, int track) noexcept
{
    using W = edit::StructuralChange;
    const auto scope = track >= 0 ? base::Scope::ofTrack(sceneIx(scene), base::TrackIndex {track})
                                  : base::Scope::ofScene(sceneIx(scene));
    const W where {edit::Structure::Pattern, scope, base::PatternIndex {pattern}};
    if (track == kSceneRule)
        return {[](Project& p, const W& w) noexcept -> model::FollowRule& {
                    return p.scenes[at(w.scope.scene.value())].follow;
                },
                where};
    if (track < 0)
        return {[](Project& p, const W& w) noexcept -> model::FollowRule& {
                    return p.scenes[at(w.scope.scene.value())].patterns[at(w.pattern.value())].follow;
                },
                where};
    return {[](Project& p, const W& w) noexcept -> model::FollowRule& {
                return p.scenes[at(w.scope.scene.value())].patterns[at(w.pattern.value())]
                    .trackFollow[at(w.scope.track.value())];
            },
            where};
}
} // namespace

std::unique_ptr<edit::Command> setFollow(const Project& p, int scene, int pattern, int track, FollowField field,
                                         int value)
{
    if (! sceneOk(scene) || ! patternOk(pattern) || (track != kSceneRule && track != kPatternRule && ! trackOk(track)))
        return nullptr;
    const auto& sc = p.scenes[at(scene)];
    const auto& pt = sc.patterns[at(pattern)];
    const model::FollowRule& now = track == kSceneRule ? sc.follow : track < 0 ? pt.follow : pt.trackFollow[at(track)];
    model::FollowRule next = now;
    using A = model::FollowAction;
    switch (field)
    {
    case FollowField::Action:
        next.action = static_cast<A>(
            std::clamp(value, 0, static_cast<int>(track >= 0 ? A::Goto : A::Stop))); // a track has no STOP
        break;
    case FollowField::Count: next.count = static_cast<std::uint8_t>(std::clamp(value, 1, model::kFollowMaxCount)); break;
    case FollowField::Chance: next.chance = static_cast<std::uint8_t>(std::clamp(value, 1, 100)); break; // lint-ok: %
    case FollowField::Target:
        next.target = static_cast<std::uint8_t>(std::clamp(value, 0, model::kFollowTargets - 1));
        break;
    case FollowField::Unit:
        if (track != kSceneRule)
            return nullptr; // plays only: a pattern's or a track's COUNT is in plays
        next.bars = value != 0;
        break;
    }
    next = model::normalisedRule(next);
    if (next == now)
        return nullptr;
    return edit::makeSetValue("FOLLOW", followSlot(scene, pattern, track), next, edit::Coalesce::Yes,
                              static_cast<std::uint64_t>(field) + 1);
}

std::unique_ptr<edit::Command> clearMotionLanes(const Project& p, int scene, int pattern, int track)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return {};
    auto lanes = p.scenes[at(scene)].tracks[at(track)].motion;
    const auto kept = std::remove_if(lanes.begin(), lanes.end(), [&](const auto& l) {
        const auto* spec = params::find(l.param);
        return l.pattern == pattern && ! (spec && spec->lockSlot && stepNoteLock(*spec->lockSlot));
    });
    if (kept == lanes.end())
        return {};
    lanes.erase(kept, lanes.end());
    return std::make_unique<SetMotion>(scene, track, std::move(lanes), base::PatternIndex {pattern});
}

std::unique_ptr<edit::Command> changeTrackType(const Project& p, int scene, int track, double type, int& dropped,
                                               int* devices)
{
    dropped = 0;
    int removed = 0;
    if (devices != nullptr)
        *devices = 0;
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return {};
    const auto& current = p.scenes[at(scene)].tracks[at(track)];
    const auto& lanes = current.motion;
    // Entering PLUGIN must not inherit a loop's fixed level. Returning to SAMPLE uses its saved LOOP mode.
    const bool plugin = type == static_cast<double>(model::TrackType::Plugin);
    const bool sample = type == static_cast<double>(model::TrackType::Sample);
    const bool sensitive = plugin || ! current.playback.loop;
    const bool setVelocity = (sample || plugin) && type != static_cast<double>(current.type) &&
                             current.ampEnv.velocitySensitive != sensitive;
    std::unique_ptr<edit::Command> chain;
    if (type == static_cast<double>(model::TrackType::Deck) && current.type != model::TrackType::Deck)
        chain = trimDevices(p, scene, track, model::DeckTrack::kMaxDevices, removed);
    if (lanes.empty() && ! setVelocity && chain == nullptr)
        return {};
    if (devices != nullptr)
        *devices = removed;
    dropped = static_cast<int>(lanes.size());
    auto group = std::make_unique<edit::CommandGroup>("TRACK TYPE");
    const auto scope = base::Scope::ofTrack(sceneIx(scene), base::TrackIndex {track});
    group->add(std::make_unique<edit::SetParam>(params::ParamId::TrackType, scope, type, edit::Coalesce::No));
    if (setVelocity)
        group->add(std::make_unique<edit::SetParam>(params::ParamId::EnvVelocitySensitive, scope, sensitive,
                                                    edit::Coalesce::No));
    if (! lanes.empty())
        group->add(std::make_unique<SetMotion>(scene, track, Lanes {}));
    if (chain != nullptr)
        group->add(std::move(chain));
    return group;
}
} // namespace domain::scenes
