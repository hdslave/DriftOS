#include "dsp/Asrc.h"

#include "base/IntMath.h"
#include "base/simd/F32x4.h"
#include "dsp/Interp.h"

#include <cmath>
#include <cstdint>

namespace dsp
{
namespace
{
constexpr double kPi = 3.14159265358979323846;

double besselI0(double x) noexcept
{
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 40; ++k)
    {
        term *= (x / 2.0) / k;
        sum += term * term;
    }
    return sum;
}

struct Design
{
    int taps, phaseBits;
    double beta;
};

// (s1 − s0) / n, truncated toward zero as the 64-bit division is. The A9 has no divide instruction: a 64-bit one is a
// library call of about a hundred instructions, a 32-bit one a quarter of that, and a step change fits 32 bits.
inline std::int64_t perFrame(std::int64_t d, int n) noexcept
{
    if (d >= INT32_MIN && d <= INT32_MAX)
        return static_cast<std::int32_t>(d) / n;
    return d / n;
}

// The windowed-sinc lengths: Asrc::process instantiates sincFrames for these two.
constexpr int kStandardTaps = 16, kHighTaps = 32, kSincPhaseBits = 7;

constexpr Design designOf(AsrcQuality q) noexcept
{
    switch (q)
    {
    case AsrcQuality::High: return {kHighTaps, kSincPhaseBits, 10.0};
    case AsrcQuality::Standard: return {kStandardTaps, kSincPhaseBits, 10.0};
    case AsrcQuality::LowCpu: break;
    }
    return {4, 0, 0.0};
}

static_assert(kHighTaps <= Asrc::kMaxTaps && kHighTaps % 4 == 0 && kStandardTaps % 4 == 0);

#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
// ARMv7 NEON always rounds to nearest and flushes denormals to zero; VFP follows the FPSCR. In that mode (FZ set,
// round to nearest: every DSP thread) a NEON pairwise add gives the bits of the scalar ((l0 + l1) + (l2 + l3)).
APP_ALWAYS_INLINE bool neonMatchesVfp() noexcept
{
    unsigned fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    constexpr unsigned kFlushToZero = 1u << 24, kRoundingMode = 3u << 22;
    return (fpscr & (kFlushToZero | kRoundingMode)) == kFlushToZero;
}
#endif

// The windowed-sinc frames of one process() call for a tap count known at compile time (designOf), so the
// interpolated coefficients stay in registers across the channels. src[c] points `history` frames before the base
// frame. The same products as a loop over a runtime count, added in the same order. Returns the position after it.
// Channels > 0 fixes the channel count too (stereo, the common case): the channel loop unrolls and its pointers stay
// in registers, where the runtime loop reloaded them and spent 10 of its 25 instructions a channel-frame on itself
// (on the unit's core: 18 % of a 64-frame device period, 14 % of a master one).
template <int Taps, int Channels>
std::uint64_t sincFrames(const AsrcTable& t, const float* const* src, float* const* dst, int channels, int n,
                         std::uint64_t pos, std::int64_t s, std::int64_t delta, std::uint64_t s1) noexcept
{
    using base::simd::F32x4;
    constexpr int kVectors = Taps / 4;
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
    const bool paired = neonMatchesVfp();
    // Keep the four-channel loop on NEON. For other rounding modes or
    // unflushed subnormals use the general loop with its scalar reduction.
    if constexpr (Channels == 4)
        if (! paired)
            return sincFrames<Taps, 0>(t, src, dst, channels, n, pos, s, delta, s1);
#endif
    const int count = Channels > 0 ? Channels : channels;
    constexpr int phaseBits = kSincPhaseBits;
    const float* table = t.phase(0);
    // process() passes at least one frame. Count down to the last sample and apply the exact end step
    // once outside the loop. This keeps the choice between two 64-bit steps out of the ARMv7 inner loop.
    for (int i = 0;; ++i)
    {
        const auto k = static_cast<std::ptrdiff_t>(pos >> 32);
        const auto frac = static_cast<std::uint32_t>(pos);
        const auto p = static_cast<int>(frac >> (32 - phaseBits));
        const auto blend = frac << phaseBits;
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
        // Convert the unsigned 0.32 fraction directly in the vector register.
        const auto a = paired ? F32x4 {vcvtq_n_f32_u32(vdupq_n_u32(blend), 32)}
                              : F32x4::splat(static_cast<float>(blend) * (1.0f / 4294967296.0f));
#else
        const auto a = F32x4::splat(static_cast<float>(blend) * (1.0f / 4294967296.0f));
#endif
        const float* h0 = table + static_cast<std::ptrdiff_t>(p) * Taps;
        // ARMv7 can round the product and the sum separately in one instruction.
        // Keep that order for both the coefficient blend and each lane of the dot product.
        F32x4 h[kVectors];
        for (int j = 0; j < kVectors; ++j, h0 += 4)
        {
            const F32x4 c0 = F32x4::load(h0);
            h[j] = addProduct(c0, a, F32x4::load(h0 + Taps) - c0);
        }
        const auto convolve = [&](int c) {
            const float* x = src[c] + k;
            F32x4 acc = F32x4::zero();
            for (int j = 0; j < kVectors; ++j, x += 4)
                acc = addProduct(acc, h[j], F32x4::load(x));
            return acc;
        };
#if APP_SIMD_NEON_64
        if constexpr (Channels == 4)
        {
            // Reduce four channels together in the same pairwise order as storeSum.
            const auto a01 = vpaddq_f32(convolve(0).v, convolve(1).v);
            const auto a23 = vpaddq_f32(convolve(2).v, convolve(3).v);
            const auto frame = vpaddq_f32(a01, a23);
            vst1q_lane_f32(dst[0] + i, frame, 0);
            vst1q_lane_f32(dst[1] + i, frame, 1);
            vst1q_lane_f32(dst[2] + i, frame, 2);
            vst1q_lane_f32(dst[3] + i, frame, 3);
        }
        else
#endif
        for (int c = 0; c < count; ++c)
        {
            const auto acc = convolve(c);
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
            if (! paired)
            {
                dst[c][i] = horizontalSum(acc);
                continue;
            }
#endif
            storeSum(dst[c] + i, acc);
        }
        if (--n == 0)
            break;
        s += delta;
        pos += static_cast<std::uint64_t>(s);
    }
    return pos + s1;
}
} // namespace

