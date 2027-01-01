// The QUANTIZE dialog (QuantizePopup.h): grid (1/1 to 1/32, 1/8T to 1/32T), SWING −50…+50 %, ORIGINAL and CANCEL /
// APPLY. The SELECTOR walks the controls and its push picks (APPLY quantizes); touch picks any control; BACK leaves
// without quantizing. The nine grids and ORIGINAL come from mtslp's opensp (AGPL-3.0-only).
#include "gui/screens/sequence/QuantizePopup.h"

#include "gui/core/Popup.h"
#include "gui/core/PopupSpec.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <string_view>

namespace gui::screens
{
namespace
{
using Kind = hal::ControlEvent::Kind;

struct GridChoice
{
    int ticks; // 480 to the quarter note
    std::string_view label;
};
constexpr std::array<GridChoice, 9> kGrids {{{1920, "1/1"}, {960, "1/2"}, {480, "1/4"},
                                             {240, "1/8"}, {120, "1/16"}, {60, "1/32"},
                                             {160, "1/8T"}, {80, "1/16T"}, {40, "1/32T"}}};
constexpr int kGridColumns = 3;
constexpr int kGridCount = static_cast<int>(kGrids.size());
constexpr int kFocusSwingDown = kGridCount, kFocusSwingUp = kGridCount + 1, kFocusOriginal = kGridCount + 2,
              kFocusCancel = kGridCount + 3, kFocusApply = kGridCount + 4, kFocusCount = kGridCount + 5;
constexpr int kSwingStep = 5, kSwingMax = 50;

// The grid and the swing the dialog last applied (it reopens where it was left, like the unit's settings).
int gLastGrid = 4, gLastSwing = 0;

class QuantizePopup final : public PopupWidget
{
public:
    QuantizePopup(ScreenHost& h, int track, const base::StepMask& steps, int gridIndex, int swing)
        : PopupWidget(PopupSpec::Kind::Modal), host_(h), track_(track), scene_(h.state().scene),
          pattern_(h.state().pattern), steps_(steps),
          grid_(std::clamp(gridIndex, 0, kGridCount - 1)), swing_(std::clamp(swing, -kSwingMax, kSwingMax)),
          focus_(grid_)
    {
    }

    // The dialog takes the six knobs while open (1 = grid, 2 = swing); pads still reach the screen behind.
    bool capturesPads() const override { return true; }

