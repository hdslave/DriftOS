// A shared, bounded view of the beats around one generator point. Resolve the
// underlying hits first. A reply never triggers another reply or a second draw.
#pragma once

#include "engine/seq/Generative.h"

namespace engine::seq
{
struct KitStep
{
    bool stored = false; // a programmed FULL or HALF
    bool param = false;
    bool manual = false; // a programmed count, including CNT 1
};

struct KitWindow
{
    struct Beat
    {
        unsigned fixed = 0, fixedRoles = 0, movable = 0;
        unsigned cover = 0, answer = 0, pickup = 0, sounding = 0, quiet = 0;
        std::array<unsigned, model::kit::Count> roles{};

        void settle(unsigned displaced, unsigned steady) noexcept
        {
            using namespace model::kit;
            sounding = fixed;
            unsigned taken = fixedRoles;
            // A programmed voice always wins its place. Preserve the pulse and the
            // backbeat even when unrelated instruments share those grid points.
            const auto choose = [&](Role role, unsigned conflicts, bool thin) {
                const unsigned choices = roles[role];
                if (! choices || (taken & ((1u << role) | conflicts)))
                    return;
                const unsigned normal = choices & movable;
                const unsigned pool = normal ? normal : choices & cover;
                const unsigned play = pool & (0u - pool);
                if (thin && (fixed || (sounding & (sounding - 1))))
                    quiet |= play;
                if (play)
                {
                    sounding |= play;
                    taken |= 1u << role;
                }
            };
            choose(Kick, 0, true);
            choose(Snare, 0, false);
            choose(Clap, 1u << Snare, false);
            choose(Open, 1u << Closed, true);
            choose(Closed, 1u << Open, true);

            // An isolated programmed accent owns the subdivision. A continuous
            // line can carry a quiet accompaniment, never a duplicate of itself.
            const unsigned accents = sounding & ~roles[Closed];
            if ((fixed & ~steady) || (taken & (1u << Open)) || (accents & (accents - 1)) ||
                (fixed && (sounding & (sounding - 1))))
                return;
            const unsigned toms = fixedRoles & (1u << Tom) ? 0 : roles[Tom];
            const unsigned drums = fixedRoles & (1u << Perc) ? 0 : roles[Perc];
            const unsigned shakers = fixedRoles & (1u << Shaker) ? 0 : roles[Shaker];
            const unsigned extras = toms | drums | shakers;
            unsigned pool = extras & movable;
            if (! pool)
            {
                const unsigned claps = taken & ((1u << Snare) | (1u << Clap)) ? 0 : roles[Clap];
                pool = answer & displaced & (extras | claps);
            }
            if (! pool)
                return;

            // On a crowded kit let a closed hat carry a drum, and a backbeat
            // carry a shaker. Never add a fourth voice or double a role.
            const bool hat = (sounding & roles[Closed]) != 0;
            const unsigned preferred = pool & (hat || ! sounding ? drums : shakers);
            const unsigned first = preferred ? preferred : pool;
            unsigned stroke = first & (0u - first);
            if (! fixed && sounding && !(sounding & (sounding - 1)) && preferred && (pool & movable))
            {
                const unsigned other = pool & toms;
                stroke |= other & (0u - other);
            }
            if (sounding)
                quiet |= stroke;
            sounding |= stroke;
        }
    };

    Beat previous{}, now{}, next{};
    unsigned rollers = 0;
    unsigned listeners = 0, directHits = 0;
    unsigned programmed = 0, lastProgrammed = 0;
    int mainPhase = -1; // the common grid already knows the step, no division per lane

