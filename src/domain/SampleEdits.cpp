#include "domain/SampleEdits.h"

#include "domain/ModelSlots.h"
#include "domain/SliceEdits.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "model/EnvTime.h"
#include "model/Mode2000.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace domain
{
namespace
{
const model::Track& trackOf(const model::Project& p, int scene, int track) noexcept
{
    return p.scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))]
        .tracks[static_cast<std::size_t>(track & (base::kTracks - 1))];
}
// A new pool entry normally changes only the tracks in this command. If an existing track already
// refers to a missing id, adding it (or undoing the repair) must also refresh those other users.
auto appendedPool(const model::Project& project, std::span<const model::SampleRef> added)
{
    auto slot = samplePoolValue();
    for (const auto& scene : project.scenes)
        for (const auto& track : scene.tracks)
            if (! track.playback.sample.empty() && std::any_of(added.begin(), added.end(), [&](const auto& ref) {
                    return ref.id == track.playback.sample;
                }))
                return slot;
    slot.where.kind = edit::Structure::SamplePoolAppend;
    return slot;
}

model::Playback loadedPlayback(const model::Track& now, const SampleLoad& load)
{
    model::Playback next = now.playback;
    if (next.sample != load.ref.id && ! load.keepRegion)
        next.sourceBpm = 0.0;
    next.sample = load.ref.id;
    if (load.loop)
        next.loop = *load.loop;
    if (load.stretch)
        next.stretch = *load.stretch;
    if (load.sourceBpm)
        next.sourceBpm = *load.sourceBpm;
    const std::int64_t frames = std::max<std::int64_t>(0, load.frames);
    if (load.region)
    {
        const auto r = model::playback::clampRegion(*load.region, frames);
        next.start = r.start;
        next.loopStart = r.loopStart;
        next.length = r.length;
    }
    else if (load.keepRegion)
    {
        next.start = std::clamp<std::int64_t>(next.start, 0, frames);
        next.length = std::clamp<std::int64_t>(next.length > 0 ? next.length : frames, 0, frames - next.start);
        next.loopStart = std::clamp<std::int64_t>(next.loopStart, 0, frames);
    }
    else
    {
        next.start = 0;
        next.length = frames;
        next.loopStart = load.loopStart ? std::clamp<std::int64_t>(*load.loopStart, 0, next.length) : 0;
    }
    return next;
}

// The AMP ENVELOPE VELOCITY at which `to` is as loud as `from` with a slice's LEVEL on top. None: levelFits is false.
std::optional<int> velocityFor(const model::Project& p, const model::AmpEnvelope& from, const model::AmpEnvelope& to,
                               int levelTenths) noexcept
{
    constexpr int kFull = model::ampenv::kMaxFiniteIndex;
    const auto gain = [&p](int index) {
        return p.settings.mode2000 ? static_cast<float>(model::mode2000::value(index)) / 100.0f
                                   : model::ampenv::velocityGain(index);
    };
    const float wanted = (from.bypass ? 1.0f : gain(from.volume)) * slice::levelGain(levelTenths);
    if (to.bypass || wanted > 1.001f) // past full by more than rounding
        return std::nullopt;
    int best = from.bypass ? kFull : std::clamp(from.volume, 0, kFull);
    for (int i = 1; i <= kFull; ++i) // never 0, which is silent
        if (std::abs(gain(i) - wanted) < std::abs(gain(best) - wanted))
            best = i;
    return best;
}

