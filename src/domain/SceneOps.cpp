#include "domain/SceneOps.h"

#include "base/Sha256.h"
#include "domain/ModelSlots.h"
#include "domain/PluginState.h"
#include "edit/ChangeSet.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "model/FollowRule.h"
#include "model/TrackLoop.h"
#include "params/MidiFx.h"
#include "services/store/ModelCodec.h"

#include <algorithm>
#include <cmath>
#include <optional>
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

// Every sample a track refers to is in the project's pool (EDT-011: a clip from another project is refused).
bool samplesKnown(const Project& p, const Track& t) noexcept
{
    return t.playback.sample.empty() || p.sample(t.playback.sample) != nullptr;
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
    void collectChanges(edit::ChangeSet& c) const override // the pattern's masks live in the scene image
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
    std::string_view label() const override { return "SWAP TRACK"; }
    void apply(Project& p) override { p.scenes[at(scene_)].afs = value_; }
    std::unique_ptr<edit::Command> inverse(const Project& before) const override
    {
        return std::make_unique<SetSceneAfs>(scene_, before.scenes[at(scene_)].afs);
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange {edit::Structure::Effect, base::Scope::ofScene(sceneIx(scene_)), {}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int scene_;
    std::optional<model::AfsSettings> value_;
};

// Selecting a pattern of a scene with a SCENE BPM sets the tempo to it (manual addendum 1.6, 2.3 SCENE BPM).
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
            n += sizeof(l) + l.param.capacity() + l.points.capacity() * sizeof(model::MotionPoint);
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

class SetMotionPoint final : public edit::Command
{
public:
    SetMotionPoint(int scene, int pattern, int track, std::string_view key, double bucket,
                   std::optional<model::MotionPoint> point, std::optional<bool> enabled)
        : Command(edit::CommandKind::Other), scene_(scene), pattern_(pattern), track_(track), key_(key),
          bucket_(bucket), point_(std::move(point)), enabled_(enabled)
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
        const auto lane = findLane(lanes, pattern_, key_);
        if (lane != lanes.end())
        {
            enabled = lane->enabled;
            const auto found = findMotionPoint(lane->points, bucket_);
            if (found != lane->points.end())
                oldPoint = *found;
        }
        return std::make_unique<SetMotionPoint>(scene_, pattern_, track_, key_, bucket_, std::move(oldPoint), enabled);
    }

    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange {edit::Structure::Motion, base::Scope::ofTrack(sceneIx(scene_), base::TrackIndex {track_}),
                                      base::PatternIndex {pattern_}});
    }

    std::size_t sizeBytes() const override { return sizeof(*this) + key_.capacity(); }

private:
    int scene_, pattern_, track_;
    std::string key_;
    double bucket_;
    std::optional<model::MotionPoint> point_;
    std::optional<bool> enabled_;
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
        return x.param == y.param && x.points == y.points && x.enabled == y.enabled && x.unknown == y.unknown;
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
            // A pattern copied from a different instrument brings its notes. Reuse a
            // matching phrase in this instrument's WAV, or wake it to play the new notes.
            const auto signature =
                printSignature(project.scenes[at(scene)], *notes, t, motion[at(t)], project.settings.swing);
            const auto match = std::find_if(clip.phrases.begin(), clip.phrases.end(),
                                            [&](const auto& phrase) { return phrase.signature == signature; });
            if (match != clip.phrases.end())
                incoming = {clip.audio.id, match->start, match->length};
            else
            {
                group.add(plugins::setFrozenLoop(scene, t, std::nullopt));
                continue;
            }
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

// EDT-005 / EDT-006: where copied step i (of `count`) lands.
int place(int first, int i, int count, int length) noexcept
{
    const int len = std::clamp(length, 1, base::kStepsPerPattern);
    return count <= len ? (first + i) % len : (first + i) & (base::kStepsPerPattern - 1);
}

void clearLocksAt(Pattern& pat, int step, int track)
{
    std::erase_if(pat.locks, [&](const model::StepLock& l) { return l.step == step && l.track == track; });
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
    for (const auto& col : p.cells)
        for (const auto& c : col)
            if (! c.empty())
                return true;
    return false;
}

bool hasContent(const Project& p, int scene) noexcept
{
    if (! sceneOk(scene))
        return false;
    const auto& s = p.scenes[at(scene)];
    if (! s.name.empty())
        return true;
    for (const auto& t : s.tracks)
        if (! t.playback.sample.empty() || t.type != model::TrackType::Sample)
            return true;
    return std::any_of(s.patterns.begin(), s.patterns.end(), [](const Pattern& x) { return hasContent(x); });
}

