// app::StartLog: the one line that says where a start's time went.
#include "app/StartLog.h"

#include <catch_amalgamated.hpp>

TEST_CASE("start log: the steps in order, the time to the picture, then the rest", "[app][start]")
{
    app::StartLog log(1'000'000'000);
    CHECK(log.text() == "no picture yet");
    log.step("platform", 1'052'400'000);
    log.step("engine", 1'052'900'000);
    log.picture(1'200'000'000);
    CHECK(log.text() == "200 ms to the first picture: platform 52, engine 1, first picture 147");
    log.step("MIDI ports", 1'310'000'000);
    log.step("audio interfaces", 1'350'000'000);
    CHECK(log.text() == "200 ms to the first picture: platform 52, engine 1, first picture 147; then MIDI ports 110, "
                        "audio interfaces 40");
}

TEST_CASE("start log: more steps than it holds are left out, the total is still right", "[app][start]")
{
    app::StartLog log(0);
    for (int i = 1; i <= app::StartLog::kMaxSteps + 5; ++i)
        log.step("s", i * 1'000'000);
    log.picture(100'000'000);
    CHECK(log.text().starts_with("100 ms to the first picture: s 1, s 1"));
}