// TrackSampleLoad::follow: what belonged to the track's slices, on the slices they became (`next`, an exact grid).
void followSlices(edit::CommandGroup& group, const model::Project& project, int scene, int track,
                  std::span<const int> follow, model::SliceSettings& next)
{
    const auto& now = trackOf(project, scene, track).slices;
    const int count = next.gridCount;
    std::vector<bool> given(static_cast<std::size_t>(count), false);
    for (int i = 0; i < static_cast<int>(follow.size()); ++i)
    {
        const int to = follow[static_cast<std::size_t>(i)];
        if (to < 0 || to >= count || given[static_cast<std::size_t>(to)])
            continue;
        given[static_cast<std::size_t>(to)] = true;
        if (const int colour = slice::colourOverride(now, i); colour >= 0)
        {
            next.colours.resize(std::max(next.colours.size(), static_cast<std::size_t>(to) + 1), -1);
            next.colours[static_cast<std::size_t>(to)] = colour;
        }
    }
    next.windowOffset = slice::clampArea(now.windowOffset, count);
    if (now.padOffset)
        next.padOffset = std::clamp(*now.padOffset, 0, std::max(count - base::kPads, 0));
    next.unknown = now.unknown;

    const auto& patterns = project.scenes[static_cast<std::size_t>(scene)].patterns;
    for (int pattern = 0; pattern < base::kPatterns; ++pattern)
        for (const auto& lock : patterns[static_cast<std::size_t>(pattern)].locks)
        {
            if (lock.track != track || lock.slot != model::LockSlot::Slice || ! (lock.value >= 0.0) ||
                lock.value >= static_cast<double>(follow.size()))
                continue;
            const int to = follow[static_cast<std::size_t>(lock.value)];
            if (to < 0 || static_cast<double>(to) == lock.value)
                continue;
            const edit::StepAt at {base::SceneIndex {scene}, base::PatternIndex {pattern}, base::TrackIndex {track}, lock.step};
            group.add(std::make_unique<edit::SetStepLock>(at, lock.slot,
                                                          edit::SetStepLock::Lock {static_cast<double>(to), lock.change},
                                                          edit::Coalesce::No));
        }
}
} // namespace

bool assignTrackSamples(edit::CommandBus& bus, int scene, std::span<const TrackSampleLoad> loads, std::string_view label)
{
    if (scene < 0 || scene >= base::kScenes || loads.empty())
        return false;
    auto group = std::make_unique<edit::CommandGroup>(std::string(label));
    const auto& project = bus.project();
    std::vector<model::SampleRef> added;
    std::array<bool, base::kTracks> used {};
    for (const auto& item : loads)
    {
        const auto& ref = item.sample.ref;
        if (item.track < 0 || item.track >= base::kTracks || ref.id.empty())
            return false;
        auto& seen = used[static_cast<std::size_t>(item.track)];
        if (seen)
            return false;
        seen = true;
        if (! project.sample(ref.id) && std::none_of(added.begin(), added.end(), [&](const auto& r) { return r.id == ref.id; }))
            added.push_back(ref);
    }
    if (! added.empty())
    {
        auto pool = project.samples;
        pool.insert(pool.end(), added.begin(), added.end());
        group->add(edit::makeSetValue(label, appendedPool(project, added), std::move(pool), edit::Coalesce::No));
    }
    for (const auto& item : loads)
    {
        const auto& load = item.sample;
        const int t = item.track;
        const auto& now = trackOf(project, scene, t);
        if (item.slices || load.resetSlices)
        {
            auto slices = item.slices.value_or(model::SliceSettings {});
            if (! item.follow.empty())
                followSlices(*group, project, scene, t, item.follow, slices);
            if (slices != now.slices)
                group->add(edit::makeSetValue(label, sliceValue(scene, t), std::move(slices), edit::Coalesce::No));
        }
        auto next = loadedPlayback(now, load);
        if (next != now.playback || project.sample(load.ref.id) == nullptr)
            group->add(edit::makeSetValue(label, playbackValue(scene, t), std::move(next), edit::Coalesce::No));
    }
    return ! group->empty() && bus.execute(std::move(group));
}

bool assignSample(edit::CommandBus& bus, int scene, int track, const SampleLoad& load)
{
    const TrackSampleLoad item {track & (base::kTracks - 1), load, {}};
    return assignTrackSamples(bus, scene & (base::kScenes - 1), {&item, 1}, "LOAD SAMPLE");
}

static std::unique_ptr<edit::Command> deckValue(int scene, int track, model::DeckTrack deck, std::string_view label,
                                                std::uint64_t control)
{
    const edit::ExchangeSlot<model::DeckTrack> value {
        [](model::Project& project, const edit::StructuralChange& where) noexcept -> model::DeckTrack& {
            return slots::trackOf(project, where).deck;
        },
        slots::trackChange(edit::Structure::DeckSong, scene, track)};
    return edit::makeSetValue(label, value, std::move(deck), control != 0 ? edit::Coalesce::Yes : edit::Coalesce::No,
                              control);
}

bool setDeck(edit::CommandBus& bus, int scene, int track, model::DeckTrack deck, std::string_view label,
             std::uint64_t control)
{
    scene &= base::kScenes - 1;
    track &= base::kTracks - 1;
    const auto& now = trackOf(bus.project(), scene, track);
    if (now.type != model::TrackType::Deck || now.deck == deck)
        return false;
    return bus.execute(deckValue(scene, track, std::move(deck), label, control));
}

