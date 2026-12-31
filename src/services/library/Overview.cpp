#include "services/library/Overview.h"

#include "dsp/SampleStream.h"

#include <algorithm>
#include <limits>
#include <type_traits>
#include <utility>

namespace services::library
{
namespace
{
// A 16- or 24-bit value as the whole number it is. toFloat() of it is this number times 2^−15 or 2^−23.
std::int32_t wholeOf(std::int16_t v) noexcept
{
    return v;
}
std::int32_t wholeOf(const dsp::Int24& v) noexcept
{
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(v.b[2]) << 24 |
                                     static_cast<std::uint32_t>(v.b[1]) << 16 |
                                     static_cast<std::uint32_t>(v.b[0]) << 8) >>
           8;
}
template <typename T> std::int32_t wholeOf(const dsp::Interleaved<T>& f) noexcept
{
    return wholeOf(f.v);
}

template <typename T> inline constexpr bool kWhole = std::is_same_v<T, std::int16_t> || std::is_same_v<T, dsp::Int24>;
template <typename T> inline constexpr bool kWhole<dsp::Interleaved<T>> = kWhole<T>;

Overview::Level finestLevel(std::int64_t frames, bool fromDrive)
{
    Overview::Level level;
    level.framesPerBin = Overview::kFinestBin;
    while (fromDrive && frames / level.framesPerBin >= Overview::kMostBins)
        level.framesPerBin *= 4;
    const auto bins = static_cast<std::size_t>((frames + level.framesPerBin - 1) / level.framesPerBin);
    level.min.assign(bins, 0.0f);
    level.max.assign(bins, 0.0f);
    level.power.assign(bins, 0.0f);
    return level;
}
} // namespace

OverviewBuilder::OverviewBuilder(std::int64_t frames, int channels, dsp::SampleFormat format)
    : frames_(std::max<std::int64_t>(0, frames)), channels_(std::clamp(channels, 1, 2)), format_(format),
      finest_(finestLevel(frames_, format != dsp::valueFormat(format)))
{
    clearParts();
}

void OverviewBuilder::clearParts() noexcept
{
    parts_.fill({std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest(), 0.0,
                 std::numeric_limits<std::int32_t>::max(), std::numeric_limits<std::int32_t>::min(), 0});
}

template <typename T> void OverviewBuilder::take(Part& part, const T* x, std::int64_t frames) noexcept
{
    if constexpr (kWhole<T>)
    {
        auto least = part.least, most = part.most;
        auto squares = part.wholeSquares;
        for (std::int64_t i = 0; i < frames; ++i)
        {
            const auto v = wholeOf(x[i]);
            least = std::min(least, v), most = std::max(most, v);
            squares += static_cast<std::int64_t>(v) * v;
        }
        part.least = least, part.most = most, part.wholeSquares = squares;
    }
    else
    {
        auto lo = part.min, hi = part.max;
        auto squares = part.squares;
        for (std::int64_t i = 0; i < frames; ++i)
        {
            const float v = dsp::toFloat(x[i]);
            lo = std::min(lo, v), hi = std::max(hi, v);
            squares += static_cast<double>(v) * static_cast<double>(v);
        }
        part.min = lo, part.max = hi, part.squares = squares;
    }
}

template <typename T> void OverviewBuilder::addTyped(const T* const* channels, std::int64_t frames) noexcept
{
    frames = std::min(frames, frames_ - done_);
    for (std::int64_t at = 0; at < frames;)
    {
        const auto count = std::min(frames - at, finest_.framesPerBin - inBin_);
        for (std::size_t c = 0; c < static_cast<std::size_t>(channels_); ++c)
            take(parts_[c], channels[c] + at, count);
        at += count, done_ += count, inBin_ += count;
        if (inBin_ == finest_.framesPerBin || done_ == frames_)
            closeBin();
    }
}

void OverviewBuilder::closeBin() noexcept
{
    const auto k = bin_++;
    const auto values = static_cast<double>(static_cast<std::int32_t>(std::exchange(inBin_, 0)) * channels_);
    const auto& a = parts_[0];
    const auto& b = parts_[static_cast<std::size_t>(channels_ - 1)];
    if (const auto held = dsp::valueFormat(format_); held == dsp::SampleFormat::Float32)
    {
        finest_.min[k] = std::min(a.min, b.min);
        finest_.max[k] = std::max(a.max, b.max);
        finest_.power[k] = static_cast<float>((channels_ > 1 ? a.squares + b.squares : a.squares) / values);
    }
    else
    {
        const float scale = held == dsp::SampleFormat::Int16 ? dsp::kInt16Scale : dsp::kInt24Scale * 256.0f;
        const auto squares = channels_ > 1 ? a.wholeSquares + b.wholeSquares : a.wholeSquares;
        finest_.min[k] = static_cast<float>(std::min(a.least, b.least)) * scale;
        finest_.max[k] = static_cast<float>(std::max(a.most, b.most)) * scale;
        finest_.power[k] =
            static_cast<float>(static_cast<double>(squares) * static_cast<double>(scale * scale) / values);
    }
    clearParts();
}

