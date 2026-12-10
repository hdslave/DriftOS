// BAR MODE (UTILITY › PLAYBACK › SEQUENCE, seq.barMode, a machine preference, not saved with the project):
//
//   8 BARS  (the default) a pattern runs for up to 128 steps; SHIFT + BAR reaches bars 5–8.
//   4 BARS  works as stock: every pattern plays, shows and edits at most its first 64 steps, and the panel and the
//           screens show no bars 5–8. A longer LENGTH stays stored with its steps, and comes back in 8 BARS.
//
// Everything that plays or shows a pattern reads its length through playedSteps(); only an edit of LENGTH writes the
// stored one.
#pragma once

#include "base/Limits.h"
#include "model/Project.h"

#include <algorithm>
#include <cstdint>

namespace model
{
enum class BarMode : std::uint8_t { Four, Eight }; // seq.barMode 0 / 1

inline constexpr BarMode kDefaultBarMode = BarMode::Eight;

constexpr BarMode barModeOf(int setting) noexcept
{
    return setting == 0 ? BarMode::Four : BarMode::Eight;
}
constexpr int maxBars(BarMode m) noexcept
{
    return m == BarMode::Four ? base::kStockBarsPerPattern : base::kBarsPerPattern;
}
constexpr int maxSteps(BarMode m) noexcept
{
    return maxBars(m) * base::kStepsPerBar;
}
// The steps a pattern of `length` plays and shows when patterns may hold at most `maxSteps` (1 … maxSteps).
constexpr int playedSteps(int length, int maxSteps) noexcept
{
    return std::clamp(length, 1, std::clamp(maxSteps, 1, base::kStepsPerPattern));
}
// A private copy that plays as `maxSteps` allows (an offline render, FREEZE TO PATTERN): every LENGTH cut to it.
inline void capLengths(Project& copy, int maxSteps) noexcept
{
    for (auto& scene : copy.scenes)
        for (auto& pattern : scene.patterns)
            pattern.length = std::min(pattern.length, playedSteps(pattern.length, maxSteps));
}
} // namespace model