void AsrcTable::build(AsrcQuality quality, double cutoff)
{
    quality_ = quality;
    const Design d = designOf(quality);
    taps_ = d.taps;
    phaseBits_ = d.phaseBits;
    if (quality == AsrcQuality::LowCpu)
    {
        coeffs_.clear();
        return;
    }
    const int phases = 1 << phaseBits_;
    coeffs_.assign(static_cast<std::size_t>((phases + 1) * taps_), 0.0f); // rt-ok: message thread (table build)
    const double i0Beta = besselI0(d.beta);
    const int centre = taps_ / 2 - 1;
    std::vector<double> row(static_cast<std::size_t>(taps_)); // rt-ok: message thread (table build)
    for (int p = 0; p <= phases; ++p)
    {
        double sum = 0.0;
        for (int k = 0; k < taps_; ++k)
        {
            // Tap k reads input frame base + k − centre; the output sits at base + p / phases.
            const double x = static_cast<double>(k - centre) - static_cast<double>(p) / phases;
            const double arg = 2.0 * kPi * cutoff * x;
            const double sinc = x == 0.0 ? 1.0 : std::sin(arg) / arg;
            const double r = x / (taps_ / 2.0);
            const double window = std::fabs(r) >= 1.0 ? 0.0 : besselI0(d.beta * std::sqrt(1.0 - r * r)) / i0Beta;
            row[static_cast<std::size_t>(k)] = 2.0 * cutoff * sinc * window;
            sum += row[static_cast<std::size_t>(k)];
        }
        for (int k = 0; k < taps_; ++k) // unity gain at DC in every phase
            coeffs_[static_cast<std::size_t>(p * taps_ + k)] = static_cast<float>(row[static_cast<std::size_t>(k)] / sum);
    }
}

std::uint64_t Asrc::toFixed(double step) noexcept
{
    step = step < 0.0625 ? 0.0625 : (step > 16.0 ? 16.0 : step);
    return base::truncToUnsigned(step * 4294967296.0 + 0.5); // the cast, without the unit's library routine
}

double Asrc::inverseStep(double step) noexcept
{
    // ⌊2⁶⁴ / f⌋ without 128-bit arithmetic: (2⁶⁴ − 1) / f, plus one when f divides 2⁶⁴. f ≥ 2²⁸, so the quotient is at
    // most 2³⁶ and the double holds it exactly (toFixed gives it back unchanged).
    const std::uint64_t f = toFixed(step);
    std::uint64_t q = ~std::uint64_t {0} / f;
    if (~std::uint64_t {0} % f == f - 1)
        ++q;
    return static_cast<double>(q) * (1.0 / 4294967296.0);
}

void Asrc::prepare(const AsrcTable& table, double step) noexcept
{
    table_ = &table;
    reset(step);
}

void Asrc::reset(double step, double frac) noexcept
{
    step_ = toFixed(step);
    frac = frac < 0.0 ? 0.0 : (frac >= 1.0 ? 0.0 : frac);
    pos_ = static_cast<std::uint64_t>(frac * 4294967296.0);
}

// Output i sits at pos_i: pos_0 = pos_, pos_{i+1} = pos_i + s_{i+1}, s_j = s0 + j·δ (δ = (s1 − s0) / n, truncated),
// and the call ends at pos_{n−1} + s1 exactly (so the step is exactly s1 afterwards).
Asrc::Walk Asrc::walk(int n, std::uint64_t s1) const noexcept
{
    const auto s0 = static_cast<std::int64_t>(step_);
    const std::int64_t delta = n > 0 ? perFrame(static_cast<std::int64_t>(s1) - s0, n) : 0;
    const auto m = static_cast<std::int64_t>(n > 0 ? n - 1 : 0);
    const std::int64_t span = m * s0 + delta * (m * (m + 1) / 2);
    const std::uint64_t last = pos_ + static_cast<std::uint64_t>(span);
    return {last, last + s1};
}

