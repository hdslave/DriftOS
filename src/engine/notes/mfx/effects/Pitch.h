// MIDI FX PITCH (ported from tristantinus's SP-16 APP, its own code): every note that reaches it (echoes and arp notes
// included) moves by TRANSPOSE semitones, or by scale degrees of the MASTER KEY with SCALE ON (major / natural minor;
// chromatic when no key is set), plus a random 0–RANDOM steps up or down (seeded). A note pushed outside 0–127 is
// dropped; a held note's release follows it by id.
#pragma once

#include "engine/notes/mfx/Core.h"

namespace engine::notes::mfx::pitchfx
{
using namespace params::midifx::pitch;

inline void process(void*, const int* p, const Ctx& c, Rng& rng, const Ev* in, int nin, Emit& em) noexcept
{
    for (int i = 0; i < nin; ++i)
    {
        Ev e = in[i];
        if (e.kind == On)
        {
            int st = p[Transpose];
            if (p[Random] > 0)
                st += static_cast<int>(rng.next() % static_cast<std::uint32_t>(2 * p[Random] + 1)) - p[Random];
            const int k = p[Scale] != 0 ? stepPitch(e.key, st, c.keyRoot, c.keyMinor) : stepPitch(e.key, st, -1, false);
            if (k < 0)
                continue; // outside 0–127: dropped (its Off finds no note: harmless)
            e.key = static_cast<std::uint8_t>(k);
        }
        em.now(e);
    }
}
inline const Kernel& kernel() noexcept
{
    static constexpr Kernel k {params::midifx::Type::Pitch, nullptr, process, nullptr};
    return k;
}
} // namespace engine::notes::mfx::pitchfx
