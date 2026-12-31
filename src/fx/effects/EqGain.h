#pragma once

#include "base/Compiler.h"

#include <algorithm>
#include <array>
#include <numbers>

namespace fx::eq
{
// Split the bounded ±33 dB sum into a whole-dB factor and a residual.
// |t| < ln(10)/40, so the degree-seven remainder is below 4e-15.
APP_NOINLINE inline double designGain(float db) noexcept
{
    constexpr int limit = 33;
    static constexpr auto factors = [] {
        std::array<double, 2 * limit + 1> a{};
        a[limit] = 1;
        constexpr double step = 1.0592537251772889; // 10^(1/40)
        for (int i = 1; i <= limit; ++i)
        {
            a[limit + i] = a[limit + i - 1] * step;
            a[limit - i] = 1.0 / a[limit + i];
        }
        return a;
    }();
    const int whole = static_cast<int>(db);
    const double t = (static_cast<double>(db) - whole) * (std::numbers::ln10 / 40);
    const double t2 = t * t;
    const double even = 1.0 + t2 * (0.5 + t2 * (1.0 / 24 + t2 / 720));
    const double odd = 1.0 + t2 * (1.0 / 6 + t2 * (1.0 / 120 + t2 / 5040));
    return factors[std::clamp(whole, -limit, limit) + limit] * (even + t * odd);
}
} // namespace fx::eq
