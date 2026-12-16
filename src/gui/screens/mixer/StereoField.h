// STEREO IMAGE's pictures, as numbers: how loud the signal is in every direction of the stereo field.
//
// A frame's direction is the angle of (SIDE, MID): 0° is the centre (left = right), −45° only left, +45° only right,
// and beyond them, up to ±90°, the frames whose left and right have opposite signs, which a sum to mono takes away. A
// frame with a negative MID points the opposite way and lies in the same direction, so the field is half a turn.
//
// Level: the RMS over 300 ms of what comes from within about 4° of a direction (a bell 3° wide, 1 at its top), so a
// mono signal reads its own RMS at 0°, and sound from everywhere spreads over the field. The held level is the highest
// the direction reached, kept for PEAK HOLD and then falling 20 dB a second; HOLD keeps it until RESET.
//
// Time is counted in points, not in frames drawn: the same signal gives the same field at any frame rate.
#pragma once

#include "gui/screens/mixer/StereoImageView.h"

#include <array>
#include <cstdint>
#include <span>

namespace gui::screens
{
class StereoField
{
public:
    using Point = StereoImageView::Point;
    static constexpr int kDirections = 180; // a degree each; direction i is −90° + i, and +90° is −90° again
    static constexpr float kFloorDb = -120.0f;
    static constexpr double kSeconds = 0.3, kFallDbPerSecond = 20.0;
    static constexpr double kGoneMs = 250.0; // no points for this long: the signal has stopped

    // The view's points since the last call. `holdSeconds` ≤ 0: held until clear().
    void step(const StereoImageView& v, double nowMs, float holdSeconds) noexcept;
    void clear() noexcept;

    // The direction of (SIDE, MID), MID ≥ 0, in degrees, to 0.001°.
    static float directionOf(float side, float mid) noexcept;
    // dBFS (RMS) at `degrees`, −90 … +90, between two directions on the straight line.
    float levelDb(float degrees) const noexcept { return at(level_, degrees); }
    float heldDb(float degrees) const noexcept { return at(held_, degrees); }
    // The points the last step() took, oldest first in two runs of the ring, and the largest |MID| or |SIDE| among them
    // (1 = the vectorscope's edge).
    std::span<const Point> fresh(int run) const noexcept { return fresh_[static_cast<std::size_t>(run)]; }
    float reach() const noexcept { return reach_; }
    bool moving() const noexcept { return moving_; }

private:
    using Curve = std::array<float, kDirections>;
    static float at(const Curve& c, float degrees) noexcept;

    Curve energy_ {}, level_ = filled(), held_ = filled(), heldFor_ {};
    static constexpr Curve filled() noexcept
    {
        Curve c {};
        for (auto& v : c)
            v = kFloorDb;
        return c;
    }
    std::array<std::span<const Point>, 2> fresh_ {};
    float reach_ = 0.0f;
    std::uint32_t total_ = 0;
    double lastMs_ = -1e18, pointsAtMs_ = -1e18;
    bool moving_ = false;
};
} // namespace gui::screens
