// A shared, bounded view of the beats around one generator point. Resolve the
// underlying hits first. A reply never triggers another reply or a second draw.
#pragma once

#include "engine/seq/Generative.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <utility>

namespace engine::seq
{
// What a voice does at one point of its grid on its own, before the rest of the kit has a say. It follows from the
// voice's settings and the point alone, whatever is written or audible there.
struct KitPoint
{
    bool hit = false, react = false, kept = false;
    bool layers = false; // doublesSnare()
    KitOption option = KitOption::None;
    bool idle = false; // rests(), and a step written here would not sound either: the kit need not look at it

    // Nothing can sound here unless the player wrote a step: decide() would answer with silence.
    bool rests(const GenSpec& g) const noexcept
    {
        return ! hit && option == KitOption::None && ! (react && listens(g) && g.relation <= 2);
    }
    static KitPoint of(const GenSpec& g, int phase, int span, GenClock point, std::uint64_t seed, std::uint64_t starts,
                       RandomHalf* half) noexcept
    {
        KitPoint p;
        if (! g.enabled)
            return p;
        const bool moving = g.shaped() || (! g.kit.now.hits && g.cell == model::kGenCellRandom) || movesCell(g);
        p.hit = moving ? landAt<true>(g, g.part, phase, span, point, seed, starts, half).hit
                       : cellHit(g, g.hits, cellSteps(g, span), g.rotate, g.part, phase, point, seed, starts);
        p.react = g.route != 1 && responds(g, phase, point);
        if (p.react && ! p.hit && ! listens(g))
            p.option = kitOption(g, phase, span, point);
        p.kept = keepsStep(g, phase, point);
        p.layers = p.hit && doublesSnare(g, phase, point);
        p.idle = p.rests(g) && g.route != 2 && ! p.kept;
        return p;
    }
    // Whether the voice would roll a hit it plays here, were it the only one that wants to.
    static bool rolls(const GenSpec& g, int phase, int span, GenClock point, std::uint64_t seed,
                      std::uint64_t starts) noexcept
    {
        if (! g.roll || g.maxCount < 2 || (g.pins & stepBit(phase)))
            return false;
        const int n = cellSteps(g, span);
        return (n == 1 || phase % n) && (! g.feel || rollPlace(g, phase, point, seed, starts).margin >= 0);
    }
};
// The points a track was asked for last. The window looks one step back and one ahead, the track itself asks before it
// plays, and the sequencer works out the step after that between notes: playback meets a point often and works it out
// once.
class KitMemory
{
public:
    const KitPoint& at(const GenSpec& g, int phase, int span, GenClock point, std::uint64_t seed, std::uint64_t starts,
                       RandomHalf* half) noexcept
    {
        return look(g, phase, span, point, seed, starts, half).point;
    }
    bool rolls(const GenSpec& g, int phase, int span, GenClock point, std::uint64_t seed, std::uint64_t starts,
               RandomHalf* half) noexcept
    {
        auto& known = look(g, phase, span, point, seed, starts, half);
        if (known.rolls == Known::kUnasked)
            known.rolls = KitPoint::rolls(g, phase, span, point, seed, starts) ? 1 : 0;
        return known.rolls != 0;
    }
    // Whether the point and both its neighbours are idle, on a grid whose steps are `point.stride` apart.
    bool idleAround(const GenSpec& g, int phase, int span, GenClock point, std::uint64_t seed, std::uint64_t starts,
                    RandomHalf* half) noexcept
    {
        if (around_.tick != point.tick || around_.phase != phase || around_.span != span ||
            around_.stride != point.stride)
            around_ = {point.tick, phase, span, point.stride,
                       at(g, phase == 0 ? span - 1 : phase - 1, span, point.advance(-1), seed, starts, half).idle &&
                           at(g, phase, span, point, seed, starts, half).idle &&
                           at(g, phase + 1 == span ? 0 : phase + 1, span, point.advance(1), seed, starts, half).idle};
        return around_.idle;
    }
    // Call it before the others: other settings or another run make every point new. An unchanged `revision` of the
    // caller's settings saves the comparison; 0 always compares. The answer changes with the settings.
    std::uint32_t follow(const GenSpec& g, std::uint64_t seed, std::uint64_t starts, std::uint32_t revision) noexcept
    {
        const bool known = std::exchange(revision_, revision) == revision && revision != 0;
        if (seed == seed_ && starts == starts_ && (known || sameBytes(g, spec_)))
            return version_;
        spec_ = g;
        seed_ = seed;
        starts_ = starts;
        points_ = {};
        around_ = {};
        return ++version_;
    }

private:
    struct Known
    {
        static constexpr std::int8_t kUnasked = -1;
        long long tick = 0;
        int phase = -1, span = 0, stride = 0; // no point yet
        KitPoint point{};
        std::int8_t rolls = kUnasked;
    };
    Known& look(const GenSpec& g, int phase, int span, GenClock point, std::uint64_t seed, std::uint64_t starts,
                RandomHalf* half) noexcept
    {
        auto& known = points_[static_cast<std::size_t>(point.index()) & (points_.size() - 1)];
        if (known.tick != point.tick || known.phase != phase || known.span != span || known.stride != point.stride)
            known = {point.tick, phase, span, point.stride, KitPoint::of(g, phase, span, point, seed, starts, half)};
        return known;
    }
    struct Around
    {
        long long tick = 0;
        int phase = -1, span = 0, stride = 0;
        bool idle = false;
    };
    std::uint64_t seed_ = 0, starts_ = 0;
    std::uint32_t revision_ = 0, version_ = 0;
    Around around_{};
    std::array<Known, 4> points_{}; // by step: a power of two, and more than the window holds
    GenSpec spec_{};
};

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
        unsigned listeners = 0, directHits = 0, programmed = 0;
        unsigned leads = 0;  // generated voices TRADE HITS follows, once they win their place
        unsigned layers = 0; // claps that double the generated snare instead of making way for it
        unsigned joins = 0;  // MY PARTS: claps and open hats that sound on top of a snare or a hat the player wrote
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
            const unsigned onSnare = fixedRoles & (1u << Snare) ? joins : layers;
            const bool doubled = (taken & (1u << Snare)) && (roles[Clap] & onSnare);
            choose(Clap, doubled ? 0u : 1u << Snare, false);
            if (doubled)
                quiet |= sounding & roles[Clap];
            choose(Open, roles[Open] & joins ? 0u : 1u << Closed, true);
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
    int mainPhase = -1; // the common grid already knows the step, no division per lane

