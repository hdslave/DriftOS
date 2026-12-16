// MIDI FX SHIFT (ported from tristantinus's SP-16 APP, its own code): moves notes in time by up to one step either way,
// in ticks (24 a step, following the tempo) or ms (capped at one step at the current tempo).
//   later (+)    every note waits in the slot's queue; a held note's release moves with it
//   earlier (−)  the sequencer plays the track's steps early (Sequencer::setEarlyShift, as a negative OFF SET);
//                pads and MIDI in cannot be played before they happen: they pass unshifted
#pragma once

#include "engine/notes/mfx/Core.h"

namespace engine::notes::mfx::shiftfx
{
using namespace params::midifx::shift;
inline constexpr int kTicksPerStep = 24;

// Signed steps, clamped to ±1 step.
inline double steps(const int* p, double sps, double sampleRate) noexcept
{
    const double s = p[Mode] == 1 ? p[Ms] * sampleRate / 1000.0 / (sps > 1.0 ? sps : 1.0)
                                  : static_cast<double>(p[Ticks]) / kTicksPerStep;
    return s < -1.0 ? -1.0 : s > 1.0 ? 1.0 : s;
}
inline double earlySteps(const int* p, double sps, double sampleRate) noexcept
{
    const double s = steps(p, sps, sampleRate);
    return s < 0.0 ? s : 0.0;
}
inline void process(void*, const int* p, const Ctx& c, Rng&, const Ev* in, int nin, Emit& em) noexcept
{
    const double s = steps(p, c.sps, c.sampleRate);
    for (int i = 0; i < nin; ++i)
    {
        if (s <= 0.0)
        {
            em.now(in[i]); // earlier: done by the sequencer (steps) / not possible (live)
            continue;
        }
        if (p[Mode] == 0)
            em.atSteps(in[i], in[i].off / c.sps + s);
        else
            em.at(in[i], in[i].off + s * c.sps);
    }
}
inline const Kernel& kernel() noexcept
{
    static constexpr Kernel k {params::midifx::Type::Shift, nullptr, process, nullptr};
    return k;
}
} // namespace engine::notes::mfx::shiftfx
