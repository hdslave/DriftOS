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
#include <tuple>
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
    std::int64_t frame(std::int64_t cpuNs, std::int64_t gpuNs, std::span<const hal::Rect> changed = {})
    {
        pacer.begin();
        began = clock.monotonicNs();
        refreshNs = pacer.refreshNs();
        const auto before = surface.drawnNs;
        clock.advance(cpuNs);
        surface.drawnNs = std::max(surface.drawnNs, clock.monotonicNs() - cpuNs / 2) + gpuNs;
        pacer.beforeShown(changed);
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
    // The first refresh that shows a picture complete at `shown`, in this row. The display reads for nine tenths of a
    // refresh, from `lead` of it after the beginning, and the picture takes `writing` ns from its first row to its
    // last.
    std::int64_t seenIn(std::int64_t shown, int row = 240, double lead = 0.05, double writing = 0.5e6) const
    {
        if (surface.showing() != hal::Showing::AtOnce)
            return panel.refreshOf(shown) + 1;
        const double share = row / 480.0, period = 1e9 / 59.5;
        const double before = (lead + 0.9 * share) * period - writing * share;
        return panel.refreshOf(shown - static_cast<std::int64_t>(before)) + 1;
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

TEST_CASE("frame pacer: every refresh gets one frame, shown just before it begins", "[app][pacer]")
{
    Bench b(59.5);
    for (int i = 0; i < 60; ++i)
        b.frame(2 * kMs, 3 * kMs);
    REQUIRE(b.pacer.following());
    CHECK(b.pacer.refreshHz() == Catch::Approx(59.5).epsilon(1e-3));
    auto last = b.panel.refreshOf(b.frame(2 * kMs, 3 * kMs) + kMs / 2);
    const int looks = b.panel.looks;
    int looked = looks;
    for (int i = 0; i < 3600; ++i)
    {
        // Now and then a longer one that is still in time.
        const auto shown = b.frame((i % 50 == 0 ? 3 : 2) * kMs, 3 * kMs);
        REQUIRE(b.panel.refreshOf(b.refreshNs + kMs / 2) == last + 1); // what the frame was told
        const auto refresh = b.panel.refreshOf(shown + kMs / 2);
        INFO("frame " << i);
        REQUIRE(refresh == last + 1);
        // The display's first row may be read as the refresh begins. One that has seen it begin comes a little later.
        const auto early = b.panel.at(refresh) - shown;
        REQUIRE(early < kMs / 2);
        if (b.panel.looks == looked)
            REQUIRE(early > kMs / 10);
        else
            REQUIRE(early > -kMs);
        looked = b.panel.looks;
        last = refresh;
    }
    CHECK(b.panel.looks - looks < 45); // of a minute's refreshes
}

TEST_CASE("frame pacer: rows that change are those of one area, or of areas that meet", "[app][pacer]")
{
    using app::ChangedRows;
    const auto rows = [](std::vector<hal::Rect> changed) { return ChangedRows::of(changed, 480); };
    const auto are = [](const ChangedRows& r, int top, int bottom, bool tall) {
        CHECK(r.top == Catch::Approx(top / 480.0));
        CHECK(r.bottom == Catch::Approx(bottom / 480.0));
        CHECK(r.tall == tall);
    };
    are(rows({}), 0, 480, true); // all of it
    are(ChangedRows::of({}, 0), 0, 480, true);
    are(rows({{25, 96, 700, 288}}), 96, 384, true);
    are(rows({{25, 96, 700, 48}}), 96, 144, false);
    are(rows({{25, 96, 700, 49}}), 96, 145, true);
    // A line of text above a tall area is too little to be seen torn, but not where it meets that area.
    are(rows({{300, 40, 80, 20}, {25, 96, 700, 288}}), 96, 384, true);
    are(rows({{300, 76, 80, 20}, {25, 96, 700, 288}}), 76, 384, true);
    are(rows({{25, 96, 700, 288}, {300, 384, 80, 20}}), 96, 404, true);
    // Small ones that are a tall one together, in any order.
    are(rows({{0, 100, 9, 30}, {0, 160, 9, 30}, {0, 130, 9, 30}}), 100, 190, true);
    are(rows({{0, 160, 9, 30}, {0, 130, 9, 30}, {0, 100, 9, 30}, {0, 300, 9, 9}}), 100, 190, true);
    are(rows({{0, 100, 9, 30}, {0, 200, 9, 30}}), 100, 230, false);
    are(rows({{0, 120, 9, 10}, {0, 100, 9, 10}, {0, 140, 9, 10}, {0, 110, 9, 10}, {0, 130, 9, 10}}), 100, 150, true);
    are(rows({{0, 60, 9, 60}, {0, 300, 9, 60}}), 60, 360, true);
    are(rows({{0, 300, 9, 60}, {0, 60, 9, 60}}), 60, 360, true);
    // What is off the screen is not read, and an empty area changes nothing.
    are(rows({{0, -50, 9, 150}, {0, 470, 9, 60}}), 0, 100, true);
    are(rows({{0, -90, 9, 60}, {0, 90, 9, 0}, {0, 500, 9, 90}}), 240, 240, false);
}

TEST_CASE("frame pacer: a picture never comes while the display reads the rows that change", "[app][pacer]")
{
    // The first row is read as the refresh begins, or a tenth of it later; a picture is written in 0.3 ms, or in 1.
    const auto [top, bottom] = GENERATE(std::pair {96, 384}, std::pair {0, 480}, std::pair {0, 200},
                                        std::pair {300, 480}, std::pair {200, 260});
    const auto gpu = GENERATE(3 * kMs, 9 * kMs, 13 * kMs);
    const hal::Rect changed {20, top, 700, bottom - top};
    Bench b(59.5);
    for (int i = 0; i < 200; ++i)
        b.frame(i % 7 == 0 ? 2 * kMs : kMs, gpu, {&changed, 1});
    REQUIRE(b.pacer.following());
    const double period = 1e9 / 59.5;
    const auto late = b.pacer.tally().late;
    int torn = 0, looks = 0;
    std::int64_t last = 0;
    double age = 0.0;
    for (int i = 0; i < 2000; ++i)
    {
        const int before = b.panel.looks;
        const auto shown = b.frame(i % 7 == 0 ? 2 * kMs : kMs, gpu, {&changed, 1});
        const auto refresh = b.seenIn(shown, (top + bottom) / 2);
        if (i > 0)
            REQUIRE(refresh == last + 1);
        last = refresh;
        looks += b.panel.looks - before;
        age += static_cast<double>(b.panel.at(refresh)) - static_cast<double>(b.began);
        for (const double lead : {0.0, 0.05, 0.1})
            for (const double writing : {0.3 * kMs, 1.0 * kMs})
                torn += b.seenIn(shown, top, lead, writing) != b.seenIn(shown, bottom - 1, lead, writing) &&
                                b.panel.looks == before
                            ? 1
                            : 0;
    }
    CHECK(torn == 0);
    CHECK(looks < 40);
    CHECK(b.pacer.tally().free == 0);
    CHECK(b.pacer.tally().late == late);
    // It begins later the lower the rows are: they have more time to be complete in.
    const double needs = static_cast<double>(gpu) + 1.5 * kMs + 0.5 * kMs;
    const double spare = top == 0 ? -0.3 * kMs : top / 480.0 * (0.9 * period - kMs) - 0.2 * kMs;
    CHECK(age / 2000 == Catch::Approx(needs - spare).margin(0.7 * kMs));
}

TEST_CASE("frame pacer: a few rows are shown when they are complete", "[app][pacer]")
{
    Bench b(59.5);
    const hal::Rect line {20, 230, 700, 24};
    const std::vector<hal::Rect> lines {{20, 156, 700, 7}, {20, 233, 700, 6}, {20, 386, 700, 6}};
    const std::vector<hal::Rect> ends {{20, 10, 700, 7}, {20, 460, 700, 6}};
    const auto changed = GENERATE_COPY(std::vector {line}, lines, ends);
    const auto gpu = [](int i) { return i % 2 == 0 ? 3 * kMs : 2 * kMs; };
    for (int i = 0; i < 200; ++i)
        b.frame(2 * kMs, gpu(i), changed);
    REQUIRE(b.pacer.following());
    const int looks = b.panel.looks;
    int waited = 0;
    std::int64_t last = 0;
    for (int i = 0; i < 1000; ++i)
    {
        const int looked = b.panel.looks;
        const auto shown = b.frame(2 * kMs, gpu(i), changed);
        waited += shown > b.began + kMs + gpu(i) ? 1 : 0;
        const auto refresh = b.seenIn(shown, changed.front().y);
        if (i > 0)
            REQUIRE(refresh == last + 1);
        // One that takes longer than these is still seen in time.
        if (changed.front().y > 100 && b.panel.looks == looked)
            REQUIRE(b.seenIn(shown + 2 * kMs, changed.front().y, 0.0, 1e6) == refresh);
        last = refresh;
    }
    CHECK(waited <= b.panel.looks - looks); // but for one that has seen a refresh begin
}

// SCROLL NAMES moves a name by a pixel every second frame and draws nothing between. The eye follows it, so a step seen
// for one refresh or for three among those seen for two is a hitch.
TEST_CASE("frame pacer: every step of a scrolling name is seen for two refreshes", "[app][pacer]")
{
    const bool follows = GENERATE(true, false);
    const auto cpuNs = GENERATE(2, 5) * kMs;
    CAPTURE(follows, cpuNs);
    Bench b(59.5);
    if (! follows)
        b.panel.answer = Panel::Answer::No; // the timer alone
    const hal::Rect names[] = {{20, 60, 90, 20}, {620, 400, 90, 20}};
    constexpr int kSteps = 1200, kFirstStep = 100; // forty seconds
    int uneven[2] = {0, 0};
    std::int64_t before[2] = {0, 0};
    for (int step = 0; step < kSteps; ++step)
    {
        const auto shown = b.frame(cpuNs, 3 * kMs, names);
        b.still();
        for (int n = 0; n < 2; ++n)
        {
            const auto seen = b.seenIn(shown, names[n].y + names[n].height / 2);
            uneven[n] += step > kFirstStep && seen - before[n] != 2 ? 1 : 0;
            before[n] = seen;
        }
    }
    for (const int hitches : uneven)
    {
        if (follows)
            CHECK(hitches == 0);
        else
            CHECK(hitches >= 15); // one every other second
    }
}

TEST_CASE("frame pacer: after a change of the whole screen, all of it is seen in time for a while", "[app][pacer]")
{
    Bench b(59.5);
    const auto low = GENERATE(hal::Rect {20, 240, 700, 200}, hal::Rect {20, 430, 700, 20});
    for (int i = 0; i < 300; ++i)
        b.frame(2 * kMs, 3 * kMs, {&low, 1});
    REQUIRE(b.pacer.following());
    const auto late = b.pacer.tally().late;
    b.frame(2 * kMs, 3 * kMs); // the first one is planned as those before it, and may be late
    CHECK(b.pacer.tally().late <= late + 1);
    const auto then = b.pacer.tally().late;
    for (int i = 0; i < 40; ++i)
        b.frame(2 * kMs, 3 * kMs, i % 10 == 9 ? std::span<const hal::Rect> {} : std::span<const hal::Rect> {&low, 1});
    CHECK(b.pacer.tally().late == then);
    // And then forgotten: a frame begins as late as it may again.
    for (int i = 0; i < 100; ++i)
        b.frame(2 * kMs, 3 * kMs, {&low, 1});
    double age = 0.0;
    for (int i = 0; i < 100; ++i)
    {
        const auto shown = b.frame(2 * kMs, 3 * kMs, {&low, 1});
        age += static_cast<double>(b.panel.at(b.panel.refreshOf(shown)) - b.began) / 100;
    }
    CHECK(age < 0.5 * kMs);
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
        seen.push_back(b.seenIn(b.frame(cpu, gpu + (i * 7 % 5 - 2) * 1'100'000))); // not all alike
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
    const auto free = b.pacer.tally().free;
    for (int i = 0; i < 12'000; ++i)
    {
        const auto refresh = b.seenIn(b.frame(spread(12 * kMs), spread(9 * kMs)));
        first = i == 0 ? refresh : first;
        seen += refresh != last ? 1 : 0;
        last = refresh;
    }
    CHECK(static_cast<double>(seen) > 0.985 * static_cast<double>(last - first));
    // They are in time for the most part, although the longest of them are not.
    CHECK(b.pacer.tally().free - free < 600);
    // And quick ones are held again soon after.
    for (int i = 0; i < 80; ++i)
        b.frame(2 * kMs, 3 * kMs);
    const auto onTime = b.pacer.tally().onTime;
    for (int i = 0; i < 100; ++i)
        b.frame(2 * kMs, 3 * kMs);
    CHECK(b.pacer.tally().onTime >= onTime + 98);
}

TEST_CASE("frame pacer: from slow frames to quick ones, no refresh goes by without one", "[app][pacer]")
{
    const hal::Rect area {20, 96, 700, 288};
    const auto changed = std::span<const hal::Rect> {&area, 1}.first(GENERATE(0u, 1u)); // all of the screen, or that
    const auto slow = GENERATE(2000, range(120, 160)); // at any time between two measured ones
    const auto gpu = GENERATE(3 * kMs, 9 * kMs);
    Bench b(59.5);
    for (int i = 0; i < 200; ++i)
        b.frame(2 * kMs, 13 * kMs, changed);
    REQUIRE(b.pacer.following());
    for (int i = 0; i < slow; ++i)
        b.frame(12 * kMs, 12 * kMs, changed);
    auto last = b.seenIn(b.frame(2 * kMs, gpu, changed));
    const auto free = b.pacer.tally().free, late = b.pacer.tally().late;
    int held = 0;
    for (int i = 0; i < 100; ++i)
    {
        const int looks = b.panel.looks;
        const auto onTime = b.pacer.tally().onTime;
        const auto refresh = b.seenIn(b.frame(2 * kMs, gpu, changed));
        REQUIRE(refresh <= last + 1 + b.panel.looks - looks); // a look at the display can take the place of a frame
        last = refresh;
        // Held again, they begin no earlier than such frames need, whatever came before.
        if (b.pacer.tally().onTime > onTime && ++held > 2)
            REQUIRE(b.refreshNs - b.began < gpu + 3 * kMs);
    }
    CHECK(b.pacer.tally().free < free + 70); // and they are held again
    CHECK(b.pacer.tally().late == late);
}

TEST_CASE("frame pacer: slow frames that keep up are complete between two readings of what changes", "[app][pacer]")
{
    const auto [top, cpu, gpu] = GENERATE(std::tuple {144, 13, 15}, std::tuple {280, 12, 14});
    Bench b(59.5);
    const hal::Rect area {20, top, 700, 196};
    int torn = 0;
    for (int i = 0; i < 1500; ++i)
    {
        const auto shown = b.frame(cpu * kMs, (gpu + i * 7 % 3 - 1) * kMs, {&area, 1}); // not all alike
        torn += i >= 500 && b.seenIn(shown, area.y) != b.seenIn(shown, area.y + area.height - 1) ? 1 : 0;
    }
    REQUIRE(b.pacer.following());
    CHECK(b.pacer.tally().free > 1300);
    CHECK(torn < 40); // of a thousand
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
