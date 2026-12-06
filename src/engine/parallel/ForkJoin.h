// Two-way track render. The audio thread publishes a mask and renders its own tracks, then takes back any
// unclaimed tracks. It joins only a track already claimed by the helper. The caller sums in track order.
// The owner detaches and stops the helper only after the device callback has stopped.
#pragma once

#include "base/rt/TimingHistogram.h"

#include <atomic>
#include <cstdint>

namespace engine::parallel
{
class ForkJoin
{
public:
    using Job = void (*)(void* ctx, std::uint32_t mask) noexcept;
    static constexpr auto kBusy = std::uint32_t {1} << 31; // separate from the track mask

    ForkJoin() = default;
    ForkJoin(const ForkJoin&) = delete;
    ForkJoin& operator=(const ForkJoin&) = delete;

    void workerLoop() noexcept; // helper only
    void stop() noexcept; // owner, after audio stops
    bool hasWorker() const noexcept { return worker_.load(std::memory_order_acquire); }
    void setTiming(bool enabled) noexcept { timing_ = enabled; } // before starting

    // Audio thread. wake() may also be called early; the bell alone never publishes work.
    void wake() noexcept;
    void run(Job job, void* ctx, std::uint32_t maskA, std::uint32_t maskB) noexcept;

    // Caller thread, or after audio stops.
    std::uint64_t forks() const noexcept { return forks_; }
    std::uint64_t sleeps() const noexcept { return sleeps_; }
    std::uint64_t takebacks() const noexcept { return takebacks_; }
    const base::rt::TimingHistogram& waits() const noexcept { return waits_; }
    std::uint64_t renderedTracks() const noexcept { return renderedTracks_; } // after joining the helper
    // Wake-ups that found no track to render after the helper's short wait: against forks(), how often the wake at
    // the start of a block came too early to be a head start (after joining the helper).
    std::uint64_t idleWakes() const noexcept { return idleWakes_; }

private:
    static constexpr int kSpinLoads = 256;
    static constexpr int kEarlyLoads = 512;
    alignas(64) std::atomic<std::uint32_t> bell_ {0};
    alignas(64) std::atomic<std::uint32_t> state_ {0}; // unclaimed tracks and the helper's in-flight bit
    alignas(64) Job job_ = nullptr;
    void* ctx_ = nullptr;
    std::atomic<bool> worker_ {false}, stop_ {false};
    bool timing_ = false;
    std::uint64_t forks_ = 0, sleeps_ = 0, takebacks_ = 0;
    base::rt::TimingHistogram waits_;
    alignas(64) std::uint64_t renderedTracks_ = 0; // helper thread only
    std::uint64_t idleWakes_ = 0;                  // helper thread only
};
} // namespace engine::parallel
