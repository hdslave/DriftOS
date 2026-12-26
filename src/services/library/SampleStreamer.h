// Reads ahead for the samples that play from their files (dsp/SampleStream.h): one thread for all of them.
//
//   audio threads ── "this chunk is playing" (StreamFeed) ──▶ streamer: holds what comes next, lets go of what is over
//   message thread ── setStarts(): where the next notes start ──▶ streamer: keeps those places in memory
//
// A sounding part keeps Config::aheadSeconds of the file in memory on both sides of it (more when it is pitched up), so
// that a turn, a loop's end or a scratch finds what it needs. A start that is not kept, such as one that just moved, is
// silent until its chunk has been read; that chunk goes before everything else.
//
// The thread sleeps while nothing plays. It reads at Role::Stream, below the audio device's threads.
#pragma once

#include "base/Result.h"
#include "base/os/Thread.h"
#include "base/threads/ThreadMap.h"
#include "dsp/SampleBuffer.h"
#include "dsp/SampleStream.h"
#include "services/library/StreamScheduler.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

namespace services::library
{
class SampleStreamer final : public StreamScheduler::Client
{
public:
    struct Config
    {
        double aheadSeconds = 2.0;
        double startSeconds = 0.25;              // kept from each start on
        std::size_t startBytes = sizeof(void*) < 8 ? (24u << 20) : (64u << 20); // all starts together
        std::size_t maxHeldBytes = sizeof(void*) < 8 ? (48u << 20) : (256u << 20); // total held budget
        std::size_t keepSystemBytes = sizeof(void*) < 8 ? (64u << 20) : 0; // stop pre-warming below this OS reserve
        std::int64_t keepMs = 2000;              // how long a part stays after it was last wanted
        std::int64_t graceMs = 100;              // longer than any audio block: then nobody reads a dropped chunk any more
        std::uint64_t mostOpen = defaultMostOpen(); // all open files together
        bool thread = true;                      // false: the owner calls cycle() (tests)
    };

    // A 32-bit program has only 2 or 3 GB of addresses: 1 GB for the files leaves the rest for the program, its loaded
    // samples and plug-ins. Elsewhere there are plenty.
    static constexpr std::uint64_t defaultMostOpen() noexcept { return sizeof(void*) < 8 ? 1ull << 30 : 1ull << 40; }

    SampleStreamer(StreamScheduler&, Config config);
    explicit SampleStreamer(StreamScheduler& s) : SampleStreamer(s, Config {}) {}
    SampleStreamer(const base::threads::ThreadMap&, Config);
    explicit SampleStreamer(const base::threads::ThreadMap& map) : SampleStreamer(map, Config {}) {}
    ~SampleStreamer() override; // streams still in use stay readable; nothing reads ahead for them any more
    SampleStreamer(const SampleStreamer&) = delete;
    SampleStreamer& operator= (const SampleStreamer&) = delete;

    // Any thread that may wait. The stream ends with its last reference. An error with a code that tooManyOpen() knows: it
    // may work once other streams have ended.
    base::Result<std::shared_ptr<dsp::SampleStream>> open(const std::filesystem::path& file, double bytesPerSecond);

    static bool tooManyOpen(const base::Error&) noexcept;
    bool hasRoom(std::uint64_t bytes) const noexcept; // for a file of this length (another one may take it first)
    std::uint64_t mostOpen() const noexcept { return config_.mostOpen; }

    // A place where a note can start next. For a sample in memory it means nothing and is skipped.
    struct Start
    {
        const dsp::SampleBuffer* buffer = nullptr;
        std::int64_t frame = 0;
        bool reverse = false; // it plays towards the sample's beginning
        float speed = 1;      // frames of the sample a frame of the output takes: a faster note needs more
    };
    // Message thread: every start there is now, the most important first. Buffers are only looked at inside this call.
    void setStarts(const std::vector<Start>& starts);

    // Any thread.
    std::size_t heldBytes() const noexcept { return heldChunks_.load() * dsp::SampleStream::kChunkBytes; }
    std::uint64_t lateChunks() const noexcept { return feed_->lateChunks(); }
    bool startsReady() const noexcept { return startsReady_.load(); } // every start given last is in memory (or over the budget)

    // One round of work at a time `nowMs`; false when there is nothing left to do until something plays. Only the reading
    // thread, or the owner of a streamer without one.
    bool cycle(std::int64_t nowMs);

    // StreamScheduler::Client
    void adopt(std::int64_t nowMs) noexcept override;
    bool hasUrgent() const noexcept override;
    bool serveUrgent(std::int64_t nowMs) noexcept override;
    bool serveAhead(std::int64_t nowMs) noexcept override;
    bool servePrewarm(std::int64_t nowMs) noexcept override;
    bool idleCleanup(std::int64_t nowMs) noexcept override;
    bool wantsPoll(std::int64_t nowMs) const noexcept override;

private:
    struct Chunk
    {
        std::uint32_t stream, chunk;
        friend bool operator== (const Chunk&, const Chunk&) = default;
    };
    struct Entry // the reading thread's view of one stream
    {
        std::weak_ptr<dsp::SampleStream> stream;
        std::uint32_t ahead = 1;               // chunks for aheadSeconds
        std::vector<std::int64_t> wantedAt;    // by chunk; meaningful for the held ones
        std::vector<bool> start;               // by chunk: a note can start here
        std::vector<std::uint32_t> held;
    };
    struct Want
    {
        std::uint32_t distance; // from what plays, in chunks
        Chunk at;
    };
    struct Leaving
    {
        Chunk at;
        std::int64_t since;
    };

    enum class HoldResult
    {
        Failed,
        AlreadyHeld,
        Loaded
    };
    void adoptInbox() noexcept;                                        // new streams and starts from the other threads
    HoldResult hold(const Chunk& at, std::int64_t nowMs, bool allowEvict);
    void evictForBudget(std::int64_t nowMs);
    void plan(std::int64_t nowMs);
    bool drop(std::int64_t nowMs); // true while something is still waiting to be dropped

    Config config_;
    std::unique_ptr<StreamScheduler> ownScheduler_;
    StreamScheduler* scheduler_ = nullptr;
    std::shared_ptr<dsp::StreamFeed> feed_;
    std::atomic<std::uint32_t> nextId_ {1};
    std::atomic<std::size_t> heldChunks_ {0};
    std::atomic<bool> quit_ {false}, startsReady_ {true};
    std::uint32_t seenLate_ = 0;

    std::mutex inboxMutex_; // what other threads hand over; never held while reading a file
    std::vector<std::pair<std::uint32_t, Entry>> inboxStreams_;
    std::optional<std::vector<Chunk>> inboxStarts_;
    std::vector<Chunk> lastStarts_; // message thread

    // The reading thread's own.
    std::unordered_map<std::uint32_t, Entry> entries_;
    std::vector<Chunk> starts_;
    std::size_t nextStart_ = 0;
    std::vector<dsp::StreamFeed::Touch> touched_;
    std::vector<Want> wants_;
    std::size_t nextWant_ = 0;
    std::vector<Leaving> leaving_;
    std::int64_t playedAt_ = 0;
    std::int64_t lastMemCheckMs_ = -1000;
    std::uint64_t lastAvailMem_ = 0;
};
} // namespace services::library
