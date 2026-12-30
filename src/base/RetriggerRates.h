// Fractions of a sequencer step. Saved tracks and locks hold the index, so new rates go at the end.
#pragma once

#include <algorithm>
#include <iterator>

namespace base::retrig
{
struct Rate
{
    int numerator, denominator;
};
inline constexpr Rate kRates[] = {{1, 8},  {1, 6},  {1, 4}, {1, 3}, {1, 2}, {1, 1}, {1, 16},
                                  {1, 12}, {2, 3}, {4, 3}, {2, 1}, {8, 3}, {4, 1}};
inline constexpr int kCount = static_cast<int>(std::size(kRates));
// The encoder and stock lock words use increasing durations, independent of native storage order.
inline constexpr int kByDuration[] = {6, 7, 0, 1, 2, 3, 4, 8, 5, 9, 10, 11, 12};
inline constexpr int kPosition[] = {2, 3, 4, 5, 6, 8, 0, 1, 7, 9, 10, 11, 12};
static_assert(std::size(kByDuration) == std::size(kRates) && std::size(kPosition) == std::size(kRates));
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
// Rise builds into the next beat from a soft first hit, Fall dies away after a strong one. Both keep even time.
// Drag is two soft strokes and a loud one, Gallop leaves a hole after the first, Bounce falls and comes back halfway.
enum Roll : unsigned char
{
    Straight,
    Ghost,
    Lift,
    Answer,
    Pickup,
    Turn,
    Rise2,
    Rise3,
    Rise4,
    Fall2,
    Fall3,
    Drag3,
    Gallop3,
    Bounce3
};
inline constexpr int kLastRoll = Bounce3;
struct Stroke
{
    int time, velocity;
};
constexpr int strokes(int shape) noexcept
{
    switch (shape)
    {
    case Ghost:
    case Lift:
    case Rise2:
    case Fall2:
        return 2;
    case Answer:
    case Pickup:
    case Rise3:
    case Fall3:
    case Drag3:
    case Gallop3:
    case Bounce3:
        return 3;
    case Turn:
    case Rise4:
        return 4;
    default:
        return 0;
    }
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
    case Rise2:
        return {100, 124};
    case Rise3:
        return k == 1 ? Stroke{100, 118} : Stroke{200, 142};
    case Rise4:
        return k == 1 ? Stroke{100, 114} : k == 2 ? Stroke{200, 132} : Stroke{300, 154};
    case Fall2:
        return {100, 58};
    case Fall3:
        return k == 1 ? Stroke{100, 66} : Stroke{200, 44};
    case Drag3:
        return k == 1 ? Stroke{100, 88} : Stroke{200, 160};
    case Gallop3:
        return k == 1 ? Stroke{200, 84} : Stroke{300, 136};
    case Bounce3:
        return k == 1 ? Stroke{100, 46} : Stroke{200, 72};
    default: return {k * 100, 100};
    }
}
} // namespace base::retrig
