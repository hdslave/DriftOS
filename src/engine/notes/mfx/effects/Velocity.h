// MIDI FX VELOCITY (ported from tristantinus's SP-16 APP, its own code): curve, rate (0–200 %), offset (±127) and a
// random amount (±RANDOM, seeded).
//   v' = clamp(1, 127, 127 × (v / 127) ^ (2 ^ (−CURVE / 50)) × RATE / 100 + OFFSET + random(−RANDOM … +RANDOM))
#pragma once

#include "engine/notes/mfx/Core.h"

namespace engine::notes::mfx::velfx
{
using namespace params::midifx::velocity;

inline int apply(int v, const int* p, Rng& rng) noexcept
{
    double x = v / 127.0;
    if (p[Curve] != 0)
        x = std::pow(x, std::pow(2.0, -p[Curve] / 50.0));
    double y = x * 127.0 * p[Rate] / 100.0 + p[Offset];
    if (p[Random] > 0)
        y += static_cast<int>(rng.next() % static_cast<std::uint32_t>(2 * p[Random] + 1)) - p[Random];
    const int r = static_cast<int>(std::lround(y));
    return r < 1 ? 1 : r > 127 ? 127 : r;
}
inline void process(void*, const int* p, const Ctx&, Rng& rng, const Ev* in, int nin, Emit& em) noexcept
{
    for (int i = 0; i < nin; ++i)
    {
        Ev e = in[i];
        if (e.kind == On)
            e.vel = static_cast<std::uint8_t>(apply(e.vel, p, rng));
        em.now(e);
    }
}
inline const Kernel& kernel() noexcept
{
    static constexpr Kernel k {params::midifx::Type::Velocity, nullptr, process, nullptr};
    return k;
}
} // namespace engine::notes::mfx::velfx
