#include "gui/widgets/BarCounter.h"

#include "gui/theme/Draw.h"

#include <algorithm>
#include <cmath>

namespace gui
{
namespace
{
// Sizes in whole pixels of the SP-16's 800 × 480 panel: marks this small blur off its grid.
constexpr float px = 1.6f;
constexpr int kGroup = 4;              // bars 1–4, 5–8: as the panel's BAR keys count them
constexpr int kCellW = 8, kCellH = 3;  // the widest a cell gets (a SHIFT header leaves less room)
constexpr int kGap = 2, kGroupGap = 5; // between cells, between the groups
constexpr int kWideGap = 3;            // between the four cells of 4 BARS
constexpr int kMarkGap = 1, kMarkH = 2;

struct Inks
{
    std::uint32_t past, inside;
};
// About 2:1 and 4:1 against the background in every theme. DARK's borders are quieter than the others', so it takes the
// next step up for both.
Inks inks(const theme::tk::Palette& p) noexcept
{
    const bool dark = draw::flatFaces(p) && ! p.noir;
    return dark ? Inks {p.borderStrong, p.text3} : Inks {p.border, p.borderStrong};
}
struct Grid
{
    int w;
    bool wide;
    float left;
    float top;

    RectF cellAt(int bar) const noexcept
    {
        const int x = wide ? bar * (w + kWideGap) : bar * (w + kGap) + bar / kGroup * (kGroupGap - kGap);
        return {(left + static_cast<float>(x)) * px, top * px, static_cast<float>(w) * px, kCellH * px};
    }
};

Grid makeGrid(RectF slot, int bars) noexcept
{
    const int room = static_cast<int>(slot.w / px);
    const int gaps = (base::kBarsPerPattern - 2) * kGap + kGroupGap;
    const int narrow = std::clamp((room - gaps) / base::kBarsPerPattern, 1, kCellW);
    const int total = base::kBarsPerPattern * narrow + gaps;
    const bool wide = bars <= kGroup;
    const int w = wide ? (total - (kGroup - 1) * kWideGap) / kGroup : narrow;
    const float left = std::round((slot.x + slot.w / 2) / px - static_cast<float>(total) / 2);
    // The mark ends a pixel above the slot's lower edge.
    const float top = std::round(slot.bottom() / px) - 1 - kMarkH - kMarkGap - kCellH;
    return {w, wide, left, top};
}
} // namespace

RectF BarCounter::cell(RectF slot, int bars, int bar) noexcept
{
    return makeGrid(slot, bars).cellAt(bar);
}

RectF BarCounter::viewMark(RectF c) noexcept
{
    return {c.x, c.bottom() + kMarkGap * px, c.w, kMarkH * px};
}

float BarCounter::filled(RectF c, int steps, int bar) noexcept
{
    const int inBar = std::clamp(steps - bar * base::kStepsPerBar, 0, base::kStepsPerBar);
    if (inBar <= 0)
        return 0.0f;
    if (inBar >= base::kStepsPerBar)
        return c.w;
    // Whole pixels, and at least one of them for a bar that plays at all.
    return std::ceil(c.w / px * static_cast<float>(inBar) / base::kStepsPerBar - 0.01f) * px;
}

void BarCounter::build(DrawList& dl, const theme::tk::Palette& p, RectF slot, const BarCounterModel& m)
{
    const auto ink = inks(p);
    const auto grid = makeGrid(slot, m.bars);
    for (int bar = 0; bar < m.bars; ++bar)
    {
        const auto c = grid.cellAt(bar);
        const float w = filled(c, m.steps, bar);
        if (w < c.w)
            dl.fill({c.x + w, c.y + px, c.w - w, px}, ink.past);
        if (w > 0)
            dl.fill({c.x, c.y, w, c.h}, bar != m.play ? ink.inside : m.playing ? p.play : p.text1);
        if (bar == m.shown)
            dl.fill(viewMark(c), p.accent);
    }
}
} // namespace gui
