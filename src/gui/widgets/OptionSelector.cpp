#include "gui/widgets/OptionSelector.h"

#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/TrackTile.h"

namespace gui
{
namespace tk = ::gui::tokens;

void OptionSelector::draw(DrawList& dl, const UiContext& ctx, RectF r, const OptionSelectorModel& m)
{
    const auto& p = ctx.palette;
    draw::controlFace(dl, p, r, m.pressed ? p.surface3 : p.surface2, tk::radiusM, m.focused);
    const bool classic = p.classic && ! p.driftos;
    const RectF box{r.x + tk::space[3], r.y + r.h - 48, r.w - 2 * tk::space[3], 36};
    const float centre = r.x + r.w / 2;
    const auto captionStyle =
        classic ? fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, m.caption, box.w - 12)
                : TextStyleId::Caption;
    if (classic) // centred in the band above the value's box
        dl.text(centre, CapMid{(r.y + box.y) / 2}, Align::Centre, captionStyle, m.disabled ? p.text3 : p.text2,
                m.caption);
    else
        dl.text(r.x + tk::space[4], r.y + 18, Align::Left, captionStyle, m.disabled ? p.text3 : p.text2, m.caption);
    dl.fill(box, p.surface1, tk::radiusS);
    // A long value (JAPANESE MIYAKOBUSHI) steps down to the label style, then middle-truncates, before the chevron.
    // Classic centres the value on the selector. One too wide for that is centred in the whole box left of the chevron
    // instead (MASTER and M + 6CH on the narrow OUTPUT SETTING rail, where the centred room is 60 lpx).
    const float left = r.x + tk::space[5], right = r.right() - 42;
    float x = classic ? centre : left;
    float room = classic ? 2 * (right - centre) : right - left;
    auto style = TextStyleId::BodyStrong;
    std::string_view value = m.value;
    char fit[64];
    if (classic && ctx.measure && ctx.measure(style, value) > room)
    {
        const float wideLeft = box.x + tk::space[2];
        x = (wideLeft + right) / 2;
        room = right - wideLeft;
    }
    if (ctx.measure && ctx.measure(style, value) > room)
    {
        style = TextStyleId::Label;
        if (ctx.measure(style, value) > room)
            value = TrackTile::middleTruncate(value, room, style, ctx.measure, fit, sizeof fit);
    }
    dl.text(x, CapMid{box.y + 18}, classic ? Align::Centre : Align::Left, style, m.disabled ? p.text3 : p.text1, value);
    glyph::draw(dl, glyph::Kind::ChevronDown, r.x + r.w - 28 - 10, box.y + 18 - 10, 20, p.text3);
    if (m.focused)
        draw::focusRing(dl, p, r, tk::radiusM);
}
} // namespace gui
