#include "services/interop/sp16/StockEdits.h"

#include "model/Reflect.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/StepNotes.h"
#include "services/store/ModelCodec.h"

#include <algorithm>
#include <array>
#include <memory>
#include <span>

namespace services::interop::sp16
{
namespace
{
namespace codec = store::codec;
using model::LockSlot;
using model::Pattern;
using model::Scene;
using model::Track;
constexpr auto kStockSteps = static_cast<std::size_t>(kStepCount);

template <typename T>
inline constexpr bool kTracksOrPatterns = std::is_same_v<T, decltype(Scene::tracks)> || std::is_same_v<T, decltype(Scene::patterns)>;

// ── how much is the same ───────────────────────────────────────────────────────────────────────────────────────────
struct Count
{
    std::size_t all = 0, same = 0;
    double share() const noexcept { return all == 0 ? 0.0 : static_cast<double>(same) / static_cast<double>(all); }
};

template <typename T>
void count(Count& n, const T& package, const T& saved, const T& fresh)
{
    if (package == fresh)
        return;
    if constexpr (std::is_same_v<T, std::vector<model::StepLock>>)
        for (const auto& lock : package) // sorted
        {
            const auto at = std::lower_bound(saved.begin(), saved.end(), lock, model::StepLock::before);
            ++n.all;
            n.same += at != saved.end() && *at == lock;
        }
    else if constexpr (codec::IsStdArray<T>::value)
        for (std::size_t i = 0; i < package.size(); ++i)
            count(n, package[i], saved[i], fresh[i]);
    else if constexpr (model::Reflected<T> && ! std::is_same_v<T, model::StepCell>)
        model::forEachField<T>([&](const auto& f) {
            if (f.name != "colour" && f.name != "sample") // every project has the colours, and many use the same sounds
                count(n, package.*(f.member), saved.*(f.member), fresh.*(f.member));
        });
    else
    {
        ++n.all;
        n.same += package == saved;
    }
}

Count countScene(const Scene& package, const Scene& saved)
{
    static const auto fresh = [] {
        auto project = std::make_unique<model::Project>();
        project->scenes.front().afs.emplace(); // every stock file has it
        asStockSaves(*project);
        return std::make_unique<const Scene>(std::move(project->scenes.front()));
    }();
    Count n;
    count(n, package, saved, *fresh);
    return n;
}

// ── stock's edits ──────────────────────────────────────────────────────────────────────────────────────────────────
template <typename T>
void take(T& ours, const T& package, const T& saved)
{
    if (package == saved)
        return;
    if constexpr (codec::IsStdArray<T>::value)
        for (std::size_t i = 0; i < ours.size(); ++i)
            take(ours[i], package[i], saved[i]);
    else if constexpr (std::is_same_v<T, model::EffectSlot>)
    {
        // Stock holds an effect that only DriftOS has as OFF, with its knobs. More than one that differs: another slot.
        std::size_t turned = 0;
        for (std::size_t i = 0; i < package.params.size(); ++i)
            turned += package.params[i] != saved.params[i];
        if (package.type != saved.type || (ours.type != package.type && turned > 1))
            ours = saved;
        else if (ours.type == package.type)
            model::forEachField<T>([&](const auto& f) { take(ours.*(f.member), package.*(f.member), saved.*(f.member)); });
    }
    else if constexpr (model::Reflected<T>)
        model::forEachField<T>([&](const auto& f) { take(ours.*(f.member), package.*(f.member), saved.*(f.member)); });
    else if constexpr (codec::IsOptional<T>::value)
    {
        if (ours && package && saved)
            take(*ours, *package, *saved);
        else
            ours = saved;
    }
    else
        ours = saved;
}

void takeTrack(Track& ours, const Track& package, const Track& saved)
{
    if (package == saved)
        return;
    if (package.type != saved.type)
    {
        ours = saved;
        return;
    }
    if (package.playback.sample != saved.playback.sample)
        ours.playback.sourceBpm = saved.playback.sourceBpm;
    if (package.playback.sample != saved.playback.sample || package.slices.gridCount != saved.slices.gridCount ||
        package.slices.grids != saved.slices.grids)
        ours.slices = saved.slices; // the sounds and colours belong to the slices as they were cut
    const auto shape = [](const Track& t) { return std::span(t.midi.notes).subspan<1, 3>(); }; // semitones from NOTE
    if (! std::ranges::equal(shape(package), shape(saved)))
        ours.midi.notes = saved.midi.notes;
    take(ours, package, saved);
}

// What a stock file says about one step of a track.
bool sameLock(const Pattern& a, const Pattern& b, int step, int track, LockSlot slot)
{
    const auto* x = a.lock(step, track, slot);
    const auto* y = b.lock(step, track, slot);
    return (x == nullptr) == (y == nullptr) && (x == nullptr || x->value == y->value);
}

bool sameChord(const Pattern& a, const Pattern& b, int step, int track) // NOTE may move: the others follow it
{
    return std::all_of(model::kNoteSlots.begin() + 1, model::kNoteSlots.begin() + 4,
                       [&](LockSlot slot) { return sameLock(a, b, step, track, slot); }) &&
           (a.lock(step, track, LockSlot::MidiNote) == nullptr) == (b.lock(step, track, LockSlot::MidiNote) == nullptr);
}

// Drops the settings only DriftOS has for one track of a pattern: what the saved project says is left.
void forgetTrack(Pattern& ours, const Pattern& saved, std::size_t t)
{
    ours.cells[t] = saved.cells[t];
    std::erase_if(ours.locks, [t](const auto& lock) { return lock.track == t; });
    for (const auto& lock : saved.locks)
        if (lock.track == t)
            ours.setLock(lock);
    ours.loops.length[t] = saved.loops.length[t];
    ours.loops.start[t] = saved.loops.start[t];
    ours.loops.rate[t] = saved.loops.rate[t];
    ours.loops.direction[t] = saved.loops.direction[t];
    ours.loops.conditionLength[t] = saved.loops.conditionLength[t];
    ours.trackFollow[t] = saved.trackFollow[t];
    ours.midiFxOff[t] = saved.midiFxOff[t];
    ours.midiPrograms[t] = saved.midiPrograms[t];
    ours.printedGenerator[t] = saved.printedGenerator[t];
    ours.printedStepLfo[t] = saved.printedStepLfo[t];
    std::erase_if(ours.pluginClips, [t](const auto& clip) { return clip.track == static_cast<int>(t); });
}

// What stock firmware cannot show and another app can: the steps after bar 4 and a lock's end mode.
void takeBeyondStock(Pattern& ours, const Pattern& package, const Pattern& saved)
{
    for (std::size_t t = 0; t < ours.cells.size(); ++t)
        for (std::size_t s = kStockSteps; s < ours.cells[t].size(); ++s)
            if (package.cells[t][s] != saved.cells[t][s])
                ours.cells[t][s] = saved.cells[t][s];
    for (const auto& lock : package.locks)
        if (lock.step >= kStockSteps && saved.lock(lock.step, lock.track, lock.slot) == nullptr)
            std::erase_if(ours.locks, [&](const auto& l) {
                return l.step == lock.step && l.track == lock.track && l.slot == lock.slot;
            });
    for (const auto& lock : saved.locks)
    {
        const auto* was = package.lock(lock.step, lock.track, lock.slot);
        if (lock.step >= kStockSteps ? was == nullptr || *was != lock : lock.change != (was ? was->change : model::LockChange::Revert))
            ours.setLock(lock);
    }
}

bool hasSteps(const Pattern& p)
{
    return std::ranges::any_of(p.cells, [](const auto& track) {
        return std::any_of(track.begin(), track.begin() + kStepCount, [](const auto& cell) { return ! cell.empty(); });
    });
}

using Tracks = std::array<bool, base::kTracks>;

// Recorded motion is not in a stock file. Another app that keeps it changes one lane at a time.
void takeMotion(std::vector<model::MotionLane>& ours, const std::vector<model::MotionLane>& package,
                const std::vector<model::MotionLane>& saved)
{
    const auto find = [](const auto& lanes, const model::MotionLane& like) {
        return std::ranges::find_if(lanes, [&](const auto& l) { return l.pattern == like.pattern && l.param == like.param; });
    };
    const auto drop = [&](const model::MotionLane& like) {
        std::erase_if(ours, [&](const auto& l) { return l.pattern == like.pattern && l.param == like.param; });
    };
    for (const auto& lane : package)
        if (find(saved, lane) == saved.end())
            drop(lane);
    for (const auto& lane : saved)
        if (const auto was = find(package, lane); was == package.end() || *was != lane)
        {
            drop(lane);
            ours.push_back(lane);
        }
}

// Returns the tracks whose DriftOS settings are gone.
Tracks takePattern(Pattern& ours, const Pattern& package, const Pattern& saved)
{
    Tracks gone {};
    if (package == saved)
        return gone;
    if (hasSteps(package) && ! hasSteps(saved))
    {
        ours = saved;
        gone.fill(true);
        return gone;
    }
    for (std::size_t t = 0; t < ours.cells.size(); ++t)
    {
        const auto was = std::span(package.cells[t]).first<kStockSteps>(), is = std::span(saved.cells[t]).first<kStockSteps>();
        bool had = false, kept = false;
        for (std::size_t s = 0; s < kStockSteps; ++s)
        {
            had = had || ! was[s].empty();
            kept = kept || (! was[s].empty() && ! is[s].empty());
        }
        gone[t] = had && ! kept; // cleared, or other steps altogether: the bars stock cannot show go too
        if (gone[t])
            forgetTrack(ours, saved, t);
        std::ranges::copy(is, ours.cells[t].begin());
    }
    std::erase_if(ours.locks, [&](const auto& lock) {
        if (lock.step >= kStockSteps)
            return false;
        const int step = lock.step, track = lock.track;
        if (package.cells[lock.track][lock.step].empty() != saved.cells[lock.track][lock.step].empty())
            return true;
        if (stepLength(lock.slot) && ! sameLock(package, saved, step, track, LockSlot::MidiLength))
            return true;
        const bool chord = model::noteSlot(lock.slot) && lock.slot != LockSlot::MidiNote;
        return chord ? ! sameChord(package, saved, step, track)
                     : (lock.slot == LockSlot::LfoSpeed || lock.slot == LockSlot::RetriggerSpeed) &&
                           ! sameLock(package, saved, step, track, lock.slot);
    });
    model::forEachField<Pattern>([&](const auto& f) {
        if constexpr (! std::is_same_v<std::remove_cvref_t<decltype(ours.*(f.member))>, decltype(Pattern::cells)> &&
                      ! std::is_same_v<std::remove_cvref_t<decltype(ours.*(f.member))>, decltype(Pattern::locks)>)
            take(ours.*(f.member), package.*(f.member), saved.*(f.member));
    });
    takeBeyondStock(ours, package, saved);
    return gone;
}

// Alike both ways: next to nothing is in every scene and pattern.
double alike(const Count& a, const Count& b) { return a.all == 0 || b.all == 0 ? 0.0 : std::min(a.share(), b.share()); }
double alike(const Scene& a, const Scene& b) { return alike(countScene(a, b), countScene(b, a)); }
double alike(const Pattern& a, const Pattern& b, bool withLocks = true) // stock copies a pattern without mutes and solos
{
    static const auto fresh = std::make_unique<const Pattern>();
    const auto steps = [withLocks](const Pattern& in, const Pattern& of) {
        Count n;
        count(n, in.cells, of.cells, fresh->cells);
        if (withLocks)
            count(n, in.locks, of.locks, fresh->locks);
        return n;
    };
    return alike(steps(a, b), steps(b, a));
}
constexpr double kSame = 0.5; // edited, or copied and then edited

using Scenes = decltype(model::Project::scenes);

// `full` are DriftOS's scenes as packaged, `package` the same as stock was given them.
void takeScene(Scene& ours, const Scenes& full, const Scenes& package, std::size_t from, const Scene& saved)
{
    const auto& before = package[from];
    ours = full[from];
    for (std::size_t t = 0; t < ours.tracks.size(); ++t)
        takeTrack(ours.tracks[t], before.tracks[t], saved.tracks[t]);
    struct Source
    {
        std::size_t scene = 0, pattern = 0;
        Tracks gone {};
    };
    std::array<Source, base::kPatterns> sources;
    for (std::size_t p = 0; p < ours.patterns.size(); ++p)
    {
        const auto& now = saved.patterns[p];
        auto scene = from, pattern = p; // where it was in the package
        auto best = hasSteps(now) && alike(before.patterns[p], now) < kSame ? kSame : 1.0; // it stays where it is if it can
        for (std::size_t i = 0; i < package.size() * ours.patterns.size() && best < 1.0; ++i)
        {
            const auto s = (from + i / ours.patterns.size()) % package.size(), q = i % ours.patterns.size(); // its own scene first
            if (alike(package[s].patterns[q], now, false) < kSame)
                continue;
            if (const auto share = alike(package[s].patterns[q], now); share > best)
            {
                best = share;
                scene = s;
                pattern = q;
            }
        }
        ours.patterns[p] = full[scene].patterns[pattern];
        sources[p] = {scene, pattern, takePattern(ours.patterns[p], package[scene].patterns[pattern], now)};
        for (std::size_t t = 0; t < ours.tracks.size(); ++t)
            if (package[scene].tracks[t].type != saved.tracks[t].type)
            {
                forgetTrack(ours.patterns[p], now, t);
                sources[p].gone[t] = true;
            }
    }
    for (std::size_t t = 0; t < ours.tracks.size(); ++t) // recorded motion names its pattern, and goes where that went
    {
        std::vector<model::MotionLane> lanes;
        for (std::size_t s = 0; s < full.size(); ++s)
            for (const auto& lane : full[(from + s) % full.size()].tracks[t].motion) // its own scene's first
                for (std::size_t p = 0; p < sources.size(); ++p)
                    if (sources[p].scene == (from + s) % full.size() && static_cast<int>(sources[p].pattern) == lane.pattern &&
                        ! sources[p].gone[t])
                        lanes.emplace_back(lane).pattern = static_cast<int>(p);
        ours.tracks[t].motion = std::move(lanes);
        takeMotion(ours.tracks[t].motion, before.tracks[t].motion, saved.tracks[t].motion);
    }
    model::forEachField<Scene>([&](const auto& f) {
        if constexpr (! kTracksOrPatterns<std::remove_cvref_t<decltype(ours.*(f.member))>>)
            take(ours.*(f.member), before.*(f.member), saved.*(f.member));
    });
}
} // namespace

std::size_t contentOf(const model::Project& project)
{
    const auto saved = std::make_unique<model::Project>(project);
    asStockSaves(*saved);
    std::size_t n = 0;
    for (const auto& scene : saved->scenes)
        n += countScene(scene, scene).all;
    return n;
}

InCommon inCommon(const model::Project& package, const model::Project& saved)
{
    const auto part = [](const Scenes& in, const Scenes& of) {
        Count n;
        for (std::size_t s = 0; s < in.size(); ++s)
        {
            auto scene = countScene(in[s], of[s]);
            for (std::size_t other = 0; other < of.size() && scene.same < scene.all; ++other) // it may have moved
                if (const auto there = countScene(in[s], of[other]); there.same > scene.same)
                    scene = there;
            n.all += scene.all;
            n.same += scene.same;
        }
        return InCommon {n.same, n.share()};
    };
    const auto kept = part(package.scenes, saved.scenes), known = part(saved.scenes, package.scenes);
    return kept.share >= known.share ? kept : known;
}

void takeStockEdits(model::Project& ours, const model::Project& package, const model::Project& saved)
{
    constexpr double kReplaced = 0.25; // less than this left of a scene: another one was loaded over it
    const auto full = std::make_unique<const Scenes>(ours.scenes);
    for (std::size_t s = 0; s < ours.scenes.size(); ++s)
    {
        const auto& now = saved.scenes[s];
        if (package.scenes[s] == now)
            continue;
        auto from = s;
        auto best = alike(package.scenes[s], now) < kSame ? kSame : 1.0;
        for (std::size_t other = 0; other < full->size() && best < 1.0; ++other)
            if (const auto share = alike(package.scenes[other], now); share > best)
            {
                best = share;
                from = other;
            }
        if (const auto left = countScene(package.scenes[s], now); from == s && left.all != 0 && left.share() < kReplaced)
            ours.scenes[s] = now;
        else
            takeScene(ours.scenes[s], *full, package.scenes, from, now);
    }
    take(ours.settings, package.settings, saved.settings);
    take(ours.ribbon, package.ribbon, saved.ribbon);
    take(ours.midi, package.midi, saved.midi);
}
} // namespace services::interop::sp16
