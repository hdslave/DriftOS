// Temporary GENERATE gestures and a two-bar history of sequencer onsets. Nothing
// here enters a project. Never keep pointers to locks across pattern swaps.
#pragma once

#include "base/Limits.h"
#include "engine/notes/NoteEvent.h"
#include "engine/seq/GenNotes.h"
#include "engine/seq/Generative.h"

namespace engine::seq
{
struct GenPerformance
{
    static constexpr int kDrums = -1; // Hit::notes: DRUM MACHINE's
    struct Hit
    {
        double time;
        float gate;
        std::uint8_t track, step, velocity, count, speed, shape, rests, swung;
        notes::NoteKind kind;
        bool dry;
        std::int8_t notes; // of `keys`: a melodic part's, or kDrums. Another pattern's step at its place has others
        std::array<std::int8_t, base::kMidiNotesPerStep> keys;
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
    std::uint32_t ended = 0; // counts reset(): the gestures held before it are over
    std::uint32_t revision = 0; // counts the times `live` or a gesture may have changed what plays

    static long long barOf(double ppq) noexcept { return static_cast<long long>(std::floor((ppq + 1e-9) / 4)); }
    Bar& bank(long long n) noexcept { return history[static_cast<std::size_t>(n & 1)]; }
    void reset() noexcept
    {
        ++ended;
        ++revision;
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
            closeNotes(bank(held));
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

    // CATCH BAR as someone else caught it: whatever this one has of that bar.
    void catchBar(long long number) noexcept
    {
        prepareBar(number);
        bank(number).overflow = false;
        held = number;
        gesture = ribbon = 0;
        fill = -1;
        dirty = true;
    }

    // The bar comes round again: a note of a line ends where the next one of its track starts there.
    static void closeNotes(Bar& b) noexcept
    {
        constexpr double kBar = 4.0, kSixteenths = 4.0;
        std::array<double, base::kTracks> next{};
        for (auto i = b.used; i-- > 0;) // the first of each track, as the bar after has it
            next[b.hits[i].track] = b.hits[i].time + kBar;
        for (auto i = b.used; i-- > 0;)
        {
            auto& h = b.hits[i];
            if (h.notes > 0 && h.gate > 0.0f)
                h.gate = heldFor(h.gate, (next[h.track] - h.time) * kSixteenths);
            next[h.track] = h.time;
        }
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

    // One bar for the gesture, in place of what the voice plays.
    static void hold(GenSpec& g, std::uint16_t hits) noexcept
    {
        g.kit.now.hits = g.kit.next.hits = hits;
        g.kit.now.turns = g.kit.next.turns = {};
        g.kit.own = 0;
        g.kit.keeps = false;
        for (auto* around : {&g.kit.beats, &g.kit.taken, &g.kit.still}) // they are in the voice's own steps
            *around = static_cast<std::uint16_t>(turned(*around, kKitCycle, g.rotate & (kKitCycle - 1)));
        g.rotate = 0;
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
            // AUTO MORPH can give TRADE HITS another backbeat in every bar.
            dirty = dirty || filling != (fill >= 0 && fill == bar) || gesture == 3;
        }
        if (! dirty && scene == s)
            return;
        scene = s;
        dirty = false;
        ++revision;
        filling = fill >= 0 && fill == bar;
        active = gesture || ribbon || filling;
        if (! active)
            return;
        live = tracks;
        using namespace model::kit;
        const auto generates = [](const GenSpec& g) { return g.plays() && g.route != 1; };
        // TRADE HITS follows a programmed kick and snare, or the generated ones when the whole kit generates.
        int kick = 0, snare = 0, voices = 0;
        std::array<int, Count> first{}; // the first generated track of each role, 1-based
        for (const bool generated : {false, true})
            for (int i = 0; i < base::kTracks; ++i)
            {
                const auto& g = tracks[static_cast<std::size_t>(i)];
                const auto role = g.enabled ? g.voice() : g.sampleRole;
                if (g.enabled != generated || (generated && ! generates(g)))
                    continue;
                if (role == Kick && ! kick)
                    kick = i + 1;
                if (role == Snare && ! snare)
                    snare = i + 1;
                voices += generated && ! melodic(role);
                if (generated && role && ! first[role])
                    first[role] = i + 1;
            }
        // One generated voice runs into the next bar: a snare, or whatever is there in its place.
        int runner = 0;
        for (const auto role : {Snare, Tom, Perc, Clap, Closed, Shaker})
            if (! runner)
                runner = first[role];
        const auto runs = runner ? tracks[static_cast<std::size_t>(runner - 1)].voice() : Off;
        const bool hatsRun = runs == Closed || runs == Shaker;
        for (int i = 0; i < base::kTracks; ++i)
        {
            auto& g = live[static_cast<std::size_t>(i)];
            if (! generates(g))
                continue;
            const auto role = g.voice();
            const bool foundation = role == Kick || role == Snare;
            if (gesture == 1 && ! foundation)
            {
                // Only the offbeat hat stays with the kick and the backbeat, with no ghosts, rolls or answers.
                const bool pulse = role == Closed && i + 1 == first[Closed];
                const bool beat = role == Clap && ! snare && i + 1 == first[Clap];
                g.activity = pulse && ! g.kit.now.hits ? 32 : pulse || beat ? 50 : 0;
                if (pulse && g.kit.now.hits)
                    hold(g, style::on({2, 6, 10, 14}));
                g.kit.keeps = false;
                g.balance = 50;
                g.kit.ghosts = false;
                g.fixed = true;
                g.phrase = g.roll = g.burst = 0;
            }
            if (gesture == 2)
            {
                // The kick holds the time and the others fall behind it, the backbeat furthest. A kick that is the only
                // generated voice leans on the programmed ones instead.
                const int late = role == Kick                       ? (voices == 1 ? 14 : 0)
                                 : role == Snare || role == Clap    ? 16
                                 : role == Closed || role == Shaker ? 10
                                 : role == Bass                     ? 8
                                                                    : 14;
                g.pocket = static_cast<std::int8_t>(std::min(24, g.pocket + late));
                g.retimePocket(bpm);
            }
            if (gesture == 3)
            {
                // The closed hat keeps time while the others trade: shakers and toms answer the kick, percussion the
                // snare. An open hat, a clap or a tom on top of both would only fill the holes again, unless the open
                // hat is the only voice left to trade: then it barks right after the backbeat.
                const bool traders = first[Shaker] || first[Tom] || first[Perc];
                const bool answersKick = role == Shaker || (role == Tom && ! first[Shaker]);
                const int near = answersKick ? kick : snare, lead = near ? near : kick ? kick : snare;
                if (foundation)
                    g.lead = i + 1 == kick || i + 1 == snare;
                else if (g.tonal())
                {
                    // The bass keeps the ground. Chords come right after the kick, the lead right after the backbeat,
                    // and TECHNO an eighth after both.
                    if (role != Bass && g.kit.now.hits)
                    {
                        const int beat = g.kit.morphs && morphAt(g, GenClock::at(ppq)) > 50 ? g.nextBeat : g.beat;
                        const unsigned calls = style::backbeat(g.style, beat) & 0xffffu;
                        const unsigned kicks = style::figure(g.style, beat, Kick).still() & 0xffffu;
                        // TECHNO knows where the kit really plays them.
                        const unsigned busy =
                            kicks | calls | turned(g.kit.beats, kKitCycle, g.rotate & (kKitCycle - 1));
                        const auto answers = role == Lead
                                                 ? turned(calls, kKitCycle, 1) | turned(calls, kKitCycle, 3)
                                                 : turned(role == Techno ? kicks | calls : kicks, kKitCycle,
                                                          role == Techno ? 2 : 1) &
                                                       ~busy;
                        hold(g, static_cast<std::uint16_t>(answers));
                        if (! answers) // nothing to say: without a figure its own cell would play
                        {
                            g.activity = g.phrase = 0;
                            g.balance = 50;
                        }
                        g.kit.ghosts = false;
                        g.fixed = g.fixed || role != Techno; // it moves along with the kick's phrase
                    }
                }
                else if (role == Open && ! traders && g.kit.now.hits)
                {
                    const int beat = g.kit.morphs && morphAt(g, GenClock::at(ppq)) > 50 ? g.nextBeat : g.beat;
                    hold(g, static_cast<std::uint16_t>(turned(style::backbeat(g.style, beat), kKitCycle, 1)));
                    g.kit.ghosts = false;
                    g.fixed = true;
                }
                else if (lead && (role == Open || role == Clap || (role == Tom && first[Shaker] && first[Perc])))
                {
                    g.activity = 0;
                    g.kit.keeps = false;
                    g.balance = 50;
                    g.fixed = true;
                }
                else if (lead && role != Closed)
                {
                    g.kit.keeps = g.kit.ghosts = false;
                    g.listen = static_cast<std::uint8_t>(lead);
                    g.relation = 2;
                    g.fixed = false;
                    g.response = 100;
                }
            }
            if (gesture == 4 && role != Open)
            {
                g.turnaround = true;
                if (runs != Snare && i + 1 == runner)
                {
                    g.run = 1;
                    g.holds = true;
                }
                if (! foundation)
                    g.roll = std::max<std::uint8_t>(g.roll, 1); // opens the last count to rolls (funkyRoll)
            }
            if (filling)
            {
                const bool carries = i + 1 == runner;
                if (role == Off) // nothing says what it is: roll through the bar
                    g.turnaround = true;
                else
                {
                    g.fillBar = true;
                    if (runs != Snare && ! g.tonal())
                    {
                        g.run = carries ? 1 : hatsRun ? 2 : 0;
                        g.holds = carries;
                    }
                }
                if (role == Off || carries || role == Snare || role == Tom || role == Perc)
                    g.roll = std::max<std::uint8_t>(g.roll, g.feel ? 1 : 87); // GROOVE brings its own (rollPlace)
            }
            if (ribbon && ! foundation && role != Open)
                g.roll = static_cast<std::uint8_t>(g.roll + (100 - g.roll) * ribbon / 100);
        }
    }

    void remember(double ppq, const notes::NoteEvent& e, int step, float gate,
                  const std::array<std::int8_t, base::kMidiNotesPerStep>& keys = {}, int notes = 0) noexcept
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
        b.hits[i] = {at,          gate,      e.track,        static_cast<std::uint8_t>(step),
                     e.velocity,  e.ratchet, e.ratchetSpeed, e.rollShape,
                     e.restNotes, e.swung,   e.kind,         e.dry,
                     static_cast<std::int8_t>(notes), keys};
    }
};
} // namespace engine::seq
