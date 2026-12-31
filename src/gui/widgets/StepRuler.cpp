#include "gui/widgets/StepRuler.h"
#include "base/RetriggerRates.h"

#include <algorithm>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr auto kBeatLabels = [] {
    std::array<std::array<char, 4>, base::kBarsPerPattern * 4> labels {};
    for (int bar = 0; bar < base::kBarsPerPattern; ++bar)
        for (int beat = 0; beat < 4; ++beat)
            labels[bar * 4 + beat] = {static_cast<char>('1' + bar), '.', static_cast<char>('1' + beat), '\0'};
    return labels;
}();
} // namespace

void StepRuler::draw(DrawList& dl, const UiContext& ctx, const StepGridModel& m)
{
    const auto& p = ctx.palette;
    if (p.cloudPop)
        dl.fill({kX0 - 12, kBase - 68, kW + 24, 80}, theme::withOpacity(p.surface1, 0.65f), 16);
    constexpr float sub = kW / 384.0f; // 16 steps × 24
    for (int k = 1; k < 384; ++k)
    {
        if (k % 24 == 0)
            continue;
        const float h = k % 12 == 0 ? 10.0f : 5.0f;
        const auto ink = p.cloudPop && k % 4 != 0 ? theme::withOpacity(p.border, 0.28f) : p.border;
        dl.fill({kX0 + sub * static_cast<float>(k) - 0.5f, kBase - h, 1, h}, ink);
    }
    for (int k = 0; k <= kStepsPerBar; ++k)
    {
        const bool beat = k % 4 == 0;
        const float h = beat ? 40.0f : 22.0f;
        dl.fill({kX0 + StepGrid::kPitch * static_cast<float>(k) - 0.5f, kBase - h, 1, h},
                beat ? (p.cloudPop ? p.accent : p.borderStrong) : p.cloudPop ? p.border : p.text3);
    }
    dl.fill({kX0, kBase - 0.5f, kW, 1}, p.borderStrong);

    for (int n = 1; n <= kStepsPerBar; ++n)
    {
        const auto& c = m.cells[static_cast<std::size_t>(n - 1)];
        if (c.kind == StepKind::Empty)
            continue;
        // A near-step pickup can precede the panel. Keep its marker visible and its repeats on the time grid.
        const float start = markX(n, c.offset48);
        const float x = std::max(start, StepGrid::kPanel.x + 12);
        const RectF mark{x - 1.5f, kBase - 64, 3, 60};
        if (c.kind == StepKind::Param)
            dl.stroke(mark, m.colour, 1);
        else
            dl.fill(mark, c.kind == StepKind::Full ? m.colour : theme::withOpacity(m.colour, 0.5f));
        const float spacing = StepGrid::kPitch / static_cast<float>(base::retrig::divisor(c.retrigSpeed));
        const int repeats =
            c.kind == StepKind::Param ? 1 : std::clamp(c.retrigCount, 1, kStepsPerBar); // RETRIGGER CNT 1–16
        const bool shaped = c.rollShape != 0 && base::retrig::strokes(c.rollShape) == repeats;
        const double swing = base::retrig::swingForRate(c.retrigSpeed, m.retriggerSwing);
        float last = x;
        for (int r = 1; r < repeats; ++r)
        {
            const double interval = shaped ? base::retrig::stroke(c.rollShape, r).time / 100.0
                                           : r + base::retrig::swingDelay(r, swing);
            const float rx = start + spacing * static_cast<float>(interval);
            if (rx >= kX0 + kW)
                break;
            if (rx <= x)
                continue;
            dl.fill({rx - 1, kBase - 40, 2, 36}, m.colour);
            last = rx;
        }
        if ((m.flashing >> (n - 1) & 1u) != 0)
            dl.stroke({x - 6, kBase - 70, 12 + last - x, 72}, p.accent, 1.5f, tk::radiusXs);
    }
    if (m.playStep > 0) // playing: a 2 lpx playhead line at the current step (sequence.md "States")
        dl.fill(
            {kX0 + StepGrid::kPitch * (static_cast<float>(m.playStep - 1) + m.playFraction) - 1, kTop, 2, kBase - kTop},
            p.playhead);
    const int firstLabel = (std::clamp(m.bar, 1, base::kBarsPerPattern) - 1) * 4;
    for (int k = 0; k < 4; ++k)
        dl.text(kX0 + StepGrid::kPitch * 4 * static_cast<float>(k), 466, Align::Left,
                p.driftos ? TextStyleId::Body : TextStyleId::Caption, p.driftos ? p.text2 : p.text3, kBeatLabels[firstLabel + k].data());
}
} // namespace gui
