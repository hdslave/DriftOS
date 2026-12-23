// The engine block (plan §5.1): 64 frames at 44.1 kHz, planar stereo, cache-line aligned.
#pragma once

#include "base/Compiler.h"
#include "base/Limits.h"
#include "base/simd/Stream.h"

#include <cstring>

namespace engine
{
inline constexpr int kBlockFrames = base::kBlockFrames;
inline constexpr int kTracks = base::kTracks;
inline constexpr int kScenes = base::kScenes;

struct alignas(kCacheLine) StereoBlock
{
    alignas(16) float l[kBlockFrames];
    alignas(16) float r[kBlockFrames];
    // Every block clears a dozen of these, and the ARMv7 runtime's memset stores eight bytes at a time. One copy of the
    // stores, not one a caller.
    APP_NOINLINE void clear() noexcept
    {
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
        static_assert(kBlockFrames % 8 == 0);
        const auto zero = base::simd::F32x8::splat(0.0f);
        float *toL = l, *toR = r;
        for (int i = 0; i < kBlockFrames; i += 8)
        {
            base::simd::storeNext(toL, zero);
            base::simd::storeNext(toR, zero);
        }
#else
        std::memset(l, 0, sizeof(l));
        std::memset(r, 0, sizeof(r));
#endif
    }
};
} // namespace engine
