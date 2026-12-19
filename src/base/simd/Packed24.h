// Four planar columns of signed PCM to four rows of packed signed 24-bit PCM in wire order.
#pragma once

#include "base/simd/F32x4.h"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace base::simd
{
template <bool LittleEndian>
APP_ALWAYS_INLINE void storeS24Transposed(std::byte* dst, std::size_t stride, const I32x4* cols) noexcept
{
#if APP_SIMD_NEON
    if constexpr (std::endian::native == std::endian::little)
    {
        // Each 8-byte table register holds two frames from one channel.
        // Gather the first eight bytes of each row and both four-byte
        // tails. Never overwrite the next channel or the end of a packet.
        const auto pair = [stride](std::byte* out, uint8x8x4_t table)
        {
            const auto first = LittleEndian ? uint8x8_t{0, 1, 2, 8, 9, 10, 16, 17} : uint8x8_t{2, 1, 0, 10, 9, 8, 18, 17};
            const auto second = LittleEndian ? uint8x8_t{4, 5, 6, 12, 13, 14, 20, 21} : uint8x8_t{6, 5, 4, 14, 13, 12, 22, 21};
            const auto tails = LittleEndian ? uint8x8_t{18, 24, 25, 26, 22, 28, 29, 30} : uint8x8_t{16, 26, 25, 24, 20, 30, 29, 28};
            const auto ends = vreinterpret_u32_u8(vtbl4_u8(table, tails));
            vst1_u8(reinterpret_cast<std::uint8_t*>(out), vtbl4_u8(table, first));
            vst1_u8(reinterpret_cast<std::uint8_t*>(out + stride), vtbl4_u8(table, second));
#if defined(__arm__)
            // Straight from the vector register, at any address. Through a
            // core register the Cortex-A9 waits for its vector unit each time.
            asm("vst1.32 {%P1[0]}, [%2]" : "=m"(*reinterpret_cast<std::array<std::byte, 4>*>(out + 8)) : "w"(ends), "r"(out + 8));
            asm("vst1.32 {%P1[1]}, [%2]" : "=m"(*reinterpret_cast<std::array<std::byte, 4>*>(out + stride + 8))
                : "w"(ends), "r"(out + stride + 8));
#else
            const auto a = vget_lane_u32(ends, 0);
            const auto b = vget_lane_u32(ends, 1);
            std::memcpy(out + 8, &a, 4);
            std::memcpy(out + stride + 8, &b, 4);
#endif
        };
        uint8x8x4_t lo, hi;
        for (int c = 0; c < 4; ++c)
        {
            const auto bytes = vreinterpretq_u8_s32(cols[c].v);
            lo.val[c] = vget_low_u8(bytes);
            hi.val[c] = vget_high_u8(bytes);
        }
        pair(dst, lo);
        pair(dst + 2 * stride, hi);
        return;
    }
#endif
    for (int c = 0; c < 4; ++c)
    {
        int words[4];
        cols[c].store(words);
        for (int i = 0; i < 4; ++i)
        {
            const auto word = static_cast<std::uint32_t>(words[i]);
            auto* p = dst + i * stride + c * 3;
            p[LittleEndian ? 2 : 0] = static_cast<std::byte>(word >> 16);
            p[1] = static_cast<std::byte>(word >> 8);
            p[LittleEndian ? 0 : 2] = static_cast<std::byte>(word);
        }
    }
}
} // namespace base::simd
