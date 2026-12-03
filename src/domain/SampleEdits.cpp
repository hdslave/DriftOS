#include "domain/SampleEdits.h"

#include "domain/ModelSlots.h"
#include "domain/SliceEdits.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"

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
} // namespace

bool assignSample(edit::CommandBus& bus, int scene, int track, const SampleLoad& load)
{
    if (load.ref.id.empty())
        return false;
    const auto& p = bus.project();
    const auto& now = trackOf(p, scene, track);
    model::Playback next = now.playback;
    next.sample = load.ref.id;
    const std::int64_t frames = std::max<std::int64_t>(0, load.frames);
    if (load.keepRegion)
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
    const bool known = p.sample(load.ref.id) != nullptr;
    const bool slicesDefault = now.slices == model::SliceSettings {};
    if (known && next == now.playback && (! load.resetSlices || slicesDefault))
        return false;
    auto group = std::make_unique<edit::CommandGroup>("LOAD SAMPLE");
    if (! known)
    {
        auto pool = p.samples;
        pool.push_back(load.ref);
        group->add(edit::makeSetValue("LOAD SAMPLE", samplePoolValue(), std::move(pool), edit::Coalesce::No));
    }
    if (load.resetSlices && ! slicesDefault)
        group->add(edit::makeSetValue("LOAD SAMPLE", sliceValue(scene, track), model::SliceSettings {}, edit::Coalesce::No));
    group->add(edit::makeSetValue("LOAD SAMPLE", playbackValue(scene, track), std::move(next), edit::Coalesce::No));
    bus.execute(std::move(group));
    return true;
}

bool assignTrimmedSample(edit::CommandBus& bus, int scene, int track, const SampleLoad& load, std::int64_t start,
                         std::int64_t sourceFrames)
{
    if (load.ref.id.empty() || start < 0 || sourceFrames <= start || load.frames <= 0 ||
        load.frames > sourceFrames - start)
        return false;
    scene &= base::kScenes - 1;
    track &= base::kTracks - 1;
    const auto& p = bus.project();
    const auto& now = trackOf(p, scene, track);
    const auto end = start + load.frames;
    auto group = std::make_unique<edit::CommandGroup>("TRIM SAMPLE");
    if (p.sample(load.ref.id) == nullptr)
    {
        auto pool = p.samples;
        pool.push_back(load.ref);
        group->add(edit::makeSetValue("TRIM SAMPLE", samplePoolValue(), std::move(pool), edit::Coalesce::No));
    }
    auto playback = now.playback;
    playback.sample = load.ref.id;
    playback.start = 0;
    playback.length = load.frames;
    playback.loopStart = std::clamp<std::int64_t>(now.playback.loopStart - start, 0, load.frames - 1);
    group->add(edit::makeSetValue("TRIM SAMPLE", playbackValue(scene, track), std::move(playback), edit::Coalesce::No));

    auto slices = now.slices;
    const auto points = slice::slicePoints(slices, sourceFrames);
    slices.gridCount = 1;
    slices.gridStart = 0;
    slices.grids.clear();
    int first = -1, count = 0;
    for (int i = 0; i < points.count; ++i)
    {
        if (points.end(i) <= start || points.start(i) >= end)
            continue;
        const auto offset = std::max<std::int64_t>(points.start(i) - start, 0);
        if (count++ == 0)
        {
            first = i;
            slices.gridStart = offset;
        }
        else
            slices.grids.insert(slices.grids.end(), {slice::kAddedTag, offset});
    }
    if (slices.padOffset)
        *slices.padOffset = std::clamp(*slices.padOffset - std::max(first, 0), 0, std::max(count - base::kPads, 0));
    else if (count > 0)
        slices.windowOffset = slice::clampArea(std::max(slices.windowOffset * base::kPads - first, 0) / base::kPads, count);
    else
        slices.windowOffset = 0;
    group->add(edit::makeSetValue("TRIM SAMPLE", sliceValue(scene, track), std::move(slices), edit::Coalesce::No));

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
                    value = std::max(value - static_cast<double>(start), 0.0);
                    break;
                case model::LockSlot::Length:
                    value = std::clamp(value, 0.0, static_cast<double>(load.frames));
                    break;
                case model::LockSlot::Slice:
                    if (first >= 0 && value >= 0.0)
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

bool unloadSample(edit::CommandBus& bus, int scene, int track)
{
    const auto& now = trackOf(bus.project(), scene, track).playback;
    if (now.sample.empty())
        return false;
    model::Playback next = now;
    next.sample.clear();
    bus.execute(edit::makeSetValue("UNLOAD SAMPLE", playbackValue(scene, track), std::move(next), edit::Coalesce::No));
    return true;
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
