// MotionBadge: MOTION RECORD's M (ported from tristantinus's SP-16 APP, its own design) on whatever holds a recorded
// lane in the current pattern: a knob column, a HOME tile, a MIXER / OUTPUT SETTING strip. A 36 × 28 chip with a bold
// M in the theme's accent (the selection ink of tokens.json, so it follows the skin), text-3 when the lane is OFF, the
// REC colour while a move records it, and dim (the accent's weak fill, the M in the accent) while a control takes it
// over with REC off. A tap on it opens RECORDED MOTION on that lane; SHIFT + tap clears the lane (the app asks first).
// Message thread; draws only.
#pragma once

#include "gui/core/Widget.h"

#include <cstdint>

namespace gui
{
enum class MotionMark : std::uint8_t
{
    None,
    On,       // a lane plays
    Off,      // a lane is kept but switched OFF
    Recording, // a move records it now
    TakenOver  // REC off, a control took it over until the pass ends
};

struct MotionBadge
{
    static constexpr float kW = 36, kH = 28;
    // A badge whose top-right corner is at (right, top).
    static constexpr RectF at(float right, float top) noexcept { return {right - kW, top, kW, kH}; }
    static void draw(DrawList&, const UiContext&, RectF, MotionMark);
};
} // namespace gui
