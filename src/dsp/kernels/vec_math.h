// Four independent samples through a cubic saturator. Unity slope at zero, zero slope at ±1.5.
#pragma once

#include "base/simd/F32x4.h"

namespace dsp::vmath
{
inline base::simd::F32x4 softClip(base::simd::F32x4 sample) noexcept
{
    using F = base::simd::F32x4;
    const F limited = base::simd::clamp(sample, F::splat(-1.5f), F::splat(1.5f));
    return limited - (limited * (limited * limited)) * F::splat(4.0f / 27.0f);
}
} // namespace dsp::vmath
