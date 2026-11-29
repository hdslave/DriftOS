// A track mask across a track exchange (Engine::exchangeTracks): bits a and b swapped, the others kept.
#pragma once

#include <type_traits>

namespace engine
{
template <typename Mask> constexpr Mask exchangeBits(Mask mask, int a, int b) noexcept
{
    static_assert(std::is_unsigned_v<Mask>);
    const Mask ba = static_cast<Mask>(Mask {1} << a), bb = static_cast<Mask>(Mask {1} << b);
    const bool ha = (mask & ba) != 0, hb = (mask & bb) != 0;
    if (ha == hb)
        return mask;
    return static_cast<Mask>(mask ^ ba ^ bb);
}

// A track index across the exchange: a ↔ b, others kept.
constexpr int exchangedTrack(int t, int a, int b) noexcept { return t == a ? b : (t == b ? a : t); }
} // namespace engine
