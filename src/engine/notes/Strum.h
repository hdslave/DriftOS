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

    // The trigger's notes that start later wait here: a strummed chord's, spread evenly by pitch (after the one delay
    // they may all have), or the notes with starts of their own (OwnNotes::delays), whose attack has no strum.
    void begin(NoteEvent& e, Attack a, double rate) noexcept
    {
        if ((! a.strum && ! a.own.delayed) || size_ == kGroups)
            return;
        const auto slots = a.keys;
        const auto end = orderedKeys(a.keys);
        const auto count = static_cast<int>(end - a.keys.begin());
        const bool timed = ! a.strum || count < 2;
        const auto slotOf = [&slots](int key) {
            return static_cast<std::size_t>(std::find(slots.begin(), slots.end(), key) - slots.begin());
        };
        const auto startOf = [&](int key) { return a.own.delays[slotOf(key)]; };
        int last = 0; // the last note's delay
        if (timed)
        {
            for (auto it = a.keys.begin(); it != end; ++it) // the first to sound first, by pitch where equal
                for (auto at = it; at != a.keys.begin() && startOf(at[-1]) > startOf(*at); --at)
                    std::swap(at[-1], *at);
            last = count > 0 ? startOf(end[-1]) : 0;
            if (last == 0)
                return; // they start together
        }
        else if (a.strum < 0)
            std::reverse(a.keys.begin(), end);
        auto& g = groups_[index(size_++)];
        g.event = e;
        g.event.locks = nullptr;
        g.event.pad = -1;
        g.event.chordMember = true;
        g.event.velocity = static_cast<std::uint8_t>(a.velocity);
        g.keys = a.keys;
        g.velocities.fill(g.event.velocity);
        // The trigger's gate covers the last note: a PLUGIN track's note without a length of its own ends before that.
        g.lengths.fill(timed && a.length == 0 && e.gateFrames > last ? e.gateFrames - last : a.length);
        for (int i = 0; a.own.any && i < count; ++i) // a note's own values go with its key
        {
            const auto slot = slotOf(g.keys[index(i)]);
            g.velocities[index(i)] = static_cast<std::uint8_t>(a.own.velocity(slot, a.velocity));
            if (const int own = a.own.lengths[slot];
                own != 0 && (g.lengths[index(i)] == 0 || own < g.lengths[index(i)]))
                g.lengths[index(i)] = own;
        }
        g.count = count;
        g.start = e.frame;
        for (int i = 0; i < count; ++i)
            g.delay[index(i)] = startOf(g.keys[index(i)]) + (timed ? 0 : attackDelay(a.strum, i, count, rate));
        g.next = g.delay[0] > 0 ? 0 : 1;
        if (g.next == 0)
        {
            e.notesLater = true;
            return;
        }
        e.memberVelocity = g.velocities[0];
        e.memberLength = g.lengths[0];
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
