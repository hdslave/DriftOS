#include "gui/screens/trackmenu/DeckPadCard.h"

#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ModuleCard.h"
#include "gui/widgets/ParamColumn.h"

namespace gui::screens
{
namespace tk = ::gui::tokens;

DeckPadCard::DeckPadCard(ScreenHost* host, RectF area) noexcept
    : area_(area), pad_(host, kDeckXyKeys, {area.x, area.y + kHead, area.w, area.h - kHead})
{
}

DeckPadCard::Hit DeckPadCard::press(float x, float y, double nowMs, double sampleMs)
{
    if (contains(pad_.area(), x, y))
    {
        pad_.press(x, y, nowMs, sampleMs);
        return Hit::Pad;
    }
    if (contains({holdKey().x, area_.y, kHoldW, kHead}, x, y))
    {
        pad_.toggle(kDeckXyKeys.hold);
        return Hit::Hold;
    }
    return contains(area_, x, y) ? Hit::Name : Hit::Nothing;
}

bool DeckPadCard::drag(float x, float y, double nowMs, double sampleMs)
{
    pad_.drag(x, y, nowMs, sampleMs);
    return pad_.touching();
}

bool DeckPadCard::lift(double sampleMs)
{
    const bool mine = pad_.touching();
    pad_.release(sampleMs);
    return mine;
}

void DeckPadCard::column(int column0, ParamColumnModel& c) const
{
    if (column0 != 0 && column0 != 1)
        return;
    const int k = column0 == 0 ? pad_.knobX() : pad_.knobY();
    c.valueText = pad_.knobText(k, pad_.get(column0 == 0 ? kDeckXyKeys.x : kDeckXyKeys.y), column0);
    c.subReadout = pad_.knobLabel(k);
}

bool DeckPadCard::dirty(const DeckView* v, double nowMs) const
{
    return pad_.dirty(nowMs, plays(v)) || pad_.effect() != drawnEffect_ ||
           (pad_.get(kDeckXyKeys.hold) >= 0.5f) != drawnHold_;
}

void DeckPadCard::draw(DrawList& dl, const UiContext& ctx, const DeckView* v, bool focused) const
{
    const auto& p = ctx.palette;
    drawnEffect_ = pad_.effect();
    drawnHold_ = pad_.get(kDeckXyKeys.hold) >= 0.5f;
    const auto* e = pad_.info();
    const RectF name {area_.x, area_.y, area_.w - kHoldW - 8, kHead - 6};
    draw::controlFace(dl, p, name, p.surface2, tk::radiusS, focused);
    dl.text(name.x + 12, CapMid {name.y + name.h / 2}, Align::Left, TextStyleId::Caption, p.text2, "XY");
    dl.text(name.x + 44, CapMid {name.y + name.h / 2}, Align::Left, TextStyleId::Label, p.text1,
            e != nullptr ? e->label : std::string_view("--"), 0, {name.x + 44, name.right() - 8});
    if (focused)
    {
        draw::focusRing(dl, p, name, tk::radiusS);
        ModuleCard::cornerTriangle(dl, name, p.accent);
    }
    const auto hold = holdKey();
    dl.fill(hold, drawnHold_ ? p.accent : p.surface2, tk::radiusS);
    dl.text(hold.x + hold.w / 2, CapMid {hold.y + hold.h / 2}, Align::Centre, TextStyleId::Label,
            drawnHold_ ? p.onAccent : p.text1, "HOLD");
    pad_.draw(dl, ctx, plays(v));
}
} // namespace gui::screens
