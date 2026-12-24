// Note quantization. ORIGINAL retrieves the unquantized take without undoing unrelated edits.
#include "gui/screens/sequence/QuantizePopup.h"

#include "gui/core/Popup.h"
#include "gui/core/PopupSpec.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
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
    int ticks; // 480 ticks per quarter
    std::string_view label;
};
// Ticks at 480 PPQN. Keep the legacy 40-tick division as 1/32T.
constexpr std::array<GridChoice, 9> kGrids {{{1920, "1/1"}, {960, "1/2"}, {480, "1/4"},
                                             {240, "1/8"}, {120, "1/16"}, {60, "1/32"},
                                             {160, "1/8T"}, {80, "1/16T"}, {40, "1/32T"}}};
constexpr int kGridCount = static_cast<int>(kGrids.size());
constexpr int kFocusSwingDown = kGridCount, kFocusSwingUp = kGridCount + 1, kFocusOriginal = kGridCount + 2,
              kFocusCancel = kGridCount + 3, kFocusApply = kGridCount + 4, kFocusCount = kGridCount + 5;
constexpr int kSwingStep = 5, kSwingMax = 50;

// The grid and the swing the dialog last applied (it reopens where it was left, like the unit's settings).
int gLastGrid = 4, gLastSwing = 0;

class QuantizePopup final : public PopupWidget
{
public:
    QuantizePopup(ScreenHost& h, int track, int bar, std::uint16_t mask, int gridIndex, int swing)
        : PopupWidget(PopupSpec::Kind::Modal), host_(h), track_(track), bar_(bar), mask_(mask),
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
        draw::titleBand(dl, p, b, 48, bar_ < 0 ? "QUANTIZE  /  ALL BARS" : "QUANTIZE  /  SELECTION", true, true, true);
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
        const float w = (b.w - 48 - 2 * 8) / 3.0f;
        return {b.x + 24 + (w + 8) * static_cast<float>(i % 3), b.y + 94 + 60 * static_cast<float>(i / 3), w, 52};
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
        {
            host_.command({"seq.quantizeNotes", track_, 0, -1});
            closed = true;
        }
        else if (focus == kFocusCancel)
            cancel();
        else if (focus == kFocusApply)
            apply();
    }
    void apply()
    {
        gLastGrid = grid_;
        gLastSwing = swing_;
        const int gridTicks = kGrids[static_cast<std::size_t>(grid_)].ticks;
        const int packedSettings = (gridTicks & 255) | ((swing_ + 50) << 8) | ((gridTicks >> 8) << 16);
        const int packedScope = bar_ < 0 ? -1 : (bar_ << 16) | (mask_ & 0xFFFFu);
        host_.command({"seq.quantizeNotes", track_, packedSettings, packedScope});
        closed = true;
    }

    ScreenHost& host_;
    int track_, bar_;
    std::uint16_t mask_;
    int grid_, swing_;
    int focus_ = 0;
    int pressed_ = -1;
};
} // namespace

void openQuantizePopup(ScreenHost& host, int track, int bar, std::uint16_t mask)
{
    host.showPopup(std::make_unique<QuantizePopup>(host, track, bar, mask, gLastGrid, gLastSwing));
}
} // namespace gui::screens
