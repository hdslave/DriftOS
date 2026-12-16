// FOLLOW ACTIONS' arithmetic (ported from tristantinus's SP-16 APP, its own code; banks left out: 16 scenes × 16
// patterns here): when a rule is due and where it goes. Pure, header-only, RT-safe; FollowPlayer.h applies it.
//
//   Rng          a small seeded xorshift generator: the same seed gives the same choices, so a render repeats
//   firesOnPlay  the pass that just ended was play number `plays` (1 = the first): every COUNT-th play rolls CHANCE
//   firesOnBars  a scene rule in bars: the pass spanned [barsBefore, barsBefore + passBars) bars of the scene; it is
//                due when it ended on or past the next multiple of COUNT
//   pick         the slot (pattern or scene 0–15) the rule goes to from `from` (a single slot, or a chain: its first
//                and last entry and every slot it holds), among `used` (bit i = slot i has steps); −1 = keep playing
//                (OFF, STOP, nothing to go to). NEXT / PREV wrap and skip a chain's own slots; FIRST falls back to slot
//                1; RANDOM may pick the current slot again, OTHER never picks it (nor a chain's slots).
#pragma once

#include "model/FollowRule.h"

#include <bit>
#include <cstdint>

namespace engine::seq::follow
{
inline constexpr int kSlots = model::kFollowTargets;

struct Rng
{
    static constexpr std::uint32_t kSeed = 0x9e3779b9u;
    std::uint32_t s = kSeed;
    void seed(std::uint32_t v = kSeed) noexcept { s = v != 0 ? v : kSeed; }
    std::uint32_t next() noexcept
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
};

inline bool roll(const model::FollowRule& r, Rng& rng) noexcept
{
    return r.chance >= 100 || static_cast<int>(rng.next() % 100u) < r.chance;
}

inline bool firesOnPlay(const model::FollowRule& r, long long plays, Rng& rng) noexcept
{
    if (! r.on() || plays < 1 || r.count < 1 || plays % r.count != 0)
        return false;
    return roll(r, rng);
}

inline bool firesOnBars(const model::FollowRule& r, double barsBefore, double passBars, Rng& rng) noexcept
{
    if (! r.on() || r.count < 1)
        return false;
    const double n = r.count;
    const auto a = static_cast<long long>(barsBefore / n + 1e-9), b = static_cast<long long>((barsBefore + passBars) / n + 1e-9);
    if (b <= a)
        return false;
    return roll(r, rng);
}

struct From
{
    int first = 0, last = 0; // a single slot: first == last
    std::uint16_t set = 0;   // every slot it holds
};
inline From single(int slot) noexcept
{
    const int s = slot & (kSlots - 1);
    return {s, s, static_cast<std::uint16_t>(1u << s)};
}

inline int pick(const model::FollowRule& r, From from, std::uint16_t used, Rng& rng) noexcept
{
    const bool group = std::popcount(static_cast<unsigned>(from.set)) > 1;
    const auto has = [used](int i) { return (used >> i & 1u) != 0; };
    const auto mine = [&from](int i) { return (from.set >> i & 1u) != 0; };
    switch (r.action)
    {
    case model::FollowAction::Next:
        for (int d = 1; d <= kSlots; ++d)
            if (const int i = (from.last + d) % kSlots; has(i) && ! (group && mine(i)))
                return i;
        return -1;
    case model::FollowAction::Prev:
        for (int d = 1; d <= kSlots; ++d)
            if (const int i = (from.first - d + 2 * kSlots) % kSlots; has(i) && ! (group && mine(i)))
                return i;
        return -1;
    case model::FollowAction::First:
        for (int i = 0; i < kSlots; ++i)
            if (has(i))
                return i;
        return 0;
    case model::FollowAction::Last:
        for (int i = kSlots - 1; i >= 0; --i)
            if (has(i))
                return i;
        return -1;
    case model::FollowAction::Random:
    case model::FollowAction::Other:
    {
        int candidates[kSlots] {};
        int n = 0;
        for (int i = 0; i < kSlots; ++i)
            if (has(i) && ! (r.action == model::FollowAction::Other && mine(i)))
                candidates[n++] = i;
        if (n == 0)
            return -1;
        return candidates[rng.next() % static_cast<std::uint32_t>(n)];
    }
    case model::FollowAction::Goto: return r.target & (kSlots - 1);
    case model::FollowAction::Off:
    case model::FollowAction::Stop: break;
    }
    return -1;
}
} // namespace engine::seq::follow
