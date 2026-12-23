#include "app/FramePacer.h"
#include "app/Loop.h"
#include "platform/shared/system/VirtualClock.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <random>
#include <span>
#include <utility>
#include <vector>

namespace
{
constexpr std::int64_t kMs = 1'000'000;
constexpr std::int64_t kTimerNs = 16'666'666;

// A panel of its own rate, whose refreshes are seen a little late now and then.
class Panel final : public hal::Display
{
public:
    enum class Answer
    {
        Yes,
        No,
        Never, // the wait ends without a refresh, long after one was due
        AtOnce // it does not wait
    };
    Panel(platform::shared::VirtualClock& clock, double hz) : clock_(clock), periodNs_(1e9 / hz) {}

    hal::DisplayMode mode() const noexcept override { return {}; }
    base::Result<std::unique_ptr<hal::RenderSurface>> createSurface(hal::RenderBackend) override
    {
        return base::Result<std::unique_ptr<hal::RenderSurface>>::failure("none", "");
    }
    bool waitForRefresh() noexcept override
    {
        ++looks;
        const auto a = failsEvery > 0 && looks % failsEvery == 0 ? Answer::Never : answer;
        if (a == Answer::Never)
            clock_.advance(200 * kMs);
        if (a == Answer::Yes)
        {
            clock_.sleepUntilNs(at(refreshOf(clock_.monotonicNs()) + 1));
            clock_.advance(looks % 7 == 3 ? 900'000 : 20'000 * (looks % 5));
        }
        return a != Answer::No;
    }
    std::int64_t at(std::int64_t refresh) const
    {
        return phaseNs + std::llround(static_cast<double>(refresh) * periodNs_);
    }
    std::int64_t refreshOf(std::int64_t ns) const
    {
        return static_cast<std::int64_t>(std::floor(static_cast<double>(ns - phaseNs) / periodNs_));
    }

    Answer answer = Answer::Yes;
    std::int64_t phaseNs = 3'456'789;
    int looks = 0, failsEvery = 0;

private:
    platform::shared::VirtualClock& clock_;
    double periodNs_;
};

class Surface final : public hal::RenderSurface
{
public:
    Surface(platform::shared::VirtualClock& clock, hal::Showing showing) : clock_(clock), showing_(showing) {}
    hal::RenderBackend backend() const noexcept override { return hal::RenderBackend::Gles2; }
    hal::Size size() const noexcept override { return {800, 480}; }
    void present(std::span<const hal::Rect>) override {}
    hal::Showing showing() const noexcept override { return showing_; }
    void finish() noexcept override
    {
        ++finishes;
        clock_.sleepUntilNs(drawnNs);
    }

