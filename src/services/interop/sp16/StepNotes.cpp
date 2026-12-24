#include "services/interop/sp16/StepNotes.h"

#include "params/Params.h"
#include "services/interop/sp16/StepMatrix.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <utility>

namespace services::interop::sp16
{
namespace
{
using model::LockSlot;

constexpr int kQuarters = 4;                  // LENGTH in the stock file: quarters of a step
constexpr int kNoteBits = 8, kLengthBits = 9; // −128…127 (NOTE2–NOTE4 are semitones from NOTE), 0–256
constexpr std::int64_t kPlaces = std::int64_t {base::kScenes} * base::kPatterns * base::kTracks * kStepCount;

bool midiTrack(const model::Track& t) noexcept
{
    return t.type == model::TrackType::Midi || t.type == model::TrackType::As1;
}

bool beyondStock(const model::StepLock& lock) noexcept
{
    return model::ownNoteSlot(lock.slot) || model::programSlot(lock.slot) || exactLength(lock) ||
           (lock.slot >= LockSlot::Note5 && lock.slot <= LockSlot::Strum);
}

// What the stock file says about a step's notes: whether it has a trigger, NOTE–NOTE4 and, in the lowest bits, LENGTH.
std::int64_t markOf(const model::Scene& scene, const model::Pattern& pattern, int step, int track)
{
    const auto t = static_cast<std::size_t>(track);
    const auto& midi = scene.tracks[t].midi;
    const auto value = [&](LockSlot slot, double own) {
        const auto* lock = pattern.lock(step, track, slot);
        return lock != nullptr ? lock->value : own;
    };
    const auto bits = [](double v, int count)
    { return std::int64_t{std::clamp(std::lround(v), 0L, (1L << count) - 1)}; };
    constexpr LockSlot kNotes[] = {LockSlot::MidiNote, LockSlot::Note2, LockSlot::Note3, LockSlot::Note4};
    std::int64_t mark = pattern.cells[t][static_cast<std::size_t>(step)].empty() ? 0 : 1;
    for (std::size_t i = 0; i < std::size(kNotes); ++i)
        mark = mark << kNoteBits | bits(value(kNotes[i], midi.notes[i]) + (1 << (kNoteBits - 1)), kNoteBits);
    return mark << kLengthBits | bits(value(LockSlot::MidiLength, midi.length) * kQuarters, kLengthBits);
}
} // namespace

bool stepLength(LockSlot s) noexcept
{
    return s == LockSlot::MidiLength || (s >= LockSlot::NoteLen1 && s <= LockSlot::NoteLen8);
}

bool exactLength(const model::StepLock& lock) noexcept
{
    const double quarters = lock.value * kQuarters;
    return lock.slot == LockSlot::MidiLength && (quarters < 1.0 || quarters != std::round(quarters));
}

store::cbor::Array noteSteps(const model::Project& extras, const model::Project& stock)
{
    store::cbor::Array out;
    for (std::size_t s = 0; s < extras.scenes.size(); ++s)
        for (std::size_t p = 0; p < extras.scenes[s].patterns.size(); ++p)
        {
            std::int64_t last = -1;
            for (const auto& lock : extras.scenes[s].patterns[p].locks) // sorted by step and track
            {
                if (lock.step >= kStepCount || lock.track >= base::kTracks || ! beyondStock(lock) ||
                    ! midiTrack(stock.scenes[s].tracks[lock.track]))
                    continue;
                const auto pattern = static_cast<std::int64_t>(s * extras.scenes[s].patterns.size() + p);
                const auto place = (pattern * base::kTracks + lock.track) * kStepCount + lock.step;
                if (std::exchange(last, place) == place)
                    continue;
                out.emplace_back(place);
                out.emplace_back(markOf(stock.scenes[s], stock.scenes[s].patterns[p], lock.step, lock.track));
            }
        }
    return out;
}

int restoreNoteSteps(const store::cbor::Value& steps, const model::Project& extras, model::Project& project)
{
    int restored = 0;
    const auto& list = steps.asArray();
    for (std::size_t i = 0; i + 1 < list.size(); i += 2)
    {
        const auto place = list[i].asInt();
        if (! list[i].isInt() || ! list[i + 1].isInt() || place < 0 || place >= kPlaces)
            continue;
        const int step = static_cast<int>(place % kStepCount);
        const int track = static_cast<int>(place / kStepCount % base::kTracks);
        const auto pattern = static_cast<std::size_t>(place / kStepCount / base::kTracks);
        auto& scene = project.scenes[pattern / base::kPatterns];
        auto& to = scene.patterns[pattern % base::kPatterns];
        if (! midiTrack(scene.tracks[static_cast<std::size_t>(track)]))
            continue;
        const auto was = list[i + 1].asInt(), now = markOf(scene, to, step, track);
        if (was >> kLengthBits != now >> kLengthBits)
            continue;
        bool any = false;
        const auto& from = extras.scenes[pattern / base::kPatterns].patterns[pattern % base::kPatterns].locks;
        const auto before = [&](const model::StepLock& lock) {
            return lock.step != step ? lock.step < step : lock.track < track;
        };
        for (auto it = std::ranges::partition_point(from, before);
             it != from.end() && it->step == step && it->track == track; ++it)
        {
            auto lock = *it;
            if (! beyondStock(lock) || (stepLength(lock.slot) && was != now))
                continue;
            lock.value = params::clampLock(lock.slot, lock.value);
            to.setLock(lock);
            any = true;
        }
        restored += any ? 1 : 0;
    }
    return restored;
}
} // namespace services::interop::sp16
