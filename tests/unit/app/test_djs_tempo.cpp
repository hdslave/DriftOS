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
