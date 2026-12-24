// Two-way track render. The audio thread publishes a mask and renders its own tracks, then takes back any
// unclaimed tracks. It waits only for work the helper has already claimed. The caller sums in track order.
// The owner detaches and stops the helper only after the device callback has stopped.
//
// run(): the helper claims maskB one bit at a time, lowest first; the caller renders maskA, then takes back what the
// helper has not started, in one call.
// share(): the helper renders `pinned` first, in one call; then both threads claim the bits of `shared`, lowest first,
// `width` at a time, until none is left: neither waits while the other has work it could take. The caller takes the
// pinned work only as a whole, only after its own and the shared work, and only if the helper has not started it (a
// late wake): the pinned bits are always rendered in one call on one thread. A bit is any unit of work the job knows
// (engine/mix/TrackSlot numbers its tracks heaviest first).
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
    // An early wake for work this block is about to publish: the helper stays up until the fork, or until release()
    // says there is none after all. Woken for a plain bell it gives up after a short look, and a block that takes
    // longer to prepare would pay for a second wake.
    void expect() noexcept;
    void release() noexcept { expected_.store(false, std::memory_order_relaxed); }
    bool expecting() const noexcept { return expected_.load(std::memory_order_relaxed); } // for the tests
    void run(Job job, void* ctx, std::uint32_t maskA, std::uint32_t maskB) noexcept;
    // mine, pinned and shared are disjoint and leave kBusy clear; width is 1 or 2. Without a helper the caller renders
    // all of it in one call.
    void share(Job job, void* ctx, std::uint32_t mine, std::uint32_t pinned, std::uint32_t shared, int width) noexcept;

    // Caller thread, or after audio stops.
    std::uint64_t forks() const noexcept { return forks_; }
    std::uint64_t sleeps() const noexcept { return sleeps_; }
    // run(): the bits taken back; share(): the shared bits the caller took.
    std::uint64_t takebacks() const noexcept { return takebacks_; }
    // share() calls with pinned work, and those in which the caller rendered it because the helper had not started.
    std::uint64_t pinnedForks() const noexcept { return pinnedForks_; }
    std::uint64_t pinnedTakebacks() const noexcept { return pinnedTakebacks_; }
    const base::rt::TimingHistogram& waits() const noexcept { return waits_; }
    std::uint64_t renderedTracks() const noexcept { return renderedTracks_; } // bits, after joining the helper
    // Wake-ups that found no track to render after the helper's short wait: against forks(), how often the wake at
    // the start of a block came too early to be a head start (after joining the helper).
    std::uint64_t idleWakes() const noexcept { return idleWakes_; }

    // The pinned bits the caller may take from the word `work`: all of them while every one is unclaimed (the helper
    // has not started), otherwise none.
    static constexpr std::uint32_t reclaimablePinned(std::uint32_t work, std::uint32_t pinned) noexcept
    {
        return pinned != 0 && (work & pinned) == pinned ? pinned : 0u;
    }

private:
    void join() noexcept;
    static std::uint32_t lowest(std::uint32_t bits, int width) noexcept
    {
        const auto first = bits & (0u - bits);
        if (width < 2)
            return first;
        const auto rest = bits ^ first;
        return first | (rest & (0u - rest));
    }

    // On i.MX6 the helper has its own core. Give it time to see the tracks after an early wake (the earliest comes
    // before the block's notes are routed), and let the caller catch a short final track before sleeping. Both waits
    // still fall back to the futex. These limits count relaxed loads, not clock cycles. Work that was announced
    // (expect()) is worth a longer wait: the caller ends it in the same block, so its limit is only a safeguard.
#if defined(APP_PLATFORM_imx6)
    static constexpr int kSpinLoads = 4096;
    static constexpr int kEarlyLoads = 3072;
    static constexpr int kExpectedLoads = 32768;
#else
    static constexpr int kSpinLoads = 512;
    static constexpr int kEarlyLoads = 512;
    static constexpr int kExpectedLoads = 8192;
#endif
    alignas(64) std::atomic<std::uint32_t> bell_ {0};
    alignas(64) std::atomic<std::uint32_t> state_ {0}; // unclaimed tracks and the helper's in-flight bit
    std::atomic<std::uint32_t> joining_ {0}; // the caller may be parked on this word
    std::atomic<bool> expected_ {false};     // the audio thread has announced work for this block
    alignas(64) Job job_ = nullptr;
    void* ctx_ = nullptr;
    // How the helper claims (share()): written before the work is published, read by the helper before its claim. A
    // helper held up past the end of a fork can read the next fork's values for a word the CAS then rejects, or for
    // the same word of the next fork: either way it only changes how many bits it takes at once. The caller uses its
    // own copy of pinned, and takes the pinned bits only while all of them are unclaimed.
    std::atomic<std::uint32_t> pinned_ {0};
    std::atomic<int> width_ {1};
    std::atomic<bool> worker_ {false}, stop_ {false};
    bool timing_ = false;
    std::uint64_t forks_ = 0, sleeps_ = 0, takebacks_ = 0, pinnedForks_ = 0, pinnedTakebacks_ = 0;
    base::rt::TimingHistogram waits_;
    alignas(64) std::uint64_t renderedTracks_ = 0; // helper thread only
    std::uint64_t idleWakes_ = 0;                  // helper thread only
};
} // namespace engine::parallel
