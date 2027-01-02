// A decoder's place in a ByteSource, as the read, seek and tell functions that dr_flac and dr_mp3 call.
#pragma once

#include "services/library/AudioFile.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace services::library
{
struct StreamCursor
{
    ByteSource& source;
    std::int64_t start; // what is before it does not exist for the decoder
    std::int64_t position = 0;
    // A corrupt stream can keep looking for a frame. Limit work between decoded
    // blocks, independent of song length. Skipping artwork by seek costs no reads.
    static constexpr std::size_t kMp3Block = 256 * 1024;
    static constexpr std::size_t kFlacBlock = 4 * 1024 * 1024; // up to 8 channels of 32-bit audio
    static constexpr std::size_t kSeek = 8 * 1024 * 1024;
    bool broken = false; // sticky for this decoder, including a pulled stick
    std::uint64_t remaining = kMp3Block;

    // Cap each request for codec scratch before the decoder tries to allocate it.
    template<class Callbacks, std::size_t Limit>
    static const Callbacks* allocations() noexcept
    {
        static constexpr Callbacks callbacks {
            nullptr,
            [](std::size_t n, void*) { return n <= Limit ? std::malloc(n) : nullptr; },
            [](void* p, std::size_t n, void*) { return n <= Limit ? std::realloc(p, n) : nullptr; },
            [](void* p, void*) { std::free(p); }};
        return &callbacks;
    }

    std::int64_t size() const noexcept { return source.size() - start; }

    static std::size_t read(void* user, void* dst, std::size_t bytes) noexcept
    {
        auto& c = *static_cast<StreamCursor*>(user);
        if (c.broken || ! bytes || c.position >= c.size())
            return 0;
        const auto want = std::min<std::uint64_t>(bytes, static_cast<std::uint64_t>(c.size() - c.position));
        if (want > c.remaining)
        {
            c.broken = true;
            return 0;
        }
        c.remaining -= want;
        const auto actual = c.source.read(c.start + c.position, dst, static_cast<std::size_t>(want));
        c.broken = actual != want;
        c.position += static_cast<std::int64_t>(actual);
        return actual;
    }

    template <typename Origin, Origin kFromHere, Origin kFromEnd>
    static unsigned seek(void* user, int offset, Origin origin) noexcept
    {
        auto& c = *static_cast<StreamCursor*>(user);
        const auto base = origin == kFromHere ? c.position : (origin == kFromEnd ? c.size() : 0);
        if (c.broken || static_cast<std::int64_t>(offset) < -base || static_cast<std::int64_t>(offset) > c.size() - base)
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
