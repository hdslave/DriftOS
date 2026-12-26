// A decoder's place in a ByteSource, as the read, seek and tell functions that dr_flac and dr_mp3 call.
#pragma once

#include "services/library/AudioFile.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace services::library
{
struct StreamCursor
{
    ByteSource& source;
    std::int64_t start; // what is before it does not exist for the decoder
    std::int64_t position = 0;
    bool broken = false; // the source gave less than it holds: a pulled stick

    std::int64_t size() const noexcept { return source.size() - start; }

    static std::size_t read(void* user, void* dst, std::size_t bytes) noexcept
    {
        auto& c = *static_cast<StreamCursor*>(user);
        const auto actual = c.source.read(c.start + c.position, dst, bytes);
        c.broken = c.broken || static_cast<std::int64_t>(actual) < std::min(static_cast<std::int64_t>(bytes), c.size() - c.position);
        c.position += static_cast<std::int64_t>(actual);
        return actual;
    }

    template <typename Origin, Origin kFromHere, Origin kFromEnd>
    static unsigned seek(void* user, int offset, Origin origin) noexcept
    {
        auto& c = *static_cast<StreamCursor*>(user);
        const auto base = origin == kFromHere ? c.position : (origin == kFromEnd ? c.size() : 0);
        if (static_cast<std::int64_t>(offset) < -base || static_cast<std::int64_t>(offset) > c.size() - base)
            return 0;
        c.position = base + offset;
        return 1;
    }

    template <typename Int> static unsigned tell(void* user, Int* out) noexcept
    {
        *out = static_cast<Int>(static_cast<StreamCursor*>(user)->position);
        return 1;
    }
};
} // namespace services::library
