// The MIXER and OUTPUT SETTING touch faders: select first, then adjust. A touch on a strip's fader whose track is not
// the selected one only selects that track (its VOLUME goes on knob 1, its fader is drawn armed); the touch moves
// nothing, however it is dragged. On the selected track, a touch and drag moves the fader by how far the finger
// travels, from where the fader was, once the finger has moved past kSlop: a touch never makes the fader jump to the
// finger, and a tap or a resting finger changes nothing. This keeps a stray touch from changing the mix.
#pragma once

#include <cmath>
#include <optional>

namespace gui::screens
{
class FaderTouch
{
public:
    // Canvas units the finger travels before the fader moves (5 touchscreen pixels); the fader then follows the travel
    // past it, so it starts from where it was.
    static constexpr float kSlop = 8;

    // A touch down at y on track t's fader, whose marker sits at faderY.
    void begin(int track, float y, float faderY) noexcept
    {
        track_ = track;
        moving_ = false;
        downY_ = y;
        faderY_ = faderY;
    }
    // The y to set the fader from for a drag to y, or none while the finger is still within kSlop of where it went
    // down (or no fader is held). Once past kSlop the fader follows every move, back through the start too.
    std::optional<float> drag(float y) noexcept
    {
        if (track_ == 0)
            return std::nullopt;
        if (! moving_)
        {
            const float dy = y - downY_;
            if (std::fabs(dy) < kSlop)
                return std::nullopt;
            moving_ = true;
            downY_ += dy > 0 ? kSlop : -kSlop; // the travel counts from the edge of the slop
        }
        return faderY_ + (y - downY_);
    }
    void end() noexcept { track_ = 0; }
    int track() const noexcept { return track_; }

private:
    int track_ = 0;
    bool moving_ = false;
    float downY_ = 0, faderY_ = 0;
};
} // namespace gui::screens
