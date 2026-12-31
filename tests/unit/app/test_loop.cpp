#include "app/GuiHost.h"
#include "app/Loop.h"
#include "app/SurfaceHost.h"

#include "base/os/Event.h"
#include "edit/CommandBus.h"
#include "platform/shared/display/MemorySurface.h"
#include "platform/shared/input/QueuedPanel.h"
#include "platform/shared/system/BasicStorage.h"
#include "platform/shared/system/VirtualClock.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <cstdlib>
#include <deque>
#include <functional>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace
{
constexpr std::int64_t kMs = 1'000'000;

template <typename Event>
bool popEvent(std::deque<Event>& events, Event& out) noexcept
{
    if (events.empty())
        return false;
    out = events.front();
    events.pop_front();
    return true;
}

class Touch final : public hal::TouchInput
{
public:
    bool pop(hal::TouchEvent& out) noexcept override
    {
        ++polls;
        return popEvent(events, out);
    }
    int polls = 0;
    std::deque<hal::TouchEvent> events;
};

class Strip final : public hal::Strip
{
public:
    base::Result<void> start() override { return {}; }
    void stop() override {}
    bool pop(hal::StripEvent& out) noexcept override { return popEvent(events, out); }
    std::deque<hal::StripEvent> events;
};

class Platform final : public hal::Platform
{
public:
    std::string_view id() const noexcept override { return "loop-test"; }
    std::string describe() const override { return "simulated input and clock"; }
    hal::Capabilities caps() const noexcept override { return {}; }
    const hal::BoardProfile& board() const noexcept override { return profile; }
    hal::AudioSystem& audio() noexcept override { std::abort(); }
    hal::MidiSystem& midi() noexcept override { std::abort(); }
    hal::Storage& storage() noexcept override { return media; }
    hal::Power& power() noexcept override { std::abort(); }
    hal::Sensors& sensors() noexcept override { return readings; }
    hal::SystemTuning& tuning() noexcept override { std::abort(); }
    base::threads::ThreadMap& threadMap() noexcept override { std::abort(); }
    hal::Clock& clock() noexcept override { return time; }
    hal::Panel* panel() noexcept override { return &keys; }
    hal::Strip* strip() noexcept override { return &ribbon; }
    hal::TouchInput* touch() noexcept override { return &screen; }
    hal::Display* display() noexcept override { return surface; }
    base::os::Event* inputWake() noexcept override { return wake; }

    platform::shared::VirtualClock time {0};
    hal::BoardProfile profile {};
    hal::Sensors readings;
    platform::shared::BasicStorage media {hal::StoragePaths {}};
    platform::shared::QueuedPanel keys;
    Strip ribbon;
    Touch screen;
    hal::Display* surface = nullptr;
    base::os::Event* wake = nullptr;
};

// A display whose memory is drawn on while it shows it, and that tells its refreshes.
class PacedDisplay final : public hal::Display
{
public:
    explicit PacedDisplay(platform::shared::VirtualClock& clock) : clock_(clock) {}
    hal::DisplayMode mode() const noexcept override { return {{800, 480}, 60.0, 1.0}; }
    base::Result<std::unique_ptr<hal::RenderSurface>> createSurface(hal::RenderBackend) override
    {
        return std::unique_ptr<hal::RenderSurface>(std::make_unique<Surface>(*this));
    }
    bool waitForRefresh() noexcept override
    {
        clock_.sleepUntilNs(after(clock_.monotonicNs()));
        return true;
    }
    static std::int64_t after(std::int64_t ns) { return (ns - kPhaseNs) / kPeriodNs * kPeriodNs + kPeriodNs + kPhaseNs; }

    static constexpr std::int64_t kPeriodNs = 16'806'723, kPhaseNs = 3'456'789; // 59.5 Hz
    std::int64_t handedNs = 0, shownNs = 0;                                     // the last frame

private:
    class Surface final : public hal::RenderSurface
    {
    public:
        explicit Surface(PacedDisplay& display) : display_(display) {}
        hal::RenderBackend backend() const noexcept override { return hal::RenderBackend::Soft; }
        hal::Size size() const noexcept override { return {800, 480}; }
        hal::Showing showing() const noexcept override { return hal::Showing::AtOnce; }
        void setBeforeShown(std::function<void(std::span<const hal::Rect>)> call) override
        {
            beforeShown_ = std::move(call);
        }
        void present(std::span<const hal::Rect> damage) override
        {
            display_.handedNs = display_.clock_.monotonicNs();
            if (beforeShown_)
                beforeShown_(damage);
            display_.shownNs = display_.clock_.monotonicNs();
        }

    private:
        PacedDisplay& display_;
        std::function<void(std::span<const hal::Rect>)> beforeShown_;
    };
    platform::shared::VirtualClock& clock_;
};
} // namespace

