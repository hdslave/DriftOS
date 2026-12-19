#include "gui/widgets/BigValueField.h"

#include "gui/theme/Draw.h"

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr float kStepperWidth = 64;

// The stepper is drawn while the field is focused and editable (the mockup shows it on the focused BPM field
// only; the unfocused SWING field has none).
bool stepperShown(const BigValueModel& m) noexcept
{
    return m.editable && m.focused && ! m.disabled;
}
} // namespace

void BigValueField::draw(DrawList& dl, const UiContext& ctx, RectF r, const BigValueModel& m, Motion* motion)
{
    const auto& p = ctx.palette;
    draw::plotPanel(dl, p, r, tk::radiusM);
    const float cy = r.y + 84;
    // The whole readout is centred as a group, in every theme (as SP-16 CLASSIC set it first), in the room the stepper
    // leaves even before the field gains focus, so it does not move when the stepper appears.
    const float gap = m.fractionGap;
    float right = r.x + m.split;
    if (ctx.measure)
    {
        const float wholeW = ctx.measure(TextStyleId::Display, m.whole);
        const float fractionW = m.fraction.empty() ? 0.0f : gap + ctx.measure(TextStyleId::ValueL, m.fraction);
        const float room = r.w - (m.editable && ! m.disabled ? kStepperWidth : 0.0f);
        right = r.x + (room + wholeW - fractionW) / 2;
    }
    if (motion && ! m.disabled)
    {
        const auto carry = motion->whole.draw(dl, ctx, right, cy, Align::Right, TextStyleId::Display, p.text1, m.whole);
        motion->fraction.draw(dl, ctx, right + gap, cy + m.fractionDy, Align::Left, TextStyleId::ValueL, p.text2,
                              m.fraction, carry);
    }
    else
    {
        dl.text(right, cy, Align::Right, TextStyleId::Display, m.disabled ? p.text2 : p.text1, m.whole);
        if (! m.fraction.empty())
            dl.text(right + gap, cy + m.fractionDy, Align::Left, TextStyleId::ValueL, p.text2, m.fraction);
    }
    if (m.disabled && ! m.badge.empty())
    {
        const float w = (ctx.measure ? ctx.measure(TextStyleId::Caption, m.badge) : 32.0f) + 16;
        dl.fill({r.x + 12, r.y + 12, w, 22}, p.surface3, tk::radiusXs);
        dl.text(r.x + 12 + w / 2, CapMid{r.y + 23}, Align::Centre, TextStyleId::Caption, p.text1, m.badge);
    }
    if (stepperShown(m))
    {
        const float x = r.right() - kStepperWidth;
        dl.fill({x, r.y + 4, kStepperWidth - 4, r.h - 8}, p.surface2, tk::radiusXs);
        draw::vline(dl, x, r.y + 4, r.bottom() - 4, p.border);
        draw::hline(dl, x + 10, r.right() - 14, r.y + r.h / 2, p.borderStrong);
        const float centre = x + (kStepperWidth - 4) / 2;
        dl.text(centre, r.y + r.h / 4, Align::Centre, TextStyleId::Value, p.text2, "+");
        dl.text(centre, r.y + r.h * 0.75f, Align::Centre, TextStyleId::Value, p.text2, "\xE2\x88\x92");
    }
    if (m.focused)
        draw::focusRing(dl, p, r, tk::radiusM);
    else
        dl.stroke(r, p.border, 1.6f, tk::radiusM);
}

int BigValueField::stepAt(RectF r, const BigValueModel& m, float x, float y) noexcept
{
    if (! stepperShown(m) || x < r.right() - kStepperWidth || x >= r.right() || y < r.y || y >= r.bottom())
        return 0;
    return y < r.y + r.h / 2 ? 1 : -1;
}
} // namespace gui
