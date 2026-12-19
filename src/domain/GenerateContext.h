#pragma once

#include "domain/StepEdits.h"
#include "engine/seq/Generative.h"

#include <array>

namespace domain
{
// Resolve names and grid information once for a view or print operation, never per step.
struct GenerateContext
{
    GenerateContext(const model::Project&, TrackPattern, double bpm, bool inspectSteps = true);
    engine::seq::RollContext rolls(const engine::seq::GenPosition&, engine::seq::GenClock, int length,
                                   int phase, bool oddStart = false) const noexcept;
    const engine::seq::GenSpec& selected() const noexcept { return tracks[static_cast<std::size_t>(at.track)]; }

    const model::Project& project;
    TrackPattern at;
    std::array<engine::seq::GenSpec, base::kTracks> tracks{};
    unsigned solo = 0, candidates = 0;
    int linked = 0;
    bool responding = false;
};
} // namespace domain
