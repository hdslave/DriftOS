// FOLLOW ACTIONS (ported from tristantinus's SP-16 APP, its own code): what happens after a pattern, a track's pattern or
// a scene has played COUNT times. NEXT / PREV = the next / previous pattern (scene) with steps, wrapping; FIRST / LAST
// = the first / last one with steps; RANDOM = any one with steps; OTHER = any other one; GOTO = a fixed one; STOP = the
// transport stops at the end of the pass. CHANCE % of the times it is due (a failed roll plays COUNT more and rolls
// again). Kept per pattern (Pattern::follow), per pattern and track (Pattern::trackFollow) and per scene
// (Scene::follow, whose COUNT may be in bars). The engine's rules: engine/seq/FollowPlayer.h.
#pragma once

#include "model/Enums.h"

#include <cstdint>

namespace model
{
inline constexpr int kFollowMaxCount = 64;
inline constexpr int kFollowTargets = 16; // GOTO: a pattern (scene) 1–16

struct FollowRule
{
    FollowAction action = FollowAction::Off;
    std::uint8_t count = 1;    // plays (bars for a scene rule with `bars`), 1–64
    std::uint8_t chance = 100; // %, 1–100
    std::uint8_t target = 0;   // GOTO: pattern (scene) 0–15
    bool bars = false;         // a scene rule counts bars, not plays
    bool on() const noexcept { return action != FollowAction::Off; }
    friend bool operator== (const FollowRule&, const FollowRule&) = default;
};

// A rule in range: an unknown action is OFF, COUNT 1–64, CHANCE 1–100 (0 or more than 100 = 100), GOTO 0–15.
constexpr FollowRule normalisedRule(FollowRule r) noexcept
{
    if (static_cast<int>(r.action) > static_cast<int>(FollowAction::Stop))
        r.action = FollowAction::Off;
    r.count = r.count < 1 ? 1 : r.count > kFollowMaxCount ? kFollowMaxCount : r.count;
    r.chance = r.chance < 1 || r.chance > 100 ? 100 : r.chance;
    r.target = r.target >= kFollowTargets ? kFollowTargets - 1 : r.target;
    return r;
}

// One 32-bit value (the SP-16 APP's project property form, the SCENE MANAGER's command argument):
// action | bars << 7 | count << 8 | chance << 16 | target << 24.
constexpr std::int32_t packFollow(const FollowRule& r) noexcept
{
    const auto u = (static_cast<std::uint32_t>(r.action) & 0x7Fu) | (r.bars ? 0x80u : 0u) |
                   static_cast<std::uint32_t>(r.count) << 8 | static_cast<std::uint32_t>(r.chance) << 16 |
                   static_cast<std::uint32_t>(r.target) << 24;
    return static_cast<std::int32_t>(u);
}
// The rule of a packed value, normalised; a GOTO past pattern (scene) 16 (another app's banks) is OFF.
constexpr FollowRule unpackFollow(std::int32_t v) noexcept
{
    const auto u = static_cast<std::uint32_t>(v);
    FollowRule r;
    r.action = static_cast<FollowAction>(u & 0x7Fu);
    r.bars = (u & 0x80u) != 0;
    r.count = static_cast<std::uint8_t>(u >> 8);
    r.chance = static_cast<std::uint8_t>(u >> 16);
    const auto target = (u >> 24) & 0x3Fu;
    if (target >= kFollowTargets && r.action == FollowAction::Goto)
        r.action = FollowAction::Off;
    r.target = static_cast<std::uint8_t>(target < kFollowTargets ? target : 0);
    return normalisedRule(r);
}
} // namespace model
