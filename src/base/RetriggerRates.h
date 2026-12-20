// Fractions of a sequencer step. Keep the original six native indices stable in saved tracks and locks.
#pragma once

#include <algorithm>
#include <iterator>

namespace base::retrig
{
struct Rate
{
    int numerator, denominator;
};
inline constexpr Rate kRates[] = {{1, 8}, {1, 6}, {1, 4}, {1, 3}, {1, 2}, {1, 1}, {1, 16}, {1, 12}, {2, 3}};
inline constexpr int kCount = static_cast<int>(std::size(kRates));
// The encoder and stock lock words use increasing durations, independent of native storage order.
inline constexpr int kByDuration[] = {6, 7, 0, 1, 2, 3, 4, 8, 5};
inline constexpr int kPosition[] = {2, 3, 4, 5, 6, 8, 0, 1, 7};
constexpr Rate rate(int index) noexcept { return kRates[std::clamp(index, 0, kCount - 1)]; }
constexpr double divisor(int index) noexcept
{
    const auto r = rate(index);
    return static_cast<double>(r.denominator) / r.numerator;
}
// Triplet rates keep their even subdivisions. Other rates delay the second hit of each pair.
constexpr double swingForRate(int index, double swing) noexcept
{
    return rate(index).denominator % 3 == 0 ? 0.0 : swing;
}
constexpr double swingDelay(int repeat, double swing) noexcept
{
    return (repeat & 1) != 0 ? swing : 0.0;
}

// Printed roll shapes are saved IDs. Their time is measured from the main hit, as a
// percentage of one retrigger interval. The original hit always keeps its velocity.
enum Roll : unsigned char { Straight, Ghost, Lift, Answer, Pickup, Turn };
struct Stroke
{
    int time, velocity;
};
constexpr int strokes(int shape) noexcept
{
    return shape == Ghost || shape == Lift ? 2 : shape == Answer || shape == Pickup ? 3 : shape == Turn ? 4 : 0;
}
constexpr Stroke stroke(int shape, int k) noexcept
{
    switch (shape)
    {
    case Ghost: return {108, 54};
    case Lift: return {105, 76};
    case Answer: return k == 1 ? Stroke{92, 64} : Stroke{211, 43};
    case Pickup: return k == 1 ? Stroke{113, 49} : Stroke{203, 83};
    case Turn: return k == 1 ? Stroke{114, 47} : k == 2 ? Stroke{209, 65} : Stroke{287, 88};
    default: return {k * 100, 100};
    }
}
} // namespace base::retrig
