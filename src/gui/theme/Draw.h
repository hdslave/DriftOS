// Shared drawing primitives of the component library (07-ui-design/components/): the focus ring (UID-150), hairlines,
// the elevation-2 popup panel with its title band and ✕ (popups-and-feedback.md "Layout"), the scrim (overlay token),
// and the section caption on a hairline. Every colour comes from the palette passed in; sizes from the tokens. The
// skins' own faces (a key, a toggle lamp, a plot's recess, a selected row) are here too, so each widget asks for the
// same part at the same bounds and the palette chooses its finish.
#pragma once

#include "gui/render/DrawList.h"
#include "gui/theme/Theme.h"
#include "gui/theme/ThemeArt.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace gui::draw
{
namespace tk = ::gui::tokens;

// How far the ink of a track ID sits right of its centre, in canvas units. VALUE S figures are tabular: each sits in
// the widest digit's cell, so a narrow "1" leaves an empty gap on its left and "10" … "16" lean right in their chip
// (about a pixel on the unit) while "11" stays centred. The table holds each figure's ink edges in em, measured from
// its pen within the cell (Inter Medium, the weight VALUE S uses; tools/gen/gen_atlas.py centres the figures). The
// cell width (tokens::valueS.tracking included) and the em come from the tokens. Classic is drawn on the panel's own
// pixels, and the figures land on whole pixels there, so the shift is whole panel pixels too (a smaller nudge would
// leave the same pixels lit).
inline float classicTrackNumberInkShift(std::string_view number, float trackingPx) noexcept
{
    constexpr float kPanelPixel = 1.6f; // canvas units per pixel on the SP-16
    constexpr float kInkLeft[10] = {0.060f, 0.167f, 0.089f, 0.070f, 0.056f, 0.083f, 0.087f, 0.087f, 0.068f, 0.087f};
    constexpr float kInkRight[10] = {0.595f, 0.455f, 0.570f, 0.587f, 0.603f, 0.575f, 0.569f, 0.570f, 0.588f, 0.569f};
    constexpr float kCellEm = 0.65625f; // Inter's widest figure ("4")
    auto digit = [](char c) noexcept { return c >= '0' && c <= '9' ? c - '0' : -1; };
    if (number.empty())
        return 0;
    const int first = digit(number.front());
    const int last = digit(number.back());
    if (first < 0 || last < 0)
        return 0;
    const float em = tk::valueS.size;
    const float cell = (kCellEm + tk::valueS.tracking) * em;
    const auto n = static_cast<float>(number.size());
    const float width = n * cell + (n - 1) * trackingPx; // as GlyphAtlas::measure counts it
    const float inkLeft = kInkLeft[first] * em;
    const float inkRight = (n - 1) * (cell + trackingPx) + kInkRight[last] * em;
    return std::round((inkLeft + inkRight - width) / 2 / kPanelPixel) * kPanelPixel;
}

// Classic track IDs in the channel strips (Mixer and Cue) use compact tabular figures centred on their ink.
inline void classicTrackNumber(DrawList& dl, RectF chip, std::uint32_t ink, std::string_view number)
{
    constexpr float tracking = -2.4f;
    dl.text(chip.x + chip.w / 2 - classicTrackNumberInkShift(number, tracking), CapMid{chip.y + chip.h / 2},
            Align::Centre, TextStyleId::ValueS, ink, number, tracking);
}

// DARK and NOIR use a single hairline edge. Classic and DRIFTOS share geometry, and LIGHT has outlined keys.
inline bool flatFaces(const tk::Palette& p) noexcept
{
    return ! p.classic && ! p.outlined;
}

// Key geometry is shared with hit testing. A rounded edge stays inside those same bounds.
void controlFace(DrawList&, const tk::Palette&, RectF, std::uint32_t fill, float radius, bool selected = false);

// A readout set into a key (DARK and NOIR: none, the readout sits on the key). Only DRIFTOS adds a fine lower lip.
void readoutWell(DrawList&, const tk::Palette&, RectF);

// A toggle's lamp in its slot. DRIFTOS tells on from off by length as well as colour (a short low bar when off).
void toggleLamp(DrawList&, const tk::Palette&, RectF slot, bool on, std::uint32_t onColour, bool disabled = false);

// The recessed surface behind a signal or a step grid (surface-1; DRIFTOS: darker, between bg and surface-1).
void plotPanel(DrawList&, const tk::Palette&, RectF, float radius);
std::uint32_t plotPanelInk(const tk::Palette&) noexcept; // plotPanel's face

// A focused list row: the accent-weak wash; DRIFTOS prints it with the selection ink and rings it.
void selectedRow(DrawList&, const tk::Palette&, RectF);

// Classic includes its own filled corner, separated from the frame by a dark diagonal.
void classicFocusRing(DrawList&, const tk::Palette&, RectF);

// Keep focus inside the touch target. SP-16 CLASSIC keeps its diagonal cursor.
inline float cloudRadius(RectF r, float minimum)
{
    const bool large = r.w >= tk::sizeHitMin && r.h >= tk::sizeHitMin;
    const float round = large ? std::max(minimum, std::min(20.0f, 0.28f * r.h)) : minimum;
    return std::min({round, r.w / 2, r.h / 2});
}

// A pane on a pre-rendered sheet needs only its state tint.
inline void panelFace(DrawList& dl, const tk::Palette& p, RectF r, std::uint32_t fill, float radius,
                      bool selected = false)
{
    if (! p.cloudPop)
    {
        controlFace(dl, p, r, fill, radius, selected);
        return;
    }
    const float opacity = fill == p.surface1 ? 0.62f : selected ? 0.50f : 0.14f;
    dl.fill(r, theme::withOpacity(selected ? p.accentWeak : p.surface1, opacity), cloudRadius(r, radius));
}

inline void focusRing(DrawList& dl, const tk::Palette& p, RectF r, float itemRadius)
{
    if (p.classic && ! p.driftos)
    {
        classicFocusRing(dl, p, r);
        return;
    }
    if (p.cloudPop)
        itemRadius = cloudRadius(r, itemRadius);
    constexpr float inset = 1.6f;
    dl.stroke({r.x + inset, r.y + inset, r.w - 2 * inset, r.h - 2 * inset}, p.accent, 2 * inset,
              p.noir ? 0.0f : std::max(0.0f, itemRadius - inset));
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
