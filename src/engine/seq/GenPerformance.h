// Temporary GENERATE gestures and a two-bar history of sequencer onsets. Nothing
// here enters a project. Never keep pointers to locks across pattern swaps.
#pragma once

#include "base/Limits.h"
#include "engine/notes/NoteEvent.h"
#include "engine/seq/Generative.h"

namespace engine::seq
{
struct GenPerformance
{
    struct Hit
    {
        double time;
        float gate;
        std::uint8_t track, step, velocity, count, speed, shape;
        notes::NoteKind kind;
        bool dry;
    };
    struct Bar
    {
        // Up to 32 grid points per track plus room for displaced hits crossing a bar line.
        std::array<Hit, base::kTracks * 36> hits;
        std::array<std::uint16_t, base::kTracks> played{}, rolls{};
        std::size_t used = 0;
        long long number = -1;
        bool overflow = false;
    };
    std::array<Bar, 2> history{};
    using Tracks = std::array<GenSpec, base::kTracks>;
    Tracks live{};
    int gesture = 0, ribbon = 0, scene = -1;
    long long fill = -1, bar = -1, held = -1;
    bool dirty = false, active = false, filling = false;

    static long long barOf(double ppq) noexcept { return static_cast<long long>(std::floor((ppq + 1e-9) / 4)); }
    Bar& bank(long long n) noexcept { return history[static_cast<std::size_t>(n & 1)]; }
    void reset() noexcept
    {
        gesture = ribbon = 0;
        fill = held = bar = scene = -1;
        active = filling = dirty = false;
        for (auto& b : history)
            b.number = -1;
    }

    void control(int key, int value) noexcept
    {
        if (key == 3)
        {
            if (held >= 0)
            {
                reset();
                return;
            }
            if (bar <= 0 || bank(bar - 1).number != bar - 1 || bank(bar - 1).overflow)
                return;
            held = bar - 1;
            gesture = ribbon = 0;
            fill = -1;
        }
        else if (held >= 0)
            return;
        else if (key == 0)
            gesture = std::clamp(value, 0, 4);
        else if (key == 1)
            ribbon = std::clamp(value, 0, 100);
        else if (key == 2)
            fill = fill < 0 ? bar + 1 : -1;
        dirty = true;
    }

    void prepareBar(long long number) noexcept
    {
        auto& b = bank(number);
        if (b.number != number)
        {
            b.number = number;
            b.used = 0;
            b.played.fill(0);
            b.rolls.fill(0);
            b.overflow = false;
        }
    }

    void begin(int s, double ppq, const Tracks& tracks, double bpm) noexcept
    {
        const auto current = barOf(ppq);
        if (held < 0 && current != bar)
        {
            const bool partial = bar < 0 && ppq - 4.0 * static_cast<double>(current) > 1e-6;
            bar = current;
            prepareBar(bar);
            if (partial)
                bank(bar).overflow = true; // no complete capture on a mid-bar enable or release
            if (fill >= 0 && fill < bar)
                fill = -1;
            dirty = dirty || filling != (fill >= 0 && fill == bar);
        }
        if (! dirty && scene == s)
            return;
        scene = s;
        dirty = false;
        filling = fill >= 0 && fill == bar;
        active = gesture || ribbon || filling;
        if (! active)
            return;
        live = tracks;
        int kick = 0, snare = 0;
        for (int i = 0; i < base::kTracks; ++i)
        {
            const auto& g = tracks[static_cast<std::size_t>(i)];
            if (g.enabled)
                continue;
            if (g.sampleRole == model::kit::Kick && ! kick)
                kick = i + 1;
            if (g.sampleRole == model::kit::Snare && ! snare)
                snare = i + 1;
        }
        for (auto& g : live)
        {
            if (! g.enabled || g.route == 1)
                continue;
            const auto role = g.linked() ? g.role : g.sampleRole;
            const bool foundation = role == model::kit::Kick || role == model::kit::Snare;
            if (gesture == 1 && ! foundation)
            {
                g.activity = role == model::kit::Closed ? 32 : 0;
                g.balance = 50;
                g.phrase = g.roll = g.burst = 0;
            }
            if (gesture == 2)
            {
                g.pocket = static_cast<std::int8_t>(std::min(24, g.pocket + 14));
                g.retimePocket(bpm);
            }
            if (gesture == 3 && ! foundation)
            {
                g.listen = static_cast<std::uint8_t>(role == model::kit::Shaker ? kick : snare);
                g.relation = 2;
                g.fixed = false;
                g.response = 100;
            }
            if (! foundation && role != model::kit::Open)
            {
                if (gesture == 4 || filling)
                {
                    g.roll = std::max<std::uint8_t>(g.roll, 87);
                    g.turnaround = true;
                }
                if (ribbon)
                    g.roll = static_cast<std::uint8_t>(g.roll + (100 - g.roll) * ribbon / 100);
            }
        }
    }

    void remember(double ppq, const notes::NoteEvent& e, int step, float gate) noexcept
    {
        const auto n = barOf(ppq);
        if (n < 0 || held >= 0)
            return;
        prepareBar(n);
        if (e.kind == notes::NoteKind::LockOnly)
            return;
        auto& b = bank(n);
        if (b.used == b.hits.size())
        {
            b.overflow = true;
            return;
        }
        const double at = std::max(0.0, ppq - 4.0 * static_cast<double>(n));
        const auto bit = static_cast<std::uint16_t>(stepBit(step));
        b.played[e.track] |= bit;
        if (e.ratchet > 1)
            b.rolls[e.track] |= bit;
        // Only onsets within this audio block can arrive out of order.
        auto i = b.used++;
        while (i && b.hits[i - 1].time > at)
        {
            b.hits[i] = b.hits[i - 1];
            --i;
        }
        b.hits[i] = {at,         gate,      e.track,        static_cast<std::uint8_t>(step),
                     e.velocity, e.ratchet, e.ratchetSpeed, e.rollShape,
                     e.kind,     e.dry};
    }
};
} // namespace engine::seq