    // Inspect only points actually aligned with this subdivision. Pattern steps
    // use passStart, independent loops use their own reset origin. Work in
    // integer ticks so triplets coincide exactly and chance uses the same clock.
    template <class Read>
    void observe(int track, const GenSpec& g, const model::trackloop::Grid& grid, bool own, GenClock clock,
                 long long originTick, std::uint64_t seed, std::uint64_t starts, Read read, RandomHalf* half = nullptr,
                 KitMemory* memory = nullptr, std::uint32_t revision = 0) noexcept
    {
        if (g.tonal()) // notes neither take a drum's place nor give theirs away
            return;
        const unsigned bit = 1u << track;
        const int stride = own ? static_cast<int>(std::lround(grid.step * GenClock::kTicks * 4)) : GenClock::kTicks;
        const auto period = own && grid.period > 0.0 ? GenClock::at(grid.period).tick : 0;
        const bool common = ! own && mainPhase >= 0;
        if (memory != nullptr && g.enabled)
        {
            memory->follow(g, seed, starts, revision);
            if (common && clock.stride == stride &&
                memory->idleAround(g, mainPhase, grid.length, clock, seed, starts, half))
                return;
        }
        const auto role = model::kit::checked(g.role > model::kit::Auto ? g.role : g.sampleRole);
        const auto offset = clock.tick - originTick;
        // On an aligned grid the neighbours are adjacent clock points, even when they repeat a cell.
        const bool aligned = common || (clock.stride == stride && ! period && offset % stride == 0);
        const int centre = common ? mainPhase : aligned ? grid.cyclePoint(offset / stride) : 0;
        const int count = grid.cycleSteps();
        for (int delta = -1; delta <= 1; ++delta)
        {
            GenClock point{clock.tick + delta * clock.stride, stride};
            int phase;
            if (aligned)
            {
                int index = centre + delta;
                if (index < 0)
                    index += count;
                else if (index >= count)
                    index -= count;
                phase = grid.stepAtPoint(index) - grid.start;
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
            const auto alone = memory != nullptr && g.enabled
                                   ? memory->at(g, phase, grid.length, point, seed, starts, half)
                                   : KitPoint::of(g, phase, grid.length, point, seed, starts, half);
            const auto [hit, react, kept, layers, option, idle] = alone;
            const bool direct = react && listens(g);
            if (idle)
                continue;

            KitStep step;
            if (! read(grid.start + phase, point, step))
                continue;
            auto& beat = delta == 0 ? now : delta < 0 ? previous : next;
            const bool stored = step.stored && (! g.enabled || hit || g.route == 2 || kept);
            const bool generated = hit && g.route != 1 && ! step.stored;
            if (stored && (! g.enabled || kept))
                beat.programmed |= bit;
            if (g.lead && ! direct && (stored || generated))
                beat.leads |= bit;
            if (delta == 0 && generated && ! step.manual &&
                (memory != nullptr ? memory->rolls(g, phase, grid.length, point, seed, starts, half)
                                   : KitPoint::rolls(g, phase, grid.length, point, seed, starts)))
                rollers |= bit;
            if (direct && ! stored && ! step.param && ! step.manual)
            {
                beat.listeners |= bit;
                if (generated)
                    beat.directHits |= bit;
            }
            else if (stored || (generated && (! react || step.param || step.manual)))
            {
                beat.fixed |= bit;
                beat.fixedRoles |= 1u << role;
            }
            else if (react && ! stored && ! step.param && ! step.manual)
            {
                if (generated)
                {
                    beat.movable |= bit;
                    if (layers)
                        beat.layers |= bit;
                    if (g.mine && (role == model::kit::Clap || role == model::kit::Open))
                        beat.joins |= bit;
                }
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
        // Include the neighbouring followers when fitting a roll. Only programmed hits, and the generated kick
        // or snare TRADE HITS picked, can lead a response. Never let one follower trigger or block another.
        for (auto* beat : {&previous, &now, &next})
            beat->programmed |= beat->leads & beat->sounding;
        const auto resolve = [&](Beat& beat, unsigned preceding)
        {
            const unsigned occupied = beat.sounding;
            for (unsigned remaining = beat.listeners; remaining; remaining &= remaining - 1)
            {
                const auto i = static_cast<std::size_t>(std::countr_zero(remaining));
                const auto& g = tracks[i];
                const auto bit = 1u << i;
                const unsigned source = (1u << (g.listen - 1)) & ~bit;
                const bool lead = (beat.programmed & source) != 0;
                const bool reply = g.relation == 2 && (preceding & source) && ! occupied;
                if (lead ? g.relation == 1 : (beat.directHits & bit) || reply)
                    beat.sounding |= bit;
            }
        };
        resolve(previous, 0);
        resolve(now, previous.programmed);
        resolve(next, now.programmed);
        RollRow result;
        result.before = std::popcount(previous.sounding);
        result.here = now.sounding;
        result.after = std::popcount(next.sounding);
        result.rest = (now.movable | now.directHits) & ~now.sounding;
        result.fill = now.sounding & (now.cover | now.answer | now.pickup | (now.listeners & ~now.directHits));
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
