#include "gui/widgets/Button.h"

#include "gui/theme/Draw.h"

#include <algorithm>

namespace gui
{
namespace tk = ::gui::tokens;

TextStyleId controlLabelStyle(const UiContext& ctx, std::string_view legend, float keyWidth)
{
    if (! ctx.palette.hdslave || ! ctx.measure)
        return TextStyleId::Label;
    const float room = keyWidth - 2 * tk::space[3];
    for (const auto style : {TextStyleId::ValueS, TextStyleId::Body})
        if (ctx.measure(style, legend) <= room)
            return style;
    return TextStyleId::Label;
}

void Button::draw(DrawList& dl, const UiContext& ctx, RectF r, const ButtonModel& m)
{
    const auto& p = ctx.palette;
    const bool primary = m.style == ButtonStyle::Primary && ! m.disabled;
    // HDSLAVE: a primary key is a raised face with text-1, not an accent fill.
    const auto fill = m.disabled
                          ? p.surface1
                          : (primary ? (p.hdslave ? p.surface3 : p.accent) : (m.pressed ? p.surface3 : p.surface2));
    draw::controlFace(dl, p, r, fill, tk::radiusS, m.focused);
    const auto ink = m.disabled ? p.text3
                                : (primary ? (p.hdslave ? p.text1 : p.onAccent)
                                           : (m.style == ButtonStyle::Destructive ? p.rec : p.text1));
    const float cx = r.x + r.w / 2, cy = r.y + r.h / 2 + 1;
    const auto label = controlLabelStyle(ctx, m.label, r.w);
    if (m.line2.empty())
        dl.text(cx, cy, Align::Centre, label, ink, m.label);
    else
    {
        const float offset = p.hdslave ? 11.0f : 9.0f;
        dl.text(cx, cy - offset, Align::Centre, label, ink, m.label);
        dl.text(cx, cy + offset, Align::Centre, controlLabelStyle(ctx, m.line2, r.w), ink, m.line2);
    }
    if (m.focused)
        draw::focusRing(dl, p, r, tk::radiusS);
}

RectF hitArea(RectF v) noexcept
{
    const float min = tk::sizeHitMin;
    const float w = std::max(v.w, min), h = std::max(v.h, min);
    return {v.x - (w - v.w) / 2, v.y - (h - v.h) / 2, w, h};
}
} // namespace gui
