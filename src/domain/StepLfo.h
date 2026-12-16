// Message-thread view of the sequencer routes that can affect this track in one pattern.
// GENERATE previews the grid before live modulation. MIDI FX Freeze prints the decisions.
#pragma once

#include "model/Pattern.h"
#include "model/Track.h"
#include "model/TrackLoop.h"
#include "params/Params.h"

#include <algorithm>
#include <cstddef>

namespace domain
{
struct StepLfoRoutes
{
    bool probability = false;
    bool mute = false;

    bool active() const noexcept { return probability || mute; }
};

inline StepLfoRoutes stepLfoRoutes(const model::Pattern& pat, const model::Track& tr, std::size_t i, int length)
{
    const auto& lfo = tr.lfo;
    if (lfo.bypass || (pat.midiFxOff[i] && pat.printedStepLfo[i]))
        return {};
    const auto routed = [&](params::ParamId id) {
        const auto key = params::spec(id).key;
        if (lfo.destination2 == key && lfo.depth2 != 0)
            return true;
        if (lfo.destination != key)
            return false;
        if (lfo.depth > 0)
            return true;

        // A primary DEPTH lock on a reachable trigger can activate a zero-depth route.
        const auto& loops = pat.loops;
        const auto grid = model::trackloop::gridOf(length, loops.start[i], loops.length[i], loops.rate[i], loops.reset);
        const int count = grid.points > 0 && grid.points < grid.length ? static_cast<int>(grid.points) : grid.length;
        const bool generated = tr.seq.gen.enabled && ! pat.generatorFrozen(i) && tr.seq.gen.route != model::GenRoute::Gate;
        return std::any_of(pat.locks.begin(), pat.locks.end(), [&](const model::StepLock& l) {
            return l.track == i && l.slot == model::LockSlot::LfoDepth && l.value > 0 &&
                   l.step >= grid.start && l.step < grid.start + count && (generated || ! pat.cells[i][l.step].empty());
        });
    };
    return {routed(params::ParamId::SeqProbability), routed(params::ParamId::TrackMute)};
}
} // namespace domain