bool assignSong(edit::CommandBus& bus, int scene, int track, const model::SampleRef& song,
                const model::DeckTrack& cues)
{
    scene &= base::kScenes - 1;
    track &= base::kTracks - 1;
    const auto& p = bus.project();
    const auto& now = trackOf(p, scene, track);
    if (now.type != model::TrackType::Deck)
        return false;
    const auto* known = p.sample(song.id);
    const auto* before = known != nullptr ? bus.adoptedFrom(*known) : nullptr; // a save has copied that file into the project
    const bool isNew = ! song.id.empty() && known == nullptr,
               moved = known != nullptr && known->path != song.path && (before == nullptr || *before != song.path);
    if (now.deck.song == song.id && ! moved)
        return false;
    constexpr std::string_view label = "LOAD SONG";
    auto group = std::make_unique<edit::CommandGroup>(std::string(label));
    if (isNew || moved)
    {
        auto pool = p.samples;
        if (isNew)
            pool.push_back(song);
        else
            std::ranges::find(pool, song.id, &model::SampleRef::id)->path = song.path;
        auto slot = samplePoolValue();
        slot.where.kind = edit::Structure::SamplePoolAppend; // no SAMPLE track names a song's id
        group->add(edit::makeSetValue(label, slot, std::move(pool), edit::Coalesce::No));
    }
    if (now.deck.song != song.id)
    {
        auto deck = now.deck;
        deck.song = song.id;
        deck.cue = cues.cue;
        deck.hotCues = cues.hotCues;
        group->add(deckValue(scene, track, std::move(deck), label, 0));
    }
    return bus.execute(std::move(group));
}

