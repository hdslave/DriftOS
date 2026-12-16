// Saved CONDITION indices. The pattern pass is zero-based and belongs to the unswung grid point.
// Each cycle length adds its phases in order: 1:2, 2:2, 1:3, ... 8:8.
#pragma once

#include <array>
#include <cstddef>

namespace model::condition
{
inline constexpr int kAlways = 0, kFirst = 1, kExceptFirst = 2;
inline constexpr int kMaxCycle = 8;
inline constexpr int kLast = 1 + kMaxCycle * (kMaxCycle + 1) / 2;
struct Phase
{
    int position = 0, period = 0;
};
inline constexpr auto kPhases = [] {
    std::array<Phase, kLast + 1> phases {};
    std::size_t i = kExceptFirst + 1;
    for (int period = 2; period <= kMaxCycle; ++period)
        for (int position = 0; position < period; ++position)
            phases[i++] = {position, period};
    return phases;
}();

constexpr int checked(int value) noexcept
{
    return value >= kAlways && value <= kLast ? value : kAlways;
}

constexpr int fromLock(double value) noexcept
{
    return value >= 0 && value <= kLast ? static_cast<int>(value + 0.5) : kAlways;
}

constexpr bool plays(int value, long long pass) noexcept
{
    switch (checked(value))
    {
        case kAlways: return true;
        case kFirst: return pass == 0;
        case kExceptFirst: return pass > 0;
        default:
            const auto phase = kPhases[static_cast<std::size_t>(value)];
            return pass >= 0 && pass % phase.period == phase.position;
    }
}
} // namespace model::condition
