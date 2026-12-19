// ZERO SNAP: where a cut, a marker or a selection edge may sit without a click — the frames where the sample changes
// sign (the sum of its channels). One definition for every wave screen, the slice edits and CHOP's files: the crossing
// is the first frame after the change, and a frame that is exactly 0 is one already.
//   nearest   a touch: the crossing nearest to the finger within a window, else the frame itself
//   next      a knob: the first crossing at or past the turn's target, in the turn's direction, so a detent always
//             moves on and never falls back onto the crossing it left. The sample's own ends count: a turn that finds
//             no crossing before one of them stops there (0, or `count`)
// `valueAt(i)` reads frame i (0 … frames − 1). Pure functions; the cost is one value per frame searched.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace base::zero
{
inline constexpr double kNearMs = 10.0; // half a cycle at 50 Hz: a bass note's crossing is in reach of every touch
inline constexpr double kNextMs = 50.0; // a turn looks further: one cycle at 20 Hz

inline std::int64_t frames(double ms, double rate) noexcept
{
    return std::llround(ms * 0.001 * (rate > 0.0 ? rate : 44100.0));
}

template <class ValueAt> bool isCrossing(std::int64_t frame, ValueAt&& valueAt)
{
    const auto v = valueAt(frame);
    return v == 0 || (frame > 0 && std::signbit(valueAt(frame - 1)) != std::signbit(v));
}

// Two crossings equally far: the earlier one.
template <class ValueAt>
std::int64_t nearest(std::int64_t count, std::int64_t frame, std::int64_t window, ValueAt&& valueAt)
{
    if (count < 2)
        return std::max<std::int64_t>(frame, 0);
    const auto last = count - 1, at = std::clamp<std::int64_t>(frame, 0, last);
    for (std::int64_t d = 0; d <= window; ++d)
    {
        const auto lo = at - d, hi = at + d;
        if (lo >= 0 && isCrossing(lo, valueAt))
            return lo;
        if (hi <= last && isCrossing(hi, valueAt))
            return hi;
        if (lo < 0 && hi > last)
            break;
    }
    return at;
}

template <class ValueAt>
std::int64_t next(std::int64_t count, std::int64_t target, bool up, std::int64_t window, ValueAt&& valueAt)
{
    if (count < 2)
        return std::max<std::int64_t>(target, 0);
    const auto last = count - 1, at = std::clamp<std::int64_t>(target, 0, last);
    for (std::int64_t d = 0; d <= window; ++d)
    {
        const auto f = up ? at + d : at - d;
        if (f < 0 || f > last)
            return up ? count : 0;
        if (isCrossing(f, valueAt))
            return f;
    }
    return at;
}
} // namespace base::zero
