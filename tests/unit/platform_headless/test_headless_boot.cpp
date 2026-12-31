#include "app/Loop.h"
#include "base/os/Time.h"
#include "platform/headless/HeadlessPlatform.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>

TEST_CASE("the headless platform boots the UI loop on a virtual clock", "[serial]")
{
    hal::PlatformSettings s {{"clock", "virtual"},
                             {"display", "offscreen"},
                             {"data_root", std::string(APP_ARTIFACT_DIR) + "/headless-root"}};
    auto created = hal::createPlatform(s);
    REQUIRE(created.ok());
    auto& p = static_cast<platform::headless::HeadlessPlatform&>(*created.value());
    REQUIRE(p.id() == "headless");
    REQUIRE(p.display() != nullptr);
    REQUIRE(p.strip() == nullptr);
    REQUIRE(p.audio().list().size() == 3);
    REQUIRE(p.midi().list().size() == 4);
    REQUIRE(p.storage().paths().data == std::string(APP_ARTIFACT_DIR) + "/headless-root/data");

    REQUIRE(p.panel()->start(nullptr).ok());
    p.scriptedPanel().tap(hal::Control::Play);
    p.scriptedPanel().tap(hal::knob(3), 1);

    const auto wallStart = base::os::monotonicNs();
    app::Loop loop(p, {2.0, 60.0}, nullptr);
    const auto r = loop.run();
    REQUIRE(r.frames >= 120);
    REQUIRE(r.frames <= 122);
    REQUIRE(r.panelEvents == 4);
    REQUIRE(base::os::monotonicNs() - wallStart < 1'000'000'000); // virtual time: far faster than 2 s
}

TEST_CASE("the loop reports its first frame on the screen once, when the draw hook first drew")
{
    const std::string root = std::string(APP_ARTIFACT_DIR) + "/headless-root";
    auto shown = hal::createPlatform({{"clock", "virtual"}, {"display", "offscreen"}, {"data_root", root}});
    REQUIRE(shown.ok());
    int calls = 0;
    {
        app::Loop loop(*shown.value(), {0.5, 60.0}, nullptr);
        int draws = 0, at = -1;
        loop.setDrawHook([&](hal::RenderSurface&) { return ++draws >= 4; }); // three frames with nothing drawn first
        loop.setFirstFrameHook(
            [&]
            {
                ++calls;
                at = draws;
            });
        REQUIRE(loop.run().frames >= 30);
        CHECK(calls == 1);
        CHECK(at == 4);
    }
    {
        app::Loop plain(*shown.value(), {0.1, 60.0}, nullptr); // the loop's own frame counts too
        calls = 0;
        plain.setFirstFrameHook([&] { ++calls; });
        plain.run();
        CHECK(calls == 1);
    }
    auto dark = hal::createPlatform({{"clock", "virtual"}, {"data_root", root}}); // no display: no frame, no call
    REQUIRE(dark.ok());
    app::Loop none(*dark.value(), {0.1, 60.0}, nullptr);
    calls = 0;
    none.setFirstFrameHook([&] { ++calls; });
    none.run();
    CHECK(calls == 0);
}