TEST_CASE("loop: panel, strip, and touch events reach callers in timestamp order", "[app][loop]")
{
    Platform platform;
    using C = hal::Control;
    using Kind = hal::ControlEvent::Kind;
    REQUIRE(platform.keys.inject({Kind::Press, C::Shift, 127, hal::kSourcePanel, 10}));
    REQUIRE(platform.keys.inject({Kind::Release, C::Shift, 0, hal::kSourcePanel, 30}));
    platform.ribbon.events = {{true, 70, 25}, {true, 70, 26}, {false, 70, 40}};
    platform.screen.events = {{hal::TouchEvent::Kind::Down, 100, 100, 0, 20},
                              {hal::TouchEvent::Kind::Up, 100, 100, 0, 40}};

    app::Loop loop(platform, {}, nullptr);
    using Report = std::pair<C, std::int64_t>;
    std::vector<Report> delivered;
    loop.setControlHook([&](const hal::ControlEvent& e) { delivered.emplace_back(e.control, e.timeNs); });
    loop.setTouchHook([&](const hal::TouchEvent& e) { delivered.emplace_back(C::Screen, e.timeNs); });
    loop.setFrameHook([&] { loop.quit(); });
    const auto result = loop.run();

    // SHIFT is still held when the touch arrives. An unchanged strip report produces no event.
    // When report times tie, the strip callback comes before touch.
    const std::vector<Report> expected {
        {C::Shift, 10}, {C::Screen, 20}, {C::Strip, 25}, {C::Shift, 30}, {C::Strip, 40}, {C::Screen, 40}};
    CHECK(delivered == expected);
    CHECK(result.panelEvents == 2);
}

TEST_CASE("DJS-1000 panel keys cancel deferred BACK before opening LIVE SAMPLING", "[app][loop][djs1000]")
{
    using C = hal::Control;
    using Kind = hal::ControlEvent::Kind;
    Platform platform;
    platform.profile.id = "djs1000";
    int exits = 0;
    app::AppContext ctx;
    ctx.platform = &platform;
    ctx.exitToBootmenu = [&] { ++exits; };
    edit::CommandBus bus;
    app::GuiHost gui {bus, nullptr, "", {}, ctx};
    bus.checkpoint();
    const bool shifted = GENERATE(false, true);
    // BACK and SHIFT arrive in this order when pressed in the same panel frame.
    REQUIRE(platform.keys.inject({Kind::Press, C::Back}));
    if (shifted)
        REQUIRE(platform.keys.inject({Kind::Press, C::Shift}));
    platform.keys.tap(C::LiveSampling, 0, hal::kSourcePanel);
    app::Loop loop(platform, {}, nullptr);
    loop.setControlHook([&](const hal::ControlEvent& e) { gui.control(e, 100); });
    loop.setFrameHook([&] { loop.quit(); });
    loop.run();
    REQUIRE(gui.shell().current().id == "sampling.live");
    const double releaseMs = shifted ? 2200.0 : 150.0;
    gui.surface().frame(releaseMs, nullptr);
    CHECK(exits == 0);
    CHECK_FALSE(gui.shell().popupOpen());
    gui.control({Kind::Release, C::Back}, releaseMs);
    if (shifted)
        gui.control({Kind::Release, C::Shift}, releaseMs);
    CHECK(gui.shell().current().id == "sampling.live");
}

