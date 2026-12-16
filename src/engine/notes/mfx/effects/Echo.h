// MIDI FX NOTE ECHO (ported from tristantinus's SP-16 APP, its own code): the note plays, then REPEATS more times, each
// TIME later (synced 1/32 … 1/2 with triplets and dotted, or ms with SYNC OFF); FEEDBACK = velocity lost per repeat
// (%), PITCH = steps per repeat (semitones, or MASTER KEY scale degrees with SCALE ON), GATE = a repeat's length (% of
// the note's length; a held note: % of the echo time). A repeat below velocity 1 or outside 0–127 ends the echo.
#pragma once

#include "engine/notes/mfx/Core.h"

#include <algorithm>

namespace engine::notes::mfx::echofx
{
using namespace params::midifx::echo;
inline constexpr int kMaxRepeats = 16;

inline void process(void*, const int* p, const Ctx& c, Rng&, const Ev* in, int nin, Emit& em) noexcept
{
    const bool sync = p[Sync] != 0;
    const double tSteps = sync ? params::midifx::syncSteps(p[Time]) : p[Ms] * c.samplesPerMs() / c.sps;
    const double tSamples = tSteps * c.sps;
    const int reps = std::clamp(p[Repeats], 1, kMaxRepeats);
    const double keep = 1.0 - std::clamp(p[Feedback], 0, 100) / 100.0;
    for (int i = 0; i < nin; ++i)
    {
        const Ev& e = in[i];
        em.now(e); // the note itself (and its release) as played
        if (e.kind != On)
            continue;
        const double base = e.len > 0 ? static_cast<double>(e.len) : tSamples;
        const auto len = static_cast<std::int32_t>(std::max(32.0, base * (p[Gate] < 10 ? 10 : p[Gate]) / 100.0));
        double vel = e.vel;
        for (int r = 1; r <= reps; ++r)
        {
            vel *= keep;
            const int v = static_cast<int>(std::lround(vel));
            if (v < 1)
                break;
            const int k = p[Scale] != 0 ? stepPitch(e.key, p[Pitch] * r, c.keyRoot, c.keyMinor)
                                        : stepPitch(e.key, p[Pitch] * r, -1, false);
            if (k < 0)
                break;
            Ev x = e;
            x.kind = On;
            x.key = static_cast<std::uint8_t>(k);
            x.vel = static_cast<std::uint8_t>(v > 127 ? 127 : v);
            x.len = len;
            x.id = c.newId();
            if (sync)
                em.atSteps(x, e.off / c.sps + r * tSteps);
            else
                em.at(x, e.off + r * tSamples);
        }
    }
}
inline const Kernel& kernel() noexcept
{
    static constexpr Kernel k {params::midifx::Type::Echo, nullptr, process, nullptr};
    return k;
}
} // namespace engine::notes::mfx::echofx
