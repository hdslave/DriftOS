#pragma once
#include "base/Limits.h"
#include <algorithm>

namespace model
{
// Absolute piano-roll positions at 480 PPQ. The step is only a projection for buttons and locks.
struct MidiNote
{
    static constexpr int ticks = 120;
    static constexpr int limit = ticks * base::kStepsPerPattern;
    int track = 0, pitch = 60, velocity = 100, start = 0, length = ticks, original = -1;
    bool followSwing = true; // raw takes and explicitly swung grids already include their timing
    int step(int span) const noexcept
    {
        return std::min((std::clamp(start, 0, limit - 1) + ticks / 2) / ticks,
                        std::clamp(span, 1, base::kStepsPerPattern) - 1);
    }
    bool valid() const noexcept
    {
        return track >= 0 && track < base::kTracks && pitch >= 0 && pitch <= 127 && velocity > 0 &&
               velocity <= 127 && start >= 0 && start < limit && length > 0 && length <= limit;
    }
    friend bool operator==(const MidiNote&, const MidiNote&) = default;
};
}
