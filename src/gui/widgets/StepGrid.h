// StepGrid (components/visuals.md "StepGrid"; screens/sequence.md "Layout", UID-750…761): the SEQUENCE screen's 16
// step cells of one bar of one track (the micro-timing ruler under them is StepRuler.h, on the same model).
//   StepGrid: panel 16, 152, 1248 × 336 (surface-1, radius 8); cells x = 72 + 72·(n−1), y 200, 56 × 88 (radius 6):
//     empty key face, FULL track-colour fill, HALF the bottom half (OQ-09), PARAM a 2 lpx outline + 8 lpx mod dot,
//     `×n` (caption, on-accent) when RETRIGGER CNT > 1; numbers above at y 184 (1, 5, 9, 13 boxed 28 × 20); targets on
//     an 8 lpx accent-weak halo; the playing step outlined 2 lpx playhead; held steps get a focus ring; a muted
//     track draws its cells at 40 %.
// Plain models only (UID-201); no allocation in build.
#pragma once

#include "gui/core/Touch.h"
#include "gui/core/Widget.h"

#include "base/Limits.h"

#include <array>
#include <cstdint>

namespace gui
{
// One bar: the 16 step keys show one bar.
inline constexpr int kStepsPerBar = base::kStepsPerBar;

enum class StepKind : std::uint8_t
{
    Empty,
    Full,
    Half,
    Param
};

// One step of the shown bar.
struct StepCellView
{
    StepKind kind = StepKind::Empty;
    int offset48 = 0;    // −47 … +47 in 1/48 step (SEQ-005)
    int retrigCount = 1; // 1–16 (SEQ-030)
    int retrigSpeed = 2; // index into base::retrig::kRates (default 1/4 step, SEQ-030 M p.40)
    bool locked = false; // any lock on the cell
    int slice = -1;      // displayed slice number (0-based), or -1
    std::uint8_t rollShape = 0;
};

struct StepGridModel
{
    int track = 1, bar = 1, length = 16; // bar 1–8 shown; pattern length in steps
    std::array<StepCellView, kStepsPerBar> cells{};
    std::uint16_t targets = 0;  // bit n−1: step n is a target (UID-755)
    std::uint16_t flashing = 0; // bit n−1: step n's ruler mark is boxed this frame (targets at 2 Hz)
    int playStep = 0;           // 1–16 in the shown bar while playing, 0 = none (UID-761)
    float playFraction = 0;     // position inside the playing step 0–1 (the ruler's playhead line)
    std::uint16_t heldSteps = 0; // bit n−1: step n has a focus ring while held
    std::uint16_t outside = 0;   // bit n−1: step n is outside the track's own loop (POLYMETER): drawn dimmed
    std::uint32_t colour = 0;   // track colour
    bool muted = false;
    double retriggerSwing = 0.0; // fraction of the selected repeat interval
};

class StepGrid final : public Widget
{
public:
    static constexpr RectF kPanel{16, 152, 1248, 336};
    static constexpr float kCellX0 = 72, kPitch = 72, kCellW = 56, kCellY = 200, kCellH = 88;
    static constexpr RectF cell(int n1) noexcept
    {
        return {kCellX0 + kPitch * static_cast<float>(n1 - 1), kCellY, kCellW, kCellH};
    }
    // The number sits under the same curved glass as the trigger. Hit testing
    // and the trigger's full/half boundary still use the original cell.
    static constexpr RectF glassFace(int n1) noexcept
    {
        constexpr float cap = 23 * touch::kToCanvas;
        const auto r = cell(n1);
        return {r.x, r.y - cap, r.w, r.h + cap};
    }
    // Step 1–16 under a canvas point (the cell plus its 8 lpx gutters), 0 = none.
    static int stepAt(float x, float y) noexcept;

    explicit StepGrid(const StepGridModel* model = nullptr) noexcept : model_(model) {}
    RectF bounds() const noexcept override { return kPanel; }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (model_ != nullptr)
            draw(dl, ctx, *model_);
    }
    static void draw(DrawList&, const UiContext&, const StepGridModel&);

private:
    const StepGridModel* model_;
};

} // namespace gui
