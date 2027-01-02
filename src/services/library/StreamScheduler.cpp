#include "services/library/StreamScheduler.h"

#include "base/Log.h"
#include "base/os/Time.h"
#include "base/threads/Spawn.h"

#include <algorithm>

namespace services::library
{
StreamScheduler::StreamScheduler(const base::threads::ThreadMap& map, Config config) : config_(config)
{
    if (! config_.thread)
        return;
    auto started = base::threads::spawn(map, base::threads::Role::Stream, [this] { run(); }, "audio-stream");
    if (started)
        thread_ = std::move(started.value());
    else
        APP_LOG_ERROR("samples", "no thread for audio streaming: %s", started.error().message.c_str());
}

StreamScheduler::~StreamScheduler()
{
    quit_.store(true, std::memory_order_release);
    wake_->wake();
    thread_.join();
}

void StreamScheduler::addClient(Client* client)
{
    if (client == nullptr)
        return;
    {
        std::lock_guard lock(clientsMutex_);
        if (std::find(clients_.begin(), clients_.end(), client) == clients_.end())
            clients_.push_back(client);
    }
    wake_->wake();
}

void StreamScheduler::removeClient(Client* client)
{
    if (client == nullptr)
        return;
    {
        std::lock_guard lock(clientsMutex_);
        std::erase(clients_, client);
    }
    // Wait for any pass that snapshotted `client` to finish before the caller destroys it.
    std::lock_guard pass(passMutex_);
}

void StreamScheduler::observeAudioStats(float load, std::uint64_t xruns) noexcept
{
    constexpr float kLess = 0.97f, kLate = 20.0f;
    const auto prevXruns = xruns_.exchange(xruns, std::memory_order_relaxed);
    const float prevLoad = audioLoad();
    load_->audio.store(std::max(prevLoad * kLess, xruns != prevXruns ? kLate : load), std::memory_order_relaxed);
}

bool StreamScheduler::cycle(std::int64_t nowMs)
{
    bool immediate = false;
    return step(nowMs, immediate);
}

bool StreamScheduler::step(std::int64_t nowMs, bool& immediate)
{
    immediate = false;
    std::lock_guard pass(passMutex_);
    auto& clients = passClients_;
    {
        std::lock_guard lock(clientsMutex_);
        clients = clients_;
    }
    using Stream = AnalysisLoad::Stream;
    if (clients.empty())
    {
        load_->stream.store(Stream::Idle, std::memory_order_relaxed);
        return false;
    }

    const auto n = clients.size();
    const auto start = roundStart_ % n;
    roundStart_ = (roundStart_ + 1) % n;

    const auto stillValid = [&](Client* c) {
        std::lock_guard lock(clientsMutex_);
        return std::find(clients_.begin(), clients_.end(), c) != clients_.end();
    };
    const auto anyUrgent = [&] {
        for (auto* c : clients)
            if (stillValid(c) && c->hasUrgent())
                return true;
        return false;
    };

    for (std::size_t k = 0; k < n; ++k)
    {
        auto* c = clients[(start + k) % n];
        if (stillValid(c))
            c->adopt(nowMs);
    }

    const bool busy = audioLoad() >= kBusyLoad;
    store::Pace aheadPace(busy ? config_.busyAheadRate : config_.aheadRate);
    store::Pace bgPace(busy ? config_.busyBackgroundRate : config_.backgroundRate);

    // A seek can arrive just before or during a rest, even inside a decoder.
    // Take the wake mark before checking priority. Routine touches must not
    // cancel the budget, so finish the remaining wait on a nonurgent wake.
    const auto wait = [&](std::int64_t ns) {
        if (ns <= 0)
            return;
        const auto until = base::os::monotonicNs() + ns;
        while (ns > 0)
        {
            const auto mark = wake_->mark();
            if (quit_.load(std::memory_order_acquire) || anyUrgent())
                return;
            wake_->sleep(mark, ns);
            ns = until - base::os::monotonicNs();
        }
    };
    // The callable lives for this pass. Both references fit without a heap allocation.
    aheadPace.setWait(std::cref(wait));
    bgPace.setWait(std::cref(wait));

    bool didWork = false;
    // Tier 1: urgent playback requests across all clients (round-robin, unthrottled).
    {
        aheadPace.hurry(true);
        const store::Pace::Scope scoped(aheadPace);
        bool progressed = true;
        while (progressed && ! quit_.load(std::memory_order_acquire))
        {
            progressed = false;
            for (std::size_t k = 0; k < n; ++k)
            {
                auto* c = clients[(start + k) % n];
                if (! stillValid(c) || ! c->hasUrgent())
                    continue;
                // Stop competing reads before the first urgent request touches the disk.
                load_->stream.store(Stream::Urgent, std::memory_order_relaxed);
                if (c->serveUrgent(nowMs))
                {
                    didWork = true;
                    progressed = true;
                }
            }
        }
        aheadPace.hurry(false);
    }

    // Tier 2: read-ahead (paced; yields back immediately if any client becomes urgent).
    constexpr int kMaxBurst = 16;
    bool urgentNow = false;
    std::uint64_t aheadRests = 0;
    {
        const store::Pace::Scope scoped(aheadPace);
        aheadRests = aheadPace.rests();
        for (int burst = 0; burst < kMaxBurst && aheadPace.rests() == aheadRests && ! quit_.load(std::memory_order_acquire);)
        {
            bool roundDidWork = false;
            for (std::size_t k = 0;
                 k < n && burst < kMaxBurst && aheadPace.rests() == aheadRests && ! quit_.load(std::memory_order_acquire);
                 ++k)
            {
                if (anyUrgent())
                {
                    urgentNow = true;
                    break;
                }
                auto* c = clients[(start + k) % n];
                if (stillValid(c) && c->serveAhead(nowMs))
                {
                    didWork = true;
                    roundDidWork = true;
                    ++burst;
                }
            }
            if (urgentNow || ! roundDidWork)
                break;
        }
        // Tier 3: pre-warm starts / hot cues (paced; yields immediately if any client becomes urgent).
        if (! urgentNow && aheadPace.rests() == aheadRests && ! quit_.load(std::memory_order_acquire))
        {
            for (int burst = 0;
                 burst < kMaxBurst && aheadPace.rests() == aheadRests && ! quit_.load(std::memory_order_acquire);)
            {
                bool roundDidWork = false;
                for (std::size_t k = 0; k < n && burst < kMaxBurst && aheadPace.rests() == aheadRests &&
                                        ! quit_.load(std::memory_order_acquire);
                     ++k)
                {
                    if (anyUrgent())
                    {
                        urgentNow = true;
                        break;
                    }
                    auto* c = clients[(start + k) % n];
                    if (stillValid(c) && c->servePrewarm(nowMs))
                    {
                        didWork = true;
                        roundDidWork = true;
                        ++burst;
                    }
                }
                if (urgentNow || ! roundDidWork)
                    break;
            }
        }
    }

    // Tier 4: background scans (waveform/beat analysis) only when Tiers 1-3 did nothing.
    if (! didWork && ! urgentNow && ! quit_.load(std::memory_order_acquire))
    {
        const store::Pace::Scope scoped(bgPace);
        const auto rests = bgPace.rests();
        for (std::size_t k = 0; k < n && ! quit_.load(std::memory_order_acquire) && bgPace.rests() == rests; ++k)
        {
            if (anyUrgent())
            {
                urgentNow = true;
                break;
            }
            auto* c = clients[(start + k) % n];
            while (stillValid(c) && bgPace.rests() == rests && ! quit_.load(std::memory_order_acquire) &&
                   c->serveBackground(nowMs))
            {
                didWork = true;
                if (anyUrgent())
                {
                    urgentNow = true;
                    break;
                }
            }
            if (urgentNow)
                break;
        }
    }

    const bool rested = aheadPace.rests() > 0 || bgPace.rests() > 0;
    // A paced chunk may have been interrupted just as it finished.
    urgentNow = urgentNow || (rested && anyUrgent());
    immediate = urgentNow || rested;
    bool pending = urgentNow || didWork;
    for (std::size_t k = 0; k < n; ++k)
    {
        auto* c = clients[(start + k) % n];
        if (! stillValid(c))
            continue;
        if (c->idleCleanup(nowMs) || c->wantsPoll(nowMs))
            pending = true;
    }
    load_->stream.store(urgentNow ? Stream::Urgent : pending ? Stream::Active : Stream::Idle,
                        std::memory_order_relaxed);
    return pending;
}

void StreamScheduler::run()
{
    while (! quit_.load(std::memory_order_acquire))
    {
        const auto mark = wake_->mark();
        bool immediate = false;
        const bool more = step(base::os::monotonicNs() / 1'000'000, immediate);
        if (quit_.load(std::memory_order_acquire))
            break;
        if (immediate)
            continue;
        if (more)
            wake_->sleep(mark, kPollNs);
        else
            wake_->sleep(mark, -1);
    }
}
} // namespace services::library
