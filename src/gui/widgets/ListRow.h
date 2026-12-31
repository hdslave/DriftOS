// ListRow (components/controls.md "ListRow"; popups-and-feedback.md "ListRow states inside popups"): 44 tall, the
// label in title at x + 24, optional value column (from 50 % of the width, body text-2), trailing › (opens) or ✓
// (current value). Zebra: even rows surface-2, odd surface-1. Focused: accent-weak + 3 lpx accent left bar. Current
// value: accent text + ✓ at x + w − 32. Disabled: text-3, skipped by the rotary but kept in place. Group header: 36
// tall, surface-3, body-strong text-2, never focused. A note after the label (noteX): body text-3, text-2 while
// focused, cut at its end where it does not fit. Editing: the value cell becomes an inset with an accent border
// and ‹ ›.
#pragma once

#include "gui/core/Widget.h"

#include <string_view>

namespace gui
{
struct ListRowModel
{
    std::string_view label{}, value{};
    float valueX = -1; // value column offset from the row's x; < 0 = 50 % of the width
    int zebra = 0;     // row index for the zebra fill
    bool header = false, focused = false, current = false, disabled = false, opens = false, editing = false;
    float indent = 0;  // TreeRow / grouped list indentation
    float trailingValueWidth = 0; // space occupied by a warning after the value
    bool scrollValue = false;
    float labelX = 24; // 72 with an icon column
    std::string_view note{}; // a quiet line between the label and the value
    float noteX = -1;        // the note column's offset from the row's x; < 0 = the list has none
    bool glassBacking = false; // row already has a refracted background
    bool scrollNote = false; // a note wider than its room scrolls (ctx's trackTextStep) instead of being cut
};

class ListRow final : public Widget
{
public:
    ListRow(RectF r = {}, ListRowModel m = {}) noexcept : rect_(r), model_(m) {}
    ListRowModel& model() noexcept { return model_; }
    RectF bounds() const noexcept override { return rect_; }
    void build(DrawList& dl, const UiContext& ctx) const override { draw(dl, ctx, rect_, model_); }
    static void drawValue(DrawList&, const UiContext&, float left, float right, float midY, TextStyleId,
                          std::uint32_t ink, std::string_view value, bool scroll);
    static void draw(DrawList&, const UiContext&, RectF, const ListRowModel&);
    static TextStyleId labelStyle(const UiContext&, bool focused) noexcept; // the style a row's label is set in

private:
    RectF rect_;
    ListRowModel model_;
};
} // namespace gui
