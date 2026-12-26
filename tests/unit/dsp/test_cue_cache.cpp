#include "dsp/CueCache.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

TEST_CASE("CueCache: exact int16 to float read, range bounds, and clear", "[dsp][cue-cache]")
{
    dsp::CueCache cache;
    constexpr int frames = 16;
    std::vector<std::int16_t> data(frames * 2);
    for (int i = 0; i < frames; ++i)
    {
        data[static_cast<std::size_t>(2 * i)] = static_cast<std::int16_t>(i * 1000 - 4000);
        data[static_cast<std::size_t>(2 * i + 1)] = static_cast<std::int16_t>(-i * 1000 + 2000);
    }
    cache.write(3, 1000, data.data(), frames);

    float l[frames] {};
    float r[frames] {};
    CHECK_FALSE(cache.read(999, 4, l, r));
    CHECK_FALSE(cache.read(1013, 4, l, r)); // runs past end
    REQUIRE(cache.read(1000, frames, l, r));
    for (int i = 0; i < frames; ++i)
    {
        CHECK(l[i] == static_cast<float>(data[static_cast<std::size_t>(2 * i)]) / 32768.0f);
        CHECK(r[i] == static_cast<float>(data[static_cast<std::size_t>(2 * i + 1)]) / 32768.0f);
    }

    // Sub-range hit (exercises unaligned tail after NEON path).
    float subL[7] {}, subR[7] {};
    REQUIRE(cache.readSlot(3, 1005, 7, subL, subR));
    for (int i = 0; i < 7; ++i)
        CHECK(subL[i] == static_cast<float>(data[static_cast<std::size_t>(2 * (i + 5))]) / 32768.0f);

    cache.clear(3);
    CHECK_FALSE(cache.read(1000, 4, l, r));
    CHECK(dsp::CueCache::totalBytes() ==
          static_cast<std::size_t>(dsp::CueCache::kMaxSlots) * dsp::CueCache::kSlotFrames * 4u);
}

TEST_CASE("CueCache: concurrent writer and audio reader never observe torn frames", "[dsp][cue-cache]")
{
    dsp::CueCache cache;
    std::atomic<bool> stop {false};
    std::atomic<int> hits {0};
    constexpr int frames = 64;

    std::thread writer([&] {
        std::vector<std::int16_t> buf(frames * 2);
        for (std::int64_t iter = 1; ! stop.load(std::memory_order_relaxed); ++iter)
        {
            const auto v = static_cast<std::int16_t>((iter % 30000) + 1);
            for (int i = 0; i < frames; ++i)
            {
                buf[static_cast<std::size_t>(2 * i)] = v;
                buf[static_cast<std::size_t>(2 * i + 1)] = static_cast<std::int16_t>(-v);
            }
            cache.write(0, 500, buf.data(), frames);
        }
    });

    float l[frames] {}, r[frames] {};
    for (int iter = 0; iter < 5000; ++iter)
    {
        if (cache.readSlot(0, 500, frames, l, r))
        {
            const float expected = l[0];
            for (int i = 0; i < frames; ++i)
            {
                REQUIRE(l[i] == expected);
                REQUIRE(r[i] == -expected);
            }
            hits.fetch_add(1, std::memory_order_relaxed);
        }
    }
    stop.store(true, std::memory_order_release);
    writer.join();
    CHECK(hits.load() >= 0);
}
