#include "gui/widgets/Progress.h"

#include "gui/core/Layout.h"
#include "gui/core/Timing.h"
#include "gui/core/UiState.h"
#include "gui/theme/Draw.h"

#include <algorithm>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
} // namespace

Progress::Progress(ProgressRequest request) : PopupWidget(PopupSpec::Kind::Message), req_(std::move(request)) {}

RectF Progress::bounds() const noexcept
{
    return place(L::centred(L::popupW, req_.cancellable ? 212.0f : 140.0f));
}

bool Progress::visibleAt(double nowMs) const
{
    return immediate_ || nowMs - openedMs >= timing::progressDelayMs;
}

void Progress::set(float f, std::string_view detail)
{
    f = std::clamp(f, 0.0f, 1.0f);
    if (! indeterminate_ && f != fraction_)
        changed_ = true;
    fraction_ = f;
    if (! detail.empty() && detail != req_.detail)
    {
        req_.detail.assign(detail);
        changed_ = true;
    }
}

void Progress::cancel()
{
    if (! req_.cancellable || closed)
        return; // BACK is ignored while a non-cancellable job runs
    closed = true;
    if (req_.onCancel)
        req_.onCancel();
}

bool Progress::handle(const hal::ControlEvent& e, UiContext& ctx)
{
    if ((e.control == hal::Control::SelectorPush || e.control == hal::Control::Back) && e.kind == Kind::Press)
    {
        cancel();
        return true;
    }
    if (touch::isTouch(e) && e.value == touch::kDown)
    {
        const auto b = bounds();
        if (req_.cancellable && visibleAt(ctx.nowMs) &&
            contains(hitArea({b.x + b.w - 24 - 144, b.y + b.h - 72, 144, 48}), touch::x(e), touch::y(e)))
            cancel();
        return true;
    }
    return e.control == hal::Control::Selector;
}

bool Progress::textKey(TextKey k)
{
    if (k == TextKey::Escape)
        cancel();
    return true;
}

void Progress::build(DrawList& dl, const UiContext& ctx) const
{
    if (! visibleAt(ctx.nowMs))
        return;
    changed_ = false;
    const auto& p = ctx.palette;
    const auto b = bounds();
    draw::panel(dl, p, b);
    const float x = b.x + 222, right = b.x + b.w - tk::space[5];
    const float centre = b.y + (indeterminate_ ? 70 : 56);
    wave_.draw(dl, p, ctx.nowMs, state && state->reduceMotion, {b.x + 24, centre - 42, 174, 84});
    const float end = right - (indeterminate_ ? 0 : 112);
    const auto style = fitStyle(ctx.measure, {TextStyleId::Title, TextStyleId::BodyStrong, TextStyleId::Caption},
                                req_.title, end - x);
    dl.text(x, centre - (req_.detail.empty() ? 0 : 20), Align::Left, style, p.text1, req_.title, 0, {x, end});
    if (! req_.detail.empty())
        dl.text(x, centre + 22, Align::Left, TextStyleId::Body, p.text2, req_.detail, 0, {x, right});
    if (! indeterminate_)
    {
        char pct[8];
        const int n = std::snprintf(pct, sizeof pct, "%d %%", static_cast<int>(fraction_ * 100));
        dl.text(right, centre - (req_.detail.empty() ? 0 : 20), Align::Right, TextStyleId::ValueS, p.text2,
                std::string_view(pct, static_cast<std::size_t>(std::max(0, n))));
        const RectF bar {b.x + tk::space[5], b.y + 104, b.w - 2 * tk::space[5], 8};
        dl.fill(bar, p.border, 4);
        if (fraction_ > 0)
            dl.fill({bar.x, bar.y, std::max(8.0f, bar.w * fraction_), bar.h}, p.accent, 4);
    }
    if (req_.cancellable)
        Button::draw(dl, ctx, {b.x + b.w - 24 - 144, b.y + b.h - 72, 144, 48},
                     {"CANCEL", ButtonStyle::Plain, false, false, true});
}

void Progress::drawInline(DrawList& dl, const UiContext& ctx, RectF host, float fraction)
{
    dl.fill({host.x, host.y, host.w, 4}, ctx.palette.border, 2);
    dl.fill({host.x, host.y, host.w * std::clamp(fraction, 0.0f, 1.0f), 4}, ctx.palette.accent, 2);
}
} // namespace gui
