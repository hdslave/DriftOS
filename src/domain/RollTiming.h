// Session-local timing before APPLY. Only the affected cells and their locks are restored.
// A later recording or edit on one of those cells must never be overwritten by ORIGINAL.
#pragma once
#include "model/Pattern.h"
#include "base/StepMask.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace domain
{
struct RollTiming
{
    struct Row
    {
        model::StepCell cell;
        std::vector<model::StepLock> locks;
        friend bool operator==(const Row&, const Row&) = default;
    };
    struct Change
    {
        int step;
        Row original, applied;
    };
    std::vector<Change> changes;
    int length = 0;
    using Rows = std::array<Row, base::kStepsPerPattern>;

    static Rows read(const model::Pattern& p, int track)
    {
        Rows rows {};
        for (std::size_t i = 0; i < rows.size(); ++i)
            rows[i].cell = p.cells[static_cast<std::size_t>(track)][i];
        for (const auto& lock : p.locks)
            if (lock.track == track && lock.step < rows.size())
                rows[lock.step].locks.push_back(lock);
        return rows;
    }

    // Work in 48ths of a step. An occupied destination is never replaced, including automation on rests.
    // Prefer the existing cell whenever microtiming can express the new start.
    static int snap(Rows& rows, int span, base::StepMask steps, int ticks, int swing)
    {
        const int grid = std::clamp(ticks, 5, 1920) * 48 / 120;
        swing = std::clamp(swing, -50, 50);
        base::StepMask moved;
        int skipped = 0;
        for (int s = 0; s < span; ++s)
        {
            const auto i = static_cast<std::size_t>(s);
            auto& row = rows[i];
            if (!steps[i] || moved[i] || row.cell.empty() || row.cell.trig == model::Trig::Param)
                continue;
            const auto offset = [](const auto& l) { return l.slot == model::LockSlot::Offset; };
            const auto it = std::find_if(row.locks.begin(), row.locks.end(), offset);
            const int before = it == row.locks.end() ? row.cell.offset : static_cast<int>(std::lround(it->value));
            const int start = s * 48 + before;
            const int line = (std::max(0, start) + grid / 2) / grid;
            int target = line * grid + (line % 2 ? static_cast<int>(std::lround(swing * grid / 200.0)) : 0);
            if (target >= span * 48)
                target = 0;
            if (target == start)
                continue;
            const int dest = std::abs(target - s * 48) < 48 ? s : (target + 24) / 48;
            const auto d = static_cast<std::size_t>(std::min(dest, span - 1));
            if (d != i && (!rows[d].cell.empty() || !rows[d].locks.empty()))
            {
                ++skipped;
                continue;
            }
            std::erase_if(row.locks, offset);
            row.cell.offset = static_cast<std::int8_t>(target - static_cast<int>(d) * 48);
            if (d != i)
            {
                for (auto& lock : row.locks)
                    lock.step = static_cast<std::uint8_t>(d);
                std::swap(rows[d], row);
                moved.set(d);
            }
        }
        return skipped;
    }

    // grid == 0 restores the take. Repeated APPLY starts from the take rather than the previous grid.
    bool edit(model::Pattern& p, int track, int span, base::StepMask steps, int grid, int swing, int& skipped)
    {
        skipped = 0;
        if (track < 0 || track >= base::kTracks || span < 1 || span > base::kStepsPerPattern)
            return false;
        base::StepMask projected;
        bool movedNotes = false;
        for (auto& note : p.midiNotes)
        {
            if (note.track != track || !note.valid() || note.start >= span * model::MidiNote::ticks)
                continue;
            const int from = note.step(span);
            projected.set(from);
            if (!steps[from])
                continue;
            const int raw = note.original >= 0 && note.original < span * 120 ? note.original : note.start;
            int dest = raw;
            if (grid > 0)
            {
                const int line = (raw + grid / 2) / grid;
                dest = line * grid + (line % 2 ? static_cast<int>(std::lround(swing * grid / 200.0)) : 0);
                if (dest >= span * 120)
                    dest = 0;
            }
            if (note.start == dest)
                continue;
            note.original = raw;
            note.start = dest;
            note.followSwing = false;
            projected.set(note.step(span));
            movedNotes = true;
        }
        if (projected.any())
        {
            if (movedNotes)
                for (int step = 0; step < span; ++step)
                    if (projected[step])
                        p.projectNotes(track, step);
            steps &= ~projected;
        }
        const auto current = read(p, track);
        auto original = current;
        if (length != span || std::any_of(changes.begin(), changes.end(), [&](const Change& c) {
                return current[static_cast<std::size_t>(c.step)] != c.applied;
            }))
            changes.clear();
        for (const auto& c : changes)
            original[static_cast<std::size_t>(c.step)] = c.original;
        auto next = original;
        if (grid > 0)
            skipped = snap(next, span, steps, grid, swing);
        changes.clear();
        length = span;
        base::StepMask changed;
        for (int s = 0; s < span; ++s)
        {
            const auto i = static_cast<std::size_t>(s);
            if (next[i] != original[i])
                changes.push_back({s, original[i], next[i]});
            if (next[i] != current[i])
                changed.set(i);
        }
        if (changed.none())
            return movedNotes;
        std::erase_if(p.locks, [&](const auto& l) {
            return l.track == track && l.step < changed.size() && changed[l.step];
        });
        for (std::size_t i = 0; i < next.size(); ++i)
            if (changed[i])
            {
                p.cells[static_cast<std::size_t>(track)][i] = next[i].cell;
                p.locks.insert(p.locks.end(), next[i].locks.begin(), next[i].locks.end());
            }
        std::sort(p.locks.begin(), p.locks.end(), model::StepLock::before);
        return true;
    }
};
} // namespace domain
