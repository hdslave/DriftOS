// The unit's screen arithmetic (pure; host-tested).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace platform::imx6::io
{
// Request two pages only if they fit in both the current virtual mode and the backing memory.
inline int framebufferPageCount(std::uint32_t height, std::uint32_t virtualHeight, std::uint32_t stride,
                                std::uint32_t allocatedBytes, bool singlePageRequested) noexcept
{
    if (singlePageRequested || height == 0 || stride == 0)
        return 1;
    const auto rowsInMemory = allocatedBytes / stride;
    return std::min(virtualHeight, rowsInMemory) / 2 >= height ? 2 : 1;
}

inline bool rgb565FrameFits(std::uint32_t width, std::uint32_t height, std::uint32_t stride,
                            std::uint32_t allocatedBytes) noexcept
{
    constexpr auto pixelBytes = sizeof(std::uint16_t);
    if (width == 0 || height == 0 || stride % pixelBytes != 0 || width > stride / pixelBytes)
        return false;
    return height <= allocatedBytes / stride;
}

inline void toRgb565(const std::uint32_t* from, std::uint16_t* to, int pixels) noexcept
{
    for (int i = 0; i < pixels; ++i)
    {
        const std::uint32_t p = from[i];
        to[i] = static_cast<std::uint16_t>(((p >> 8) & 0xf800u) | ((p >> 5) & 0x07e0u) | ((p >> 3) & 0x001fu));
    }
}

// The page shown now (`bytes` from `offset`) copied to the start of the frame buffer memory. False: it is not all there.
inline bool copyPageToFront(std::span<std::byte> memory, std::size_t offset, std::size_t bytes) noexcept
{
    if (offset > memory.size() || bytes > memory.size() - offset)
        return false;
    if (offset != 0)
        std::memmove(memory.data(), memory.data() + offset, bytes);
    return true;
}

// The raw value for a level (0…1) on a device whose maximum is `max`: rounded, and ≥ 1 for any level above 0 so a
// dimmed screen never turns black.
inline int backlightValue(float level01, int max) noexcept
{
    if (max <= 0)
        return 0;
    const float l = std::clamp(level01, 0.0f, 1.0f);
    if (l <= 0.0f)
        return 0;
    return std::clamp(static_cast<int>(std::lround(l * static_cast<float>(max))), 1, max);
}
} // namespace platform::imx6::io
