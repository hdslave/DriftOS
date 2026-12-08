// Instruments and effects draw one canvas pixel per panel pixel from the full body's top left.
#pragma once

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"

#include <algorithm>
#include <cmath>

namespace gui::screens::pluginCanvas
{
inline constexpr RectF body = layout::bodyRects(BodyTemplate::Full).content;

constexpr RectF rect(int width, int height) noexcept
{
    return {body.x, body.y, static_cast<float>(width) * touch::kToCanvas,
            static_cast<float>(height) * touch::kToCanvas};
}

inline int pixel(float point, float origin, int size, float scale = touch::kToCanvas) noexcept
{
    // Touch coordinates have made a round trip through logical pixels.
    return std::clamp(static_cast<int>(std::floor((point - origin) / scale + 1e-3f)), 0, size - 1);
}
} // namespace gui::screens::pluginCanvas
