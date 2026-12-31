#include "gui/theme/Draw.h"

#include "gui/theme/Glyphs.h"

#include <algorithm>
#include <cmath>

namespace gui::draw
{
void controlFace(DrawList& dl, const tk::Palette& p, RectF r, std::uint32_t fill, float radius, bool selected)
{
    if (p.classic && ! p.driftos)
    {
        dl.fill(r, fill, 2);
        dl.stroke({r.x + 0.75f, r.y + 0.75f, r.w - 1.5f, r.h - 1.5f}, p.border, 1.5f, 2);
        return;
    }
    constexpr float px = 1.6f; // one panel pixel
    const float corner =
        p.noir ? 0.0f : std::min({std::max(radius, static_cast<float>(tk::radiusS)), r.w / 2, r.h / 2});
    if (p.cloudPop)
    {
        const bool raised = r.w >= tk::sizeHitMin && r.h >= tk::sizeHitMin;
        const float round = cloudRadius(r, corner);
        const bool recessed = fill == p.surface3 || fill == p.accent;
        if (raised && !recessed)
        {
            dl.fill({r.x, r.y + 3 * px, r.w, r.h}, theme::withOpacity(p.text1, 0.06f), round);
            dl.fill({r.x, r.y + px, r.w, r.h}, theme::withOpacity(p.text1, 0.10f), round);
        }
        const auto face = fill == p.surface2
                              ? theme::withOpacity(selected ? p.accentWeak : p.surface1, selected ? 0.62f : 0.46f)
                              : fill;
        dl.fill(r, face, round);
        const bool smallKey = fill == p.surface2 && r.w >= tk::sizeHitMin && r.h >= 2 * tk::space[4];
        if ((raised || smallKey) && ! recessed && r.h <= 2 * tk::sizeContextBar)
            theme::drawCloudGloss(dl, {r.x + px, r.y + px, r.w - 2 * px, r.h - 2 * px}, p.onAccent);
        return;
    }
    dl.fill(r, fill, corner);
    if (p.noir)
        return; // The fill is the entire key. Only focus gets an outline.
    const bool flat = flatFaces(p);
    if (p.driftos && selected)
        theme::drawSelectionInk(dl, r, p.bg);
    // Light falls off quickly at the top of a moulded key. Short strips keep it in the same draw batch.
    if (! flat && ! selected && r.h >= 16 * px && r.w > 2 * corner) // lint-ok: minimum key height in panel pixels
    {
        constexpr float light[] = {0.09f, 0.06f, 0.04f, 0.025f, 0.012f};
        const auto highlight = p.outlined ? p.surface1 : p.text2;
        const auto shadow = p.outlined ? p.border : p.bg;
        float top = r.y + px;
        for (const float opacity : light)
        {
            dl.fill({r.x + px, top, r.w - 2 * px, 2 * px}, theme::withOpacity(highlight, opacity), px);
            top += 2 * px;
        }
        dl.fill({r.x + px, r.bottom() - 3 * px, r.w - 2 * px, 2 * px}, theme::withOpacity(shadow, 0.22f), px);
    }
    dl.stroke({r.x + px / 2, r.y + px / 2, r.w - px, r.h - px}, p.border, px, std::max(0.0f, corner - px / 2));
    if (flat)
        return; // DARK keeps just the hairline.
    dl.fill({r.x + corner, r.y, r.w - 2 * corner, px}, selected ? p.accent : p.borderStrong, px / 2);
    dl.fill({r.x + corner, r.bottom() - px, r.w - 2 * corner, px}, p.outlined ? p.border : p.surface1, px / 2);
}

void readoutWell(DrawList& dl, const tk::Palette& p, RectF r)
{
    if (flatFaces(p))
        return;
    if (p.driftos)
        dl.fill({r.x + tk::radiusXs, r.bottom(), r.w - 2 * tk::radiusXs, 1.6f}, p.border, 0.8f);
    dl.fill(r, p.driftos ? p.surface1 : p.bg, tk::radiusXs);
}

void toggleLamp(DrawList& dl, const tk::Palette& p, RectF slot, bool on, std::uint32_t onColour, bool disabled)
{
    if (p.driftos)
    {
        const float width = std::min(slot.w, on ? 40.0f : 14.0f);
        slot.x += (slot.w - width) / 2;
        slot.w = width;
        if (! on)
            slot.h = 2;
    }
    const auto offColour = disabled || p.driftos ? p.border : p.borderStrong;
    dl.fill(slot, on ? onColour : offColour, slot.h / 2);
}

std::uint32_t plotPanelInk(const tk::Palette& p) noexcept
{
    // Both inks fade with the screen: mix their colours and keep the panel's transition alpha.
    return p.driftos ? (p.surface1 & 0xff000000u) | (theme::mix(p.bg, p.surface1, 0.44f) & 0x00ffffffu) : p.surface1;
}

void plotPanel(DrawList& dl, const tk::Palette& p, RectF r, float radius)
{
    const auto fill = plotPanelInk(p);
    if (p.cloudPop)
    {
        const float round = cloudRadius(r, radius);
        dl.fill(r, fill, round);
        dl.stroke(r, theme::withOpacity(p.border, 0.30f), tk::borderHairline, round);
    }
    else if (p.outlined)
        controlFace(dl, p, r, fill, radius);
    else
        dl.fill(r, fill, p.noir ? 0 : radius);
}

void selectedRow(DrawList& dl, const tk::Palette& p, RectF r)
{
    if (p.cloudPop)
    {
        dl.fill({r.x, r.y + 1, r.w, r.h - 2}, p.accentWeak, tk::radiusL);
        dl.fill({r.x + 5, r.y + 8, 4, r.h - 16}, p.accent, 2);
        return;
    }
    dl.fill(r, p.accentWeak);
    if (p.noir)
        dl.fill({r.x, r.y, 3.2f, r.h}, p.accent);
    if (p.driftos)
    {
        theme::drawSelectionInk(dl, r, p.bg);
        focusRing(dl, p, r, 0);
    }
}

void classicFocusRing(DrawList& dl, const tk::Palette& p, RectF r)
{
    constexpr float pixel = 1.6f; // 800 px across the 1280 lpx canvas
    constexpr int edge = 2;
    const int left = static_cast<int>(std::ceil(r.x / pixel));
    const int top = static_cast<int>(std::ceil(r.y / pixel));
    const int right = static_cast<int>(std::floor(r.right() / pixel));
    const int bottom = static_cast<int>(std::floor(r.bottom() / pixel));
    const int width = right - left, height = bottom - top;
    if (width <= 2 * edge || height <= 2 * edge)
        return;

    const auto fill = [&](int x, int y, int w, int h, bool gap = false)
    {
        dl.fill({static_cast<float>(x) * pixel, static_cast<float>(y) * pixel, static_cast<float>(w) * pixel,
                 static_cast<float>(h) * pixel},
                gap ? p.bg : p.text1);
    };
    const int cut = std::min({13, width / 3, height / 3});
    fill(left, top, width, edge);
    fill(left, top + edge, edge, height - edge);
    if (cut <= 2 * edge) // too small for a distinct tip and gap
    {
        fill(right - edge, top + edge, edge, height - edge);
        fill(left + edge, bottom - edge, width - 2 * edge, edge);
        return;
    }
    fill(right - edge, top + edge, edge, height - cut - edge);
    // Adjacent runs keep the seam visible on coloured faces without double painting during fades.
    for (int row = 0; row < cut; ++row)
    {
        const int y = bottom - cut + row;
        const int outer = right - row;
        const int inner = row >= cut - edge ? left + edge : outer - edge - 1;
        fill(inner, y, outer - inner, 1);
        if (row > 0)
            fill(outer, y, std::min(row, edge), 1, true);
        if (row > edge)
            fill(outer + edge, y, row - edge, 1);
    }
}

void panel(DrawList& dl, const tk::Palette& p, RectF r)
{
    if (p.driftos)
    {
        dl.fill(r, p.surface2, tk::radiusL);
        dl.stroke(r, p.borderStrong, 2, tk::radiusL);
        return;
    }
    if (p.classic || p.noir)
    {
        controlFace(dl, p, r, p.surface1, 2);
        return;
    }
    if (p.cloudPop)
    {
        // Keep the modal interior opaque so covered text cannot bleed through.
        dl.fill({r.x, r.y + 9, r.w, r.h}, theme::withOpacity(p.text1, 0.13f), 22);
        dl.fill({r.x, r.y + 4, r.w, r.h}, theme::withOpacity(p.text1, 0.18f), 22);
        dl.fill(r, p.surface1, 22);
        return;
    }
    // Elevation 2: the token's drop shadow (offset y, 40 % black) drawn as one rect 1 lpx larger (mock.py panel()).
    dl.fill({r.x - 1, r.y + tk::elevation2OffsetY - 1, r.w + 2, r.h + 2},
            theme::withOpacity(tk::elevation2Shadow, (p.bg >> 24) / 255.0f), tk::radiusL + 1);
    dl.fill(r, p.surface1, tk::radiusL);
    dl.stroke(r, p.border, tk::elevation2Border, tk::radiusL);
}

void titleBand(DrawList& dl, const tk::Palette& p, RectF r, float bandH, std::string_view title, bool centred,
               bool close, bool hairline)
{
    const auto band = p.cloudPop ? theme::withOpacity(p.surface2, 0.72f) : p.classic ? p.accentWeak : p.surface2;
    if (p.cloudPop)
        dl.fill({r.x + 6, r.y + 5, r.w - 12, bandH - 8}, band, 18);
    else
    {
        dl.fill({r.x, r.y, r.w, bandH}, band, p.noir ? 0 : (p.classic && ! p.driftos ? 2 : tk::radiusL));
        dl.fill({r.x, r.y + bandH - tk::radiusL, r.w, static_cast<float>(tk::radiusL)}, band);
        if (hairline)
            hline(dl, r.x, r.x + r.w, r.y + bandH, p.border);
    }
    const float cy = r.y + bandH / 2;
    if (centred)
        dl.text(r.x + r.w / 2, CapMid{cy}, Align::Centre, TextStyleId::Title, p.text1, title);
    else
        dl.text(r.x + tk::space[5], CapMid{cy}, Align::Left, TextStyleId::Title, p.text1, title);
    if (close) // ✕ centred at x + w − 28 (a 44 × 44 hit area around it)
        glyph::draw(dl, glyph::Kind::Close, r.x + r.w - 28 - 12, cy - 12, tk::sizeIcon, p.text2);
}

void captionLine(DrawList& dl, const tk::Palette& p, float x, float y, float w, std::string_view caption,
                 float captionW, std::uint32_t background)
{
    const float cw = captionW + 20;
    if (p.cloudPop)
    {
        const auto hair = theme::withOpacity(p.border, 0.45f);
        if (w > cw + 12)
        {
            hline(dl, x + 6, x + (w - cw) / 2, y, hair);
            hline(dl, x + (w + cw) / 2, x + w - 6, y, hair);
        }
    }
    else
    {
        hline(dl, x, x + w, y, p.border);
        dl.fill({x + w / 2 - cw / 2, y - 8, cw, 16}, background);
    }
    dl.text(x + w / 2, CapMid{y}, Align::Centre, TextStyleId::Caption, p.text2, caption);
}
} // namespace gui::draw
