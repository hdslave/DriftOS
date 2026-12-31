#include "gui/widgets/Button.h"

#include "gui/theme/Draw.h"
#include "gui/theme/Noir.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>

namespace gui
{
namespace tk = ::gui::tokens;

TextStyleId controlLabelStyle(const UiContext& ctx, std::string_view legend, float keyWidth)
{
    // A legend is set as large as its key allows and steps down a size at a time before it is shortened: from
    // body-strong in SP-16 CLASSIC and LIGHT (CLASSIC's key type), from value-s in DRIFTOS, which sets its keys larger,
    // from label in DARK and NOIR, whose flat keys keep one quiet legend size.
    const float room = keyWidth - 2 * tk::space[3];
    if (! ctx.measure)
        return TextStyleId::Label;
    if (ctx.palette.driftos)
        return fitStyle(ctx.measure, {TextStyleId::ValueS, TextStyleId::Body, TextStyleId::Label, TextStyleId::Caption},
                        legend, room);
    if (draw::flatFaces(ctx.palette)) // DARK and NOIR use one small-caps size.
        return fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, legend, room);
    return fitStyle(ctx.measure, {TextStyleId::BodyStrong, TextStyleId::Label, TextStyleId::Caption}, legend, room);
}

void Button::draw(DrawList& dl, const UiContext& ctx, RectF r, const ButtonModel& m)
{
    const auto& p = ctx.palette;
    const bool primary = m.style == ButtonStyle::Primary && ! m.disabled;
    // DRIFTOS: a primary key is a raised face with text-1, not an accent fill.
    const auto fill = m.disabled
                          ? p.surface1
                          : (primary ? (p.driftos ? p.surface3 : p.accent) : (m.pressed ? p.surface3 : p.surface2));
    const auto face = p.cloudPop && m.disabled ? theme::withOpacity(fill, 0.64f) : fill;
    draw::controlFace(dl, p, r, face, tk::radiusS, m.focused);
    const auto ink = m.disabled ? p.text3
                                : (primary ? (p.driftos ? p.text1 : p.onAccent)
                                           : (m.style == ButtonStyle::Destructive ? p.rec : p.text1));
    const float room = r.w - 2 * tk::space[3];
    const float cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    auto style = controlLabelStyle(ctx, m.label, r.w);
    if (! m.line2.empty())
    {
        const auto second = controlLabelStyle(ctx, m.line2, r.w);
        if (theme::textStyle(second).size < theme::textStyle(style).size)
            style = second;
    }
    const auto line = [&](float y, std::string_view text)
    {
        char clipped[96];
        text = TrackTile::middleTruncate(text, room, style, ctx.measure, clipped, sizeof clipped);
        const float spacing = noir::tracking(ctx, style, text, room);
        dl.text(cx, CapMid{y}, Align::Centre, style, ink, text, spacing);
    };
    const float lineHeight = std::clamp(theme::textStyle(style).line, 20.0f, std::max(20.0f, r.h - 20));
    const float offset = m.line2.empty() ? 0.0f : lineHeight / 2;
    line(cy - offset, m.label);
    if (! m.line2.empty())
        line(cy + offset, m.line2);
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
