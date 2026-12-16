#include "gui/widgets/MotionBadge.h"

#include "gui/theme/Draw.h"

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
} // namespace

void MotionBadge::draw(DrawList& dl, const UiContext& ctx, RectF r, MotionMark mark)
{
    if (mark == MotionMark::None)
        return;
    const auto& p = ctx.palette;
    const bool taken = mark == MotionMark::TakenOver;
    const auto ink = mark == MotionMark::Recording ? p.rec : mark == MotionMark::Off ? p.text3 : taken ? p.accentWeak : p.accent;
    dl.fill(r, ink, tk::radiusS);
    dl.text(r.x + r.w / 2, CapMid{r.y + r.h / 2}, Align::Centre, TextStyleId::BodyStrong, taken ? p.accent : p.onAccent,
            "M");
}
} // namespace gui