    std::int64_t drawnNs = 0; // when the GPU is done
    int finishes = 0;

private:
    platform::shared::VirtualClock& clock_;
    hal::Showing showing_;
};

struct Bench
{
    explicit Bench(double hz, hal::Showing showing = hal::Showing::AtOnce)
        : panel(clock, hz), surface(clock, showing), pacer(clock, panel, surface, 60.0), next(clock.monotonicNs())
    {
    }
    // One turn of the loop: the CPU's part of a frame, and the GPU's after half of that. Returns when it was shown.
    std::int64_t frame(std::int64_t cpuNs, std::int64_t gpuNs)
    {
        pacer.begin();
        began = clock.monotonicNs();
        refreshNs = pacer.refreshNs();
        const auto before = surface.drawnNs;
        clock.advance(cpuNs);
        surface.drawnNs = std::max(surface.drawnNs, clock.monotonicNs() - cpuNs / 2) + gpuNs;
        pacer.beforeShown();
        clock.sleepUntilNs(before); // the GPU lets one frame wait, not more
        const auto shown = std::max(clock.monotonicNs(), surface.drawnNs);
        clock.advance(200'000);
        rest();
        return shown;
    }
    // One with nothing to draw.
    void still()
    {
        pacer.begin();
        clock.advance(300'000);
        rest();
    }
    void rest()
    {
        next = pacer.next(next + kTimerNs);
        next = std::max(next, clock.monotonicNs());
        clock.sleepUntilNs(next);
    }

    platform::shared::VirtualClock clock;
    Panel panel;
    Surface surface;
    app::FramePacer pacer;
    std::int64_t next, began = 0, refreshNs = 0;
};
} // namespace

TEST_CASE("refresh clock: finds the rate and the beginnings through late looks", "[app][pacer]")
{
    const double hz = GENERATE(57.0, 59.5, 60.0, 62.5);
    platform::shared::VirtualClock time;
    Panel panel(time, hz);
    app::RefreshClock clock(60.0);
    CHECK_FALSE(clock.knows(time.monotonicNs()));
    for (int i = 0; i < 400; ++i)
    {
        if (clock.due(time.monotonicNs()))
        {
            REQUIRE(panel.waitForRefresh());
            clock.add(time.monotonicNs());
        }
        time.advance(10 * kMs);
    }
    const auto now = time.monotonicNs();
    REQUIRE(clock.knows(now));
    CHECK(panel.looks < 40); // it asks less and less often
    CHECK(1e9 / clock.periodNs() == Catch::Approx(hz).epsilon(2e-5));
    const auto due = clock.at(clock.after(now));
    CHECK(due > now);
    CHECK(std::abs(static_cast<double>(due - panel.at(panel.refreshOf(now) + 1))) < 0.12 * kMs);
}

TEST_CASE("refresh clock: a display far from its rate or changing it is not followed blindly", "[app][pacer]")
{
    platform::shared::VirtualClock time;
    Panel other(time, 75.0);
    app::RefreshClock clock(60.0);
    for (int i = 0; i < 80; ++i)
    {
        other.waitForRefresh();
        clock.add(time.monotonicNs());
        REQUIRE_FALSE(clock.knows(time.monotonicNs()));
    }
    // One it can follow, which then begins its refreshes at other times.
    Panel panel(time, 59.5);
    clock.forget();
    const auto watch = [&](int looks) {
        for (int i = 0; i < looks; ++i)
        {
            panel.waitForRefresh();
            clock.add(time.monotonicNs());
        }
    };
    watch(30);
    REQUIRE(clock.knows(time.monotonicNs()));
    panel.phaseNs += 7 * kMs;
    watch(30);
    REQUIRE(clock.knows(time.monotonicNs()));
    const auto now = time.monotonicNs() + 5 * kMs;
    CHECK(std::abs(static_cast<double>(clock.at(clock.after(now)) - panel.at(panel.refreshOf(now) + 1))) < 0.2 * kMs);
}

TEST_CASE("refresh clock: a pause among the first looks does not give a wrong rate", "[app][pacer]")
{
    const auto pause = GENERATE(300, 900, 1500, 3000, 20'000) * kMs;
    platform::shared::VirtualClock time;
    Panel panel(time, 59.5);
    app::RefreshClock clock(60.0);
    for (int i = 0; i < 30; ++i)
    {
        if (i == 4)
            time.advance(pause);
        REQUIRE(panel.waitForRefresh());
        clock.add(time.monotonicNs());
        const auto now = time.monotonicNs() + 5 * kMs;
        if (clock.knows(now))
            REQUIRE(std::abs(static_cast<double>(clock.at(clock.after(now)) - panel.at(panel.refreshOf(now) + 1))) <
                    1.0 * kMs);
    }
    CHECK(clock.knows(time.monotonicNs()));
}

TEST_CASE("frame pacer: every refresh gets one frame, shown as it begins", "[app][pacer]")
{
    Bench b(59.5);
    for (int i = 0; i < 60; ++i)
        b.frame(2 * kMs, 3 * kMs);
    REQUIRE(b.pacer.following());
    CHECK(b.pacer.refreshHz() == Catch::Approx(59.5).epsilon(1e-3));
    auto last = b.panel.refreshOf(b.frame(2 * kMs, 3 * kMs) + kMs / 2);
    const int looks = b.panel.looks;
    for (int i = 0; i < 3600; ++i)
    {
        // Now and then a longer one that is still in time.
        const auto shown = b.frame((i % 50 == 0 ? 3 : 2) * kMs, 3 * kMs);
        REQUIRE(b.panel.refreshOf(b.refreshNs + kMs / 2) == last + 1); // what the frame was told
        const auto refresh = b.panel.refreshOf(shown + kMs / 2);
        INFO("frame " << i);
        REQUIRE(refresh == last + 1);
        REQUIRE(std::abs(static_cast<double>(shown - b.panel.at(refresh))) < (b.panel.looks > looks ? 1.1 : 0.2) * kMs);
        last = refresh;
    }
    CHECK(b.panel.looks - looks < 45); // of a minute's refreshes
}

TEST_CASE("frame pacer: a frame that comes late is shown at once, and the next one is in time", "[app][pacer]")
{
    Bench b(59.5);
    for (int i = 0; i < 200; ++i)
        b.frame(2 * kMs, 3 * kMs);
    REQUIRE(b.pacer.following());
    const auto late = b.pacer.tally().late;
    const auto shown = b.frame(2 * kMs, 11 * kMs);
    CHECK(shown == b.began + 12 * kMs); // the GPU's 11 ms after half of the CPU's
    CHECK(b.pacer.tally().late == late + 1);
    const auto following = b.frame(2 * kMs, 3 * kMs);
    CHECK(b.panel.refreshOf(following + kMs / 2) == b.panel.refreshOf(shown) + 1);
    CHECK(b.pacer.tally().late == late + 1);
}

TEST_CASE("frame pacer: a long frame now and then makes no other one wait", "[app][pacer]")
{
    const auto longOne = GENERATE(12, 28, 60) * kMs;
    Bench b(59.5);
    for (int i = 0; i < 400; ++i)
        b.frame(2 * kMs, 3 * kMs);
    REQUIRE(b.pacer.following());
    const auto waited = [&](int from, int every) {
        std::int64_t most = 0;
        for (int i = from; i < 1200; ++i)
            if (i % every == 0)
                b.frame(longOne, 3 * kMs);
            else if (const auto shown = b.frame(2 * kMs, 3 * kMs); i % every > 2)
                most = std::max(most, shown - b.began - 4 * kMs);
        return most;
    };
    CHECK(waited(0, 20) < 2 * kMs);
    // Where every fourth is longer, though short enough for its refresh, all of them are in time.
    if (longOne > 12 * kMs)
        return;
    waited(800, 4);
    const auto late = b.pacer.tally().late;
    waited(800, 4);
    CHECK(b.pacer.tally().late == late);
}

TEST_CASE("frame pacer: slow frames come no less often than with a timer", "[app][pacer]")
{
    const auto showing = GENERATE(hal::Showing::AtOnce, hal::Showing::Flipped);
    // Longer than a refresh together, though neither the CPU's part nor the GPU's is; then the CPU's alone, both, and
    // the GPU's alone, which is longer than two.
    const auto [cpu, gpu] = GENERATE(std::pair {12 * kMs, 12 * kMs}, std::pair {19 * kMs, 9 * kMs},
                                     std::pair {18 * kMs, 18 * kMs}, std::pair {8 * kMs, 38 * kMs});
    Bench b(59.5, showing);
    for (int i = 0; i < 200; ++i)
        b.frame(2 * kMs, 3 * kMs);
    REQUIRE(b.pacer.following());
    for (int i = 0; i < 100; ++i)
        b.frame(cpu, gpu);
    const auto from = b.clock.monotonicNs();
    const int finishes = b.surface.finishes;
    std::vector<std::int64_t> seen;
    constexpr int kFrames = 600;
    for (int i = 0; i < kFrames; ++i)
        seen.push_back(b.panel.refreshOf(b.frame(cpu, gpu + (i * 7 % 5 - 2) * 1'100'000))); // not all alike
    const double each = static_cast<double>(b.clock.monotonicNs() - from) / kFrames;
    CHECK(each <= std::max({1e9 / 59.5, static_cast<double>(cpu + 200'000), static_cast<double>(gpu)}) * 1.004);
    if (std::max(cpu, gpu) > 18 * kMs)
        CHECK(b.surface.finishes == finishes); // there is no time to spare to measure them
    if (cpu + gpu > 30 * kMs)
        return;
    // None takes another's place, but for the one after a look at the display: there is no time to spare for it.
    int hidden = 0;
    for (std::size_t i = 1; i < seen.size(); ++i)
        hidden += seen[i] == seen[i - 1] ? 1 : 0;
    CHECK(hidden <= 1);
}

TEST_CASE("frame pacer: frames that take about a refresh, now less and now more, come one to a refresh", "[app][pacer]")
{
    Bench b(59.5);
    std::mt19937 random {7};
    const auto spread = [&random](std::int64_t ns) { // a sixth of it either way, mostly
        double sum = 0.0;
        for (int i = 0; i < 6; ++i)
            sum += static_cast<double>(random() >> 8) / (1 << 24) - 0.5;
        return static_cast<std::int64_t>(static_cast<double>(ns) * (1.0 + sum * 0.22));
    };
    for (int i = 0; i < 400; ++i)
        b.frame(2 * kMs, 3 * kMs);
    REQUIRE(b.pacer.following());
    std::int64_t last = 0, first = 0;
    int seen = 0;
    for (int i = 0; i < 12'000; ++i)
    {
        const auto refresh = b.panel.refreshOf(b.frame(spread(12 * kMs), spread(9 * kMs)));
        first = i == 0 ? refresh : first;
        seen += refresh != last ? 1 : 0;
        last = refresh;
    }
    CHECK(static_cast<double>(seen) > 0.985 * static_cast<double>(last - first));
    // And quick ones are held again soon after.
    for (int i = 0; i < 80; ++i)
        b.frame(2 * kMs, 3 * kMs);
    const auto onTime = b.pacer.tally().onTime;
    for (int i = 0; i < 100; ++i)
        b.frame(2 * kMs, 3 * kMs);
    CHECK(b.pacer.tally().onTime >= onTime + 98);
}

TEST_CASE("frame pacer: a display that cannot tell its refreshes leaves the timer as it is", "[app][pacer]")
{
    using Answer = Panel::Answer;
    const auto answer = GENERATE(Answer::No, Answer::Never, Answer::AtOnce);
    Bench b(59.5);
    b.panel.answer = answer;
    int off = 0;
    for (int i = 0; i < 4000; ++i)
    {
        const auto from = b.next;
        b.frame(2 * kMs, 3 * kMs);
        off += b.next - from != kTimerNs ? 1 : 0;
    }
    CHECK_FALSE(b.pacer.following());
    CHECK(b.surface.finishes == 0);
    CHECK(off <= (answer == Answer::AtOnce ? 270 : 3));
    CHECK(b.panel.looks <= (answer == Answer::AtOnce ? 270 : 3));
    const int looks = b.panel.looks;
    for (int i = 0; i < 2000; ++i)
        b.frame(2 * kMs, 3 * kMs);
    CHECK(b.panel.looks == looks); // it has stopped asking
}

TEST_CASE("frame pacer: a display that tells its refreshes only after a while is followed then", "[app][pacer]")
{
    Bench b(59.5);
    b.panel.answer = Panel::Answer::AtOnce;
    while (b.panel.looks < 20)
        b.frame(2 * kMs, 3 * kMs);
    b.panel.answer = Panel::Answer::Yes;
    for (int i = 0; i < 60; ++i)
        b.frame(2 * kMs, 3 * kMs);
    CHECK(b.pacer.following());
}

TEST_CASE("frame pacer: the first frame after a rest shows at once", "[app][pacer]")
{
    Bench b(59.5);
    for (int i = 0; i < 200; ++i)
        b.frame(2 * kMs, 3 * kMs);
    REQUIRE(b.pacer.following());
    for (const std::int64_t rest : {700 * kMs + 1234, 3'000 * kMs + 56'789, 5 * kMs})
    {
        b.pacer.rest();
        b.clock.advance(rest);
        b.next = b.clock.monotonicNs();
        const auto late = b.pacer.tally().late;
        const auto first = b.frame(2 * kMs, 3 * kMs);
        CHECK(first == b.began + 4 * kMs);
        CHECK(b.pacer.tally().late == late); // it had no refresh to be in time for
        const auto shown = b.frame(2 * kMs, 3 * kMs); // and the one after it follows the display again
        CHECK(std::abs(static_cast<double>(shown - b.panel.at(b.panel.refreshOf(shown + kMs / 2)))) < 1.1 * kMs);
    }
}

TEST_CASE("frame pacer: the display stays known while nothing is drawn", "[app][pacer]")
{
    Bench b(59.5);
    for (int i = 0; i < 60; ++i)
        b.frame(2 * kMs, 3 * kMs);
    REQUIRE(b.pacer.following());
    const int looks = b.panel.looks;
    for (int i = 0; i < 36'000; ++i) // ten minutes
    {
        b.still();
        REQUIRE(b.pacer.following());
    }
    CHECK(b.panel.looks - looks < 30);
    const auto shown = b.frame(2 * kMs, 3 * kMs);
    CHECK(std::abs(static_cast<double>(shown - b.panel.at(b.panel.refreshOf(shown + kMs / 2)))) < 1.1 * kMs);
}

TEST_CASE("frame pacer: no frame waits for a refresh of a display that has stopped answering", "[app][pacer]")
{
    Bench b(60.6);
    for (int i = 0; i < 18'000; ++i)
        b.frame(2 * kMs, 3 * kMs);
    REQUIRE(b.pacer.following());
    b.panel.answer = Panel::Answer::No;
    const int looks = b.panel.looks;
    while (b.panel.looks == looks)
        b.still();
    for (int i = 0; i < 200; ++i)
    {
        const auto shown = b.frame(2 * kMs, 3 * kMs);
        REQUIRE(shown - b.began < 18 * kMs);
        REQUIRE(b.next - shown < 18 * kMs);
    }
}

TEST_CASE("frame pacer: a display that hangs now and then is soon left alone", "[app][pacer]")
{
    Bench b(59.5);
    b.panel.failsEvery = 25;
    for (int i = 0; i < 60'000; ++i)
        b.frame(2 * kMs, 3 * kMs);
    CHECK_FALSE(b.pacer.following());
    CHECK(b.panel.looks == 75); // three times
    // One that failed long ago does not count.
    Bench c(59.5);
    c.panel.failsEvery = 150;
    for (int i = 0; i < 120'000; ++i)
        c.frame(2 * kMs, 3 * kMs);
    CHECK(c.panel.looks > 450);
    CHECK(c.pacer.following());
}