TEST_CASE("loop: a slow frame resumes promptly without a burst of updates", "[app][loop]")
{
    const auto hz = GENERATE(50, 60);
    const auto stallMs = GENERATE(45, 120);
    const auto period = 1'000 * kMs / hz;
    const auto stall = stallMs * kMs;
    Platform platform;
    app::Loop loop(platform, {.frameHz = static_cast<double>(hz)}, nullptr);
    std::vector<std::int64_t> frames;
    loop.setFrameHook([&] {
        frames.push_back(platform.time.monotonicNs());
        if (frames.size() == 2)
            platform.time.advance(stall);
        if (frames.size() == 5)
            loop.quit();
    });
    CHECK(loop.run().frames == 5);
    CHECK(frames == std::vector<std::int64_t> {0, period, period + stall, 2 * period + stall, 3 * period + stall});
}

TEST_CASE("loop: reports arriving during dispatch reach the current frame", "[app][loop]")
{
    Platform platform;
    using C = hal::Control;
    using Kind = hal::ControlEvent::Kind;
    REQUIRE(platform.keys.inject({Kind::Press, C::Shift, 127, hal::kSourcePanel, 10}));

    app::Loop loop(platform, {}, nullptr);
    std::vector<C> delivered;
    loop.setControlHook([&](const hal::ControlEvent& e) {
        delivered.push_back(e.control);
        if (e.control == C::Shift && e.kind == Kind::Press)
        {
            platform.ribbon.events.push_back({true, 70, 20});
            platform.screen.events.push_back({hal::TouchEvent::Kind::Down, 100, 100, 0, 30});
            REQUIRE(platform.keys.inject({Kind::Release, C::Shift, 0, hal::kSourcePanel, 40}));
        }
    });
    loop.setTouchHook([&](const hal::TouchEvent&) { delivered.push_back(C::Screen); });
    loop.setFrameHook([&] { loop.quit(); });
    loop.run();

    CHECK(delivered == std::vector<C> {C::Shift, C::Strip, C::Screen, C::Shift});
}

