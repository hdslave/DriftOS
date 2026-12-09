#include "gui/widgets/ListRow.h"

#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/TrackTile.h"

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
        dl.text(left, CapMid{midY}, Align::Left, style, ink, value, 0, {left, right});
}

TextStyleId ListRow::labelStyle(const UiContext& ctx, bool focused) noexcept
{
    return ctx.palette.classic ? TextStyleId::Title : focused ? TextStyleId::BodyStrong : TextStyleId::Body;
}

void ListRow::draw(DrawList& dl, const UiContext& ctx, RectF r, const ListRowModel& m)
{
    const auto& p = ctx.palette;
    const float cy = r.y + r.h / 2;
    if (m.header)
    {
        dl.fill(r, p.surface3);
        const auto style = p.classic ? TextStyleId::BodyStrong : TextStyleId::Caption;
        rowText(dl, ctx, r.x + tk::space[4], r.right() - tk::space[5], cy, style, p.text2, m.label);
        return;
    }
    dl.fill(r, m.zebra % 2 == 0 ? p.surface2 : p.surface1);
    // With a detail column, the Classic cursor lights the focused label cell.
    if (p.classic)
        draw::hline(dl, r.x, r.right(), r.bottom() - 1, p.border);
    const bool split = p.classic && m.valueX >= 0;
    const bool litLabel = split && m.focused && ! p.driftos;
    if (m.focused)
    {
        draw::selectedRow(dl, p, r);
        if (litLabel)
            dl.fill({r.x, r.y, m.valueX - 16, r.h}, p.text1);
        dl.fill({r.x, r.y, 3, r.h}, p.accent);
    }
    const auto ink = m.disabled ? p.text3 : (m.current ? p.accent : p.text1);
    const auto labelStyle = ListRow::labelStyle(ctx, m.focused);
    const float lx = r.x + m.labelX + m.indent;
    const float vx = r.x + (m.valueX >= 0 ? m.valueX : r.w / 2);
    const float textRight = r.right() - (m.current || m.opens ? 48.0f : 24.0f);
    const float labelRight = m.valueX >= 0 || ! m.value.empty() ? vx - 24 : textRight;
    rowText(dl, ctx, lx, labelRight, cy, labelStyle, litLabel ? p.onAccent : ink, m.label);
    if (m.editing)
    {
        const RectF cell{vx - 8, r.y + 4, r.x + r.w - (vx - 8) - 8, r.h - 8};
        dl.fill(cell, p.surface1, tk::radiusS);
        dl.stroke(cell, p.accent, 1.5f, tk::radiusS);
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
