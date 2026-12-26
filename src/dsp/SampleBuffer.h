// A decoded sample in RAM (plan §5.4; audio-engine.md "Sample memory"): one aligned allocation per buffer holding
// this header and the planar channels, each with at least `pad` zero frames before 0 and after the end, every
// data[c] 16-byte aligned (vector loads). A mono buffer sets data[1] = data[0], so a stereo reader needs no branch.
//
// Storage format (16- and 24-bit sample memory; the idea ported from tristantinus's SP-16 APP, its own code): a buffer
// holds its frames as float, as int16 when the source was 8- or 16-bit PCM at the engine rate, or as packed 24-bit
// (three bytes, little-endian) when it was 24-bit PCM (Decoder.h). An int16 sample v reads as v / 32768 and a 24-bit
// one as v / 8388608, both exact in float, so a reader sees the very floats a float buffer of the same file holds:
// every output is bit-identical, at half (16-bit) or three quarters (24-bit) of the memory. Readers never touch
// data[] directly unless they handle every format; they use the reader API below:
//   sampleAt(b, c, i)              one frame of channel c as float (i in [−pad, frames + pad)); UI / worker code
//   readFrames(b, c, at, n, out)   n frames from `at` as float into out; frames outside [0, frames) read as 0, so
//                                  any window may be asked for (real-time safe: the voices convert a block's window)
//   visitChannels(b, f)            f(const T* left, const T* right) with T = float, std::int16_t or Int24, for
//                                  loops that should not branch per sample; toFloat(T) converts one value exactly
//   b.floats(c) / b.int16s(c) / b.int24s(c)   the typed channel, nullptr when the buffer holds another format
//
// A long sample is not loaded: its buffer reads the file it plays from (the File… formats, SampleStream.h). The frames are
// as the file has them, the channels side by side, with no padding before or after. The reader API gives the same floats
// as for a loaded sample, on any thread; on the audio device's threads a part that is not in memory yet reads as 0. There,
// readFrames is the only reader that may be used for one: the others would wait for the storage.
//
// Life cycle (one immutable object shared by the library pool, the swap slots and the voices):
//   worker          allocateSampleBuffer → fill writableChannel / writableInt16 / writableInt24 → contentId → hand
//                   to the pool
//   message thread  optionally publish a padded playback view on the unit after filling the packed data
//   any thread      retain / release (wait-free, RT-safe; the audio thread only decrements)
//   owner (pool)    freeSampleBuffer once refs == 0 — never on the audio thread. A release that reaches 0 bumps
//                   zeroReleaseCount(), so the owner's collector knows a sweep is worth it (the audio thread never
//                   frees and never touches the allocator).
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

namespace dsp
{
enum class SampleFormat : std::uint8_t
{
    Float32, // float, nominally −1 … 1
    Int16,   // std::int16_t, value v reads as v / 32768
    Int24,   // Int24 (three bytes, little-endian, two's complement), value v reads as v / 8388608
    FileFloat32, // the same three, read from the file the sample plays from
    FileInt16,
    FileInt24
};
class SampleStream;
// What a value is, whether the sample is loaded or plays from its file.
constexpr SampleFormat valueFormat(SampleFormat f) noexcept
{
    return f < SampleFormat::FileFloat32
               ? f
               : static_cast<SampleFormat>(static_cast<int>(f) - static_cast<int>(SampleFormat::FileFloat32));
}
static_assert(valueFormat(SampleFormat::FileInt16) == SampleFormat::Int16 &&
              valueFormat(SampleFormat::FileInt24) == SampleFormat::Int24 &&
              valueFormat(SampleFormat::FileFloat32) == SampleFormat::Float32);

inline constexpr float kInt16Scale = 1.0f / 32768.0f; // a power of two: v · 2^−15 is exact for every int16

// One packed 24-bit value. Its 24 significant bits fit a float's mantissa, so it converts exactly; toFloat reads it the
// way the WAV / AIFF decode converts 24-bit PCM (the value moved to the top of an int32, times 2^−31), so a packed
// buffer and a float buffer of the same file hold the same floats bit for bit.
struct Int24
{
    std::uint8_t b[3];
};
static_assert(sizeof(Int24) == 3 && alignof(Int24) == 1, "packed: three bytes a value, no padding");
inline constexpr float kInt24Scale = 1.0f / 2147483648.0f; // 2^−31, applied to the value in the top 24 bits

// A float as it lies in a file: many programs write headers after which floats do not start at a multiple of four.
struct FileFloat
{
    std::uint8_t b[sizeof(float)];
};
static_assert(sizeof(FileFloat) == sizeof(float) && alignof(FileFloat) == 1);

// One channel's value in a stereo frame of a file. A pointer to the first one steps from frame to frame of its channel.
template <typename T>
struct Interleaved
{
    T v, other;
};
static_assert(sizeof(Interleaved<Int24>) == 2 * sizeof(Int24) && alignof(Interleaved<Int24>) == 1, "two values a frame, no padding");

struct SampleBuffer
{
    static constexpr int pad = 4; // ≥ the widest interpolator's reach; zero-filled before 0 and after frames
    std::int64_t frames;
    std::uint8_t channels;                   // 1 or 2 (more are mixed down on load)
    SampleFormat format;                     // how data[] holds the frames
    bool managed = false;                    // the allocator also owns any prepared playback view
    double sampleRate;                       // = engine rate (resampled on load)
    const void* data[2];                     // planar, 16-byte aligned, data[i][-pad … frames+pad) readable
    std::uint64_t contentId;                 // content hash (pool key)
    mutable std::atomic<std::uint32_t> refs; // 0 → the owner's collector frees it

