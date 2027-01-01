#pragma once

#include "base/Limits.h"

#include <array>

namespace base
{
// 0 is the physical port. 1..256 encode a one-based destination track and part channel.
// Invalid, nonzero routes stay internal and silent, even if the destination disappears.
inline constexpr int kLastPart = kTracks * kMidiChannels;
inline constexpr int kByChannel = kTracks + 1, kSplitParts = kTracks + 2;
inline constexpr int part(int track, int channel) noexcept { return (track - 1) * kMidiChannels + channel; }
inline constexpr int partTrack(int value) noexcept
{
    return value > 0 && value <= kLastPart ? (value - 1) / kMidiChannels + 1 : 0;
}
inline constexpr int partChannel(int value) noexcept
{
    return value > 0 && value <= kLastPart ? (value - 1) % kMidiChannels + 1 : 0;
}

// One active edge per track (Note Thru or Notes To). The two edge types share a loop check.
inline bool noteRouteLoops(const std::array<int, kTracks>& thru, unsigned activeMask, int source, int destination) noexcept
{
    unsigned visited = 1u << source;
    while (destination >= 1 && destination <= kTracks)
    {
        const unsigned track = static_cast<unsigned>(destination - 1);
        const unsigned bit = 1u << track;
        if (visited & bit)
            return true;
        if (!(activeMask & bit))
            break;
        visited |= bit;
        destination = thru[track];
    }
    return false;
}
} // namespace base
