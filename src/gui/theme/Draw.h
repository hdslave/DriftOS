// Shared drawing primitives of the component library (07-ui-design/components/): the focus ring (UID-150), hairlines,
// the elevation-2 popup panel with its title band and ✕ (popups-and-feedback.md "Layout"), the scrim (overlay token),
// and the section caption on a hairline. Every colour comes from the palette passed in; sizes from the tokens. The
// skins' own faces (a key, a toggle lamp, a plot's recess, a selected row) are here too, so each widget asks for the
// part and the palette's flags choose its look: the token look, the SP-16 Classic geometry (Palette::classic) or the
// HDSLAVE inks on that geometry (Palette::hdslave).
#pragma once

#include "gui/render/DrawList.h"
#include "gui/theme/Theme.h"
#include "gui/theme/ThemeArt.h"

#include <string_view>

namespace gui::draw
{
namespace tk = ::gui::tokens;

// Track IDs on Classic use nine-pixel figures at panel scale. HOME leaves pairs at their natural spacing.
inline void classicTrackNumber(DrawList& dl, RectF chip, std::uint32_t ink, std::string_view number,
                               bool compactPair = true)
{
    dl.text(chip.x + chip.w / 2, chip.y + chip.h / 2 + 1.6f, Align::Centre, TextStyleId::ValueS, ink, number,
            compactPair ? -2.4f : 0.0f);
}

// A key's face: `fill` at the token radius; square with an edge in the Classic geometry. HDSLAVE adds a light top edge
// and a dark foot (a key stands apart from the flat panels behind it) and prints a selected key with its selection ink.
inline void controlFace(DrawList& dl, const tk::Palette& p, RectF r, std::uint32_t fill, float radius,
                        bool selected = false)
{
    dl.fill(r, fill, p.classic ? 2 : radius);
    if (p.hdslave && selected)
        theme::drawSelectionInk(dl, r, p.bg);
    if (p.hdslave)
    {
        dl.stroke({r.x + 0.8f, r.y + 0.8f, r.w - 1.6f, r.h - 1.6f}, p.border, 1.6f);
        dl.fill({r.x + 1.6f, r.y, r.w - 3.2f, 1.6f}, selected ? p.accent : p.borderStrong);
        dl.fill({r.x + 1.6f, r.bottom() - 1.6f, r.w - 3.2f, 1.6f}, p.surface1);
    }
    else if (p.classic)
        dl.stroke({r.x + 0.75f, r.y + 0.75f, r.w - 1.5f, r.h - 1.5f}, p.border, 1.5f, 2);
}

// A toggle's lamp in its slot. HDSLAVE tells on from off by length as well as colour (a short low bar when off).
void toggleLamp(DrawList&, const tk::Palette&, RectF slot, bool on, std::uint32_t onColour, bool disabled = false);

// The recessed surface behind a signal or a step grid (surface-1; HDSLAVE: darker, between bg and surface-1).
void plotPanel(DrawList&, const tk::Palette&, RectF, float radius);

// A focused list row: the accent-weak wash; HDSLAVE prints it with the selection ink and rings it.
void selectedRow(DrawList&, const tk::Palette&, RectF);

// A number plate (a track chip): the token chip; on the HDSLAVE panel a plate with two opposite corners cut.
inline void labelPlate(DrawList& dl, const tk::Palette& p, RectF r, std::uint32_t ink)
{
    if (! p.hdslave)
    {
        dl.fill(r, ink, tk::radiusXs);
        return;
    }
    constexpr int cut = 4;
    dl.fill({r.x, r.y + cut, r.w, r.h - 2 * cut}, ink);
    for (int i = 0; i < cut; ++i)
    {
        const float inset = static_cast<float>(cut - i);
        dl.fill({r.x + inset, r.y + static_cast<float>(i), r.w - inset, 1}, ink);
        dl.fill({r.x, r.bottom() - 1 - static_cast<float>(i), r.w - inset, 1}, ink);
    }
}

// 2 lpx accent ring, 2 lpx outside the item, radius = item radius + 2 (UID-150; mock.py focus()).
inline void focusRing(DrawList& dl, const tk::Palette& p, RectF r, float itemRadius)
{
    if (p.hdslave) // two rings inside the item: accent, then a fine strong border
    {
        dl.stroke({r.x + 1, r.y + 1, r.w - 2, r.h - 2}, p.accent, 2);
        dl.stroke({r.x + 4, r.y + 4, r.w - 8, r.h - 8}, p.borderStrong, 1);
        return;
    }
    if (p.classic) // the stock cursor: a 3 lpx text-1 frame inside the item, its lower right corner cut away
    {
        const float x = r.x + 1, y = r.y + 1, w = r.w - 2, h = r.h - 2;
        const float cut = std::min(16.0f, h / 3);
        dl.fill({x, y, w, 3}, p.text1);
        dl.fill({x, y, 3, h}, p.text1);
        dl.fill({x + w - 3, y, 3, h - cut + 1}, p.text1);
        dl.fill({x, y + h - 3, w - cut + 1, 3}, p.text1);
        for (int i = 0; i < static_cast<int>(cut); ++i)
            dl.fill({x + w - cut - 1 + i, y + h - 3 - i, 3, 3}, p.text1);
        return;
    }
    const float o = tk::sizeFocusRingOffset + tk::borderFocus * 0.5f + 1; // ring centre 4 lpx outside the edge
    dl.stroke({r.x - o, r.y - o, r.w + 2 * o, r.h + 2 * o}, p.accent, tk::borderFocus,
              itemRadius + tk::sizeFocusRingOffset);
}

inline void hline(DrawList& dl, float x0, float x1, float y, std::uint32_t c)
{
    dl.fill({x0, y - 0.5f, x1 - x0, 1}, c);
}
inline void vline(DrawList& dl, float x, float y0, float y1, std::uint32_t c)
{
    dl.fill({x - 0.5f, y0, 1, y1 - y0}, c);
}

// The scrim behind modals (overlay token, 72 % bg) over `r` (UID-125, UID-900).
inline void scrim(DrawList& dl, const tk::Palette& p, RectF r)
{
    dl.fill(r, p.overlay);
}

// Elevation-2 panel: drop shadow, surface-1 body radius 12, 1 lpx border (popups-and-feedback.md "Placement rule").
void panel(DrawList&, const tk::Palette&, RectF r);
// Title band of `bandH` (48 lists/messages, 56 modal/dialog/grid) with the title at x + 24 (or centred) and the ✕ at
// x + w − 28 (UID-900). A hairline closes modal bands.
void titleBand(DrawList&, const tk::Palette&, RectF r, float bandH, std::string_view title, bool centred, bool close,
               bool hairline);
// An 11 lpx caption centred on a hairline (── SLOPE ──, Modal sections); `measure` is the caption width in lpx.
void captionLine(DrawList&, const tk::Palette&, float x, float y, float w, std::string_view caption, float captionW,
                 std::uint32_t background);
} // namespace gui::draw
