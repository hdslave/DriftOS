#include "gui/widgets/Segmented.h"

#include "gui/theme/Draw.h"
#include "gui/theme/Noir.h"
#include "gui/widgets/Button.h"

namespace gui
{
namespace tk = ::gui::tokens;

void Segmented::draw(DrawList& dl, const UiContext& ctx, RectF r, const SegmentedModel& m)
{
    const auto& p = ctx.palette;
    const auto n = static_cast<int>(m.items.size());
    if (n == 0)
        return;
    if (! m.caption.empty())
        draw::captionLine(dl, p, r.x, r.y - 14, r.w, m.caption,
                          ctx.measure ? ctx.measure(TextStyleId::Caption, m.caption) : 0,
                          m.captionBackground != 0 ? m.captionBackground : p.bg);
    const float sw = r.w / static_cast<float>(n);
    if (p.cloudPop)
        dl.fill(r, theme::withOpacity(p.surface1, 0.76f), draw::cloudRadius(r, tk::radiusM));
    else
        dl.fill(r, p.surface2, p.noir ? 0 : tk::radiusM);
    for (int i = 0; i < n; ++i)
    {
        const float sx = r.x + sw * static_cast<float>(i);
        if (p.cloudPop && i > 0)
            draw::vline(dl, sx, r.y + r.h * 0.25f, r.y + r.h * 0.75f, theme::withOpacity(p.border, 0.4f));
        else if (i > 0)
            draw::vline(dl, sx, r.y + 8, r.y + r.h - 8, p.border);
        const bool disabled = (m.disabledMask >> i) & 1u;
        const bool reverse = p.noir && i == m.selected && ! disabled;
        if (reverse)
            dl.fill({sx + 2, r.y + 2, sw - 4, r.h - 4}, p.text1);
        else if (i == m.selected && p.cloudPop)
        {
            const RectF active {sx + 4, r.y + 4, sw - 8, r.h - 8};
            dl.fill(active, p.accentWeak, draw::cloudRadius(active, tk::radiusS));
        }
        else if (i == m.selected)
        {
            dl.fill({sx + 2, r.y + 2, sw - 4, r.h - 4}, p.accentWeak, tk::radiusS);
            if (p.driftos)
                theme::drawSelectionInk(dl, {sx + 2, r.y + 2, sw - 4, r.h - 4}, p.bg);
            dl.fill({sx + 12, r.y + 2, sw - 24, 3}, p.accent, 1);
        }
        const auto legend = m.items[static_cast<std::size_t>(i)];
        if (legend.empty())
            continue; // the caller draws its own
        const auto style = controlLabelStyle(ctx, legend, sw);
        const auto ink = disabled ? p.text3 : (i == m.selected ? p.text1 : p.text2);
        dl.text(sx + sw / 2, r.y + r.h / 2 + (p.cloudPop ? capMidAboveCentre(style) : 2), Align::Centre, style, reverse ? p.bg : ink, legend,
                noir::tracking(ctx, style, legend, sw - 2 * tk::space[3]));
    }
    if (m.focused)
        draw::focusRing(dl, p, r, tk::radiusM);
}

int Segmented::segmentAt(float x, float y) const noexcept
{
    const auto n = static_cast<int>(model_.items.size());
    if (n == 0 || ! contains(hitArea(rect_), x, y))
        return -1;
    const int i = static_cast<int>((x - rect_.x) / (rect_.w / static_cast<float>(n)));
    return i >= 0 && i < n && ! ((model_.disabledMask >> i) & 1u) ? i : -1;
}

bool Segmented::handle(const hal::ControlEvent& e, UiContext&)
{
    if (e.control != hal::Control::Selector || e.kind != hal::ControlEvent::Kind::Turn || ! model_.focused)
        return false;
    const auto n = static_cast<int>(model_.items.size());
    int s = model_.selected;
    for (int k = 0; k < n; ++k) // next enabled segment in the turn direction, no wrap
    {
        const int t = s + (e.value > 0 ? 1 : -1);
        if (t < 0 || t >= n)
            break;
        s = t;
        if (! ((model_.disabledMask >> s) & 1u))
        {
            model_.selected = s;
            break;
        }
    }
    return true;
}
} // namespace gui