static bool assignRegion(edit::CommandBus& bus, int scene, int track, const SampleLoad& load, std::int64_t start,
                         std::int64_t sourceFrames, std::int64_t length, bool stretch)
{
    if (load.ref.id.empty() || start < 0 || sourceFrames <= start || load.frames <= 0 ||
        length <= 0 || length > sourceFrames - start || load.frames < length)
        return false;
    scene &= base::kScenes - 1;
    track &= base::kTracks - 1;
    const auto& p = bus.project();
    const auto& now = trackOf(p, scene, track);
    const auto end = start + length;
    const char* label = stretch ? "PAUL STRETCH SAMPLE" : "TRIM SAMPLE";
    const double ratio = static_cast<double>(load.frames) / static_cast<double>(length);
    const auto scaled = [&](std::int64_t frame) {
        const auto relative = std::clamp(frame, start, end - 1) - start;
        return static_cast<std::int64_t>(std::llround(static_cast<double>(relative) * ratio));
    };
    auto group = std::make_unique<edit::CommandGroup>(label);
    if (p.sample(load.ref.id) == nullptr)
    {
        auto pool = p.samples;
        pool.push_back(load.ref);
        group->add(edit::makeSetValue(label, appendedPool(p, {&load.ref, 1}), std::move(pool), edit::Coalesce::No));
    }
    auto playback = now.playback;
    playback.sample = load.ref.id;
    playback.start = 0;
    playback.length = load.frames;
    playback.loopStart = scaled(now.playback.loopStart);
    if (stretch)
    {
        playback.stretch = model::StretchMode::Off;
        playback.sourceBpm = 0; // use the new file's own tempo when sync is enabled again
    }
    group->add(edit::makeSetValue(label, playbackValue(scene, track), std::move(playback), edit::Coalesce::No));

    auto slices = now.slices;
    const auto points = slice::slicePoints(slices, sourceFrames);
    int first = -1, count = 0;
    if (stretch && start == 0 && length == sourceFrames)
    {
        // The entire grid survives. Keep the grid IDs of moved points and the tags of added ones.
        slices.gridStart = scaled(slices.gridStart);
        const int grid = slice::gridCountOf(slices);
        slices.grids.clear();
        for (int i = 0; i < points.count; ++i)
        {
            const auto& point = points.point[static_cast<std::size_t>(i)];
            if (point.grid >= 0 && ! point.moved)
                continue;
            const auto frame = scaled(point.frame);
            if (point.grid < 0 || frame != slices.gridStart + slice::gridFrame(point.grid, grid, load.frames - slices.gridStart))
                slices.grids.insert(slices.grids.end(), {point.grid < 0 ? slice::kAddedTag : point.grid, frame});
        }
        first = 0;
        count = points.count;
    }
    else
    {
        slices.gridCount = 1;
        slices.gridStart = 0;
        slices.grids.clear();
        slices.colours.clear();
        slices.sounds.clear();
        for (int i = 0; i < points.count; ++i)
        {
            if (points.end(i) <= start || points.start(i) >= end)
                continue;
            const auto offset = scaled(points.start(i));
            if (count++ == 0)
            {
                first = i;
                slices.gridStart = offset;
            }
            else
                slices.grids.insert(slices.grids.end(), {slice::kAddedTag, offset});
            if (const int colour = slice::colourOverride(now.slices, i); colour >= 0)
            {
                slices.colours.resize(static_cast<std::size_t>(count), -1);
                slices.colours.back() = colour;
            }
            if (static_cast<std::size_t>(i) < now.slices.sounds.size() &&
                now.slices.sounds[static_cast<std::size_t>(i)] != model::SliceSound {})
            {
                slices.sounds.resize(static_cast<std::size_t>(count));
                slices.sounds.back() = now.slices.sounds[static_cast<std::size_t>(i)];
            }
        }
        if (slices.padOffset)
            *slices.padOffset = std::clamp(*slices.padOffset - std::max(first, 0), 0, std::max(count - base::kPads, 0));
        else if (count > 0)
            slices.windowOffset = slice::clampArea(std::max(slices.windowOffset * base::kPads - first, 0) / base::kPads, count);
        else
            slices.windowOffset = 0;
    }
    group->add(edit::makeSetValue(label, sliceValue(scene, track), std::move(slices), edit::Coalesce::No));

    const auto& patterns = p.scenes[static_cast<std::size_t>(scene)].patterns;
    for (int pattern = 0; pattern < base::kPatterns; ++pattern)
    {
        for (const auto& lock : patterns[static_cast<std::size_t>(pattern)].locks)
        {
            if (lock.track != track || ! std::isfinite(lock.value))
                continue;
            double value = lock.value;
            bool remove = false;
            switch (lock.slot)
            {
                case model::LockSlot::Start:
                case model::LockSlot::LoopStart:
                    remove = value >= static_cast<double>(end);
                    value = std::max(value - static_cast<double>(start), 0.0) * ratio;
                    break;
                case model::LockSlot::Length:
                    if (! stretch || value < static_cast<double>(model::playback::kWholeSample))
                        value = std::clamp(value * ratio, 0.0, static_cast<double>(load.frames));
                    break;
                case model::LockSlot::Slice:
                    if (first >= 0 && count > 0 && value >= 0.0)
                        value = std::clamp(value - first, 0.0, static_cast<double>(count - 1));
                    break;
                default: continue;
            }
            if (remove || value != lock.value)
            {
                const edit::StepAt at {base::SceneIndex {scene}, base::PatternIndex {pattern}, base::TrackIndex {track}, lock.step};
                std::optional<edit::SetStepLock::Lock> replacement;
                if (! remove)
                    replacement = edit::SetStepLock::Lock {value, lock.change};
                group->add(std::make_unique<edit::SetStepLock>(at, lock.slot, replacement, edit::Coalesce::No));
            }
        }
    }
    return bus.execute(std::move(group));
}

bool levelFits(const model::Project& p, int scene, int from, int to, int levelTenths) noexcept
{
    const auto& source = trackOf(p, scene, from).ampEnv;
    const auto& target = trackOf(p, scene, to).ampEnv;
    // A bypassed envelope plays at full level: right for a slice that does too.
    return velocityFor(p, source, target, levelTenths) ||
           (levelTenths == 0 && (source.bypass || source.volume >= model::ampenv::kMaxFiniteIndex));
}

