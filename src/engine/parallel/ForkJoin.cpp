#include "engine/parallel/ForkJoin.h"

#include "base/os/Time.h"
#include "base/os/WaitWord.h"
#include "base/rt/RealtimeContract.h"

#include <bit>

namespace engine::parallel
{
void ForkJoin::workerLoop() noexcept
{
    base::rt::ScopedRealtimeThread realtime;
    auto heard = bell_.load(std::memory_order_acquire);
    worker_.store(true, std::memory_order_release);
    while (! stop_.load(std::memory_order_acquire))
    {
        const auto bell = bell_.load(std::memory_order_acquire);
        if (bell != heard)
        {
            heard = bell;
            // A head start overlaps wake-up with engine preparation. Park again if work still isn't ready.
            for (int i = 0; i < kEarlyLoads && state_.load(std::memory_order_relaxed) == 0; ++i)
                if (stop_.load(std::memory_order_relaxed))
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
                base::os::wakeOne(state_);
                break;
            }
            const auto track = pending & (0u - pending);
            if (! state_.compare_exchange_weak(work, (work ^ track) | kBusy, std::memory_order_acq_rel))
                continue;
            job_(ctx_, track);
            ++renderedTracks_;
            work = state_.load(std::memory_order_acquire);
        }
        base::os::waitWhileEqual(bell_, bell);
    }
    worker_.store(false, std::memory_order_release);
}

void ForkJoin::wake() noexcept
{
    bell_.fetch_add(1, std::memory_order_release);
    base::os::wakeOne(bell_);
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
    state_.store(maskB, std::memory_order_release);
    wake();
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
    if (state_.load(std::memory_order_acquire) == 0)
        return;
    const auto started = timing_ ? base::os::monotonicNs() : 0;
    // Relaxed spin (no barrier per load on ARMv7); the acquire load below is the one that joins the helper's writes.
    for (int i = 0; i < kSpinLoads && state_.load(std::memory_order_relaxed) != 0; ++i)
    {
    }
    if (state_.load(std::memory_order_acquire) != 0)
    {
        ++sleeps_;
        while (state_.load(std::memory_order_acquire) != 0)
            base::os::waitWhileEqual(state_, kBusy);
    }
    if (timing_)
        waits_.add(base::os::monotonicNs() - started);
}
} // namespace engine::parallel
