// MIDI FX GATE (ported from tristantinus's SP-16 APP, its own code): note length SCALE 10–400 % or a FIXED note value.
// A held note (its length unknown until its release): SCALE above 100 % delays the release by the extra share of the
// time it was held; below 100 % a held note is left as played. FIXED gives a held note the fixed length and swallows
// its release.
#pragma once

#include "engine/notes/mfx/Core.h"

#include <memory>

namespace engine::notes::mfx::gatefx
{
using namespace params::midifx::gate;
inline constexpr int kHeld = 32;

struct State
{
    struct H
    {
        std::uint32_t id = 0;
        std::int64_t at = 0;
        bool swallow = false;
    } held[kHeld];
    int n = 0;
    void add(std::uint32_t id, std::int64_t at, bool sw) noexcept
    {
        if (n < kHeld)
            held[n++] = {id, at, sw};
        else
            held[0] = {id, at, sw};
    }
    int find(std::uint32_t id) const noexcept
    {
        for (int i = 0; i < n; ++i)
            if (held[i].id == id)
                return i;
        return -1;
    }
    void drop(int i) noexcept { held[i] = held[--n]; }
};
static_assert(sizeof(State) <= kStateBytes);

inline void init(void* st) noexcept { std::construct_at(static_cast<State*>(st)); }
inline void process(void* sv, const int* p, const Ctx& c, Rng&, const Ev* in, int nin, Emit& em) noexcept
{
    auto& s = *static_cast<State*>(sv);
    const bool fixed = p[Mode] == 1;
    const double pct = (p[Length] < 10 ? 10 : p[Length] > 400 ? 400 : p[Length]) / 100.0;
    for (int i = 0; i < nin; ++i)
    {
        Ev e = in[i];
        if (e.kind == On)
        {
            if (fixed)
            {
                const bool held = e.len < 0;
                // Rounded down, as every note's length is: 1 STEP ends where the next step starts, not a frame after.
                e.len = static_cast<std::int32_t>(params::midifx::gateFixedSteps(p[Fixed]) * c.sps + 1e-6);
                if (held)
                    s.add(e.id, 0, true);
            }
            else if (e.len > 0)
            {
                const double l = e.len * pct;
                e.len = static_cast<std::int32_t>(l < 32.0 ? 32.0 : l);
            }
            else if (pct > 1.0)
                s.add(e.id, c.t0 + e.off, false);
            if (e.len == 0)
                e.len = 32;
            em.now(e);
            continue;
        }
        const int h = s.find(e.id); // an Off
        if (h < 0)
        {
            em.now(e);
            continue;
        }
        const auto hh = s.held[h];
        s.drop(h);
        if (hh.swallow)
            continue;
        const double heldFor = static_cast<double>(c.t0 + e.off - hh.at);
        em.at(e, e.off + (heldFor > 0.0 ? heldFor * (pct - 1.0) : 0.0));
    }
}
inline void stop(void* sv) noexcept { static_cast<State*>(sv)->n = 0; }
inline const Kernel& kernel() noexcept
{
    static constexpr Kernel k {params::midifx::Type::Gate, init, process, stop};
    return k;
}
} // namespace engine::notes::mfx::gatefx
