// Note Thru destinations are 1-based track numbers. OFF and external channels terminate a chain.
// Only plug-in tracks can forward generated notes. An assignment saved for another scene on a
// currently non-plug-in track must not silence a valid route.
#pragma once

#include "base/Limits.h"

#include <array>

namespace base
{
inline bool noteRouteLoops(const std::array<int, kTracks>& thru, unsigned pluginMask, int source, int destination) noexcept
{
    unsigned visited = 1u << source;
    while (destination >= 1 && destination <= kTracks)
    {
        const unsigned track = static_cast<unsigned>(destination - 1);
        const unsigned bit = 1u << track;
        if (visited & bit)
            return true;
        if (!(pluginMask & bit))
            break;
        visited |= bit;
        destination = thru[track];
    }
    return false;
}
} // namespace base
