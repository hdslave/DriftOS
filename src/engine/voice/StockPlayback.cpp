#include "engine/voice/StockPlayback.h"

#include "base/IntMath.h"
#include "base/simd/F32x4.h"
#include "base/simd/Interpolation.h"
#include "engine/Block.h"

#include <algorithm>

namespace engine::voice
{
namespace
{
using base::simd::F32x4;
using base::simd::I32x4;
using kernels::Fixed;
using kernels::indexOf;

// Original Blackman-windowed sinc at half-frame offsets, normalized for unity DC.
// The even phase is exactly the source frame, including at integer playback rates.
constexpr std::array<float, 6> kHalfFrame{0.6187816370f,  -0.1641083815f, 0.0611150669f,
                                          -0.0201215610f, 0.0046988549f,  -0.0003656163f};
constexpr int kPairs = static_cast<int>(kHalfFrame.size());

// A pass reads up to kBlockFrames frames from up to kSpan + 1 source frames: a whole block up to an octave up.
constexpr int kSpan = 2 * kBlockFrames;
constexpr int kLanes = 4;
// The midpoints from one before the first source frame to one past the last, worked out four at a time, and the
// source frames they are made of.
constexpr int kMidpoints = (kSpan + 3 + kLanes - 1) & ~(kLanes - 1);
constexpr int kWindow = kMidpoints + 2 * kPairs - 1;

// Where a pass reads the double-rate grid (source frames at even places, midpoints at odd ones).
struct Places
{
    alignas(16) int half[kBlockFrames];  // the place at or before the position, from the pass's lowest source frame
    alignas(16) int phase[kBlockFrames]; // how far past it, in 2^-31 of a place
};

// y / 6, or y / -6 from y * -0.5: the same bits as the division, which ARMv7 has no vector form of. The remainder
// of z / 3 is exact in floats, and correcting by it rounds as the division does
// (tests/unit/engine/test_voice_quality.cpp).
APP_ALWAYS_INLINE F32x4 third(F32x4 z) noexcept
{
    const auto k = F32x4::splat(1.0f / 3.0f);
    const auto q = z * k;
    return q - ((q + q - z) + q) * k;
}

// The grid from the midpoint before source frame `first`: midpoint, frame, midpoint, ... `count` of each.
void fillGrid(const dsp::SampleBuffer& buffer, int channel, std::int64_t first, int count, float* grid) noexcept
{
    // The midpoints reach six frames before the first one's place and six after the last one's.
    count = (count + kLanes - 1) & ~(kLanes - 1);
    const std::int64_t from = first - kPairs;
    const int length = count + 2 * kPairs - 1;
    alignas(16) float window[kWindow];
    const float* data = window;
    if (buffer.format == dsp::SampleFormat::Float32 && from >= 0 && from + length <= buffer.frames)
        data = buffer.floats(channel) + from;
    else // packed PCM is converted once per window, and what lies outside the sample reads as zero
        dsp::readFrames(buffer, channel, from, length, window);
    data += kPairs - 1; // the frame before the first midpoint
    for (int i = 0; i < count; i += kLanes)
    {
        // Each lane is a separate midpoint. Keep the six pairs in scalar order.
        const float* p = data + i;
        auto sum = F32x4::zero();
        for (int j = 0; j < kPairs; ++j)
            sum = sum + (F32x4::load(p - j) + F32x4::load(p + 1 + j)) * kHalfFrame[static_cast<std::size_t>(j)];
        base::simd::storeInTurn(grid + 2 * i, sum, F32x4::load(p + 1));
    }
}

// Lagrange interpolation through four points on the double-rate grid, four frames at a time.
template <int Channels>
void readPlaces(const float (*grid)[2 * kMidpoints], const Places& at, float* const out[2], int frames) noexcept
{
    const auto one = F32x4::splat(1.0f), two = F32x4::splat(2.0f), half = F32x4::splat(0.5f);
    for (int i = 0; i < frames; i += kLanes)
    {
        const auto phase = I32x4::load(at.phase + i);
        const auto whole = equal(phase, I32x4::splat(0));
        const auto x = toFloat(phase) * (1.0f / 2147483648.0f);
        // -x (x-1) (x-2) / 6, (x+1) (x-1) (x-2) / 2, -(x+1) x (x-2) / 2, (x+1) x (x-1) / 6
        const auto above = x + one, below = x - one, twice = x - two;
        const auto rise = above * x;
        const auto before = third(x * below * twice * -0.5f), first = above * below * twice * half;
        const auto second = rise * twice * -0.5f, after = third(rise * below * half);
        for (int c = 0; c < Channels; ++c)
        {
            // The place before a position's own begins its four points, and the grid begins with a midpoint.
            const float* g = grid[c];
            auto a = F32x4::load(g + at.half[i]), b = F32x4::load(g + at.half[i + 1]);
            auto d = F32x4::load(g + at.half[i + 2]), e = F32x4::load(g + at.half[i + 3]);
            base::simd::transposeFrames(a, b, d, e);
            const auto mixed = before * a + first * b + second * d + after * e;
            const auto value = select(whole, b, mixed); // on the grid: the frame or the midpoint itself
            if (i + kLanes <= frames)
                value.store(out[c] + i);
            else
            {
                alignas(16) float rest[kLanes];
                value.store(rest);
                std::copy_n(rest, frames - i, out[c] + i);
            }
        }
    }
}

template <int Channels>
Fixed read(const dsp::SampleBuffer& buffer, Fixed pos, Fixed step, float* const out[2], int frames) noexcept
{
    // A forward return to unity settles onto the whole-frame path from the carried phase.
    constexpr auto settleThreshold = static_cast<std::uint32_t>(kernels::kOne / 10000);
    const Fixed magnitude = step < 0 ? -step : step;
    const int perPass =
        magnitude == 0 ? kBlockFrames
                       : static_cast<int>(base::stepsWithin(kSpan * kernels::kOne, magnitude, kBlockFrames));
    for (int done = 0; done < frames;)
    {
        const int count = std::min(perPass, frames - done);
        // Positions go one way: the ends hold the lowest and the highest source frame.
        const auto low = indexOf(step < 0 ? pos + (count - 1) * step : pos);
        // Twice the position from there: the place in the high word, how far past it in the low one.
        Fixed twice = 2 * (pos - low * kernels::kOne);
        Places at;
        for (int i = 0; i < count; ++i, twice += 2 * step)
        {
            at.half[i] = static_cast<int>(twice >> 32);
            at.phase[i] = static_cast<int>(static_cast<std::uint32_t>(twice) >> 1);
            if (step == kernels::kOne)
            {
                const auto phase = static_cast<std::uint32_t>(twice >> 1);
                twice -= 2 * Fixed {phase < settleThreshold ? phase : phase / 16u};
            }
        }
        pos = low * kernels::kOne + twice / 2;
        const int high = at.half[step < 0 ? 0 : count - 1] >> 1;
        for (int i = count; (i & (kLanes - 1)) != 0; ++i) // lanes past the end read the last place again
        {
            at.half[i] = at.half[count - 1];
            at.phase[i] = 0;
        }
        alignas(16) float grid[Channels][2 * kMidpoints];
        float* to[2] = {out[0] + done, Channels == 2 ? out[1] + done : nullptr};
        for (int c = 0; c < Channels; ++c)
            fillGrid(buffer, c, low, high + 3, grid[c]);
        readPlaces<Channels>(grid, at, to, count);
        done += count;
    }
    return pos;
}
} // namespace

Fixed readStockFrames(const dsp::SampleBuffer& buffer, Fixed pos, Fixed step, float* const out[2], int frames) noexcept
{
    if (frames <= 0)
        return pos;
    if (step == kernels::kOne && static_cast<std::uint32_t>(pos) == 0 && pos >= 0 &&
        indexOf(pos) + frames <= buffer.frames)
    {
        for (int c = 0; c < buffer.channels; ++c)
            dsp::readFrames(buffer, c, indexOf(pos), frames, out[c]);
        return pos + frames * step;
    }
    return buffer.channels == 2 ? read<2>(buffer, pos, step, out, frames) : read<1>(buffer, pos, step, out, frames);
}

void StockPlayback::tone(float* const out[2], int frames, int channelCount, Fixed step) noexcept
{
    if (frames <= 0)
        return;
    // Two unity-DC first-order sections. The half-speed setting places both poles at zero.
    const float rate = static_cast<float>(std::clamp(kernels::fromFixed(step), 0.25, 1.0));
    const float depth = 1.0f - rate;
    const float pole = 1.0f - 2.0f * rate;
    constexpr float kHalfSpeedGain = 0.867f; // match the measured gain at one octave down
    const float target = 1.0f - 8.0f * (1.0f - kHalfSpeedGain) * depth * depth * depth;
    const bool filtered = depth > 0.0f;
    if (! filtered)
    {
        for (int c = 0; c < channelCount; ++c)
        {
            channels[c].input.fill(out[c][frames - 1]);
            channels[c].output.fill(out[c][frames - 1]);
        }
        // A float one-pole stalls a few ULPs below unity. Finish the ramp once
        // it stops advancing, so subsequent unpitched hits are exact copies.
        for (int i = 0; i < frames && gain != 1.0f; ++i)
        {
            const float next = gain + (1.0f - gain) * (1.0f / 16.0f);
            gain = next == gain ? 1.0f : next;
            for (int c = 0; c < channelCount; ++c)
                out[c][i] *= gain;
        }
        return;
    }
    // Both channels use the same gain. Keep the exact stalled value (which
    // can differ from target by several ULPs) until the rate changes.
    const float startGain = gain;
    const bool moving = gain + (target - gain) * (1.0f / 16.0f) != gain;
    for (int c = 0; c < channelCount; ++c)
    {
        auto h = channels[c];
        float g = startGain;
        for (int i = 0; i < frames; ++i)
        {
            if (moving)
                g += (target - g) * (1.0f / 16.0f);
            const float x = out[c][i];
            const float first = rate * (x + h.input[0]) + pole * h.output[0];
            float y = rate * (first + h.input[1]) + pole * h.output[1];
            h.input = {x, first};
            h.output = {first, y};
            if (rate < 0.5f)
            {
                // Remove low-frequency buildup past an octave down (about 35 Hz at 44.1 kHz).
                h.dc += 0.005f * (y - h.dc);
                y -= h.dc;
            }
            out[c][i] = g * y;
        }
        channels[c] = h;
        gain = g;
    }
}
} // namespace engine::voice
