// NOIR sets short captions in spaced capitals and aligns two-digit indices across the sampler.
#pragma once

#include "gui/core/Widget.h"

namespace gui::noir
{
// Keep the normal spacing on long names, without truncating them to make room for extra tracking.
inline float tracking(const UiContext& ctx, TextStyleId style, std::string_view text, float room, float gap = 1.6f)
{
    if (! ctx.palette.noir || ! ctx.measure)
        return 0;
    // Ease the tracking down in half-pixel steps as a label approaches its margin.
    for (; gap >= 0.8f; gap -= 0.8f)
        if (spacedTextWidth(ctx.measure, style, text, gap) <= room)
            return gap;
    return 0;
}

// Invert the ink on the masthead and the selected pad. Preserve alpha during fades.
inline tokens::Palette paper(const tokens::Palette& ink)
{
    auto p = ink;
    p.surface1 = p.surface3 = ink.text2;
    p.surface2 = ink.text1;
    p.border = p.borderStrong = ink.text3;
    p.text1 = p.accent = p.meterMid = p.play = ink.bg;
    p.text2 = p.meterLow = ink.surface3;
    p.text3 = p.warn = ink.border;
    p.onAccent = ink.text1;
    p.accentWeak = ink.text2;
    return p;
}

// Two figures and a mute strike, from the small mixer key to the large index on a loaded pad.
inline void trackNumber(DrawList& dl, float cx, float cy, std::string_view number, std::uint32_t ink, bool muted,
                        bool large = false)
{
    dl.text(cx, CapMid{cy}, Align::Centre, large ? TextStyleId::Display : TextStyleId::ValueS, ink, number);
    if (muted)
    {
        const float half = large ? 37 : 16;
        dl.fill({cx - half, cy - 1.6f, 2 * half, 3.2f}, ink);
    }
}
} // namespace gui::noir
