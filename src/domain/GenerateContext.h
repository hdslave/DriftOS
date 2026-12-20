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

private:
    // One preview or WRITE STEPS pass can revisit the same RANDOM HALF
    // neighbours on every step. Only the deterministic draw parity is cached.
    mutable std::array<engine::seq::RandomHalf, base::kTracks> half_{};
};
} // namespace domain
