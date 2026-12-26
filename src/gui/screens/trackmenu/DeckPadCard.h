// A DECK track's own XY pad on its pages: the effect's name (its page, "DECK XY", is where another one is chosen), HOLD,
// and the pad under them.
#pragma once

#include "gui/core/ScreenHost.h"
#include "gui/core/ScreenSpec.h"
#include "gui/core/Widget.h"
#include "gui/screens/trackmenu/DeckView.h"
#include "gui/screens/xyfx/XyPadSurface.h"
#include "gui/widgets/ParamColumn.h"

#include <cstdint>

namespace gui::screens
{
class DeckPadCard
{
public:
    static constexpr StripSpec kStrip {"DECK XY", {kDeckXyKeys.x, kDeckXyKeys.y, kDeckXyKeys.mix, kDeckXyKeys.release,
                                                   "", ""}};
    DeckPadCard(ScreenHost* host, RectF area) noexcept;
    RectF area() const noexcept { return area_; }

    enum class Hit : std::uint8_t
    {
        Nothing,
        Pad,  // it plays now
        Hold, // turned over
        Name
    };
    Hit press(float x, float y, double nowMs, double sampleMs);
    bool drag(float x, float y, double nowMs, double sampleMs); // false: no finger of its own
    bool lift(double sampleMs);
    void drop() { pad_.release(); } // the finger is gone without a lift
    // X and Y read as the effect's knobs do.
    void column(int column0, ParamColumnModel& c) const;

    void draw(DrawList& dl, const UiContext& ctx, const DeckView* v, bool focused) const;
    bool dirty(const DeckView* v, double nowMs) const;

private:
    static constexpr float kHead = 44, kHoldW = 92;
    RectF holdKey() const noexcept { return {area_.right() - kHoldW, area_.y, kHoldW, kHead - 6}; }
    bool plays(const DeckView* v) const { return v != nullptr && v->ready() && v->padActive; }

    RectF area_;
    XyPadSurface pad_;
    mutable int drawnEffect_ = -1;
    mutable bool drawnHold_ = false;
};
} // namespace gui::screens
