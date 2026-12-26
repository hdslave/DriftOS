#include "dsp/SampleStream.h"

#include "base/os/WaitWord.h"
#include "base/rt/RealtimeContract.h"

#include <utility>

namespace dsp
{
void StreamWake::wake() noexcept
{
    signal.fetch_add(1, std::memory_order_seq_cst);
    if (asleep.load(std::memory_order_seq_cst) != 0)
        base::os::wakeOne(signal);
}

void StreamWake::sleep(std::uint32_t expected, std::int64_t timeoutNs) noexcept
{
    asleep.store(1, std::memory_order_seq_cst);
    if (timeoutNs < 0)
        while (signal.load(std::memory_order_seq_cst) == expected)
            base::os::waitWhileEqual(signal, expected);
    else if (signal.load(std::memory_order_seq_cst) == expected)
        (void) base::os::waitWhileEqual(signal, expected, timeoutNs);
    asleep.store(0, std::memory_order_seq_cst);
}

bool StreamFeed::note(Touch t, bool late) noexcept
{
    if (! touches_.push(t))
    {
        if (late)
            wake(); // wake a sleeping scheduler so it drains the full queue
        return false;
    }
    if (late)
    {
        lateChunks_.fetch_add(1, std::memory_order_relaxed);
        late_.fetch_add(1, std::memory_order_release);
        if (! externalWake_)
            base::os::wakeOne(late_);
    }
    wake();
    return true;
}

// The total order of these four accesses lets no wake-up fall between: either this sees the reader asleep, or the reader
// sees the new signal before it sleeps.
void StreamFeed::wake() noexcept
{
    if (externalWake_)
    {
        externalWake_->wake();
        return;
    }
    signal_.fetch_add(1, std::memory_order_seq_cst);
    if (asleep_.load(std::memory_order_seq_cst) != 0)
        base::os::wakeOne(signal_);
}

void StreamFeed::noteQuit() noexcept
{
    late_.fetch_add(1, std::memory_order_release);
    base::os::wakeOne(late_);
    wake();
}

void StreamFeed::sleep(std::uint32_t mark) noexcept
{
    asleep_.store(1, std::memory_order_seq_cst);
    while (signal_.load(std::memory_order_seq_cst) == mark)
        base::os::waitWhileEqual(signal_, mark);
    asleep_.store(0, std::memory_order_seq_cst);
}

void StreamFeed::waitForLate(std::uint32_t mark, std::int64_t timeoutNs) noexcept
{
    base::os::waitWhileEqual(late_, mark, timeoutNs);
}

SampleStream::SampleStream(base::os::PagedFile file, std::shared_ptr<StreamFeed> feed, std::uint32_t id)
    : file_(std::move(file)), feed_(std::move(feed)), id_(id),
      chunks_(static_cast<std::uint32_t>((size() + kChunkBytes - 1) / kChunkBytes)),
      held_(std::make_unique<std::atomic<std::uint8_t>[]>(chunks_)),  // rt-ok: the loading worker
      seen_(std::make_unique<std::atomic<std::uint16_t>[]>(chunks_)) // rt-ok: the loading worker
{
}

bool SampleStream::ready(std::size_t from, std::size_t to) const noexcept
{
    if (! base::rt::hasDeadline() || from >= to)
        return true;
    bool all = true;
    for (auto chunk = from / kChunkBytes; chunk <= (to - 1) / kChunkBytes; ++chunk)
        all = readyChunk(static_cast<std::uint32_t>(chunk)) && all;
    return all;
}

bool SampleStream::readyChunk(std::uint32_t chunk) const noexcept
{
    if (chunk >= chunks_)
        return false;
    const bool there = held_[chunk].load(std::memory_order_acquire) != 0;
    if (const auto round = feed_->round(); seen_[chunk].load(std::memory_order_relaxed) != round)
        if (feed_->note({id_, chunk}, ! there))
            seen_[chunk].store(round, std::memory_order_relaxed);
    return there;
}

void SampleStream::hold(std::uint32_t chunk) noexcept
{
    // Where the storage refuses, the chunk reads as zeros: held as well, or it would be asked for again all the time.
    (void) file_.hold(chunk * kChunkBytes, kChunkBytes);
    held_[chunk].store(1, std::memory_order_release);
}
} // namespace dsp
