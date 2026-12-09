// BigValueField (screens/bpm-quantize.md "BigValueField"; UID-629, UID-630): a focusable value box (surface-2,
// radius 8) with one number in `display` (56) and its fraction or unit in `value-l` text-2 after it on the same
// baseline, the two centred as a group in the room the stepper leaves. While it can be edited with the rotary and has
// the focus it shows the stepper mark at its right edge: a 2 lpx border-strong arc with `+` (top), `↕` (accent while
// focused) and `−` (bottom). Focused = accent ring.
// Disabled (tempo following an external clock): number text-2, no stepper, a source badge (`MIDI`, `LINK`; surface-3,
// caption) at the top-left. A tap on the stepper's upper / lower half steps the value by one detent (stepAt()).
#pragma once

#include "gui/core/Widget.h"

#include <string_view>

namespace gui
{
struct BigValueModel
{
    std::string_view whole{}, fraction{}; // "120" + ".0", "50" + "%"
    bool editable = true, focused = false, disabled = false;
    std::string_view badge{}; // source badge while disabled ("MIDI", "LINK")
    float split = 140;        // right edge of the number, from the box's left edge, when nothing measures text
    // The fraction's centre line below the number's: on the same baseline (a text's centre line is the middle of its
    // x-height, 1118/2048 em: 56·1118/4096 − 36·1118/4096 ≈ 5.5 lpx), 3.5 panel pixels.
    float fractionDy = 5.6f;
    float fractionGap = 4;
};

class BigValueField final : public Widget
{
public:
    BigValueField(RectF r = {}, BigValueModel m = {}) noexcept : rect_(r), model_(m) {}
    BigValueModel& model() noexcept { return model_; }
    RectF bounds() const noexcept override { return rect_; }
    void build(DrawList& dl, const UiContext& ctx) const override { draw(dl, ctx, rect_, model_); }
    static void draw(DrawList&, const UiContext&, RectF, const BigValueModel&);
    // +1 / −1 for a tap on the stepper's upper / lower half, 0 elsewhere (or when the stepper is hidden).
    static int stepAt(RectF r, const BigValueModel&, float x, float y) noexcept;

private:
    RectF rect_;
    BigValueModel model_;
};
} // namespace gui