void OverviewBuilder::add(const void* interleaved, std::int64_t frames)
{
    const auto from = [&]<typename T>(const T* first) {
        if (channels_ == 1)
            return addTyped(&first, frames);
        const auto* left = static_cast<const dsp::Interleaved<T>*>(interleaved);
        const auto* right = static_cast<const dsp::Interleaved<T>*>(static_cast<const void*>(first + 1));
        const dsp::Interleaved<T>* const both[] {left, right};
        addTyped(both, frames);
    };
    switch (format_)
    {
        case dsp::SampleFormat::FileInt16: return from(static_cast<const std::int16_t*>(interleaved));
        case dsp::SampleFormat::FileInt24: return from(static_cast<const dsp::Int24*>(interleaved));
        case dsp::SampleFormat::FileFloat32: return from(static_cast<const dsp::FileFloat*>(interleaved));
        case dsp::SampleFormat::Float32:
        case dsp::SampleFormat::Int16:
        case dsp::SampleFormat::Int24: break; // loaded ones are not interleaved: Overview::build
    }
}

Overview OverviewBuilder::finish()
{
    Overview o;
    if (frames_ == 0)
        return o;
    o.levels.push_back(std::move(finest_));
    while (o.levels.back().min.size() > 1)
    {
        const auto& prev = o.levels.back();
        Overview::Level next;
        next.framesPerBin = prev.framesPerBin * 4;
        const std::size_t n = (prev.min.size() + 3) / 4;
        next.min.resize(n), next.max.resize(n), next.power.resize(n);
        for (std::size_t i = 0; i < n; ++i)
        {
            const auto a = static_cast<std::ptrdiff_t>(i * 4);
            const auto e = static_cast<std::ptrdiff_t>(std::min(prev.min.size(), i * 4 + 4));
            next.min[i] = *std::min_element(prev.min.begin() + a, prev.min.begin() + e);
            next.max[i] = *std::max_element(prev.max.begin() + a, prev.max.begin() + e);
            double sum = 0, frames = 0; // the children's mean squares weighted by their frames (the last may be short)
            for (auto k = a; k < e; ++k)
            {
                const auto first = static_cast<std::int64_t>(k) * prev.framesPerBin;
                const auto count = static_cast<double>(std::min(prev.framesPerBin, frames_ - first));
                sum += static_cast<double>(prev.power[static_cast<std::size_t>(k)]) * count;
                frames += count;
            }
            next.power[i] = frames > 0 ? static_cast<float>(sum / frames) : 0.0f;
        }
        o.levels.push_back(std::move(next));
    }
    return o;
}

Overview Overview::build(const dsp::SampleBuffer& b, int channel)
{
    if (b.frames <= 0)
        return {};
    OverviewBuilder builder(b.frames, channel < 0 ? b.channels : 1, b.format);
    // A file's pages leave this program's memory again, a part of it at a time.
    constexpr std::int64_t kPartBytes = 4 << 20;
    const auto frameBytes = static_cast<std::int64_t>(dsp::bytesPerSample(b.format)) * b.channels;
    const auto part = b.streamed() ? std::max<std::int64_t>(1, kPartBytes / frameBytes) : b.frames;
    for (std::int64_t at = 0; at < b.frames; at += part)
    {
        const auto count = std::min(part, b.frames - at);
        dsp::visitChannels(b, [&](const auto* left, const auto* right) {
            const decltype(left) channels[] {(channel == 1 ? right : left) + at, right + at};
            builder.addTyped(channels, count);
        });
        if (! b.streamed())
            continue;
        constexpr auto kChunk = dsp::SampleStream::kChunkBytes;
        const auto base = static_cast<std::size_t>(static_cast<const std::byte*>(b.data[0]) - b.stream->data());
        const auto last = (base + static_cast<std::size_t>((at + count) * frameBytes) - 1) / kChunk;
        for (auto c = (base + static_cast<std::size_t>(at * frameBytes)) / kChunk; c <= last && c < b.stream->chunks();
             ++c)
            if (! b.stream->held(static_cast<std::uint32_t>(c)))
                b.stream->adviseDontNeed(c * kChunk, kChunk);
    }
    return builder.finish();
}

std::size_t Overview::bytes() const noexcept
{
    std::size_t values = 0;
    for (const auto& l : levels)
        values += l.min.size() + l.max.size() + l.power.size();
    return values * sizeof(float);
}
} // namespace services::library
