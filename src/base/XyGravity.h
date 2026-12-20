// The XY pad and audio engine exchange the GRAVITY button's index on the control bridge.
#pragma once

#include <cstdint>

namespace base::xy
{
enum class Gravity : std::uint8_t { Off, On, Zero };

constexpr Gravity gravity(float value) noexcept
{
    return value >= 1.5f ? Gravity::Zero : (value >= 0.5f ? Gravity::On : Gravity::Off);
}
} // namespace base::xy