namespace
{
bool ownGrid(const Pattern& p, const Column& c) noexcept
{
    namespace loops = model::trackloop;
    return loops::ownGrid(p.length, loops::effectiveLoop(p.length, c.loopStart, c.loopLength), c.rate);
}

// When a column's steps play besides the steps themselves: its own loop and RATE with the pattern's RESET
// (POLYMETER), its FOLLOW rule, and the pattern's MIDI FX OFF for it. Defaults add nothing but MIDI FX OFF.
services::store::cbor::Array timingOf(const Pattern& p, const Column& c)
{
    namespace loops = model::trackloop;
    services::store::cbor::Array out;
    if (ownGrid(p, c))
    {
        const auto loop = loops::effectiveLoop(p.length, c.loopStart, c.loopLength);
        out = {loop.start, loop.length, static_cast<int>(c.rate), static_cast<int>(p.loops.reset)};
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
        return lock->value == lock->value ? std::clamp(static_cast<int>(std::lround(lock->value)), 0, 100) : 100;
    return std::clamp(tr.seq.probability, 0, 100);
}
} // namespace

std::string printSignature(const Scene& scene, const Pattern& p, int track, Lanes lanes, int swing)
{
    using namespace services::store;
    const auto encoded = []<typename T>(const T& value) { return codec::encodeValue(value, codec::defaultOf<T>()); };
    for (auto& lane : lanes)
        lane.pattern = 0;
    const auto column = columnOf(p, track);
    cbor::Array inputs{p.length, encoded(column.cells), encoded(column.locks), encoded(lanes), timingOf(p, column),
                       std::clamp(swing, 0, 75)}; // lint-ok: SWING 0–75 % of a step, as the freeze plays it
    const auto group = scene.tracks[at(track)].chokeGroup;
    if (group)
    {
        // Mute/solo decide whether a peer can send a choke, even when it has no sample loaded. Of a peer's place only
        // its side counts: on a frame both play, the later track's note chokes the earlier one (NoteRouter). So the
        // peers are sorted, and moving one to another track on the same side keeps the phrase.
        const bool solo = std::any_of(scene.tracks.begin(), scene.tracks.end(), [](const auto& t) { return t.solo; });
        const bool patternSolo = std::any_of(p.trackSolos.begin(), p.trackSolos.end(), [](bool v) { return v; });
        std::vector<std::pair<cbor::Bytes, cbor::Array>> peers;
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto& peer = scene.tracks[at(t)];
            if (t == track || peer.chokeGroup != group)
                continue;
            const auto other = columnOf(p, t);
            cbor::Array entry{t > track, encoded(other.cells), encoded(other.locks), encoded(peer.seq), peer.mute,
                              solo && ! peer.solo, peer.muteMode == model::MuteMode::Steps, other.mute,
                              patternSolo && ! other.solo, timingOf(p, other)};
            auto bytes = cbor::encode(cbor::Value(entry));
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

std::string printSignature(const Scene& scene, int pattern, int track, int swing)
{
    return printSignature(scene, scene.patterns[at(pattern)], track, lanesOf(scene.tracks[at(track)], pattern), swing);
}

std::string_view freezeRefusal(const Scene& scene, int track)
{
    if (track < 0 || track >= base::kTracks)
        return {};
    const auto& self = scene.tracks[at(track)];
    const bool midiFx = std::any_of(self.midiFx.begin(), self.midiFx.end(), [](const model::MidiFxSlot& slot)
                                    { return params::midifx::def(slot.type) != nullptr && ! slot.bypass; });
    for (const auto& p : scene.patterns)
    {
        const int length = std::clamp(p.length, 1, base::kStepsPerPattern);
        for (int t = 0; t < base::kTracks; ++t)
        {
            const bool peer = t != track;
            const auto& tr = scene.tracks[at(t)];
            if (peer && (self.chokeGroup == 0 || tr.chokeGroup != self.chokeGroup))
                continue;
            const auto column = columnOf(p, t);
            if (model::normalisedRule(column.follow).on()) // it would play another pattern's steps
                return peer ? "Turn off the choke group's FOLLOW ACTIONS to freeze"
                            : "Turn off the track's FOLLOW ACTIONS to freeze";
            // A peer's notes choke the track; the track's own steps also carry its locks.
            bool steps = false, notes = false, chance = false;
            for (int s = 0; s < length; ++s)
            {
                const auto trig = column.cells[at(s)].trig;
                const bool note = trig == model::Trig::Full || trig == model::Trig::Half;
                if (trig == model::Trig::Off || (peer && ! note))
                    continue;
                steps = true;
                notes = notes || note;
                chance = chance || chanceOf(p, tr, s, t) < 100;
            }
            if (chance) // each pass rolls its steps anew
                return peer ? "Set the choke group's PROBABILITY to 100 to freeze"
                            : "Set the track's PROBABILITY to 100 to freeze";
            if (steps && ownGrid(p, column)) // it wraps on its own loop, not on the pattern's
                return peer ? "Clear the choke group's POLYMETER to freeze" : "Clear the track's POLYMETER to freeze";
            if (! peer && notes && midiFx && ! column.midiFxOff) // the steps the recording plays from are not the notes
                return "Bypass the track's MIDI FX to freeze";
        }
    }
    return {};
}

Column columnOf(const Pattern& p, int track)
{
    Column c;
    c.cells = p.cells[at(track)];
    for (auto l : p.locks)
        if (l.track == track)
        {
            l.track = 0;
            c.locks.push_back(l);
        }
    c.mute = p.trackMutes[at(track)];
    c.solo = p.trackSolos[at(track)];
    c.xfadeB = p.xfadeB[at(track)];
    c.loopStart = p.loops.start[at(track)];
    c.loopLength = p.loops.length[at(track)];
    c.rate = p.loops.rate[at(track)];
    c.follow = p.trackFollow[at(track)];
    c.midiFxOff = p.midiFxOff[at(track)];
    return c;
}

void putColumn(Pattern& p, int track, const Column& c)
{
    p.cells[at(track)] = c.cells;
    std::erase_if(p.locks, [&](const model::StepLock& l) { return l.track == track; });
    for (auto l : c.locks)
    {
        l.track = static_cast<std::uint8_t>(track);
        p.setLock(l);
    }
    p.trackMutes[at(track)] = c.mute;
    p.trackSolos[at(track)] = c.solo;
    p.xfadeB[at(track)] = c.xfadeB;
    p.loops.start[at(track)] = c.loopStart;
    p.loops.length[at(track)] = c.loopLength;
    p.loops.rate[at(track)] = c.rate;
    p.trackFollow[at(track)] = c.follow;
    p.midiFxOff[at(track)] = c.midiFxOff;
}

// ---- the clipboard
void Clipboard::clear()
{
    kind_ = Kind::None;
    scene_.reset();
    pattern_.reset();
    prints_ = {};
    track_.reset();
    columns_.clear();
    motion_.clear();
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
    if (! sceneOk(scene) || ! patternOk(pattern) || (track != -1 && ! trackOk(track)) || first < 0 || count < 1 ||
        first + count > base::kStepsPerPattern)
        return false;
    clear();
    const auto& pat = patternOf(p, scene, pattern);
    if (track >= 0)
        columns_.push_back(columnOf(pat, track));
    else
        for (int t = 0; t < base::kTracks; ++t)
            columns_.push_back(columnOf(pat, t));
    stepsTrack_ = track;
    stepsFirst_ = first;
    stepsCount_ = count;
    kind_ = Kind::Steps;
    return true;
}

bool Clipboard::copyTrack(const Project& p, int scene, int track, bool withSequence)
{
    if (! sceneOk(scene) || ! trackOk(track))
        return false;
    clear();
    track_ = std::make_unique<Track>(p.scenes[at(scene)].tracks[at(track)]);
    withSequence_ = withSequence;
    if (withSequence)
        for (const auto& pat : p.scenes[at(scene)].patterns)
            columns_.push_back(columnOf(pat, track));
    kind_ = Kind::Track;
    return true;
}

std::unique_ptr<edit::Command> Clipboard::pasteScene(const Project& p, int scene) const
{
    if (kind_ != Kind::Scene || ! sceneOk(scene) || *scene_ == p.scenes[at(scene)])
        return nullptr;
    for (const auto& t : scene_->tracks)
        if (! samplesKnown(p, t))
            return nullptr;
    return edit::makeSceneExchange("PASTE SCENE", edit::sceneSlot(sceneIx(scene)), p.scenes[at(scene)],
                                   std::make_unique<Scene>(*scene_));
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

std::unique_ptr<edit::Command> Clipboard::pasteSteps(const Project& p, int scene, int pattern, int track, int first) const
{
    if (kind_ != Kind::Steps || ! sceneOk(scene) || ! patternOk(pattern) || (track != -1 && ! trackOk(track)) ||
        first < 0 || first >= base::kStepsPerPattern)
        return nullptr;
    Pattern next = patternOf(p, scene, pattern);
    for (std::size_t k = 0; k < columns_.size(); ++k)
    {
        const int src = stepsTrack_ >= 0 ? stepsTrack_ : static_cast<int>(k);
        const int dst = stepsTrack_ >= 0 ? (track >= 0 ? track : src) : src;
        const auto& col = columns_[k];
        for (int i = 0; i < stepsCount_; ++i)
        {
            const int from = stepsFirst_ + i, to = place(first, i, stepsCount_, next.length);
            next.cells[at(dst)][at(to)] = col.cells[at(from)];
            clearLocksAt(next, to, dst);
            for (auto l : col.locks)
                if (l.step == from)
                {
                    l.step = static_cast<std::uint8_t>(to);
                    l.track = static_cast<std::uint8_t>(dst);
                    next.setLock(l);
                }
        }
    }
    if (next == patternOf(p, scene, pattern))
        return nullptr;
    return exchangePattern("PASTE STEPS", scene, pattern, std::move(next));
}

std::unique_ptr<edit::Command> Clipboard::pasteTrack(const Project& p, int scene, int track, bool withSequence) const
{
    if (kind_ != Kind::Track || ! sceneOk(scene) || ! trackOk(track) || ! samplesKnown(p, *track_))
        return nullptr;
    const bool sequences = withSequence && withSequence_;
    const auto& old = p.scenes[at(scene)].tracks[at(track)];
    auto g = std::make_unique<edit::CommandGroup>("PASTE TRACK");
    auto next = std::make_unique<Track>(*track_);
    if (! sequences)
    {
        next->motion = old.motion;
        if (*next == old)
            return nullptr;
    }
    if (next->isFrozen())
    {
        // Match the destination as the paste leaves it: its notes (the pasted ones, with the sequence), pattern
        // lengths, motion and choke peers. A pattern the print does not hold thaws the track.
        auto sceneCopy = std::make_unique<Scene>(p.scenes[at(scene)]);
        sceneCopy->tracks[at(track)] = *next;
        if (sequences)
            for (int pat = 0; pat < base::kPatterns; ++pat)
                putColumn(sceneCopy->patterns[at(pat)], track, columns_[at(pat)]);
        auto& clip = *next->plugin.frozen;
        for (int pat = 0; pat < base::kPatterns; ++pat)
        {
            const auto signature = printSignature(*sceneCopy, pat, track, p.settings.swing);
            const auto match = std::find_if(clip.phrases.begin(), clip.phrases.end(),
                                            [&](const auto& phrase) { return phrase.signature == signature; });
            if (match == clip.phrases.end())
            {
                next->plugin.frozen.reset();
                break;
            }
            clip.start[at(pat)] = match->start;
            clip.length[at(pat)] = match->length;
        }
    }
    if (*next != old)
    {
        if (old.isFrozen() || next->isFrozen())
            g->add(std::make_unique<Touch>(slots::sceneChange(edit::Structure::Scene, scene)));
        g->add(std::make_unique<edit::Exchange<Track>>("PASTE TRACK",
                                                       edit::trackSlot(sceneIx(scene), base::TrackIndex{track}),
                                                       std::move(next), old.isFrozen() || track_->isFrozen()));
        g->add(std::make_unique<Touch>(edit::StructuralChange{
            edit::Structure::Motion, base::Scope::ofTrack(sceneIx(scene), base::TrackIndex{track}), {}}));
    }
    if (sequences)
        for (int pat = 0; pat < base::kPatterns; ++pat)
        {
            Pattern np = patternOf(p, scene, pat);
            putColumn(np, track, columns_[at(pat)]);
            if (np != patternOf(p, scene, pat))
                g->add(exchangePattern("PASTE TRACK", scene, pat, std::move(np)));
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
    // The tracks with their motion lanes (they belong to the track), then each pattern's two columns.
    if (sc.tracks[at(a)] != sc.tracks[at(b)])
    {
        const auto ta = base::TrackIndex {a}, tb = base::TrackIndex {b};
        g->add(edit::makeExchange("SWAP TRACK", edit::trackSlot(sceneIx(scene), ta), std::make_unique<Track>(sc.tracks[at(b)])));
        g->add(edit::makeExchange("SWAP TRACK", edit::trackSlot(sceneIx(scene), tb), std::make_unique<Track>(sc.tracks[at(a)])));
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
    else if (! sc.afs && p.settings.afs.enabled && p.settings.afs.routeMode != model::AfsRouteMode::Master &&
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
    if (! sceneOk(scene) || ! patternOk(pattern) || (track != -1 && ! trackOk(track)) || first < 0 || count < 1 ||
        first + count > base::kStepsPerPattern)
        return nullptr;
    Pattern next = patternOf(p, scene, pattern);
    for (int t = 0; t < base::kTracks; ++t)
    {
        if (track >= 0 && t != track)
            continue;
        for (int s = first; s < first + count; ++s)
        {
            next.cells[at(t)][at(s)] = model::StepCell {};
            clearLocksAt(next, s, t);
        }
    }
    if (next == patternOf(p, scene, pattern))
        return nullptr;
    return exchangePattern("DELETE STEPS", scene, pattern, std::move(next));
}

std::unique_ptr<edit::Command> resetTrack(const Project& p, int scene, int track, bool withSequence)
{
    if (! sceneOk(scene) || ! trackOk(track))
        return nullptr;
    auto g = std::make_unique<edit::CommandGroup>("DELETE TRACK");
    const auto& old = p.scenes[at(scene)].tracks[at(track)];
    auto fresh = std::make_unique<Track>(defaultTrack(track));
    if (! withSequence)
        fresh->motion = old.motion;
    if (*fresh != old)
    {
        if (old.isFrozen() || fresh->isFrozen())
            g->add(std::make_unique<Touch>(slots::sceneChange(edit::Structure::Scene, scene)));
        g->add(edit::makeExchange("DELETE TRACK", edit::trackSlot(sceneIx(scene), base::TrackIndex {track}), std::move(fresh)));
        g->add(std::make_unique<Touch>(edit::StructuralChange {
            edit::Structure::Motion, base::Scope::ofTrack(sceneIx(scene), base::TrackIndex {track}), {}}));
    }
    if (withSequence)
        for (int pat = 0; pat < base::kPatterns; ++pat)
        {
            Pattern np = patternOf(p, scene, pat);
            Column cleared;
            cleared.xfadeB = track >= base::kTracks / 2;
            putColumn(np, track, cleared);
            if (np != patternOf(p, scene, pat))
                g->add(exchangePattern("DELETE TRACK", scene, pat, std::move(np)));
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

std::unique_ptr<edit::Command> setCurrent(const Project& p, int scene, int pattern)
{
    if (! sceneOk(scene) || ! patternOk(pattern) ||
        (p.settings.currentScene == scene && p.settings.currentPattern == pattern))
        return nullptr;
    return std::make_unique<SetCurrent>(scene, pattern, p.scenes[at(scene)].bpm);
}
std::unique_ptr<edit::Command> recordMotionPoint(const Project& p, int scene, int pattern, int track,
                                                std::string_view key, double step, double value, bool turnOn)
{
    if (scene < 0 || scene >= base::kScenes || pattern < 0 || pattern >= base::kPatterns ||
        track < 0 || track >= base::kTracks || ! std::isfinite(step) || ! std::isfinite(value))
        return {};
    const auto& s = p.scenes[at(scene)];
    const auto& t = s.tracks[at(track)];
    if (! t.motionRec)
        return {};
    const auto* spec = params::find(key);
    if (spec == nullptr)
        return {};
    const double length = std::clamp(s.patterns[at(pattern)].length, 1, base::kStepsPerPattern);
    const double position = std::floor(std::clamp(step, 0.0, length - 1.0 / kMotionSubsteps) * kMotionSubsteps) /
                            kMotionSubsteps;
    value = spec->clamp(value);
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
    return std::make_unique<SetMotionPoint>(scene, pattern, track, key, position, std::move(next), enabled);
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
    return edit::makeSetValue("FOLLOW", followSlot(scene, pattern, track), next, edit::Coalesce::Yes);
}

std::unique_ptr<edit::Command> clearMotionLanes(const Project& p, int scene, int pattern, int track)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return {};
    auto lanes = p.scenes[at(scene)].tracks[at(track)].motion;
    const auto kept = std::remove_if(lanes.begin(), lanes.end(), [&](const auto& l) { return l.pattern == pattern; });
    if (kept == lanes.end())
        return {};
    lanes.erase(kept, lanes.end());
    return std::make_unique<SetMotion>(scene, track, std::move(lanes), base::PatternIndex {pattern});
}

std::unique_ptr<edit::Command> changeTrackType(const Project& p, int scene, int track, double type, int& dropped)
{
    dropped = 0;
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return {};
    const auto& lanes = p.scenes[at(scene)].tracks[at(track)].motion;
    if (lanes.empty())
        return {};
    dropped = static_cast<int>(lanes.size());
    auto group = std::make_unique<edit::CommandGroup>("TRACK TYPE");
    group->add(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                base::Scope::ofTrack(sceneIx(scene), base::TrackIndex {track}), type,
                                                edit::Coalesce::No));
    group->add(std::make_unique<SetMotion>(scene, track, Lanes {}));
    return group;
}
} // namespace domain::scenes
