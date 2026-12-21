#include "gui/widgets/KnobStrip.h"

#include "base/Limits.h"

#include "gui/core/Layout.h"
#include "gui/core/Timing.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Noir.h"

#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
} // namespace

KnobStrip::KnobStrip() noexcept = default;

RectF KnobStrip::bounds() const noexcept
{
    constexpr float tabLift = 8.0f; // five native display pixels
    const float lift = model_.borderBelowTab ? tabLift : 0;
    return {0, L::stripY - lift, L::canvasW, L::stripH + lift};
}

void KnobStrip::build(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const float tabY = bounds().y;
    if (p.driftos) // one continuous wash behind all six readouts
        theme::drawKnobWash(dl, L::knobStrip);
    else
        dl.fill(L::knobStrip, p.noir || (p.classic && ! p.outlined) ? p.bg : p.surface1);
    if (! p.noir)
        draw::hline(dl, 0, L::canvasW, model_.borderBelowTab ? tabY + L::tabH : tabY,
                    model_.borderBelowTab ? p.surface2 : p.border);

    const bool step = model_.stepHeld > 0;
    const bool plain = p.driftos || p.noir;
    if (! plain) // StripTab: trapezoid, top edge 0–224, bottom 0–248 (slanted right edge), drawn as 2 lpx bands
    {
        const auto fill = step ? p.mod : p.surface2;
        dl.fill({0, tabY, L::tabTopW, L::tabH}, fill);
        for (int k = 0; k < static_cast<int>(L::tabH) / 2; ++k)
            dl.fill({L::tabTopW, tabY + 2.0f * static_cast<float>(k), 2.0f * static_cast<float>(k) + 1.0f, 2},
                    fill);
    }
    char tab[16]; // lint-ok: a text buffer ("STEP 16")
    std::string_view label = model_.tab;
    if (step)
    {
        const int n = std::snprintf(tab, sizeof tab, "STEP %d", model_.stepHeld);
        label = std::string_view(tab, static_cast<std::size_t>(n > 0 ? n : 0));
    }
    // On plain strips the label sits directly on the surface.
    constexpr float room = L::tabTopW - 2 * tk::space[4];
    const auto style = fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, label, room);
    const float x0 = p.noir ? L::padSlotA.x : tk::space[4];
    const float mid = tabY + (p.noir ? 6.4f : L::tabH / 2);
    const float tracking = noir::tracking(ctx, style, label, room);
    dl.text(x0, CapMid{mid}, Align::Left, style, plain ? (step ? p.mod : p.text2) : (step ? p.onAccent : p.text1),
            label, tracking);
    if (p.noir)
    {
        // The caption and the rule share one axis, inset equally from both display edges.
        const float width = ctx.measure ? spacedTextWidth(ctx.measure, style, label, tracking) : room;
        const float left = label.empty() ? x0 : x0 + width + tk::space[4];
        if (left < L::canvasW - x0)
            dl.fill({left, mid - 0.8f, L::canvasW - x0 - left, 1.6f}, p.border);
    }

    for (int n = 1; n < base::kKnobs; ++n)
    {
        const bool group = model_.groupMask & (1u << n);
        if (p.noir && ! group)
            continue;
        // Engraved dividers sit between readouts, clear of the outer encoders' wider spacing.
        if (! model_.columns[n - 1].spec || ! model_.columns[n].spec)
            continue;
        const float x = (ParamColumn::readoutCentre(n - 1, p) + ParamColumn::readoutCentre(n, p)) / 2;
        draw::vline(dl, x, L::separatorY0, L::separatorY1 - 12, p.bg);
        draw::vline(dl, x + 1.6f, L::separatorY0, L::separatorY1 - 12, group ? p.borderStrong : p.border);
    }
    for (int n = 0; n < base::kKnobs; ++n)
    {
        const auto i = static_cast<std::size_t>(n);
        ParamColumn::draw(dl, ctx, n, model_.columns[i], motion_ ? &numbers_[i] : nullptr);
    }
}

void KnobStrip::enableNumberMotion(bool enabled, std::uint16_t scope)
{
    if (motion_ && (! enabled || scope != scope_))
        for (auto& number : numbers_)
            number.reset();
    motion_ = enabled;
    scope_ = scope;
}

bool KnobStrip::dirty(double nowMs) const
{
    return nowMs - lastTouchMs < timing::recentlyTouchedMs + 20 ||
           (motion_ && std::any_of(numbers_.begin(), numbers_.end(), [](const auto& n) { return n.dirty(); }));
}

int KnobStrip::columnAt(float x, float y) const noexcept
{
    if (y < L::stripY + L::tabH || y >= L::canvasH || x < L::columnX0)
        return -1;
    const int n = static_cast<int>((x - L::columnX0) / L::columnW);
    return n >= 0 && n < base::kKnobs ? n : -1;
}
} // namespace gui
