// Single prioritized, paced Role::Stream scheduler shared by long-sample streaming and (once merged) Deck tracks.
// Running one Role::Stream thread prevents two streamers from fighting over the SP-16's USB 2.0 host controller and
// DDR3 memory bus, while store::Pace + live audio-load feedback keeps background I/O from starving the audio core.
//
// Wake-up uses dsp::StreamWake (WaitWord / futex): wait-free and RT-safe from the audio thread, and immune to wall-clock
// jumps on glibc 2.13.
#pragma once

#include "base/os/Thread.h"
#include "base/threads/ThreadMap.h"
#include "dsp/SampleStream.h"
#include "services/library/AnalysisLoad.h"
#include "services/store/Pace.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace services::library
{
class StreamScheduler
{
public:
    static constexpr float kBusyLoad = AnalysisLoad::kBusy;
    static constexpr std::int64_t kPollNs = 10'000'000; // 10 ms monotonic poll while active

    struct Config
    {
        bool thread = true; // false: caller drives cycle(nowMs) directly (tests)
        store::Pace::Rate aheadRate {300'000, 6'000'000, 64 * 1024};
        store::Pace::Rate busyAheadRate {300'000, 12'000'000, 64 * 1024};
        store::Pace::Rate backgroundRate {300'000, 6'000'000, 64 * 1024};
        store::Pace::Rate busyBackgroundRate {300'000, 60'000'000, 64 * 1024};
    };

    class Client
    {
    public:
        virtual ~Client() = default;
        virtual void adopt(std::int64_t nowMs) noexcept { (void) nowMs; }
        virtual bool hasUrgent() const noexcept = 0;
        // Returns true if work was performed; scheduler re-checks urgent priority across all clients.
        virtual bool serveUrgent(std::int64_t nowMs) noexcept = 0;
        virtual bool serveAhead(std::int64_t nowMs) noexcept = 0;
        virtual bool servePrewarm(std::int64_t nowMs) noexcept = 0;
        virtual bool serveBackground(std::int64_t nowMs) noexcept { (void) nowMs; return false; }
        // Returns true while grace timers or cleanup work remain pending.
        virtual bool idleCleanup(std::int64_t nowMs) noexcept { (void) nowMs; return false; }
        virtual bool wantsPoll(std::int64_t nowMs) const noexcept { (void) nowMs; return false; }
    };

    StreamScheduler(const base::threads::ThreadMap& map, Config config);
    explicit StreamScheduler(const base::threads::ThreadMap& map) : StreamScheduler(map, Config {}) {}
    ~StreamScheduler();
    StreamScheduler(const StreamScheduler&) = delete;
    StreamScheduler& operator= (const StreamScheduler&) = delete;

    // Shared lock-free wake word for RT callers (e.g. dsp::StreamFeed).
    const std::shared_ptr<dsp::StreamWake>& wakeWord() const noexcept { return wake_; }
    void wake() noexcept { wake_->wake(); }

    // Message thread (or any thread): registers/unregisters a client. removeClient waits for any in-flight pass.
    void addClient(Client* client);
    void removeClient(Client* client);

    // Message thread: 0.0 … 1.0 of the audio thread's deadline.
    void setAudioLoad(float load) noexcept { load_->audio.store(load, std::memory_order_relaxed); }
    // Message thread: smooths per-period audio load (peak hold ~0.5 s) and latches xruns (~2 s) so
    // brief spikes or late periods keep background I/O paced long enough for audio to recover.
    void observeAudioStats(float load, std::uint64_t xruns) noexcept;
    float audioLoad() const noexcept { return load_->audio.load(std::memory_order_relaxed); }
    const std::shared_ptr<AnalysisLoad>& analysisLoad() const noexcept { return load_; }

    // Runs one prioritized scheduling round. Returns true while more work or polling is needed.
    bool cycle(std::int64_t nowMs);

private:
    bool step(std::int64_t nowMs, bool& immediate);
    void run();

    Config config_;
    std::shared_ptr<dsp::StreamWake> wake_ = std::make_shared<dsp::StreamWake>();
    std::shared_ptr<AnalysisLoad> load_ = std::make_shared<AnalysisLoad>();
    std::atomic<std::uint64_t> xruns_ {0};
    std::atomic<bool> quit_ {false};

    std::mutex clientsMutex_;
    std::mutex passMutex_; // held while a cycle iterates client pointers, so removeClient synchronizes cleanly
    std::vector<Client*> clients_;
    std::vector<Client*> passClients_; // reused under passMutex_, even on the 10 ms idle poll
    std::size_t roundStart_ = 0;

    base::os::Thread thread_;
};
} // namespace services::library
