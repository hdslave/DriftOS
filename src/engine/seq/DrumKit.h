// DRUM MACHINE: one GENERATE track plays a whole kit, each drum as a note of its own on the track's plug-in or MIDI
// channel. Here is what a drum plays, for the sequencer that plays them (DrumMachine.h), the screen and WRITE STEPS.
#pragma once

#include "base/Limits.h"
#include "engine/seq/Generative.h"

#include <array>
#include <cstdint>

namespace engine::seq::drums
{
// A drum for each KIT role a voice can have, in their order.
inline constexpr int kDrums = model::kit::Count - model::kit::Kick;
static_assert(2 * kDrums == base::kTracks); // DrumMachine.h plays them on tracks, beside as many it only listens to

constexpr model::kit::Role roleOf(int drum) noexcept
{
    return model::kit::checked(model::kit::Kick + drum);
}

struct Kit
{
    bool on = false;
    std::uint8_t off = 0;                                                  // bit d: drum d is switched off
    std::array<std::int8_t, kDrums> notes{-1, -1, -1, -1, -1, -1, -1, -1}; // MIDI notes as they sound, -1 = none
    std::int8_t transpose = 0; // the track's, which moves written notes and never the kit

    constexpr bool plays(int drum) const noexcept
    {
        return on && (off >> drum & 1u) == 0 && notes[static_cast<std::size_t>(drum)] >= 0;
    }
    // A drum's note as a step holds it, -1 = a step can't.
    constexpr int written(int drum) const noexcept
    {
        const int sounds = notes[static_cast<std::size_t>(drum)], note = sounds - transpose;
        return sounds >= 0 && note >= 0 && note < model::kGenDrumAuto ? note : -1;
    }
    // The drum a written note belongs to, one that plays before one that is off. -1 = none.
    constexpr int drumOf(int note) const noexcept
    {
        int found = -1;
        for (int d = 0; note >= 0 && d < kDrums; ++d)
            if (notes[static_cast<std::size_t>(d)] == note + transpose && (found < 0 || (! plays(found) && plays(d))))
                found = d;
        return found;
    }
    friend constexpr bool operator==(const Kit&, const Kit&) = default;
};

// What drum `drum` of `track` plays: the track's own settings, as one voice of the kit. MY RHYTHM is the percussion's:
// a chosen rhythm on every drum at once would be one loud line.
inline GenSpec voiceOf(const GenSpec& track, const Kit& kit, int drum) noexcept
{
    GenSpec g = track;
    g.drums = false;
    g.enabled = track.enabled && kit.plays(drum);
    g.role = roleOf(drum);
    g.sampleRole = g.enabled ? g.role : model::kit::Off;
    g.kitCell = track.kitCell && g.role == model::kit::Perc;
    g.listen = g.relation = 0; // they are other tracks
    g.pins = g.rests = 0;      // drawn for one voice
    g.kit = {};
    return g;
}
// A drum somebody else plays: MY PARTS arranges the kit around its steps.
inline GenSpec playerOf(int drum) noexcept
{
    GenSpec g;
    g.role = roleOf(drum);
    return g;
}
} // namespace engine::seq::drums
