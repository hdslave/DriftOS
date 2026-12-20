// Temporary headphone sources, independent of the project's scene output assignment.
// One atomic snapshot lets CLEAR CUE change both the track mask and the input on the same block.
#pragma once

#include <cstdint>

namespace base
{
enum class CueInput : std::uint16_t { Off, In1, In2, Stereo };

struct CueSelection
{
    std::uint16_t pads = 0; // bit 0 is pad 1
    CueInput input = CueInput::Off;

    constexpr bool active() const noexcept { return pads != 0 || input != CueInput::Off; }
    constexpr bool operator==(const CueSelection&) const = default;
};
} // namespace base
