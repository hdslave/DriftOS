// The pattern's bars at a glance: a thin strip below the context bar's BAR:BEAT:STEP readout, one cell a bar, in fours.
// In 4-bar mode, bars 1–4 use the blue bank. In 8-bar mode, bars 1–4 use the green bank and bars 5–8 use the blue
// bank (NOIR stays monochrome).
//
//   muted bank    inside the pattern's LENGTH, not playing (a last bar cut short is filled as far as it plays)
//   a thin line   past the pattern's end
//   bright bank   the bar being heard (text-1 while the transport is paused in it)
//   accent mark   under the bar in view: the one the step keys and SEQUENCE show (base::BarSelection)
//
// CLOUD POP uses glass beads for cells and empty rings past the end.
// BAR MODE's 4 BARS shows four wider cells over the same width.
#pragma once

#include "base/Limits.h"
#include "gui/render/DrawList.h"
#include "gui/theme/Theme.h"

#include <string_view>

namespace gui
{
struct BarCounterModel
{
    int bars = base::kBarsPerPattern; // cells: the most bars a pattern may play (BAR MODE)
    int steps = base::kStepsPerBar;   // the steps the pattern plays
    int shown = 0;                    // the bar in view (0-based)
    int play = -1;                    // the bar being heard (0-based), -1 = stopped
    bool playing = false;             // false with `play` set: paused there
};

class BarCounter
{
public:
    // The cell of `bar` along the bottom of `slot`, on the SP-16's own pixels.
    static RectF cell(RectF slot, int bars, int bar) noexcept;
    // The mark under the bar in view.
    static RectF viewMark(RectF cell) noexcept;
    // How much of a cell is filled for a pattern of `steps`.
    static float filled(RectF cell, int steps, int bar) noexcept;
    static void build(DrawList&, const theme::tk::Palette&, RectF slot, const BarCounterModel&,
                      std::string_view position = {});
};
} // namespace gui
