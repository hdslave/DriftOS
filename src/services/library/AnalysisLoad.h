#pragma once

#include <atomic>

namespace services::library
{
// The message and stream threads publish independently. Library workers only read
// these hints. The audio callback never consults them or waits for a scanner.
struct AnalysisLoad
{
    static constexpr float kBusy = 0.7f;
    enum class Stream { Idle, Active, Urgent };
    std::atomic<Stream> stream {Stream::Idle};
    std::atomic<float> audio {0};
    std::atomic<bool> preview {false};

    bool playbackBusy() const noexcept
    {
        return stream.load(std::memory_order_relaxed) == Stream::Urgent ||
               audio.load(std::memory_order_relaxed) >= kBusy;
    }
    bool hold() const noexcept
    {
        return playbackBusy() || preview.load(std::memory_order_relaxed);
    }
    bool active() const noexcept
    {
        return stream.load(std::memory_order_relaxed) != Stream::Idle ||
               audio.load(std::memory_order_relaxed) >= 0.35f;
    }
};
} // namespace services::library