int Asrc::framesNeeded(int n, double stepEnd) const noexcept
{
    if (n <= 0)
        return 0;
    return static_cast<int>(walk(n, toFixed(stepEnd)).last >> 32) + table_->lookahead();
}

int Asrc::advance(int n, double stepEnd) const noexcept
{
    if (n <= 0)
        return 0;
    return static_cast<int>(walk(n, toFixed(stepEnd)).next >> 32);
}

int Asrc::process(const float* const* in, float* const* out, int channels, int n, double stepEnd) noexcept
{
    if (n <= 0)
        return 0;
    channels = channels > kMaxChannels ? kMaxChannels : channels;
    const AsrcTable& t = *table_;
    const int taps = t.taps();
    const int centre = t.history();

    // Compact once per block. The four outputs of a master and cue pair
    // share the position and coefficients just as a stereo pair does.
    const float* src[kMaxChannels];
    float* dst[kMaxChannels];
    int active = 0;
    for (int c = 0; c < channels; ++c)
        if (out[c] != nullptr)
        {
            src[active] = in[c] - centre;
            dst[active] = out[c];
            ++active;
        }

    // Start the rate ramp after compaction so its 64-bit state need not stay live across that loop.
    const std::uint64_t s1 = toFixed(stepEnd);
    const auto s0 = static_cast<std::int64_t>(step_);
    const std::int64_t delta = perFrame(static_cast<std::int64_t>(s1) - s0, n);
    std::int64_t s = s0;
    std::uint64_t pos = pos_;
    if (active == 0)
        pos = walk(n, s1).next;
    else if (t.quality() == AsrcQuality::LowCpu)
    {
        using base::simd::F32x4;
        bool four = active == 4;
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
        four &= neonMatchesVfp();
#endif
        for (int i = 0; i < n; ++i)
        {
            const auto k = static_cast<std::ptrdiff_t>(pos >> 32);
            const auto fraction = static_cast<std::uint32_t>(pos);
            if (four)
            {
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
                const F32x4 f {vcvtq_n_f32_u32(vdupq_n_u32(fraction), 32)};
#else
                const float f = static_cast<float>(fraction) * (1.0f / 4294967296.0f);
#endif
                // One Hermite interpolator per lane, sharing the same phase.
                auto m = F32x4::load(src[0] + k), a = F32x4::load(src[1] + k);
                auto b = F32x4::load(src[2] + k), c = F32x4::load(src[3] + k);
                transpose4(m, a, b, c);
                const auto c1 = (b - m) * 0.5f;
                const auto c2 = (m - a * 2.5f) + (b * 2.0f - c * 0.5f);
                const auto c3 = (c - m) * 0.5f + (a - b) * 1.5f;
                const auto y = ((c3 * f + c2) * f + c1) * f + a;
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
                // Constant lane stores keep all four samples off the stack on ARMv7.
                vst1q_lane_f32(dst[0] + i, y.v, 0);
                vst1q_lane_f32(dst[1] + i, y.v, 1);
                vst1q_lane_f32(dst[2] + i, y.v, 2);
                vst1q_lane_f32(dst[3] + i, y.v, 3);
#else
                for (int channel = 0; channel < 4; ++channel)
                    dst[channel][i] = y.lane(channel);
#endif
            }
            else
            {
                const float f = static_cast<float>(fraction) * (1.0f / 4294967296.0f);
                for (int c = 0; c < active; ++c)
                {
                    const float* x = src[c] + k;
                    dst[c][i] = interp::hermite(x[0], x[1], x[2], x[3], f);
                }
            }
            s += delta;
            pos += i + 1 < n ? static_cast<std::uint64_t>(s) : s1;
        }
    }
    else if (taps == kHighTaps)
    {
        if (active == 4)
            pos = sincFrames<kHighTaps, 4>(t, src, dst, active, n, pos, s, delta, s1);
        else
            pos = active == 2 ? sincFrames<kHighTaps, 2>(t, src, dst, active, n, pos, s, delta, s1)
                              : sincFrames<kHighTaps, 0>(t, src, dst, active, n, pos, s, delta, s1);
    }
    else if (active == 4)
        pos = sincFrames<kStandardTaps, 4>(t, src, dst, active, n, pos, s, delta, s1);
    else
        pos = active == 2 ? sincFrames<kStandardTaps, 2>(t, src, dst, active, n, pos, s, delta, s1)
                          : sincFrames<kStandardTaps, 0>(t, src, dst, active, n, pos, s, delta, s1);
    step_ = s1;
    const auto whole = static_cast<int>(pos >> 32);
    pos_ = pos & 0xffffffffu;
    return whole;
}
} // namespace dsp