bool sendRegions(edit::CommandBus& bus, int scene, int from, std::span<const RegionSend> sends, std::string_view label)
{
    if (scene < 0 || scene >= base::kScenes || from < 0 || from >= base::kTracks)
        return false;
    const auto& source = trackOf(bus.project(), scene, from);
    if (source.type != model::TrackType::Sample || source.playback.sample.empty())
        return false;
    auto group = std::make_unique<edit::CommandGroup>(std::string(label));
    for (const auto& send : sends)
    {
        if (send.track < 0 || send.track >= base::kTracks || send.track == from || send.start < 0 || send.length < 1)
            return false;
        const auto& now = trackOf(bus.project(), scene, send.track);
        if (now.type != model::TrackType::Sample)
            return false;
        auto next = source.playback;
        next.start = next.loopStart = send.start;
        next.length = send.length;
        next.loop = false;
        next.bypass = now.playback.bypass;
        next.unknown = now.playback.unknown;
        if (send.sound)
        {
            next.reverse = next.reverse != send.sound->reverse;
            next.pitchCents = std::clamp(next.pitchCents + send.sound->pitchCents, -base::kSlicePitchCents, base::kSlicePitchCents);
            auto velocity = velocityFor(bus.project(), source.ampEnv, now.ampEnv, send.sound->levelTenths);
            if (! velocity)
                velocity = velocityFor(bus.project(), source.ampEnv, now.ampEnv, 0);
            if (velocity && *velocity != now.ampEnv.volume)
                group->add(std::make_unique<edit::SetParam>(
                    params::ParamId::EnvVelocity,
                    base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {send.track}), *velocity));
        }
        if (now.slices != model::SliceSettings {})
            group->add(edit::makeSetValue(label, sliceValue(scene, send.track), model::SliceSettings {}, edit::Coalesce::No));
        if (next != now.playback)
            group->add(edit::makeSetValue(label, playbackValue(scene, send.track), std::move(next), edit::Coalesce::No));
    }
    return ! sends.empty() && (group->empty() || bus.execute(std::move(group)));
}

bool assignTrimmedSample(edit::CommandBus& bus, int scene, int track, const SampleLoad& load, std::int64_t start,
                         std::int64_t sourceFrames)
{
    return assignRegion(bus, scene, track, load, start, sourceFrames, load.frames, false);
}

bool assignStretchedSample(edit::CommandBus& bus, int scene, int track, const SampleLoad& load, std::int64_t start,
                           std::int64_t length, std::int64_t sourceFrames)
{
    return assignRegion(bus, scene, track, load, start, sourceFrames, length, true);
}

bool unloadSample(edit::CommandBus& bus, int scene, int track)
{
    const auto& now = trackOf(bus.project(), scene, track).playback;
    if (now.sample.empty())
        return false;
    model::Playback next = now;
    next.sample.clear();
    next.sourceBpm = 0.0;
    bus.execute(edit::makeSetValue("UNLOAD SAMPLE", playbackValue(scene, track), std::move(next), edit::Coalesce::No));
    return true;
}

bool setSampleBpm(edit::CommandBus& bus, int scene, int track, double bpm)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks || ! std::isfinite(bpm) ||
        (bpm != 0.0 && (bpm < 20.0 || bpm > 300.0)))
        return false;
    const auto& current = trackOf(bus.project(), scene, track);
    if (current.type != model::TrackType::Sample || current.playback.sample.empty())
        return false;
    using params::ParamId;
    const auto scope = base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track});
    const auto stretch = current.playback.stretch;
    if (bpm == 0.0 || stretch == model::StretchMode::Resample || model::usesMasterTempo(stretch))
    {
        const auto coalesce = bpm == 0.0 ? edit::Coalesce::No : edit::Coalesce::Yes;
        return bpm != current.playback.sourceBpm &&
               bus.execute(std::make_unique<edit::SetParam>(ParamId::PlaybackSourceBpm, scope, bpm, coalesce));
    }
    auto group = std::make_unique<edit::CommandGroup>("SOURCE BPM", edit::Coalesce::Yes);
    if (bpm != current.playback.sourceBpm)
        group->add(std::make_unique<edit::SetParam>(ParamId::PlaybackSourceBpm, scope, bpm));
    group->add(std::make_unique<edit::SetParam>(ParamId::PlaybackStretch, scope,
                                                static_cast<int>(model::StretchMode::MasterTempo)));
    return bus.execute(std::move(group));
}

bool restoreSample(edit::CommandBus& bus, int scene, int track, const model::Playback& playback,
                   const model::SliceSettings& slices, std::string_view label)
{
    const auto& now = trackOf(bus.project(), scene, track);
    if (now.playback == playback && now.slices == slices)
        return false;
    auto group = std::make_unique<edit::CommandGroup>(std::string(label));
    if (now.slices != slices)
        group->add(edit::makeSetValue(label, sliceValue(scene, track), slices, edit::Coalesce::No));
    if (now.playback != playback)
        group->add(edit::makeSetValue(label, playbackValue(scene, track), playback, edit::Coalesce::No));
    bus.execute(std::move(group));
    return true;
}
} // namespace domain