TEST_CASE("loop: strip reports from a draw can arrive before sleep without another frame", "[app][loop][strip]")
{
    using Kind = hal::ControlEvent::Kind;
    Platform platform;
    platform::shared::MemoryDisplay display;
    platform.surface = &display;
    app::Loop loop(platform, {}, nullptr);
    const bool allowEarly = GENERATE(true, false); // deck SEARCH waits for the next frame
    int frames = 0, draws = 0, checks = 0;
    loop.setEarlyStripPredicate([&] {
        ++checks;
        return allowEarly;
    });
    std::vector<Kind> kinds;
    std::vector<std::int64_t> stamps, times;
    loop.setFrameHook([&] {
        if (++frames == 2)
            loop.quit();
    });
    loop.setDrawHook([&](hal::RenderSurface&) {
        if (++draws == 1)
        {
            platform.ribbon.events = {{true, 20, kMs}, {true, 20, 2 * kMs}, {true, 70, 3 * kMs}, {false, 70, 4 * kMs}};
            platform.time.advance(5 * kMs);
        }
        return true;
    });
    loop.setControlHook([&](const hal::ControlEvent& e) {
        kinds.push_back(e.kind);
        stamps.push_back(e.timeNs);
        times.push_back(platform.time.monotonicNs());
    });
    CHECK(loop.run().frames == 2);
    CHECK(draws == 2);
    CHECK(frames == 2);
    CHECK(platform.time.monotonicNs() == 1'000 * kMs / 60);
    CHECK(kinds == std::vector<Kind> {Kind::Touch, Kind::Value, Kind::Release});
    CHECK(stamps == std::vector<std::int64_t> {kMs, 3 * kMs, 4 * kMs});
    CHECK(checks == 1);
    const auto when = allowEarly ? 5 * kMs : 1'000 * kMs / 60;
    CHECK(times == std::vector<std::int64_t> {when, when, when});
}

TEST_CASE("loop: the extra pass only checks other queues with a waiting strip and spare time", "[app][loop][strip]")
{
    constexpr auto period = 1'000 * kMs / 60;
    const bool late = GENERATE(false, true);
    const bool report = GENERATE(false, true);
    Platform platform;
    app::Loop loop(platform, {}, nullptr);
    int frames = 0, checks = 0, delivered = 0;
    loop.setEarlyStripPredicate([&] {
        ++checks;
        return true;
    });
    loop.setFrameHook([&] {
        if (++frames == 2)
        {
            loop.quit();
            return;
        }
        if (report)
            platform.ribbon.events = {{true, 20, kMs}};
        platform.time.advance(late ? period - kMs / 2 : 5 * kMs);
    });
    loop.setControlHook([&](const hal::ControlEvent&) { ++delivered; });
    CHECK(loop.run().frames == 2);
    CHECK(delivered == (report ? 1 : 0));
    const int extra = report && ! late ? 1 : 0;
    CHECK(checks == extra);
    CHECK(platform.screen.polls == 2 + (report ? 1 : 0));
}

TEST_CASE("loop: an early strip never overtakes a panel key or a screen touch", "[app][loop][strip]")
{
    using C = hal::Control;
    using Kind = hal::ControlEvent::Kind;
    constexpr auto period = 1'000 * kMs / 60;
    Platform platform;
    app::Loop loop(platform, {}, nullptr);
    std::vector<std::pair<C, std::int64_t>> delivered;
    int frames = 0;
    loop.setFrameHook([&] {
        if (++frames == 2)
        {
            loop.quit();
            return;
        }
        platform.time.advance(8 * kMs);
        platform.ribbon.events = {{true, 20, kMs}, {true, 30, 3 * kMs}, {false, 30, 6 * kMs}};
        platform.screen.events = {{hal::TouchEvent::Kind::Down, 20, 20, 0, kMs},
                                  {hal::TouchEvent::Kind::Up, 20, 20, 0, 4 * kMs}};
        REQUIRE(platform.keys.inject({Kind::Press, C::Shift, 127, hal::kSourcePanel, 3 * kMs}));
    });
    loop.setControlHook([&](const hal::ControlEvent& e) {
        delivered.emplace_back(e.control, platform.time.monotonicNs());
    });
    loop.setTouchHook([&](const hal::TouchEvent&) {
        delivered.emplace_back(C::Screen, platform.time.monotonicNs());
    });
    CHECK(loop.run().panelEvents == 1);
    const std::vector<std::pair<C, std::int64_t>> expected {
        {C::Strip, 8 * kMs}, {C::Screen, period}, {C::Shift, period},
        {C::Strip, period}, {C::Screen, period}, {C::Strip, period}};
    CHECK(delivered == expected);
}

TEST_CASE("loop: the strip pass respects its time and report limits without losing the lift", "[app][loop][strip]")
{
    using Kind = hal::ControlEvent::Kind;
    const int expectedEarly = GENERATE(0, 1, 4);
    constexpr auto period = 1'000 * kMs / 60;
    Platform platform;
    app::Loop loop(platform, {}, nullptr);
    std::vector<int> positions;
    int frames = 0, early = 0;
    loop.setFrameHook([&] {
        if (++frames == 2)
        {
            loop.quit();
            return;
        }
        platform.time.advance(expectedEarly == 0 ? period - kMs / 4 : 8 * kMs);
        platform.ribbon.events = {{true, 10, kMs}, {true, 20, 2 * kMs}, {true, 30, 3 * kMs},
                                  {true, 40, 4 * kMs}, {true, 50, 5 * kMs}, {false, 50, 6 * kMs}};
    });
    loop.setControlHook([&](const hal::ControlEvent& e) {
        positions.push_back(e.kind == Kind::Release ? -e.value : e.value);
        if (platform.time.monotonicNs() < period)
        {
            ++early;
            if (expectedEarly == 1)
                platform.time.advance(period - 8 * kMs - kMs / 4);
        }
    });
    CHECK(loop.run().frames == 2);
    CHECK(early == expectedEarly);
    CHECK(positions == std::vector<int> {10, 20, 30, 40, 50, -50});
    CHECK(platform.time.monotonicNs() == period);
}

TEST_CASE("loop: quitting in a strip callback skips the wait and remaining inputs", "[app][loop][strip]")
{
    Platform platform;
    app::Loop loop(platform, {}, nullptr);
    int delivered = 0;
    loop.setFrameHook([&] {
        platform.time.advance(3 * kMs);
        platform.ribbon.events = {{true, 20, kMs}, {false, 20, 2 * kMs}};
    });
    loop.setControlHook([&](const hal::ControlEvent&) {
        ++delivered;
        loop.quit();
    });
    CHECK(loop.run().frames == 1);
    CHECK(delivered == 1);
    CHECK(platform.time.monotonicNs() == 3 * kMs);
}

TEST_CASE("loop: queued input wakes an idle wait and a held button keeps the active cadence", "[app][loop]")
{
    const bool held = GENERATE(false, true);
    using Kind = hal::ControlEvent::Kind;
    Platform platform;
    platform::shared::MemoryDisplay display;
    base::os::Event wake;
    REQUIRE(wake.valid());
    platform.surface = &display;
    platform.wake = &wake;
    app::Loop loop(platform, {}, nullptr);
    loop.setIdlePredicate([] { return true; });
    int frame = 0;
    std::int64_t queuedAt = -1, deliveredAt = -1;
    if (held)
        REQUIRE(platform.keys.inject({Kind::Press, hal::Control::Shift, 127, hal::kSourcePanel, 0}));
    loop.setFrameHook([&] {
        ++frame;
        if (frame == 31)
        {
            queuedAt = platform.time.monotonicNs();
            REQUIRE(platform.keys.inject({held ? Kind::Release : Kind::Press, hal::Control::Shift, 127,
                                          hal::kSourcePanel, queuedAt}));
            wake.signal();
        }
        if (frame == 32)
            loop.quit();
    });
    loop.setDrawHook([&](hal::RenderSurface&) { return frame == 1; });
    loop.setControlHook([&](const hal::ControlEvent&) { deliveredAt = platform.time.monotonicNs(); });
    CHECK(loop.run().panelEvents == (held ? 2 : 1));
    CHECK(deliveredAt == queuedAt + (held ? 1'000 * kMs / 60 : 0));
    CHECK(platform.time.monotonicNs() == deliveredAt); // quit during a frame skips the next wait
}

TEST_CASE("loop: frames follow the display, but for the first one, one after a rest and the last", "[app][loop][pacer]")
{
    Platform platform;
    platform.time.advance(1'000 * kMs);
    PacedDisplay display(platform.time);
    base::os::Event wake;
    REQUIRE(wake.valid());
    platform.surface = &display;
    platform.wake = &wake;
    app::Loop loop(platform, {}, nullptr);
    loop.setIdlePredicate([] { return true; });
    int frame = 0, followed = 0;
    std::int64_t before = 0; // the refresh the last one was told
    bool draws = true;
    // All of the screen changes, or an area below its middle, which the display comes to later.
    const auto changed = GENERATE(std::vector<hal::Rect> {}, std::vector<hal::Rect> {{0, 240, 800, 200}});
    loop.setFrameHook([&] {
        ++frame;
        draws = frame <= 400 || frame > 435; // long enough without one for the loop to rest
        if (! draws)
            before = 0;
        if (frame == 435)
            wake.signal(); // the user is back
        if (frame == 700)
            loop.quit();
    });
    loop.setDrawHook([&](hal::RenderSurface& surface) {
        if (! draws)
            return false;
        platform.time.advance(3 * kMs);
        const auto told = loop.refreshNs();
        surface.present(changed);
        CAPTURE(frame);
        const bool atOnce = display.shownNs == display.handedNs;
        if (frame == 1 || frame == 436 || frame == 700)
            CHECK(atOnce);
        else if ((frame > 100 && frame < 400) || (frame > 440 && frame < 700))
        {
            // Every refresh gets a frame, the one it was told. It is shown just before that begins, or, where there is
            // time, when it is complete, unless it has seen the refresh begin.
            CHECK(std::abs(told - (display.after(told + kMs) - display.kPeriodNs)) < kMs / 10);
            const auto early = told - display.shownNs;
            CHECK(early < kMs / 2);
            CHECK(early > (changed.empty() ? -kMs / 10 : -7 * kMs));
            CHECK((before == 0 || std::abs(told - before - display.kPeriodNs) < kMs / 5));
            before = told;
            followed += atOnce == ! changed.empty() ? 1 : 0;
        }
        return true;
    });
    loop.run();
    CHECK(frame == 700);
    CHECK(followed >= 299 + 259 - (changed.empty() ? 0 : 12)); // the ones that have seen a refresh begin
}
