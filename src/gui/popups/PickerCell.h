// What the grids of SELECT FX and SELECT PLUGIN draw in a GridPopup's cells (GridRequest::drawCell): the entry's icon, a
// caption under its label (what a group holds), and once per page, with its first cell, the note after the title.
#pragma once

#include "gui/core/Popup.h"
#include "gui/core/UiState.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/EffectIcon.h"

#include <string_view>

namespace gui::popups
{
inline constexpr float kPickerNoteY = 29;     // the note, popup-relative; its x follows the title's width
inline constexpr float kPickerCaptionY = 134; // the caption, cell-relative (its capitals' middle)

inline void drawPickerCell(DrawList& dl, const GridCell& c, float noteX, std::string_view note,
                           std::string_view caption = {})
{
    EffectIcon::draw(dl, c.icon, c.icon48.x, c.icon48.y, 48, c.ink);
    const auto& p = c.palette != nullptr ? *c.palette : theme::palette(true);
    if (! caption.empty())
        dl.text(c.cell.x + c.cell.w / 2, CapMid{c.cell.y + kPickerCaptionY}, Align::Centre, TextStyleId::Caption,
                p.text3, caption);
    if (c.slotOnPage == 0) // from the popup's top-left, which follows its open animation
        dl.text(c.popup.x + noteX, c.popup.y + kPickerNoteY, Align::Left, TextStyleId::Caption, p.text2, note);
}

inline void pluginCount(FixedText<24>& out, int count)
{
    if (count == 1)
        out.set("1 PLUG-IN");
    else
        out.format("%d PLUG-INS", count);
}
} // namespace gui::popups
