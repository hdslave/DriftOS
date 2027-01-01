// Panel-sized artwork for the DRIFTOS and CLOUD POP skins, embedded as 800 × 480 pixels.
// DRIFTOS also draws a selection print and a continuous wash behind the knob strip. These are
// made on first use. Subsequent frames only append commands for the persistent images.
#pragma once

#include "gui/render/DrawList.h"

#include <cstdint>

namespace gui::theme
{
// The backdrops are packed inside the program. Each is unpacked when it is first drawn, or by this, on any thread.
void unpackBackdrops();
// Static backdrops at panel resolution.
void drawFlare(DrawList&, RectF bounds);
void drawCloudPop(DrawList&, RectF bounds, bool grid);
inline constexpr float cloudPadRadius = 28.8f; // 18 pixels on the panel
// A darker patch of sky needs more frost behind a populated track's two lines.
float cloudPadOpacity(int track, bool selected);
void drawCloudPadRim(DrawList&, RectF bounds, std::uint32_t ink, bool focus);
// One curved reflection shared by every Cloud Pop key. The ink supplies the screen fade.
void drawCloudGloss(DrawList&, RectF bounds, std::uint32_t ink);
// The selection print inside a two-pixel rim, centred on the print's busiest row at panel resolution. Only
// `ink`'s alpha is used: pass the palette's bg, so the print fades with the screen.
void drawSelectionInk(DrawList&, RectF bounds, std::uint32_t ink);
// The knob strip's wash scaled into `bounds` (the knob strip).
void drawKnobWash(DrawList&, RectF bounds);
} // namespace gui::theme
