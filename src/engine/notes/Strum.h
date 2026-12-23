// Delayed attacks have the trigger's release owner. No pointer into a pattern, scene
// or live lock bank may survive the block that supplied the trigger.
#pragma once
#include "engine/notes/NoteEvent.h"
#include "engine/notes/OwnNotes.h"
#include "model/Enums.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace engine::notes
{
// Compact sparse NOTE slots and sort their active pitches with bounded work.
// The prefix before the returned iterator contains at most eight keys.
inline auto orderedKeys(std::array<int, base::kMidiNotesPerStep>& keys) noexcept
{
    auto end = keys.begin();
    for (const int key : keys)
    {
        if (key < 0)
            continue;
        auto insert = end++;
        while (insert != keys.begin() && insert[-1] > key)
        {
            *insert = insert[-1];
            --insert;
        }
        *insert = key;
    }
    return end;
}

struct Preview
{
    std::array<std::uint8_t, base::kMidiNotesPerStep> pitches{};
    std::uint8_t scene = 0, track = 0, count = 0, velocity = 100;
    std::int8_t strum = 0;
    model::TrackType type = model::TrackType::Plugin;
    float length = 1.0f;
    // A touch lift lets a short tap finish its timed audition. An empty preview stops immediately.
    enum class Gate : std::uint8_t { Timed, Hold, Lift };
    Gate gate = Gate::Timed;
};

struct Attack
{
    std::array<int, base::kMidiNotesPerStep> keys{-1, -1, -1, -1, -1, -1, -1, -1};
    int strum = 0;
    int velocity = 0;
    int length = 0;
    OwnNotes own {}; // by the place in keys
};

class AttackSource
{
public:
    virtual ~AttackSource() = default;
    virtual Attack attack(const NoteEvent&, int scene, model::TrackType, double bpm) const noexcept = 0;
};

inline int attackDelay(int strum, int i, int count, double rate) noexcept
{
    if (count < 2)
        return 0;
    const int ticks = std::clamp(strum, -model::kMaxStrum, model::kMaxStrum);
    return static_cast<int>(std::lround(rate * model::kStrumStepMs * std::abs(ticks) * i / (1000.0 * (count - 1))));
}

class Strum
{
public:
    // Bound the number of overlapping sweeps independently of the per-block event count.
    static constexpr int kGroups = 64;
    void reset() noexcept { size_ = 0; }
    bool empty() const noexcept { return size_ == 0; }

    void cancel(int track, int id = kNoNote) noexcept
    {
        for (int i = size_ - 1; i >= 0; --i)
        {
            const auto& e = groups_[index(i)].event;
            if (e.track == track && (id == kNoNote || e.noteId == id))
                remove(i);
        }
    }

    void begin(NoteEvent& e, Attack a, double rate) noexcept
    {
        if (! a.strum || size_ == kGroups)
            return;
        const auto slots = a.keys;
        const auto end = orderedKeys(a.keys);
        const auto count = static_cast<int>(end - a.keys.begin());
        if (count < 2)
            return;
        if (a.strum < 0)
            std::reverse(a.keys.begin(), end);
        auto& g = groups_[index(size_++)];
        g.event = e;
        g.event.locks = nullptr;
        g.event.pad = -1;
        g.event.chordMember = true;
        g.event.velocity = static_cast<std::uint8_t>(a.velocity);
        g.keys = a.keys;
        g.velocities.fill(g.event.velocity);
        g.lengths.fill(a.length);
        for (int i = 0; a.own.any && i < count; ++i) // a note's own values go with its key
        {
            const auto slot =
                static_cast<std::size_t>(std::find(slots.begin(), slots.end(), g.keys[index(i)]) - slots.begin());
            g.velocities[index(i)] = static_cast<std::uint8_t>(a.own.velocity(slot, a.velocity));
            if (const int own = a.own.lengths[slot]; own != 0 && (a.length == 0 || own < a.length))
                g.lengths[index(i)] = own;
        }
        e.memberVelocity = g.velocities[0];
        e.memberLength = g.lengths[0];
        g.next = 1;
        g.count = count;
        g.start = e.frame;
        for (int i = 1; i < count; ++i)
            g.delay[index(i)] = attackDelay(a.strum, i, count, rate);
        e.absoluteNote = static_cast<std::int8_t>(g.keys[0]);
    }

    template <class Send> void until(int frame, Send send) noexcept
    {
        while (size_)
        {
            int first = -1;
            int at = frame;
            for (int i = 0; i < size_; ++i)
            {
                const auto& g = groups_[index(i)];
                const int due = g.start + g.delay[index(g.next)];
                if (due < at)
                {
                    at = due;
                    first = i;
                }
            }
            if (first < 0)
                return;
            auto& g = groups_[index(first)];
            auto e = g.event;
            e.frame = static_cast<std::uint8_t>(at);
            e.absoluteNote = static_cast<std::int8_t>(g.keys[index(g.next)]);
            e.velocity = g.velocities[index(g.next)];
            e.memberLength = g.lengths[index(g.next)];
            if (e.gateFrames > 0)
                e.gateFrames = std::max(1, e.gateFrames - g.delay[index(g.next)]);
            send(e);
            if (++g.next == g.count)
                remove(first);
        }
    }

    void advance(int frames) noexcept
    {
        for (int i = 0; i < size_; ++i)
            groups_[index(i)].start -= frames;
    }

private:
    struct Group
    {
        NoteEvent event;
        std::array<int, base::kMidiNotesPerStep> keys{}, delay{}, lengths{};
        std::array<std::uint8_t, base::kMidiNotesPerStep> velocities{};
        int start = 0, next = 0, count = 0;
    };
    static constexpr std::size_t index(int i) noexcept { return static_cast<std::size_t>(i); }
    void remove(int i) noexcept { groups_[index(i)] = groups_[index(--size_)]; }
    std::array<Group, kGroups> groups_{};
    int size_ = 0;
};
} // namespace engine::notes
