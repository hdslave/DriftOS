#include "app/units/djs1000/DeckTempo.h"

#include <catch_amalgamated.hpp>

TEST_CASE("DJS-1000 retries tempo and reset when the engine queue is full", "[djs1000]")
{
    app::DeckTempo tempo;
    double playing = 120.0;
    bool accept = false;
    int requests = 0;
    tempo.post = [&](double bpm)
    {
        ++requests;
        if (! accept)
            return false;
        playing = bpm;
        return true;
    };

    tempo.frame(playing, 100, false, false);
    tempo.move(1023);
    CHECK(playing == 120.0);
    accept = true;
    tempo.frame(playing, 150, false, false);
    CHECK(playing == Catch::Approx(127.2));

    accept = false;
    tempo.toggleReset();
    CHECK(playing == Catch::Approx(127.2));
    accept = true;
    tempo.frame(playing, 200, false, false);
    CHECK(playing == 120.0);
    tempo.frame(playing, 250, false, false);
    CHECK(requests == 4);
}

TEST_CASE("DJS-1000 retries only the most recent tempo request", "[djs1000]")
{
    app::DeckTempo tempo;
    double playing = 120.0;
    int requests = 0;
    tempo.post = [&](double) { ++requests; return false; };
    tempo.frame(playing, 100, false, false);
    tempo.move(1023);
    tempo.nextRange();
    tempo.move(512);
    tempo.frame(playing, 150, false, false);
    CHECK(requests == 2);
}

TEST_CASE("DJS-1000 waits for the internal tempo before applying the latest fader position", "[djs1000]")
{
    app::DeckTempo tempo;
    int requests = 0;
    double playing = 120.0;
    tempo.post = [&](double bpm) {
        ++requests;
        playing = bpm;
        return true;
    };
    tempo.frame(playing, 100, false, false);
    tempo.move(1023);
    REQUIRE(playing == Catch::Approx(127.2));
    tempo.frame(playing, 150, true, false);
    tempo.frame(playing, 151, false, false);
    tempo.move(0);
    tempo.nextRange();
    tempo.toggleReset();
    tempo.toggleReset();
    CHECK(requests == 1);
    SECTION("another tempo was selected while synced")
    {
        tempo.frame(130, 190, false, false);
        CHECK(playing == Catch::Approx(117.0));
    }
    SECTION("the fader's previous tempo comes back")
    {
        tempo.frame(playing, 190, false, false);
        CHECK(playing == Catch::Approx(108.0));
    }
    tempo.frame(playing, 230, false, false);
    CHECK(requests == 2);
}

TEST_CASE("DJS-1000 honors the initial fader reading after starting in SYNC", "[djs1000]")
{
    app::DeckTempo tempo;
    double playing = 120.0;
    tempo.post = [&](double bpm) { playing = bpm; return true; };
    tempo.move(1023);
    tempo.frame(playing, 1, true, false);
    tempo.frame(playing, 2, false, false);
    CHECK(playing == 120.0);
    tempo.frame(playing, 50, false, false);
    CHECK(playing == Catch::Approx(127.2));
}

TEST_CASE("DJS-1000 SYNC holds later controls in the same panel batch", "[djs1000]")
{
    app::DeckTempo tempo;
    double playing = 120.0;
    tempo.post = [&](double bpm) { playing = bpm; return true; };
    tempo.frame(playing, 100, false, false);
    tempo.holdForSync();
    tempo.move(1023);
    tempo.nextRange();
    CHECK(playing == 120.0);
    tempo.frame(playing, 200, true, false);
    CHECK(playing == 120.0);
    tempo.frame(playing, 240, false, false);
    CHECK(playing == Catch::Approx(132.0));
}
