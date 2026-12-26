// A long sample that plays from its file (SampleBuffer.h, the File… formats): which parts of the file are in memory now.
// The file is one memory map cut into chunks. A thread that reads ahead (services/library/SampleStreamer.h) holds the
// chunks that are playing, the ones around them and the ones notes start at; the rest takes no memory.
//
// The audio device's threads may read held chunks only: ready() answers without waiting, and tells the thread which chunk is
// playing. A chunk that is not there in time is silence, never a wait. Any other thread (the screen, a worker, a song
// being rendered) reads the map as it is and waits for the storage: it always gets the file's own values.
#pragma once

#include "base/os/PagedFile.h"
#include "base/rt/MpscQueue.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace dsp
{
// Lock-free futex wake word shared between audio threads and a StreamScheduler.
// wake() is wait-free (single syscall only when the scheduler is asleep); safe on real-time threads.
struct StreamWake
{
    std::atomic<std::uint32_t> signal {0};
    std::atomic<std::uint32_t> asleep {0};

    std::uint32_t mark() const noexcept { return signal.load(std::memory_order_seq_cst); }
    void wake() noexcept;
    void sleep(std::uint32_t expected, std::int64_t timeoutNs = -1) noexcept;
};

// What the audio threads tell the reading thread. Shared by every stream of one reader; it outlives them all.
class StreamFeed
{
public:
    struct Touch
    {
        std::uint32_t stream, chunk;
    };

    explicit StreamFeed(std::shared_ptr<StreamWake> wake = {}) : externalWake_(std::move(wake)) {}

    // Audio threads: this chunk is being read. Each is told once a round. False when the queue is full (told again later).
    bool note(Touch, bool late) noexcept;
    std::uint16_t round() const noexcept { return round_.load(std::memory_order_relaxed); }
    std::uint64_t lateChunks() const noexcept { return lateChunks_.load(std::memory_order_relaxed); }

    // The reading thread.
    bool take(Touch& t) noexcept { return touches_.pop(t); }
    void nextRound() noexcept { round_.fetch_add(1, std::memory_order_relaxed); }
    std::uint32_t lateMark() const noexcept { return late_.load(std::memory_order_acquire); }
    void waitForLate(std::uint32_t mark, std::int64_t timeoutNs) noexcept; // until a chunk is late, or the time has passed
    std::uint32_t mark() const noexcept { return signal_.load(std::memory_order_seq_cst); }
    void sleep(std::uint32_t mark) noexcept; // until something happened since `mark`
    // Any thread: there is work.
    void wake() noexcept;
    void noteQuit() noexcept; // the reading thread is to look at once, whatever it waits for

private:
    std::shared_ptr<StreamWake> externalWake_;
    base::rt::MpscQueue<Touch, 1024> touches_;
    std::atomic<std::uint16_t> round_ {1};
    std::atomic<std::uint32_t> late_ {0}, signal_ {0}, asleep_ {0};
    std::atomic<std::uint64_t> lateChunks_ {0};
};

class SampleStream
{
public:
    static constexpr std::size_t kChunkBytes = 32 * 1024; // a multiple of every page size: chunks never share a page

    SampleStream(base::os::PagedFile file, std::shared_ptr<StreamFeed> feed, std::uint32_t id);

    std::uint32_t id() const noexcept { return id_; }
    const std::byte* data() const noexcept { return file_.bytes().data(); }
    std::size_t size() const noexcept { return file_.bytes().size(); }
    std::uint32_t chunks() const noexcept { return chunks_; }
    std::size_t tableBytes() const noexcept { return chunks_ * (sizeof(held_[0]) + sizeof(seen_[0])); }
    bool failed() const noexcept { return file_.failed(); }

    // Whether the bytes [from, to) may be read now. Real-time safe.
    bool ready(std::size_t from, std::size_t to) const noexcept;

    // The reading thread. A chunk is dropped in two steps: after forget() no audio thread starts to read it, and
    // letGo() comes once the last block that may have started has ended.
    void hold(std::uint32_t chunk) noexcept;
    bool held(std::uint32_t chunk) const noexcept { return held_[chunk].load(std::memory_order_relaxed) != 0; }
    void forget(std::uint32_t chunk) noexcept { held_[chunk].store(0, std::memory_order_release); }
    void letGo(std::uint32_t chunk) noexcept { file_.letGo(chunk * kChunkBytes, kChunkBytes); }
    void adviseDontNeed(std::size_t offset, std::size_t bytes) const noexcept { file_.adviseDontNeed(offset, bytes); }

private:
    bool readyChunk(std::uint32_t chunk) const noexcept;

    base::os::PagedFile file_;
    std::shared_ptr<StreamFeed> feed_;
    std::uint32_t id_, chunks_;
    std::unique_ptr<std::atomic<std::uint8_t>[]> held_;
    std::unique_ptr<std::atomic<std::uint16_t>[]> seen_; // the round each chunk was told in last
};
} // namespace dsp
