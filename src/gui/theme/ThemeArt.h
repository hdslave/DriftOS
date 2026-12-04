// The HDSLAVE skin's artwork, drawn as DrawList images (Op::Image): the panel-sized backdrop (hdslave's flare,
// resources/theme/hdslave-flare.png, converted by tools/gen/gen_image.py and carried in the program), the selection
// print a selected key or row shows a crop of (fine contour lines on a violet paper) and the knob strip's wash (one
// dithered ramp behind the six readouts, with fine wire rings along its top edge). All three are at the unit's panel
// resolution (the 1280 × 768 canvas at 0.625: 800 × 480 pixels), so on the unit an image pixel is a screen pixel.
// They are made once, on first use, and stay as they are: every call after that only appends a command.
#pragma once

#include "gui/render/DrawList.h"

#include <cstdint>

namespace gui::theme
{
// The backdrop scaled into `bounds` (the canvas).
void drawFlare(DrawList&, RectF bounds);
// The selection print the size of `bounds` (in panel pixels), about the print's busiest row: a crop of the sheet for
// an item up to one swoosh wide (185 pixels: a key, a pad), and for a wider one (a row) one broad swoosh across its
// whole width. Only `ink`'s alpha is used: pass the palette's bg, so the print fades with the screen.
void drawSelectionInk(DrawList&, RectF bounds, std::uint32_t ink);
// The knob strip's wash scaled into `bounds` (the knob strip).
void drawKnobWash(DrawList&, RectF bounds);
} // namespace gui::theme
