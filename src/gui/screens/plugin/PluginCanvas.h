// Instruments and effects draw one canvas pixel per panel pixel. Desktop effect editors can center their canvas.
#pragma once

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"

#include <algorithm>
#include <cmath>

namespace gui::screens::pluginCanvas
{
inline constexpr RectF body = layout::bodyRects(BodyTemplate::Full).content;

constexpr RectF rect(int width, int height, bool centered = false) noexcept
{
    // Use the full plug-in canvas as the viewport, and keep its origin on whole panel pixels for touch.
    constexpr int kMaxWidth = 780, kMaxHeight = 285;
    const int left = centered ? (kMaxWidth - width) / 2 : 0;
    const int top = centered ? (kMaxHeight - height) / 2 : 0;
    return {body.x + static_cast<float>(left) * touch::kToCanvas,
            body.y + static_cast<float>(top) * touch::kToCanvas, static_cast<float>(width) * touch::kToCanvas,
            static_cast<float>(height) * touch::kToCanvas};
}

inline int pixel(float point, float origin, int size, float scale = touch::kToCanvas) noexcept
{
    // Touch coordinates have made a round trip through logical pixels.
    return std::clamp(static_cast<int>(std::floor((point - origin) / scale + 1e-3f)), 0, size - 1);
}
} // namespace gui::screens::pluginCanvas