    // Inspect only points actually aligned with this subdivision. Pattern steps
    // use passStart, independent loops use their own reset origin. Work in
    // integer ticks so triplets coincide exactly and chance uses the same clock.
    template<class Read>
    void observe(int track, const GenSpec& g, const model::trackloop::Grid& grid, bool own, GenClock clock,
                 long long originTick, std::uint64_t seed, std::uint64_t starts, Read read,
                 RandomHalf* half = nullptr) noexcept
    {
        const unsigned bit = 1u << track;
        const int stride = own ? static_cast<int>(std::lround(grid.step * GenClock::kTicks * 4)) : GenClock::kTicks;
        const auto period = own && grid.period > 0.0 ? GenClock::at(grid.period).tick : 0;
        const bool moving = g.enabled && (g.shaped() || (! g.kitHits && g.cell == model::kGenCellRandom) ||
                                          (! g.groove && g.woggle && g.dest));
        const int n = g.enabled ? cellSteps(g, grid.length) : 1;
        const auto role = model::kit::checked(g.role > model::kit::Auto ? g.role : g.sampleRole);
        const auto offset = clock.tick - originTick;
        const bool common = ! own && mainPhase >= 0;
        const bool straight = common || (clock.stride == stride && ! period && offset % stride == 0);
        const int centre = common ? mainPhase : straight ? grid.stepOf(offset / stride) - grid.start : 0;
        detail::SlideWindow window;
        for (int delta = -1; delta <= 1; ++delta)
        {
            GenClock point{clock.tick + delta * clock.stride, stride};
            int phase;
            if (straight)
            {
                phase = centre + delta;
                if (phase < 0)
                    phase += grid.length;
                else if (phase >= grid.length)
                    phase -= grid.length;
            }
            else
            {
                auto tick = point.tick - originTick;
                if (period)
                {
                    tick %= period;
                    if (tick < 0)
                        tick += period;
                }
                if (tick % stride != 0)
                    continue;
                phase = grid.stepOf(tick / stride) - grid.start;
            }
            const bool hit =
                g.enabled && (moving ? landAt<true>(g, g.part, phase, grid.length, point, seed, starts, half, &window).hit
                                     : cellHit(g, g.hits, n, g.rotate, g.part, phase, point, seed, starts));
            const bool react = g.enabled && g.route != 1 && responds(g, phase);
            const bool direct = react && listens(g);
            const auto option = react && ! direct && ! hit ? kitOption(g, phase, grid.length) : KitOption::None;
            if (g.enabled && ! hit && option == KitOption::None && g.route != 2 && ! (direct && g.relation <= 2))
                continue;

            KitStep step;
            if (! read(grid.start + phase, point, step))
                continue;
            auto& beat = delta == 0 ? now : delta < 0 ? previous : next;
            const bool stored = step.stored && (! g.enabled || hit || g.route == 2);
            const bool generated = hit && g.route != 1 && ! step.stored;
            if (stored && ! g.enabled)
            {
                if (delta == 0)
                    programmed |= bit;
                if (delta == -1)
                    lastProgrammed |= bit;
            }
            if (delta == 0 && generated && ! step.manual && g.roll && g.maxCount >= 2 && ! (g.pins & stepBit(phase)) &&
                (n == 1 || phase % n))
                rollers |= bit;
            if (direct && ! stored && ! step.param && ! step.manual)
            {
                if (! delta)
                {
                    listeners |= bit;
                    if (generated)
                        directHits |= bit;
                }
            }
            else if (stored || (generated && (! react || step.param || step.manual)))
            {
                beat.fixed |= bit;
                beat.fixedRoles |= 1u << role;
            }
            else if (react && ! stored && ! step.param && ! step.manual)
            {
                if (generated)
                    beat.movable |= bit;
                else if (option == KitOption::Cover)
                    beat.cover |= bit;
                else if (option == KitOption::Answer && stride == clock.stride)
                    beat.answer |= bit;
                else if (option == KitOption::Pickup && stride == clock.stride)
                    beat.pickup |= bit;
                else
                    continue;
                beat.roles[role] |= bit;
            }
        }
    }

    template<class Tracks>
    RollRow finish(const Tracks& tracks) noexcept
    {
        // Require a run on the same lane. Two isolated hits from different
        // instruments must never be mistaken for a steady backing part.
        const auto steady = previous.fixed & now.fixed & next.fixed;
        previous.settle(0, steady);
        now.settle(previous.movable & ~previous.sounding, steady);
        next.settle(now.movable & ~now.sounding, steady);
        // The upcoming note must pass its own chance and then lose its
        // place. A skipped or muted hit cannot create an anticipatory tap.
        const auto pickups = now.pickup & next.movable & ~next.sounding;
        if (pickups && ! now.fixed && !(now.sounding & ~now.roles[model::kit::Closed]))
            now.sounding |= pickups & (0u - pickups);
        // Named relationships read programmed notes only. Evaluate all followers against
        // the same immutable source masks so track order cannot create a feedback loop.
        const unsigned occupied = now.sounding;
        for (unsigned remaining = listeners; remaining; remaining &= remaining - 1)
        {
            const auto i = static_cast<std::size_t>(std::countr_zero(remaining));
            const auto& g = tracks[i];
            const auto bit = 1u << i;
            const unsigned source = (1u << (g.listen - 1)) & ~bit;
            const bool lead = (programmed & source) != 0;
            const bool reply = g.relation == 2 && (lastProgrammed & source) && ! occupied;
            const bool play = lead ? g.relation == 1 : (directHits & bit) || reply;
            if (play)
                now.sounding |= bit;
        }
        RollRow result;
        result.before = std::popcount(previous.sounding);
        result.here = now.sounding;
        result.after = std::popcount(next.sounding);
        result.rest = (now.movable | directHits) & ~now.sounding;
        result.fill = now.sounding & (now.cover | now.answer | now.pickup | (listeners & ~directHits));
        result.soften = now.quiet;
        for (unsigned bits = rollers & now.sounding; bits; bits &= bits - 1)
        {
            const int i = std::countr_zero(bits);
            const int depth = tracks[static_cast<std::size_t>(i)].roll;
            if (depth > result.depth)
            {
                result.leader = i;
                result.depth = depth;
            }
        }
        return result;
    }
};
} // namespace engine::seq
