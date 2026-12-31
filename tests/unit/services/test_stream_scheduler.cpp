#include "services/library/StreamScheduler.h"

#include "base/threads/ThreadMap.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace
{
using services::library::StreamScheduler;

struct MockClient final : StreamScheduler::Client
{
    MockClient(std::string t, std::vector<std::string>* l) : tag(std::move(t)), log(l) {}

    std::string tag;
    std::vector<std::string>* log = nullptr;
    int urgent = 0, ahead = 0, prewarm = 0, background = 0;
    bool triggerUrgentOnAhead = false;
    MockClient* otherToTrigger = nullptr;

    bool hasUrgent() const noexcept override { return urgent > 0; }
    bool serveUrgent(std::int64_t) noexcept override
    {
        if (urgent <= 0)
            return false;
        --urgent;
        if (log)
            log->push_back(tag + ":urgent");
        return true;
    }
    bool serveAhead(std::int64_t) noexcept override
    {
        if (ahead <= 0)
            return false;
        --ahead;
        if (log)
            log->push_back(tag + ":ahead");
        if (triggerUrgentOnAhead && otherToTrigger != nullptr)
        {
            triggerUrgentOnAhead = false;
            otherToTrigger->urgent += 1;
        }
        return true;
    }
    bool servePrewarm(std::int64_t) noexcept override
    {
        if (prewarm <= 0)
            return false;
        --prewarm;
        if (log)
            log->push_back(tag + ":prewarm");
        return true;
    }
    bool serveBackground(std::int64_t) noexcept override
    {
        if (background <= 0)
            return false;
        --background;
        if (log)
            log->push_back(tag + ":bg");
        return true;
    }
};
} // namespace

TEST_CASE("StreamScheduler: strict priority ordering and urgent preemption", "[services][stream]")
{
    base::threads::ThreadMap map;
    StreamScheduler::Config cfg;
    cfg.thread = false;
    StreamScheduler sched(map, cfg);

    std::vector<std::string> log;
    MockClient samples {"samples", &log};
    MockClient deck {"deck", &log};
    samples.urgent = 1;
    samples.ahead = 1;
    samples.prewarm = 1;
    samples.background = 1;
    samples.triggerUrgentOnAhead = true;
    samples.otherToTrigger = &deck;
    deck.prewarm = 1;
    deck.background = 1;

    sched.addClient(&samples);
    sched.addClient(&deck);

    // Round 1: urgent runs first, then ahead triggers deck:urgent which preempts prewarm and bg.
    CHECK(sched.cycle(100));
    REQUIRE(log.size() == 2);
    CHECK(log[0] == "samples:urgent");
    CHECK(log[1] == "samples:ahead");

    // Round 2: deck:urgent runs before prewarm/bg.
    log.clear();
    CHECK(sched.cycle(110));
    REQUIRE(! log.empty());
    CHECK(log[0] == "deck:urgent");

    // Drain remaining prewarm.
    while (samples.prewarm > 0 || deck.prewarm > 0)
        (void) sched.cycle(120);

    // Round: background runs only once Tiers 1-3 do nothing.
    log.clear();
    CHECK(sched.cycle(130));
    REQUIRE(! log.empty());
    CHECK((log[0] == "samples:bg" || log[0] == "deck:bg"));

    sched.removeClient(&samples);
    sched.removeClient(&deck);
}

TEST_CASE("StreamScheduler: audio load feedback and clean client removal on live thread", "[services][stream]")
{
    base::threads::ThreadMap map;
    StreamScheduler sched(map);
    sched.setAudioLoad(0.9f);
    CHECK(sched.audioLoad() >= StreamScheduler::kBusyLoad);

    std::atomic<int> served {0};
    struct CountingClient final : StreamScheduler::Client
    {
        std::atomic<int>* count;
        bool hasUrgent() const noexcept override { return count->load() < 1; }
        bool serveUrgent(std::int64_t) noexcept override
        {
            count->fetch_add(1);
            return true;
        }
        bool serveAhead(std::int64_t) noexcept override { return false; }
        bool servePrewarm(std::int64_t) noexcept override { return false; }
    } client;
    client.count = &served;

    sched.addClient(&client);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (served.load() == 0 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(served.load() == 1);
    sched.removeClient(&client);
}

TEST_CASE("StreamScheduler: urgent playback interrupts an in-flight paced rest", "[services][stream][serial]")
{
    using namespace std::chrono_literals;
    struct Probe final : StreamScheduler::Client
    {
        bool background = false;
        std::atomic<bool> entered {false}, returned {false}, seek {false}, served {false};
        bool hasUrgent() const noexcept override { return seek.load(); }
        bool serveUrgent(std::int64_t) noexcept override
        {
            seek = false;
            served = true;
            return true;
        }
        bool work(bool scan) noexcept
        {
            if (background != scan || entered.exchange(true))
                return false;
            services::store::Pace::rest();
            returned = true;
            return true;
        }
        bool serveAhead(std::int64_t) noexcept override { return work(false); }
        bool servePrewarm(std::int64_t) noexcept override { return false; }
        bool serveBackground(std::int64_t) noexcept override { return work(true); }
    };
    const auto until = [](auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + 1s;
        while (! ready() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(1ms);
        return ready();
    };
    for (bool background : {false, true})
    {
        CAPTURE(background);
        Probe probe;
        probe.background = background;
        StreamScheduler::Config cfg;
        // Exaggerate a busy rest. An uninterrupted worker would miss the test deadline.
        cfg.busyAheadRate.restNs = cfg.busyBackgroundRate.restNs = 2'000'000'000;
        StreamScheduler scheduler(base::threads::ThreadMap {}, cfg);
        scheduler.setAudioLoad(0.85f);
        scheduler.addClient(&probe);
        const auto asleep = [&] { return probe.entered.load() && scheduler.wakeWord()->asleep.load() != 0; };
        CHECK(until(asleep));
        scheduler.wake(); // a routine touch must not release the budget
        std::this_thread::sleep_for(5ms);
        CHECK_FALSE(probe.returned.load());
        probe.seek = true;
        scheduler.wake();
        CHECK(until([&] { return probe.served.load(); }));
        scheduler.removeClient(&probe);
    }
}