    RectF bounds() const noexcept override { return place(kPanel); }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const auto b = bounds();
        draw::panel(dl, p, b);
        draw::titleBand(dl, p, b, 48, steps_.none() ? "QUANTIZE  /  ALL BARS" : "QUANTIZE  /  SELECTION", true, true,
                        true);
        dl.text(b.x + 24, b.y + 80, Align::Left, TextStyleId::BodyStrong, p.text2, "GRID");
        for (int i = 0; i < kGridCount; ++i)
            Button::draw(dl, ctx, gridButton(i),
                         {kGrids[static_cast<std::size_t>(i)].label,
                          i == grid_ ? ButtonStyle::Primary : ButtonStyle::Plain, false, pressed_ == i,
                          focus_ == i});
        dl.text(b.x + 24, b.y + 304, Align::Left, TextStyleId::BodyStrong, p.text2, "SWING");
        char swingText[32];
        if (swing_ == 0)
            std::snprintf(swingText, sizeof swingText, "0%%");
        else
            std::snprintf(swingText, sizeof swingText, "%+d%% %s", swing_, swing_ < 0 ? "EARLY" : "LATE");
        dl.text(b.x + b.w * 0.5f, CapMid {b.y + 344}, Align::Centre, TextStyleId::Value, p.text1, swingText);
        Button::draw(dl, ctx, swingDown(), {"\xE2\x88\x92", ButtonStyle::Plain, false, pressed_ == kFocusSwingDown,
                                            focus_ == kFocusSwingDown});
        Button::draw(dl, ctx, swingUp(), {"+", ButtonStyle::Plain, false, pressed_ == kFocusSwingUp,
                                          focus_ == kFocusSwingUp});
        Button::draw(dl, ctx, originalButton(), {"ORIGINAL", ButtonStyle::Plain, false, pressed_ == kFocusOriginal,
                                                 focus_ == kFocusOriginal});
        Button::draw(dl, ctx, cancelButton(), {"CANCEL", ButtonStyle::Plain, false, pressed_ == kFocusCancel,
                                               focus_ == kFocusCancel});
        Button::draw(dl, ctx, applyButton(), {"APPLY", ButtonStyle::Primary, false, pressed_ == kFocusApply,
                                              focus_ == kFocusApply});
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (hal::isKnob(e.control) && e.kind == Kind::Turn)
        {
            if (hal::indexOf(e.control) == 1) // knob 1: grid
            {
                grid_ = std::clamp(grid_ + e.value, 0, kGridCount - 1);
                focus_ = grid_;
            }
            else if (hal::indexOf(e.control) == 2) // knob 2: swing
            {
                adjustSwing(e.value * kSwingStep);
            }
            return true; // no knob reaches the screen behind the dialog
        }
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            focus_ = std::clamp(focus_ + e.value, 0, kFocusCount - 1);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            activate(focus_);
            return true;
        }
        if (e.control == hal::Control::Back && e.kind == Kind::Press)
        {
            cancel();
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kUp)
        {
            if (pressed_ >= 0)
            {
                const int pressed = pressed_;
                pressed_ = -1;
                activate(pressed);
            }
            return true;
        }
        if (e.value != touch::kDown)
            return true; // drag: nothing to move
        const auto b = bounds();
        if (y < b.y + 48 && x >= b.right() - 56)
        {
            cancel(); // the title band's close mark
            return true;
        }
        if (! contains(b, x, y))
            return true; // modal: a tap outside is ignored
        for (int i = 0; i < kGridCount; ++i)
            if (contains(gridButton(i), x, y))
            {
                pressed_ = focus_ = i;
                return true;
            }
        if (contains(swingDown(), x, y))
        {
            pressed_ = focus_ = kFocusSwingDown;
            return true;
        }
        if (contains(swingUp(), x, y))
        {
            pressed_ = focus_ = kFocusSwingUp;
            return true;
        }
        if (contains(originalButton(), x, y))
        {
            pressed_ = focus_ = kFocusOriginal;
            return true;
        }
        if (contains(cancelButton(), x, y))
        {
            pressed_ = focus_ = kFocusCancel;
            return true;
        }
        if (contains(applyButton(), x, y))
        {
            pressed_ = focus_ = kFocusApply;
            return true;
        }
        return true;
    }

private:
    static constexpr RectF kPanel{340, 106, 600, 456};
    RectF gridButton(int i) const noexcept
    {
        const auto b = bounds();
        const float w = (b.w - 48 - 2 * 8) / static_cast<float>(kGridColumns);
        return {b.x + 24 + (w + 8) * static_cast<float>(i % kGridColumns),
                b.y + 94 + 60 * static_cast<float>(i / kGridColumns), w, 52};
    }
    RectF swingDown() const noexcept
    {
        const auto b = bounds();
        return {b.x + 24, b.y + 316, 72, 56};
    }
    RectF swingUp() const noexcept
    {
        const auto b = bounds();
        return {b.right() - 24 - 72, b.y + 316, 72, 56};
    }
    RectF originalButton() const noexcept
    {
        const auto b = bounds();
        return {b.x + 24, b.y + b.h - 72, 196, 48};
    }
    RectF cancelButton() const noexcept
    {
        const auto b = bounds();
        return {b.right() - 24 - 152 - 8 - 140, b.y + b.h - 72, 140, 48};
    }
    RectF applyButton() const noexcept
    {
        const auto b = bounds();
        return {b.right() - 24 - 152, b.y + b.h - 72, 152, 48};
    }

    void adjustSwing(int by) { swing_ = std::clamp(swing_ + by, -kSwingMax, kSwingMax); }
    void activate(int focus)
    {
        if (focus >= 0 && focus < kGridCount)
            grid_ = focus;
        else if (focus == kFocusSwingDown)
            adjustSwing(-kSwingStep);
        else if (focus == kFocusSwingUp)
            adjustSwing(kSwingStep);
        else if (focus == kFocusOriginal)
            send(0, 0);
        else if (focus == kFocusCancel)
            cancel();
        else if (focus == kFocusApply)
        {
            gLastGrid = grid_;
            gLastSwing = swing_;
            send(kGrids[static_cast<std::size_t>(grid_)].ticks, swing_);
        }
    }
    void send(int gridTicks, int swing) // Commands.md; it says what it did
    {
        closed = true;
        if (host_.state().scene != scene_ || host_.state().pattern != pattern_) // the song went on behind the dialog
            return host_.showToast("Another pattern is on now. Nothing was quantized");
        const int settings = (gridTicks & 0xFF) | ((swing + 50) << 8) | ((gridTicks >> 8) << 16);
        int where = -1; // every bar that plays
        for (int bar = 0; bar < base::kBarsPerPattern && steps_.any(); ++bar)
            if (const int here = base::stepKeyBits(steps_, bar * base::kStepsPerBar); here != 0)
                where = where == -1 ? bar << 16 | here : -2; // more than one bar: the mask goes beside the command
        host_.state().quantizeSteps = steps_;
        host_.command({"seq.quantizeNotes", track_, settings, where});
    }

    ScreenHost& host_;
    int track_;
    int scene_, pattern_; // whose notes the dialog was opened for
    base::StepMask steps_;
    int grid_, swing_;
    int focus_ = 0;
    int pressed_ = -1;
};
} // namespace

void openQuantizePopup(ScreenHost& host, int track, const base::StepMask& steps)
{
    host.showPopup(std::make_unique<QuantizePopup>(host, track, steps, gLastGrid, gLastSwing));
}
} // namespace gui::screens
