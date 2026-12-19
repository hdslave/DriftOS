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
} // namespace base::retrig
