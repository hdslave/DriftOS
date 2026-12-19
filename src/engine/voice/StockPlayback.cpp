#include "engine/voice/StockPlayback.h"

#include "base/simd/F32x4.h"
#include "engine/Block.h"

#include <algorithm>
#include <limits>

namespace engine::voice
{
namespace
{
using kernels::Fixed;
using kernels::indexOf;

// Original Blackman-windowed sinc at half-frame offsets, normalized for unity DC.
// The even phase is exactly the source frame, including at integer playback rates.
constexpr std::array<float, 6> kHalfFrame{0.6187816370f,  -0.1641083815f, 0.0611150669f,
                                          -0.0201215610f, 0.0046988549f,  -0.0003656163f};

template <typename T> float sample(const T* data, std::int64_t frames, std::int64_t index) noexcept
{
    return index >= 0 && index < frames ? dsp::toFloat(data[index]) : 0.0f;
}

constexpr int kPairs = static_cast<int>(kHalfFrame.size());

template <typename T> float interiorMidpoint(const T* data) noexcept
{
    float result = 0.0f;
    for (int i = 0; i < kPairs; ++i)
        result += kHalfFrame[i] * (dsp::toFloat(data[-i]) + dsp::toFloat(data[1 + i]));
    return result;
}

template <typename T> float midpoint(const T* data, std::int64_t frames, std::int64_t index) noexcept
{
    if (index >= kPairs - 1 && index + kPairs < frames)
        return interiorMidpoint(data + index);
    float result = 0.0f;
    for (int i = 0; i < kPairs; ++i)
        result += kHalfFrame[i] * (sample(data, frames, index - i) + sample(data, frames, index + 1 + i));
    return result;
}

struct Weights
{
    float before, first, second, after;
};

// Lagrange interpolation through four points on the double-rate grid.
Weights cubicWeights(float x) noexcept
{
    return {-x * (x - 1.0f) * (x - 2.0f) / 6.0f, (x + 1.0f) * (x - 1.0f) * (x - 2.0f) * 0.5f,
            -(x + 1.0f) * x * (x - 2.0f) * 0.5f, (x + 1.0f) * x * (x - 1.0f) / 6.0f};
}

template <typename T>
float interpolate(const T* data, std::int64_t frames, std::int64_t index, bool upper, Weights w, float middle,
                  float adjacent) noexcept
{
    const float first = sample(data, frames, index);
    const float second = sample(data, frames, index + 1);
    if (upper)
        return w.before * first + w.first * middle + w.second * second + w.after * adjacent;
    return w.before * adjacent + w.first * first + w.second * middle + w.after * second;
}

// Below unity every pair of adjacent source frames is visited. Build its midpoint just
// once, in source order, and keep the boundary checks outside the inner loop.
template <int Channels>
void readDown(const dsp::SampleBuffer& buffer, Fixed pos, Fixed step, float* const out[2], int frames) noexcept
{
    const auto first = indexOf(pos);
    const auto last = indexOf(pos + (frames - 1) * step);
    const int span = static_cast<int>(last - first + 1);
    pos = static_cast<std::uint32_t>(pos);
    // The two adjacent midpoints extend the window by six frames on the left
    // and seven on the right. Convert packed PCM once per window, using the
    // normal sample reader for zero padding at either edge.
    alignas(16) float window[Channels][kBlockFrames + 2 * kPairs + 1];
    const float* data[Channels];
    for (int c = 0; c < Channels; ++c)
    {
        if (buffer.format == dsp::SampleFormat::Float32 && first >= kPairs && last + kPairs + 1 < buffer.frames)
            data[c] = buffer.floats(c) + first;
        else
        {
            dsp::readFrames(buffer, c, first - kPairs, span + 2 * kPairs + 1, window[c]);
            data[c] = window[c] + kPairs;
        }
    }
    alignas(16) float half[Channels][kBlockFrames + 2];
    for (int c = 0; c < Channels; ++c)
    {
        // Each lane is a separate midpoint. Keep the six pairs in scalar order.
        using base::simd::F32x4;
        int i = 0;
        for (; i + 4 <= span + 2; i += 4)
        {
            const auto* p = data[c] + i - 1;
            auto sum = F32x4::zero();
            for (int j = 0; j < kPairs; ++j)
                sum = sum + (F32x4::load(p - j) + F32x4::load(p + 1 + j)) * kHalfFrame[j];
            sum.store(half[c] + i);
        }
        for (; i < span + 2; ++i)
            half[c][i] = interiorMidpoint(data[c] + i - 1);
    }

    for (int i = 0; i < frames; ++i, pos += step)
    {
        const auto index = static_cast<int>(indexOf(pos));
        const auto phase = static_cast<std::uint32_t>(pos);
        if ((phase & 0x7fffffffu) == 0)
        {
            for (int c = 0; c < Channels; ++c)
                out[c][i] = phase == 0 ? data[c][index] : half[c][index + 1];
            continue;
        }
        const auto w = cubicWeights(static_cast<float>(phase & 0x7fffffffu) * (1.0f / 2147483648.0f));
        for (int c = 0; c < Channels; ++c)
        {
            const auto a = data[c][index], b = data[c][index + 1];
            out[c][i] = phase < 0x80000000u
                ? w.before * half[c][index] + w.first * a + w.second * half[c][index + 1] + w.after * b
                : w.before * a + w.first * half[c][index + 1] + w.second * b + w.after * half[c][index + 2];
        }
    }
}

template <typename T>
Fixed read(const dsp::SampleBuffer& buffer, const T* l, const T* r, Fixed pos, Fixed step, float* const out[2],
           int frames) noexcept
{
    const bool stereo = buffer.channels == 2;
    struct HalfFrame
    {
        std::int64_t index = std::numeric_limits<std::int64_t>::min();
        std::array<float, 2> value{};
    };
    std::array<HalfFrame, 4> cache;
    // Nearby fractional reads share the same filtered midpoints, especially when pitched down.
    const auto halfway = [&](std::int64_t index) -> const auto&
    {
        auto& entry = cache[static_cast<std::uint64_t>(index) % cache.size()];
        if (entry.index != index)
        {
            entry.index = index;
            entry.value[0] = midpoint(l, buffer.frames, index);
            if (stereo)
                entry.value[1] = midpoint(r, buffer.frames, index);
        }
        return entry.value;
    };
    for (int i = 0; i < frames; ++i, pos += step)
    {
        const auto index = indexOf(pos);
        const auto phase = static_cast<std::uint32_t>(pos);
        if (phase == 0)
        {
            out[0][i] = sample(l, buffer.frames, index);
            if (stereo)
                out[1][i] = sample(r, buffer.frames, index);
            continue;
        }
        const bool upper = phase >= 0x80000000u;
        const auto w = cubicWeights(static_cast<float>(phase & 0x7fffffffu) * (1.0f / 2147483648.0f));
        const auto& middle = halfway(index);
        const auto& adjacent = halfway(index + (upper ? 1 : -1));
        out[0][i] = interpolate(l, buffer.frames, index, upper, w, middle[0], adjacent[0]);
        if (stereo)
            out[1][i] = interpolate(r, buffer.frames, index, upper, w, middle[1], adjacent[1]);

        // A forward return to unity settles onto the whole-frame path from the carried phase.
        constexpr auto settleThreshold = static_cast<std::uint32_t>(kernels::kOne / 10000);
        if (step == kernels::kOne)
            pos -= phase < settleThreshold ? phase : phase / 16u;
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
    if (step > 0 && step < kernels::kOne && frames <= kBlockFrames)
    {
        if (buffer.channels == 2)
            readDown<2>(buffer, pos, step, out, frames);
        else
            readDown<1>(buffer, pos, step, out, frames);
        return pos + step * frames;
    }
    return dsp::visitChannels(buffer,
                              [&](const auto* l, const auto* r) { return read(buffer, l, r, pos, step, out, frames); });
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
