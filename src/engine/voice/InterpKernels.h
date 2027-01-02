// Interpolation kernels of the sample voices (PLY-021).
//
// Positions are Q32.32 fixed point (frames << 32) in a signed 64-bit integer: the integer part (the tap index)
// advances exactly in 64 bits, the fraction is the low 32 bits — exact and drift-free over any sample length below
// 2^31 frames, and the same in the scalar reference and the vector version (base::simd: the fractions of four frames
// are the scalar fractionOf() of each, so the two agree bit for bit). Negative steps play backwards (reverse).
//
//   hermite4   4-point, 3rd-order Hermite (Catmull-Rom) on taps idx−1 … idx+2. Unchecked: the caller guarantees the
//              taps are readable (SampleBuffer::pad). Vector: weights of 4 frames at once (Horner, structure of
//              arrays), one unaligned load per frame and channel, a 4 × 4 transpose, 4 multiplies and 3 adds.
//   copy       the fast path rate == ±1, fraction 0 (unpitched one-shots): a plain (or reversed) copy
//   linear     2-point linear (2000 mode)
//   sinc16     16-tap Kaiser-windowed sinc (render / quality mode, PLY-021 P2): 256 phases, linear between phases,
//              cutoff lowered with the rate (5 tables up to 4×) so transposing up does not alias
//   sinc16Glide, halve   the DECK's hand: a step that moves, and what comes before it beyond twice the speed
//   *Checked   any position: taps outside [−pad, srcFrames + pad) read as zero (generic Interpolator::render)
//
// Real-time safe: no allocation, no libm in the loops, no branch per sample in the unchecked kernels.
#pragma once

#include "base/IntMath.h"
#include "base/simd/F32x4.h"

#include <cstdint>

namespace engine::voice::kernels
{
using Fixed = std::int64_t; // Q32.32 frames
constexpr int kFracBits = 32;
constexpr Fixed kOne = Fixed {1} << kFracBits;

inline Fixed toFixed(double frames) noexcept
{
    const double v = frames * 4294967296.0;
    return static_cast<Fixed>(v < 0.0 ? v - 0.5 : v + 0.5);
}
inline double fromFixed(Fixed p) noexcept { return base::toDouble(p) * (1.0 / 4294967296.0); } // (double) p, no call
inline std::int64_t indexOf(Fixed p) noexcept { return p >> kFracBits; } // floor
inline float fractionOf(Fixed p) noexcept
{
    return static_cast<float>(static_cast<std::uint32_t>(p)) * (1.0f / 4294967296.0f);
}

// Hermite weights of the taps idx−1, idx, idx+1, idx+2 at fraction x (they sum to 1).
struct HermiteWeights
{
    float wm1, w0, w1, w2;
};
inline HermiteWeights hermiteWeights(float x) noexcept
{
    const float x2 = x * x;
    return {((-0.5f * x + 1.0f) * x - 0.5f) * x, (1.5f * x - 2.5f) * x2 + 1.0f, ((-1.5f * x + 2.0f) * x + 0.5f) * x,
            (0.5f * x - 0.5f) * x2};
}

// Scratch for one continuing stereo head. Cache the weights, never the samples.
// Identical fractions have identical weights even after a seek or a change of source.
struct HermiteCycle
{
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    static constexpr unsigned kMaxPeriod = 64;
    // The last four-lane group may straddle the period. Its extra lanes remain
    // independent cache entries, validated by the same fraction check.
    static constexpr unsigned kSlots = kMaxPeriod + 4;
    alignas(16) float phase[kSlots], wm1[kSlots] {}, w0[kSlots] {}, w1[kSlots] {}, w2[kSlots] {};
    std::uint32_t increment = 0;
    unsigned period = 0, next = 0;

    HermiteCycle() noexcept
    {
        for (auto& key : phase)
            key = -1.0f;
    }
#endif
};

namespace scalar
{
void hermite4(const float* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept;
void linear(const float* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept;
} // namespace scalar

// base::simd: four frames at a time, bit for bit the scalar reference.
namespace vector
{
// Stereo only. An optional per-voice cache can reuse weights for short tempo cycles.
void hermiteBlock(const float* const* src, Fixed pos, Fixed step, float* const* dst, int frames,
                  HermiteCycle* cycle) noexcept;
void hermite4(const float* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept;
void linear(const float* const* src, int channels, Fixed pos, Fixed step, float* const* dst, int frames) noexcept;
} // namespace vector

inline void hermite4(const float* const* src, int channels, Fixed pos, Fixed step, float* const* dst,
                     int frames) noexcept
{
    vector::hermite4(src, channels, pos, step, dst, frames);
}

// dst[c][k] = src[c][index + k] (direction +1) or src[c][index − k] (direction −1).
void copy(const float* const* src, int channels, std::int64_t index, int direction, float* const* dst,
          int frames) noexcept;

// Checked variants: srcFrames frames plus `pad` readable frames on each side; taps beyond read as zero.
void hermite4Checked(const float* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos, Fixed step,
                     float* const* dst, int frames) noexcept;
void linearChecked(const float* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos, Fixed step,
                   float* const* dst, int frames) noexcept;
void sinc16Checked(const float* const* src, int channels, std::int64_t srcFrames, int pad, Fixed pos, Fixed step,
                   float* const* dst, int frames) noexcept;

// Stereo at a fixed step. The caller supplies all taps from index - 7 through index + 8 for every output frame.
void sinc16Stereo(const float* left, const float* right, Fixed pos, Fixed step, float* l, float* r, int frames) noexcept;

// The same kernel for a hand on a song: the step itself moves, by `bend` a frame, so a change of speed has no stairs in
// it. Two channels, every tap must be readable; `rate` picks the cutoff (the fastest it gets).
void sinc16Glide(const float* const* src, double rate, Fixed pos, Fixed step, Fixed bend, float* const* dst,
                 int frames) noexcept;

// Positive frame count, all taps readable. Finer filter spacing for deck tempo, keys and hand motion.
void sinc16Deck(const float* left, const float* right, double rate, Fixed pos, Fixed step, Fixed bend,
                float* l, float* r, int frames) noexcept;

// Half as many frames in place, what they cannot hold filtered out (a half-band low-pass): x[k] is then what lay at
// 2k + kHalveDelay. Gives their number; up to kHalveSpare floats after the last one are read and written.
constexpr int kHalveDelay = 7;
constexpr int kHalveSpare = 24;
int halve(float* x, int frames) noexcept;
constexpr int kSincTaps = 16; // taps idx − 7 … idx + 8
} // namespace engine::voice::kernels