    // Only buffers owned by the allocator can publish a playback view. It stays
    // valid until the buffer's owner frees it. All ordinary readers keep using data[].
    mutable std::atomic<const float*> stereoView {nullptr};
    const SampleStream* stream = nullptr; // the file it plays from (File… formats); owned by the allocation

    bool streamed() const noexcept { return stream != nullptr; }
    const float* floats(int c) const noexcept
    {
        return format == SampleFormat::Float32 ? static_cast<const float*>(data[c & 1]) : nullptr;
    }
    const std::int16_t* int16s(int c) const noexcept
    {
        return format == SampleFormat::Int16 ? static_cast<const std::int16_t*>(data[c & 1]) : nullptr;
    }
    const Int24* int24s(int c) const noexcept
    {
        return format == SampleFormat::Int24 ? static_cast<const Int24*>(data[c & 1]) : nullptr;
    }
};

inline float toFloat(float v) noexcept { return v; }
inline float toFloat(std::int16_t v) noexcept { return static_cast<float>(v) * kInt16Scale; }
inline float toFloat(const Int24& v) noexcept
{
    const auto top = static_cast<std::int32_t>(static_cast<std::uint32_t>(v.b[2]) << 24 |
                                               static_cast<std::uint32_t>(v.b[1]) << 16 |
                                               static_cast<std::uint32_t>(v.b[0]) << 8);
    return static_cast<float>(top) * kInt24Scale;
}
inline float toFloat(const FileFloat& v) noexcept
{
    float f;
    std::memcpy(&f, &v, sizeof f);
    return f;
}
template <typename T>
inline float toFloat(const Interleaved<T>& f) noexcept
{
    return toFloat(f.v); // never the other one: the right channel's would lie past the last frame
}

float streamedSampleAt(const SampleBuffer& b, int c, std::int64_t i) noexcept;

// One frame of channel c (0 or 1) as float. i in [−pad, frames + pad).
inline float sampleAt(const SampleBuffer& b, int c, std::int64_t i) noexcept
{
    if (b.format == SampleFormat::Int16)
        return toFloat(static_cast<const std::int16_t*>(b.data[c & 1])[i]);
    if (b.format == SampleFormat::Int24)
        return toFloat(static_cast<const Int24*>(b.data[c & 1])[i]);
    if (b.streamed())
        return streamedSampleAt(b, c, i);
    return static_cast<const float*>(b.data[c & 1])[i];
}

// f(const T* left, const T* right) on the typed channels (right == left for mono); returns what f returns. For a streamed
// sample T may be Interleaved, and only the frames of the sample may be read.
template <typename F> decltype(auto) visitChannels(const SampleBuffer& b, F&& f)
{
    const auto from = [&]<typename T>(const T*) -> decltype(auto) {
        return f(static_cast<const T*>(b.data[0]), static_cast<const T*>(b.data[1]));
    };
    if (b.streamed() && b.channels == 2)
    {
        if (b.format == SampleFormat::FileInt16)
            return from(static_cast<const Interleaved<std::int16_t>*>(nullptr));
        if (b.format == SampleFormat::FileInt24)
            return from(static_cast<const Interleaved<Int24>*>(nullptr));
        return from(static_cast<const Interleaved<FileFloat>*>(nullptr));
    }
    if (b.format == SampleFormat::FileInt16)
        return from(static_cast<const std::int16_t*>(nullptr));
    if (b.format == SampleFormat::FileInt24)
        return from(static_cast<const Int24*>(nullptr));
    if (b.format == SampleFormat::FileFloat32)
        return from(static_cast<const FileFloat*>(nullptr));
    if (b.format == SampleFormat::Int16)
        return f(static_cast<const std::int16_t*>(b.data[0]), static_cast<const std::int16_t*>(b.data[1]));
    if (b.format == SampleFormat::Int24)
        return f(static_cast<const Int24*>(b.data[0]), static_cast<const Int24*>(b.data[1]));
    return f(static_cast<const float*>(b.data[0]), static_cast<const float*>(b.data[1]));
}

// Frames [start, start + count) of channel c as float into out[0 … count); frames outside [0, frames) are 0.
// Real-time safe (no allocation, one branch per call).
void readFrames(const SampleBuffer& b, int c, std::int64_t start, int count, float* out) noexcept;

// int16 values of `count` floats when every one converts back bit for bit (toFloat(out[i]) == in[i], −0.0 and NaN
// excluded); false otherwise, with out[] written but meaningless. The loader keeps a source in int16 only after this
// check.
bool packInt16(const float* in, std::int16_t* out, std::int64_t count) noexcept;
// The same for packed 24-bit values (toFloat(out[i]) == in[i] bit for bit).
bool packInt24(const float* in, Int24* out, std::int64_t count) noexcept;

// Message thread, after the packed channels are final. This optional cache has its own
// 8 MiB ceiling across all engines. Each sample has at most one padded pair of channels.
// A missing view always falls back to reading the packed channels.
void prepareStereoView(const SampleBuffer& b) noexcept;
inline std::size_t viewStride(std::int64_t frames) noexcept
{
    return (static_cast<std::size_t>(frames) + 2 * SampleBuffer::pad + 3u) & ~std::size_t {3};
}
void retain(const SampleBuffer*) noexcept;  // RT-safe
void release(const SampleBuffer*) noexcept; // RT-safe; never frees

// A zero-filled buffer of `frames` × `channels` (1 or 2) at `sampleRate` in `format`, refs = 0, contentId = 0;
// nullptr when out of memory or the size overflows. Non-real-time threads only.
SampleBuffer* allocateSampleBuffer(std::int64_t frames, int channels, double sampleRate,
                                   SampleFormat format = SampleFormat::Float32) noexcept;
// A buffer that plays `frames` frames from a file, the first of them `offset` bytes into it (even for
// 16-bit values). `format`: one of the File… formats. nullptr as above, or when the file is
// too short.
SampleBuffer* streamedSampleBuffer(std::shared_ptr<const SampleStream> stream, std::size_t offset, std::int64_t frames,
                                   int channels, double sampleRate, SampleFormat format) noexcept;
// The writable channel c of a buffer this module allocated (before it is published); nullptr when the buffer holds
// another format or c is not one of its channels.
float* writableChannel(SampleBuffer* buffer, int c) noexcept;
std::int16_t* writableInt16(SampleBuffer* buffer, int c) noexcept;
Int24* writableInt24(SampleBuffer* buffer, int c) noexcept;
// Frees a buffer from allocateSampleBuffer (nullptr is ignored). Precondition: refs == 0, no reader left.
void freeSampleBuffer(const SampleBuffer* buffer) noexcept;
// Bytes in the pool allocation. The memory meter counts these. Prepared playback
// views use a separate process-wide allowance, independent of the sample pool.
std::size_t sampleBufferBytes(const SampleBuffer* buffer) noexcept;
std::size_t sampleBufferBytesFor(std::int64_t frames, int channels,
                                 SampleFormat format = SampleFormat::Float32) noexcept;
std::size_t bytesPerSample(SampleFormat) noexcept;

// Number of releases (process-wide) that brought a count to 0. Monotonic; collectors compare it with the value of
// their last sweep.
std::uint64_t zeroReleaseCount() noexcept;

// Deleter for std::unique_ptr<SampleBuffer, SampleBufferDeleter> (a buffer not yet published).
struct SampleBufferDeleter
{
    void operator()(const SampleBuffer* b) const noexcept { freeSampleBuffer(b); }
};
} // namespace dsp
