// The ring a DECK track's song is streamed through (dsp/SongWindow.h): what the reader holds stays, what it asks for
// comes back at the right place, and a real reader and streamer on two threads never see a wrong frame.
#include "dsp/SongWindow.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

namespace
{
// Frame f of the test song: its own number in both channels (15 bits, so that it stays positive).
std::int16_t valueOf(std::int64_t f) { return static_cast<std::int16_t>(f % 32749); }

std::vector<std::int16_t> song(std::int64_t first, std::int64_t n)
{
    std::vector<std::int16_t> v;
    for (std::int64_t f = first; f < first + n; ++f)
    {
        v.push_back(valueOf(f));
        v.push_back(static_cast<std::int16_t>(-valueOf(f)));
    }
    return v;
}

bool holds(const dsp::SongWindow& w, std::int64_t first, int n)
{
    std::vector<float> l(static_cast<std::size_t>(n)), r(static_cast<std::size_t>(n));
    w.read(first, n, l.data(), r.data());
    for (int i = 0; i < n; ++i)
    {
        const auto want = first + i < 0 ? 0.0f : static_cast<float>(valueOf(first + i)) / 32768.0f;
        if (l[static_cast<std::size_t>(i)] != want || r[static_cast<std::size_t>(i)] != -want)
            return false;
    }
    return true;
}
} // namespace

TEST_CASE("song window: frames come back at their place, across the ring's seam", "[dsp][deck]")
{
    dsp::SongWindow w(8);
    REQUIRE(w.capacity() == 256);
    for (std::int64_t f = 0; f < 1000; f += 100)
    {
        REQUIRE(w.append(song(f, 100).data(), 100));
        CHECK(w.end() == f + 100);
        CHECK(holds(w, f, 100));
        CHECK(w.hold(f + 100));
    }
    CHECK(holds(w, 1000 - 256, 256));
    CHECK_FALSE(w.hold(1000 - 257)); // dropped
    CHECK(w.hold(1000 - 256));
    CHECK_FALSE(w.finished());
    w.finish();
    CHECK(w.finished());
}

TEST_CASE("song window: silence before the song's start", "[dsp][deck]")
{
    dsp::SongWindow w(8);
    REQUIRE(w.append(song(0, 50).data(), 50));
    CHECK(holds(w, -7, 20));
    CHECK(holds(w, -30, 20));
}

TEST_CASE("song window: a frame the reader holds is not written over", "[dsp][deck]")
{
    dsp::SongWindow w(8);
    REQUIRE(w.append(song(0, 200).data(), 200));
    REQUIRE(w.hold(20));
    CHECK(w.ahead() == 180);
    CHECK_FALSE(w.append(song(200, 100).data(), 100)); // would need frames 20 … 43
    CHECK(w.end() == 200);
    CHECK(holds(w, 20, 180));
    REQUIRE(w.append(song(200, 76).data(), 76)); // exactly up to them
    CHECK(holds(w, 20, 256));
    REQUIRE(w.hold(120));
    REQUIRE(w.append(song(276, 100).data(), 100));
    CHECK(holds(w, 120, 256));
}

TEST_CASE("song window: another place starts the ring again; the last request counts", "[dsp][deck]")
{
    dsp::SongWindow w(8);
    std::int64_t frame = -1;
    std::uint32_t serial = 0;
    CHECK_FALSE(w.asked(frame, serial));
    REQUIRE(w.append(song(0, 100).data(), 100));
    w.finish();
    w.want(5000);
    CHECK_FALSE(w.ready());
    REQUIRE(w.asked(frame, serial));
    CHECK(frame == 5000);
    w.want(9000); // before the answer
    w.restart(frame, serial);
    CHECK_FALSE(w.ready());
    REQUIRE(w.asked(frame, serial));
    CHECK(frame == 9000);
    w.restart(frame, serial);
    CHECK(w.ready());
    CHECK_FALSE(w.asked(frame, serial));
    CHECK_FALSE(w.finished());
    CHECK(w.end() == 9000);
    REQUIRE(w.append(song(9000, 64).data(), 64));
    CHECK(w.hold(9000));
    CHECK_FALSE(w.hold(8999));
    CHECK(holds(w, 9000, 64));
}

TEST_CASE("song window: a reader and a streamer on two threads agree on every frame", "[dsp][deck][threads]")
{
    dsp::SongWindow w(12);
    std::atomic<bool> stop {false};
    std::thread streamer([&] {
        std::int64_t at = 0;
        while (! stop.load(std::memory_order_relaxed))
        {
            std::int64_t frame = 0;
            std::uint32_t serial = 0;
            if (w.asked(frame, serial))
            {
                at = frame;
                w.restart(frame, serial);
            }
            if (w.ahead() < 3000 && w.append(song(at, 512).data(), 512))
                at += 512;
            else
                std::this_thread::yield();
        }
    });
    // The reader plays 64 frames at a time, and jumps now and then: back inside the ring, or far away.
    std::int64_t at = 0;
    int wrong = 0, blocks = 0, near = 0, far = 0;
    std::uint32_t seed = 1;
    w.want(0);
    while (blocks < 20000)
    {
        if (! w.ready() || w.end() < at + 64)
        {
            std::this_thread::yield();
            continue;
        }
        if (! w.hold(at))
        {
            w.want(at);
            continue;
        }
        wrong += holds(w, at, 64) ? 0 : 1;
        at += 64;
        ++blocks;
        seed = (seed * 1103515245u + 12345u) & 0x7fffffffu;
        const auto draw = seed >> 8;
        if (draw % 40 == 0 && at > 900)
        {
            at -= 900;
            ++near;
            if (! w.hold(at)) // gone already: ask for it
                w.want(at);
        }
        else if (draw % 397 == 0)
        {
            at = draw % 1000000;
            ++far;
            w.want(at);
        }
    }
    stop = true;
    streamer.join();
    CHECK(wrong == 0);
    CHECK(near > 0);
    CHECK(far > 0);
}
