#include "engine/parallel/ForkJoin.h"

#include "base/os/Time.h"
#include "base/os/WaitWord.h"
#include "base/rt/RealtimeContract.h"

#include <bit>

namespace engine::parallel
{
namespace
{
// Only the helper can enter kParked. A notification stays pending until consumed,
// even if it arrives between the last check for work and the helper's wait.
constexpr std::uint32_t kAwake = 0, kNotified = 1, kParked = 2;
} // namespace

void ForkJoin::workerLoop() noexcept
{
    base::rt::ScopedRealtimeThread realtime;
    worker_.store(true, std::memory_order_release);
    while (! stop_.load(std::memory_order_acquire))
    {
        if (bell_.exchange(kAwake, std::memory_order_acquire) == kNotified)
        {
            // A head start overlaps wake-up with engine preparation. Park again if work still isn't ready.
            for (int i = 0; state_.load(std::memory_order_relaxed) == 0; ++i)
                if (i >= (expected_.load(std::memory_order_relaxed) ? kExpectedLoads : kEarlyLoads) ||
                    stop_.load(std::memory_order_relaxed))
                    break;
            if (state_.load(std::memory_order_relaxed) == 0)
                ++idleWakes_; // woken with nothing to render yet (or everything taken back already)
        }
        if (stop_.load(std::memory_order_acquire))
            break;
        auto work = state_.load(std::memory_order_acquire);
        while (work != 0)
        {
            const auto pending = work & ~kBusy;
            if (pending == 0)
            {
                // Only the helper can clear kBusy, and the caller cannot publish again until we do.
                state_.store(0, std::memory_order_release);
                if (joining_.exchange(0, std::memory_order_release) != 0)
                    base::os::wakeOne(joining_);
                break;
            }
            // Pinned work first, all of it in one call; then the shared bits, lowest first.
            const auto pinned = pending & pinned_.load(std::memory_order_relaxed);
            const auto take = pinned != 0 ? pinned : lowest(pending, width_.load(std::memory_order_relaxed));
            if (! state_.compare_exchange_weak(work, (work ^ take) | kBusy, std::memory_order_acq_rel))
                continue;
            job_(ctx_, take);
            renderedTracks_ += static_cast<unsigned>(std::popcount(take));
            work = state_.load(std::memory_order_acquire);
        }
        // A concurrent wake either defeats the CAS or changes the futex word.
        auto expected = kAwake;
        if (bell_.compare_exchange_strong(expected, kParked, std::memory_order_relaxed))
            base::os::waitWhileEqual(bell_, kParked);
    }
    worker_.store(false, std::memory_order_release);
}

void ForkJoin::wake() noexcept
{
    // Coalesce an early wake and the actual handoff without another system call.
    if (bell_.exchange(kNotified, std::memory_order_release) == kParked)
        base::os::wakeOne(bell_);
}

void ForkJoin::expect() noexcept
{
    expected_.store(true, std::memory_order_relaxed); // the bell's release publishes it
    wake();
}

void ForkJoin::stop() noexcept
{
    stop_.store(true, std::memory_order_release);
    wake(); // The wake word carries no jobs.
}

void ForkJoin::run(Job job, void* ctx, std::uint32_t maskA, std::uint32_t maskB) noexcept
{
    if (maskB == 0 || ! hasWorker() || stop_.load(std::memory_order_relaxed))
    {
        job(ctx, maskA | maskB);
        return;
    }
    job_ = job;
    ctx_ = ctx;
    pinned_.store(0, std::memory_order_relaxed);
    width_.store(1, std::memory_order_relaxed);
    state_.store(maskB, std::memory_order_release);
    wake();
    release();
    ++forks_;
    job(ctx, maskA);

    // Claim any tracks the helper hasn't started. If it has already claimed a track, only it may finish that track.
    auto work = state_.load(std::memory_order_acquire);
    while (const auto pending = work & ~kBusy)
    {
        if (! state_.compare_exchange_weak(work, work & kBusy, std::memory_order_acq_rel))
            continue;
        takebacks_ += static_cast<unsigned>(std::popcount(pending));
        job(ctx, pending);
        break;
    }
    join();
}

void ForkJoin::share(Job job, void* ctx, std::uint32_t mine, std::uint32_t pinned, std::uint32_t shared,
                     int width) noexcept
{
    if ((pinned | shared) == 0 || ! hasWorker() || stop_.load(std::memory_order_relaxed))
    {
        job(ctx, mine | pinned | shared);
        return;
    }
    job_ = job;
    ctx_ = ctx;
    width = width < 2 ? 1 : 2;
    pinned_.store(pinned, std::memory_order_relaxed);
    width_.store(width, std::memory_order_relaxed);
    state_.store(pinned | shared, std::memory_order_release);
    wake();
    release();
    ++forks_;
    pinnedForks_ += pinned != 0 ? 1u : 0u;
    if (mine != 0)
        job(ctx, mine);

    // Then the shared bits, `width` at a time, lowest first, as the helper takes them: whichever thread is free renders
    // the next. The pinned bits stay for the helper.
    auto work = state_.load(std::memory_order_acquire);
    while (const auto open = work & ~kBusy & ~pinned)
    {
        const auto take = lowest(open, width);
        if (! state_.compare_exchange_weak(work, work ^ take, std::memory_order_acq_rel, std::memory_order_acquire))
            continue;
        takebacks_ += static_cast<unsigned>(std::popcount(take));
        job(ctx, take);
        work = state_.load(std::memory_order_acquire);
    }
    // Nothing else left here: if the helper has not started the pinned work yet (it is late to wake), render all of it
    // now rather than wait for the wake and then the work. All of it or none: the helper claims the pinned bits in
    // one call, so while every one of them is still in the word it has none of them, and after this CAS it never will.
    // A helper held up with a stale pinned_ may have taken only some; then they stay its own.
    while (const auto take = reclaimablePinned(work, pinned))
    {
        if (! state_.compare_exchange_weak(work, work & ~take, std::memory_order_acq_rel, std::memory_order_acquire))
            continue;
        ++pinnedTakebacks_;
        job(ctx, take);
        break;
    }
    join();
}

// Waits until the helper has finished its in-flight bits (after share(), possibly the pinned work).
void ForkJoin::join() noexcept
{
    auto now = state_.load(std::memory_order_acquire);
    if (now == 0)
        return;
    const auto started = timing_ ? base::os::monotonicNs() : 0;
    // Relaxed spin (no barrier per load on ARMv7); the acquire load below is the one that joins the helper's writes.
    for (int i = 0; i < kSpinLoads && state_.load(std::memory_order_relaxed) != 0; ++i)
    {
    }
    if ((now = state_.load(std::memory_order_acquire)) != 0)
    {
        ++sleeps_;
        // Arm the wait before rechecking. If the helper already cleared joining_,
        // the exchange acquires its completion. Otherwise the helper will clear
        // our word, so even a wake just before the futex wait cannot be missed.
        // A delayed wake from the previous block only causes another check.
        do
        {
            joining_.exchange(1, std::memory_order_acquire);
            if (state_.load(std::memory_order_acquire) == 0)
            {
                joining_.store(0, std::memory_order_relaxed);
                break;
            }
            base::os::waitWhileEqual(joining_, 1);
        }
        while (state_.load(std::memory_order_acquire) != 0);
    }
    if (timing_)
        waits_.add(base::os::monotonicNs() - started);
}
} // namespace engine::parallel
