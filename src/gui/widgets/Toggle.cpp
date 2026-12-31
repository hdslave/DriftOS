#include "gui/widgets/Toggle.h"

#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"

#include <algorithm>

namespace gui
{
namespace tk = ::gui::tokens;

void Toggle::draw(DrawList& dl, const UiContext& ctx, RectF r, const ToggleModel& m, Lamp lamp)
{
    const auto& p = ctx.palette;
    draw::controlFace(dl, p, r, m.disabled ? p.surface1 : (m.pressed ? p.surface3 : p.surface2), tk::radiusS,
                      m.focused);
    const float inset = p.cloudPop ? std::min(0.24f * r.w, 36.0f) : tk::space[4];
    const RectF slot {r.x + inset, r.y + tk::space[2], r.w - 2 * inset, 4};
    const auto onColour = m.onColour != 0 ? m.onColour : p.accent;
    if (lamp == Lamp::FullWidth)
        dl.fill(slot, m.on ? onColour : (m.disabled ? p.border : p.borderStrong), 2);
    else
        draw::toggleLamp(dl, p, slot, m.on, onColour, m.disabled);
    if (! m.label.empty()) // MOTION RECORD supplies its own two lines.
    {
        const auto style = controlLabelStyle(ctx, m.label, r.w);
        dl.text(r.x + r.w / 2, CapMid{(slot.bottom() + r.bottom()) / 2}, Align::Centre, style,
                m.disabled ? p.text3 : p.text1, m.label);
    }
    if (m.focused)
        draw::focusRing(dl, p, r, tk::radiusS);
}
} // namespace gui
