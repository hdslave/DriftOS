// A decoded sample in RAM (plan §5.4; audio-engine.md "Sample memory"): one aligned allocation per buffer holding
// this header and the planar channels, each with at least `pad` zero frames before 0 and after the end, every
// data[c] 16-byte aligned (vector loads). A mono buffer sets data[1] = data[0], so a stereo reader needs no branch.
//
// Storage format (16-bit sample memory; the idea ported from tristantinus's SP-16 APP, its own code): a buffer holds
// its frames as float, or as int16 when the source was 8- or 16-bit PCM at the engine rate (Decoder.h). An int16
// sample v reads as v / 32768, which is exact in float, so a reader sees the very floats a float buffer of the same
// file holds: every output is bit-identical, at half the memory. Readers never touch data[] directly unless they
// handle both formats; they use the reader API below:
//   sampleAt(b, c, i)              one frame of channel c as float (i in [−pad, frames + pad)); UI / worker code
//   readFrames(b, c, at, n, out)   n frames from `at` as float into out; frames outside [0, frames) read as 0, so
//                                  any window may be asked for (real-time safe: the voices convert a block's window)
//   visitChannels(b, f)            f(const T* left, const T* right) with T = float or std::int16_t, for loops that
//                                  should not branch per sample; toFloat(T) converts one value exactly
//   b.floats(c) / b.int16s(c)      the typed channel, nullptr when the buffer holds the other format
//
// Life cycle (one immutable object shared by the library pool, the swap slots and the voices):
//   worker          allocateSampleBuffer → fill writableChannel / writableInt16 → contentId → hand to the pool
//   any thread      retain / release (wait-free, RT-safe; the audio thread only decrements)
//   owner (pool)    freeSampleBuffer once refs == 0 — never on the audio thread. A release that reaches 0 bumps
//                   zeroReleaseCount(), so the owner's collector knows a sweep is worth it (the audio thread never
//                   frees and never touches the allocator).
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace dsp
{
enum class SampleFormat : std::uint8_t
{
    Float32, // float, nominally −1 … 1
    Int16    // std::int16_t, value v reads as v / 32768
};

inline constexpr float kInt16Scale = 1.0f / 32768.0f; // a power of two: v · 2^−15 is exact for every int16

struct SampleBuffer
{
    static constexpr int pad = 4; // ≥ the widest interpolator's reach; zero-filled before 0 and after frames
    std::int64_t frames;
    std::uint8_t channels;                   // 1 or 2 (more are mixed down on load)
    SampleFormat format;                     // how data[] holds the frames
    double sampleRate;                       // = engine rate (resampled on load)
    const void* data[2];                     // planar, 16-byte aligned, data[i][-pad … frames+pad) readable
    std::uint64_t contentId;                 // content hash (pool key)
    mutable std::atomic<std::uint32_t> refs; // 0 → the owner's collector frees it

    const float* floats(int c) const noexcept
    {
        return format == SampleFormat::Float32 ? static_cast<const float*>(data[c & 1]) : nullptr;
    }
    const std::int16_t* int16s(int c) const noexcept
    {
        return format == SampleFormat::Int16 ? static_cast<const std::int16_t*>(data[c & 1]) : nullptr;
    }
};

inline float toFloat(float v) noexcept { return v; }
inline float toFloat(std::int16_t v) noexcept { return static_cast<float>(v) * kInt16Scale; }

// One frame of channel c (0 or 1) as float. i in [−pad, frames + pad).
inline float sampleAt(const SampleBuffer& b, int c, std::int64_t i) noexcept
{
    if (b.format == SampleFormat::Int16)
        return toFloat(static_cast<const std::int16_t*>(b.data[c & 1])[i]);
    return static_cast<const float*>(b.data[c & 1])[i];
}

// f(const T* left, const T* right) on the typed channels (right == left for mono); returns what f returns.
template <typename F> decltype(auto) visitChannels(const SampleBuffer& b, F&& f)
{
    if (b.format == SampleFormat::Int16)
        return f(static_cast<const std::int16_t*>(b.data[0]), static_cast<const std::int16_t*>(b.data[1]));
    return f(static_cast<const float*>(b.data[0]), static_cast<const float*>(b.data[1]));
}

// Frames [start, start + count) of channel c as float into out[0 … count); frames outside [0, frames) are 0.
// Real-time safe (no allocation, one branch per call).
void readFrames(const SampleBuffer& b, int c, std::int64_t start, int count, float* out) noexcept;

// int16 values of `count` floats when every one converts back bit for bit (toFloat(out[i]) == in[i], −0.0 and NaN
// excluded); false otherwise, with out[] written but meaningless. The loader keeps a source in int16 only after this
// check.
bool packInt16(const float* in, std::int16_t* out, std::int64_t count) noexcept;

void retain(const SampleBuffer*) noexcept;  // RT-safe
void release(const SampleBuffer*) noexcept; // RT-safe; never frees

// A zero-filled buffer of `frames` × `channels` (1 or 2) at `sampleRate` in `format`, refs = 0, contentId = 0;
// nullptr when out of memory or the size overflows. Non-real-time threads only.
SampleBuffer* allocateSampleBuffer(std::int64_t frames, int channels, double sampleRate,
                                   SampleFormat format = SampleFormat::Float32) noexcept;
// The writable channel c of a buffer this module allocated (before it is published); nullptr when the buffer holds
// the other format or c is not one of its channels.
float* writableChannel(SampleBuffer* buffer, int c) noexcept;
std::int16_t* writableInt16(SampleBuffer* buffer, int c) noexcept;
// Frees a buffer from allocateSampleBuffer (nullptr is ignored). Precondition: refs == 0, no reader left.
void freeSampleBuffer(const SampleBuffer* buffer) noexcept;
// Bytes the allocation holds (the memory meter counts these).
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
