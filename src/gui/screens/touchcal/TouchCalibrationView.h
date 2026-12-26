// Calibration crosses in logical 800 × 480 coordinates. The app maps raw panel taps to these targets.
#pragma once

#include <array>

namespace gui::screens::touchcal
{
struct Target
{
    int x = 0, y = 0; // logical 800 × 480
};
// Span the whole panel, leaving room for the cross and a fingertip near the bezel.
inline constexpr std::array<Target, 3> kTargets {{{40, 36}, {760, 36}, {400, 444}}};
inline constexpr Target kCheck {400, 240};
} // namespace gui::screens::touchcal
