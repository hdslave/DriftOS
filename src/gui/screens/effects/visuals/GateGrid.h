#pragma once

#include "base/TranceGatePattern.h"
#include "gui/screens/effects/visuals/VisualModel.h"

namespace gui::screens::fxvis
{
// Drawing and touch share four equal-height rows. The numbered bottom row clears a step.
struct GateGrid
{
    RectF zone;
    float start() const noexcept { return zone.x + 56; }
    float pitch() const noexcept { return (zone.w - 64) / base::trance::kSteps; }
    float top() const noexcept { return zone.y + 8; }
    float row() const noexcept { return (zone.h - 8) / 4; }
    int stepAt(float x) const noexcept
    {
        return std::clamp(static_cast<int>((x - start()) / pitch()), 0, base::trance::kSteps - 1);
    }
    int levelAt(float y) const noexcept { return std::clamp(3 - static_cast<int>((y - top()) / row()), 0, 3); }
};
} // namespace gui::screens::fxvis
