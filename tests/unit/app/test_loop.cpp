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
    bool pop(hal::TouchEvent& out) noexcept override { return popEvent(events, out); }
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
    platform::shared::MemoryDisplay* surface = nullptr;
    base::os::Event* wake = nullptr;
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
