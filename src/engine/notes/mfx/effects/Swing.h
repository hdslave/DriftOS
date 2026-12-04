// MIDI FX SWING (ported from tristantinus's SP-16 APP, its own code): every note that reaches it (echoes and arp notes
// included, as they fire) moves later by the swing of its place in the bar. SWING 50–75 % on a GRID of 1/32, 1/16 or
// 1/8: each pair of grid units is stretched so the second unit starts at SWING % of the pair (piecewise-linear in
// time: a note between grid points moves proportionally, never earlier, never past the next pair). GROOVE adds a
// template on top: LAID BACK (beats 2 and 4 + 4 ticks), SHUFFLE (the 1/32 off-beats + 2 ticks), DRUNK (a random 0–DRUNK
// ticks, seeded). Releases of held notes move with their note. The phase is the pattern's own position, as the
// sequencer's swing.
#pragma once

#include "engine/notes/mfx/Core.h"

#include <algorithm>
#include <memory>

namespace engine::notes::mfx::swingfx
{
using namespace params::midifx::swing;
inline constexpr int kHeld = 32;
inline constexpr double kTick = 1.0 / 24.0; // steps
inline constexpr double kBarSteps = 16.0;

struct State
{
    struct D
    {
        std::uint32_t id = 0;
        double d = 0.0;
    } held[kHeld];
    int n = 0;
};
static_assert(sizeof(State) <= kStateBytes);

inline void init(void* st) noexcept { std::construct_at(static_cast<State*>(st)); }

// The delay in steps of a note at pattern position `p` (steps).
inline double delaySteps(double p, const int* v, Rng& rng) noexcept
{
    const double g = v[Grid] == 0 ? 0.5 : v[Grid] == 2 ? 2.0 : 1.0; // grid unit in steps
    const double a = std::clamp(v[Amount], 50, 75) / 100.0;
    const double pair = 2.0 * g;
    double ph = std::fmod(p, pair);
    if (ph < 0)
        ph += pair;
    const double x = ph / pair; // 0–1 in the pair
    const double y = x <= 0.5 ? x * 2.0 * a : a + (x - 0.5) * 2.0 * (1.0 - a);
    double d = (y - x) * pair;
    const double inBar = std::fmod(std::fmod(p, kBarSteps) + kBarSteps, kBarSteps);
    switch (v[Groove])
    {
        case 1: // LAID BACK: beats 2 and 4
            if (std::fabs(inBar - 4.0) < 0.25 || std::fabs(inBar - 12.0) < 0.25)
                d += 4.0 * kTick;
            break;
        case 2: // SHUFFLE: the 1/32 off-beats
        {
            const double s = std::fmod(inBar, 1.0);
            if (s > 0.4 && s < 0.6)
                d += 2.0 * kTick;
            break;
        }
        case 3: // DRUNK
            if (v[Drunk] > 0)
                d += static_cast<double>(rng.next() % static_cast<std::uint32_t>(v[Drunk] + 1)) * kTick;
            break;
        default: break;
    }
    return d < 0.0 ? 0.0 : d;
}
inline void process(void* sv, const int* v, const Ctx& c, Rng& rng, const Ev* in, int nin, Emit& em) noexcept
{
    auto& s = *static_cast<State*>(sv);
    for (int i = 0; i < nin; ++i)
    {
        const Ev& e = in[i];
        double d = 0.0;
        if (e.kind == On)
        {
            d = delaySteps(c.pass + e.off / c.sps, v, rng);
            if (e.len < 0)
            {
                if (s.n < kHeld)
                    s.held[s.n++] = {e.id, d};
                else
                    s.held[0] = {e.id, d};
            }
        }
        else
            for (int j = 0; j < s.n; ++j)
                if (s.held[j].id == e.id)
                {
                    d = s.held[j].d;
                    s.held[j] = s.held[--s.n];
                    break;
                }
        if (d <= 0.0)
            em.now(e);
        else
            em.atSteps(e, e.off / c.sps + d);
    }
}
inline void stop(void* sv) noexcept { static_cast<State*>(sv)->n = 0; }
inline const Kernel& kernel() noexcept
{
    static constexpr Kernel k {params::midifx::Type::Swing, init, process, stop};
    return k;
}
} // namespace engine::notes::mfx::swingfx
