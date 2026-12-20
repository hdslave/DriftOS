// Calibration crosses in logical 800 × 480 coordinates. The app maps raw panel taps to these targets.
#pragma once

#include <array>

namespace gui::screens::touchcal
{
struct Target
{
    int x = 0, y = 0; // logical 800 × 480
};
// Top left, top right, bottom centre: inside the body (canvas y 136–624 = logical 85–390), far apart.
inline constexpr std::array<Target, 3> kTargets {{{64, 112}, {736, 112}, {400, 368}}};
} // namespace gui::screens::touchcal
