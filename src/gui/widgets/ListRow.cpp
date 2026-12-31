#include "gui/widgets/ListRow.h"

#include "gui/theme/CloudPop.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <cstring>
#include <span>

namespace gui
{
namespace tk = ::gui::tokens;
namespace
{
void rowText(DrawList& dl, const UiContext& ctx, float x, float right, float y, TextStyleId style,
             std::uint32_t ink, std::string_view text)
{
    if (x >= right || text.empty())
        return;
    char fitted[160];
    const float room = right - x;
    text = TrackTile::middleTruncate(text, room, style, ctx.measure, fitted, sizeof fitted);
    dl.text(x, CapMid{y}, Align::Left, style, ink, text, 0, {x, right});
}

// `text`, or its start and "…" where it is wider than `room`. "" where not even one letter fits.
std::string_view endTruncate(std::string_view text, float room, TextStyleId style, const TextMeasure& measure,
                             std::span<char> out)
{
    if (! measure || measure(style, text) <= room)
        return text;
    const auto cut = [&](std::size_t keep) -> std::string_view
    {
        while (keep > 0 && (static_cast<unsigned char>(text[keep]) & 0xC0) == 0x80)
            --keep;
        while (keep > 0 && text[keep - 1] == ' ')
            --keep;
        if (keep == 0)
            return {};
        std::memcpy(out.data(), text.data(), keep);
        std::memcpy(out.data() + keep, "\xE2\x80\xA6", 3);
        return {out.data(), keep + 3};
    };
    std::size_t fits = 0, over = std::min(text.size(), out.size() - 2);
    while (over - fits > 1)
    {
        const auto middle = fits + (over - fits) / 2;
        (measure(style, cut(middle)) <= room ? fits : over) = middle;
    }
    return cut(fits);
}
} // namespace

void ListRow::drawValue(DrawList& dl, const UiContext& ctx, float left, float right, float midY, TextStyleId style,
                        std::uint32_t ink, std::string_view value, bool scroll)
{
    if (left >= right || value.empty())
        return;
    if (scroll)
    {
        auto valueCtx = ctx;
        valueCtx.scrollNames = true;
        TrackTile::drawName(dl, valueCtx, left, midY + capMidAboveCentre(style), right - left, style, ink, value);
    }
    else
    {
        // Leave a whole final glyph before the edge of an idle glass cell.
        // On focus the marquee still gets the original, unabridged value.
        char fitted[256];
        if (ctx.palette.cloudPop)
            value = endTruncate(value, right - left, style, ctx.measure, fitted);
        dl.text(left, CapMid{midY}, Align::Left, style, ink, value, 0, {left, right});
    }
}

// A row's label in title in every theme (as SP-16 CLASSIC set it first), focused or not, so it keeps its width as the
// focus moves.
TextStyleId ListRow::labelStyle(const UiContext&, bool) noexcept
{
    return TextStyleId::Title;
}

void ListRow::draw(DrawList& dl, const UiContext& ctx, RectF r, const ListRowModel& m)
{
    const auto& p = ctx.palette;
    const float cy = r.y + r.h / 2;
    if (m.header)
    {
        if (m.glassBacking)
            dl.fill(theme::cloud::listFace(r), theme::withOpacity(p.surface3, 0.52f), 14);
        else
            dl.fill(r, p.surface3);
        const float inset = m.glassBacking ? 24 : tk::space[4];
        rowText(dl, ctx, r.x + inset, r.right() - tk::space[5], cy, TextStyleId::BodyStrong, p.text2, m.label);
        return;
    }
    if (m.glassBacking)
    {
        const auto face = theme::cloud::listFace(r);
        dl.fill(face, theme::withOpacity(p.surface1, m.zebra % 2 == 0 ? 0.38f : 0.27f), 14);
        if (m.focused)
        {
            dl.fill(face, theme::withOpacity(p.accentWeak, 0.72f), 14);
            dl.stroke({face.x + 1, face.y + 1, face.w - 2, face.h - 2}, p.accent, 2, 13);
        }
    }
    else if (p.cloudPop)
        dl.fill({r.x, r.y + 1, r.w, r.h - 2}, theme::withOpacity(p.surface1, m.zebra % 2 == 0 ? 0.68f : 0.48f),
                tk::radiusL);
    else
    {
        dl.fill(r, m.zebra % 2 == 0 ? p.surface2 : p.surface1);
        draw::hline(dl, r.x, r.right(), r.bottom() - 1, p.border);
    }
    // With another column, the Classic cursor lights the focused label cell.
    const float labelEnd = m.noteX >= 0 ? m.noteX : m.valueX;
    const bool litLabel = labelEnd >= 0 && p.classic && m.focused && ! p.driftos;
    if (m.focused && ! m.glassBacking)
    {
        draw::selectedRow(dl, p, r);
        if (litLabel)
            dl.fill({r.x, r.y, labelEnd - 16, r.h}, p.text1);
        if (!p.cloudPop)
            dl.fill({r.x, r.y, 3, r.h}, p.accent);
    }
    const auto ink = m.disabled ? p.text3 : (m.current ? p.accent : p.text1);
    const auto labelStyle = ListRow::labelStyle(ctx, m.focused);
    const float lx = r.x + m.labelX + m.indent;
    const float vx = r.x + (m.valueX >= 0 ? m.valueX : r.w / 2);
    const float textRight = r.right() - (m.current || m.opens ? 48.0f : 24.0f);
    const float beforeValue = m.valueX >= 0 || ! m.value.empty() ? vx - 24 : textRight;
    const bool noted = m.noteX >= 0 && ! m.note.empty();
    const float nx = r.x + m.noteX;
    rowText(dl, ctx, lx, noted ? nx - 24 : beforeValue, cy, labelStyle, litLabel ? p.onAccent : ink, m.label);
    if (noted && nx < beforeValue)
    {
        const auto quiet = m.focused && ! m.disabled ? p.text2 : p.text3;
        char fitted[256];
        if (m.scrollNote)
            drawValue(dl, ctx, nx, beforeValue, cy, TextStyleId::Body, quiet, m.note, true);
        else
            dl.text(nx, CapMid{cy}, Align::Left, TextStyleId::Body, quiet,
                    endTruncate(m.note, beforeValue - nx, TextStyleId::Body, ctx.measure, fitted), 0,
                    {nx, beforeValue});
    }
    if (m.editing)
    {
        const float inset = m.glassBacking ? 7 : 4;
        const float radius = m.glassBacking ? 10 : tk::radiusS;
        const RectF cell{vx - 8, r.y + inset, r.x + r.w - (vx - 8) - 8, r.h - 2 * inset};
        dl.fill(cell, m.glassBacking ? theme::withOpacity(p.surface1, 0.83f) : p.surface1, radius);
        dl.stroke(cell, p.accent, 1.5f, radius);
        dl.text(cell.x + 16, cy, Align::Centre, TextStyleId::Title, p.accent, "\xE2\x80\xB9");
        if (m.scrollValue)
            drawValue(dl, ctx, cell.x + 40, cell.right() - 36 - m.trailingValueWidth, cy, labelStyle, p.text1, m.value,
                      m.focused);
        else
            rowText(dl, ctx, cell.x + 40, cell.right() - 36, cy, labelStyle, p.text1, m.value);
        dl.text(cell.x + cell.w - 16, cy, Align::Centre, TextStyleId::Title, p.accent, "\xE2\x80\xBA");
    }
    else if (! m.value.empty())
        rowText(dl, ctx, vx, textRight, cy, TextStyleId::Body, m.disabled ? p.text3 : p.text2, m.value);
    if (m.current)
        glyph::draw(dl, glyph::Kind::Check, r.x + r.w - 32 - 10, cy - 10, 20, p.accent);
    else if (m.opens)
        dl.text(r.x + r.w - 24, cy, Align::Centre, TextStyleId::Title, p.text3, "\xE2\x80\xBA");
}
} // namespace gui
