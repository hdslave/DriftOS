// Live controls and readback for one player. Auto takes a length in eighths of a beat.
#pragma once

#include <cstdint>

namespace base
{
enum class LoopAction : std::uint8_t { In, Out, Half, Double, Reloop, Slip, Auto };
enum class LoopError : std::uint8_t { None, Short, Long, End, Grid };

template<class Unit>
struct DeckLoop
{
    Unit in = -1, out = -1, returning = -1;
    bool active = false, slip = false;
    LoopError error = LoopError::None;
    bool pending() const noexcept { return in >= 0 && out < 0; }
    friend bool operator== (const DeckLoop&, const DeckLoop&) = default;
};
} // namespace base
