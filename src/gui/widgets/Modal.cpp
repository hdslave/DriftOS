#include "gui/widgets/Modal.h"

#include "gui/core/Layout.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"

namespace gui
{
namespace
{
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
} // namespace

Modal::Modal(std::string_view title, std::unique_ptr<Widget> body, std::span<const PopupBinding> bindings)
    : PopupWidget(PopupSpec::Kind::Modal), title_(title), body_(std::move(body)), bindings_(bindings)
{
}

RectF Modal::bounds() const noexcept
{
    return place(L::modalPanel);
}

RectF Modal::content() const noexcept
{
    const auto b = bounds();
    return {b.x, b.y + L::modalTitleH, b.w, b.h - L::modalTitleH};
}

void Modal::build(DrawList& dl, const UiContext& ctx) const
{
    const auto b = bounds();
    const auto& p = ctx.palette;
    if (p.driftos)
    {
        dl.fill(b, p.surface1, theme::tk::radiusL);
        dl.fill({b.x, b.y, b.w, L::modalTitleH}, p.surface3, theme::tk::radiusL);
        dl.fill({b.x, b.y + L::modalTitleH - theme::tk::radiusL, b.w, theme::tk::radiusL}, p.surface3);
        dl.stroke(b, p.borderStrong, 2, theme::tk::radiusL);
        draw::hline(dl, b.x + 2, b.right() - 2, b.y + L::modalTitleH, p.border);
        const float cy = b.y + L::modalTitleH / 2;
        dl.text(b.x + 32, CapMid{cy}, Align::Left, TextStyleId::Value, p.text1, title_);
        glyph::draw(dl, glyph::Kind::Close, b.right() - 40, cy - 12, theme::tk::sizeIcon, p.text2);
    }
    else
    {
        draw::panel(dl, p, b);
        draw::titleBand(dl, p, b, L::modalTitleH, title_, false, true, true);
    }
    if (body_)
        body_->build(dl, ctx);
}

bool Modal::handle(const hal::ControlEvent& e, UiContext& ctx)
{
    if (body_ && body_->handle(e, ctx))
        return true;
    if (e.control == hal::Control::Back && e.kind == Kind::Press)
    {
        cancel();
        return true;
    }
    if (touch::isTouch(e) && e.value == touch::kDown)
    {
        const auto b = bounds();
        if (touch::y(e) >= b.y && touch::y(e) < b.y + L::modalTitleH && touch::x(e) >= b.x + b.w - 28 - L::rowH / 2 &&
            touch::x(e) < b.x + b.w)
            cancel(); // ✕
        return true;  // click outside a modal: ignored
    }
    return e.control == hal::Control::Selector || e.control == hal::Control::SelectorPush;
}
} // namespace gui
