// MIDI FX RATCHET (ported from tristantinus's SP-16 APP, its own code): a note becomes REPEATS (2–8) hits inside its own
// length (SPAN NOTE) or inside one step (SPAN STEP; a held note always uses one step), velocity RAMP DOWN / FLAT / UP,
// PROBABILITY per note (a note that does not ratchet plays as it is), GATE = each hit's share of its slot. A
// ratcheted held note's release is swallowed (its hits have their own lengths).
#pragma once

#include "engine/notes/mfx/Core.h"

#include <algorithm>
#include <memory>

namespace engine::notes::mfx::ratchetfx
{
using namespace params::midifx::ratchet;
inline constexpr int kSwallow = 16;
inline constexpr int kMaxRepeats = 8;

struct State
{
    std::uint32_t swallow[kSwallow] {};
    int n = 0;
};
static_assert(sizeof(State) <= kStateBytes);

inline void init(void* st) noexcept { std::construct_at(static_cast<State*>(st)); }
inline void process(void* sv, const int* p, const Ctx& c, Rng& rng, const Ev* in, int nin, Emit& em) noexcept
{
    auto& s = *static_cast<State*>(sv);
    const int reps = std::clamp(p[Repeats], 2, kMaxRepeats);
    for (int i = 0; i < nin; ++i)
    {
        const Ev& e = in[i];
        if (e.kind == Off)
        {
            bool sw = false;
            for (int j = 0; j < s.n; ++j)
                if (s.swallow[j] == e.id)
                {
                    s.swallow[j] = s.swallow[--s.n];
                    sw = true;
                    break;
                }
            if (! sw)
                em.now(e);
            continue;
        }
        if (p[Prob] < 100 && static_cast<int>(rng.next() % 100u) >= p[Prob])
        {
            em.now(e);
            continue;
        }
        const double span = p[Span] == 1 || e.len <= 0 ? c.sps : static_cast<double>(e.len);
        const double sub = span / reps;
        const auto len = static_cast<std::int32_t>(std::max(16.0, sub * std::clamp(p[Gate], 10, 100) / 100.0));
        if (e.len < 0)
        {
            if (s.n < kSwallow)
                s.swallow[s.n++] = e.id;
            else
                s.swallow[0] = e.id;
        }
        for (int r = 0; r < reps; ++r)
        {
            Ev x = e;
            const double f = static_cast<double>(r) / (reps - 1);
            const double g = p[Ramp] == 0 ? 1.0 - 0.75 * f : p[Ramp] == 2 ? 0.25 + 0.75 * f : 1.0;
            const int v = static_cast<int>(std::lround(e.vel * g));
            x.vel = static_cast<std::uint8_t>(std::clamp(v, 1, 127));
            x.len = len;
            x.id = r == 0 ? e.id : c.newId();
            em.at(x, e.off + r * sub);
        }
    }
}
inline void stop(void* sv) noexcept { static_cast<State*>(sv)->n = 0; }
inline const Kernel& kernel() noexcept
{
    static constexpr Kernel k {params::midifx::Type::Ratchet, init, process, stop};
    return k;
}
} // namespace engine::notes::mfx::ratchetfx
