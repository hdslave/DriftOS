// audio/bridge/MirroredRing: contiguous windows across the wrap, the writer's room bounded by what the reader still
// needs, commit stamps and the burst statistics, and a two-thread run that sees every frame in order.
#include "audio/bridge/MirroredRing.h"
#include "base/rt/RealtimeContract.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <thread>
#include <vector>

using audio::bridge::MirroredRing;

TEST_CASE("ring: windows are contiguous across the wrap", "[audio][ring]")
{
    MirroredRing r;
    r.allocate(2, 100); // rounded up to 128
    REQUIRE(r.capacity() == 128);
    std::vector<float> a(50), b(50);
    std::uint64_t base = 0;
    float next = 0.0f;
    for (int round = 0; round < 10; ++round)
    {
        for (int i = 0; i < 50; ++i)
        {
            a[static_cast<std::size_t>(i)] = next + static_cast<float>(i);
            b[static_cast<std::size_t>(i)] = -(next + static_cast<float>(i));
        }
        REQUIRE(r.writable() >= 50);
        r.write(0, a.data(), 50);
        r.write(1, b.data(), 50);
        r.commit(50, 2000000 * (round + 1));
        next += 50.0f;
        // Read everything from base as one window.
        const auto w = r.written();
        const float* pa = r.at(0, base);
        const float* pb = r.at(1, base);
        for (std::uint64_t i = 0; i < w - base; ++i)
        {
            CHECK(pa[i] == static_cast<float>(base + i));
            CHECK(pb[i] == -static_cast<float>(base + i));
        }
        base = w - 10; // keep 10 frames of history
        r.release(base);
    }
    CHECK(r.lastCommitNs() == 20000000);
    CHECK(r.maxCommit() == 50);
    CHECK(r.commits() == 10);
    // Commits less than 1 ms apart are one burst (a device thread reading three periods at once).
    r.clearMaxCommit();
    for (int i = 0; i < 3; ++i)
    {
        r.release(r.written());
        r.write(0, a.data(), 20);
        r.write(1, b.data(), 20);
        r.commit(20, 50000000 + 1000 * i);
    }
    CHECK(r.maxCommit() == 60);
}

TEST_CASE("ring: the writer's room is what the reader released", "[audio][ring]")
{
    MirroredRing r;
    r.allocate(1, 64);
    std::vector<float> x(64, 1.0f);
    CHECK(r.writable() == 64);
    r.write(0, x.data(), 40);
    r.commit(40, 0);
    CHECK(r.writable() == 24);
    r.release(30);
    CHECK(r.writable() == 54);
    // A ramp writes g0 → g1, the last sample at g1; null source = silence.
    r.writeRamp(0, x.data(), 4, 0.0f, 1.0f);
    r.commit(4, 0);
    const float* p = r.at(0, 40);
    CHECK(p[0] == Catch::Approx(0.25f));
    CHECK(p[3] == Catch::Approx(1.0f));
    r.writeRamp(0, nullptr, 2, 1.0f, 1.0f);
    r.commit(2, 0);
    CHECK(r.at(0, 44)[0] == 0.0f);
}

TEST_CASE("ring: one writer and one reader thread see every frame in order", "[audio][ring][threads]")
{
    MirroredRing r;
    r.allocate(1, 256);
    constexpr int kTotal = 200000;
    std::atomic<bool> bad {false};
    std::thread writer([&] {
        base::rt::ScopedRealtimeThread rt;
        float chunk[37];
        int sent = 0;
        while (sent < kTotal)
        {
            const int n = std::min({37, kTotal - sent, r.writable()});
            if (n <= 0)
            {
                std::this_thread::yield();
                continue;
            }
            for (int i = 0; i < n; ++i)
                chunk[i] = static_cast<float>(sent + i);
            r.write(0, chunk, n);
            r.commit(n, 0);
            sent += n;
        }
    });
    {
        base::rt::ScopedRealtimeThread rt;
        std::uint64_t base = 0;
        while (base < kTotal)
        {
            const auto w = r.written();
            const float* p = r.at(0, base);
            for (std::uint64_t i = 0; i < w - base; ++i)
                if (p[i] != static_cast<float>(base + i))
                    bad = true;
            base = w;
            // The contract: release base minus the history at() keeps before it, so the unread frames never exceed
            // the contiguous window (capacity - kHistory).
            r.release(base - std::min<std::uint64_t>(base, MirroredRing::kHistory));
        }
    }
    writer.join();
    CHECK_FALSE(bad.load());
}

TEST_CASE("ring: the history before a position is readable at the wrap", "[audio][ring]")
{
    MirroredRing r;
    r.allocate(1, 64);
    std::vector<float> x(64);
    for (int i = 0; i < 64; ++i)
        x[static_cast<std::size_t>(i)] = static_cast<float>(i);
    r.write(0, x.data(), 64);
    r.commit(64, 0);
    r.release(64);
    r.write(0, x.data(), 3); // frames 64, 65, 66 = 0, 1, 2
    r.commit(3, 0);
    const float* p = r.at(0, 65); // frame 65 sits at ring index 1: its history wraps
    for (int k = -MirroredRing::kHistory + 1; k <= 1; ++k)
        CHECK(p[k] == static_cast<float>(65 + k < 64 ? 65 + k : 65 + k - 64)); // frame 65 + k
}

TEST_CASE("ring: skipped frames are counted with their stamp", "[audio][ring]")
{
    MirroredRing ring;
    ring.allocate(1, 64);
    const float x[16] = {};
    ring.write(0, x, 16);
    ring.commit(16, 1000);
    ring.skip(32, 5000000);
    std::int64_t stamp = 0;
    std::uint64_t skipped = 0;
    CHECK(ring.snapshot(stamp, &skipped) == 16);
    CHECK(stamp == 5000000);
    CHECK(skipped == 32);
    ring.reset();
    CHECK(ring.snapshot(stamp, &skipped) == 0);
    CHECK(skipped == 0);
}

TEST_CASE("ring: a scaled write is src × (gain × scale) in both copies, across the wrap", "[audio][ring]")
{
    // Chunks of every length mod 4 land at every offset to the wrap: the 4-wide body, the scalar tail and the split
    // at the wrap all run. Every frame is then read through every window that reaches it, so both of its copies count.
    MirroredRing r;
    r.allocate(2, 64);
    constexpr int kChunks[] = {1, 3, 4, 5, 7, 13, 31, 2, 30, 9, 32, 6, 11, 29, 17, 3};
    const float scale[2] = {0.70710678f, -1.25f};
    std::vector<float> want[2];
    std::vector<float> src(32), gain(32);
    std::uint64_t written = 0;
    int bad = 0, reads = 0;
    for (int round = 0; round < 3; ++round)
        for (const int n : kChunks)
        {
            REQUIRE(r.writable() >= n);
            for (int c = 0; c < 2; ++c)
            {
                for (std::size_t i = 0; i < static_cast<std::size_t>(n); ++i)
                {
                    const auto f = static_cast<float>(written + i);
                    src[i] = (c == 0 ? 0.37f : -0.29f) * f + 0.125f;
                    gain[i] = 1.0f / (1.0f + 0.03f * f);
                    want[c].push_back(src[i] * (gain[i] * scale[c]));
                }
                r.writeScaled(c, src.data(), gain.data(), scale[c], n);
            }
            r.commit(n, 0);
            written += static_cast<std::uint64_t>(n);
            const std::int64_t end = static_cast<std::int64_t>(written);
            const std::int64_t oldest = std::max<std::int64_t>(0, end - MirroredRing::kHistory);
            for (std::int64_t p = oldest; p <= end; ++p)
                for (int c = 0; c < 2; ++c)
                {
                    const float* w = r.at(c, static_cast<std::uint64_t>(p));
                    for (std::int64_t k = std::max<std::int64_t>(-MirroredRing::kHistory, oldest - p); k < end - p; ++k)
                    {
                        bad += w[k] != want[c][static_cast<std::size_t>(p + k)];
                        ++reads;
                    }
                }
            r.release(static_cast<std::uint64_t>(oldest));
        }
    CHECK(reads > 10000);
    CHECK(bad == 0);
}

TEST_CASE("ring: a scaled write changes only its n frames, split at the wrap in every alignment", "[audio][ring]")
{
    // Each write is compared with the whole plane (both copies) before it: frames outside the n written keep their
    // bits. Run lengths 1–20 from every offset: the split at the wrap with each of its two runs at every length mod 4.
    MirroredRing r;
    r.allocate(1, 64);
    const int cap = r.capacity();
    REQUIRE(cap == 64);
    const float* plane = r.at(0, MirroredRing::kHistory) - MirroredRing::kHistory; // both copies, 2 × cap
    std::vector<float> src(20), gain(20), before(static_cast<std::size_t>(2 * cap));
    std::uint64_t written = 0;
    std::uint32_t lcg = 1;
    bool split[4][4] = {};
    int bad = 0, writes = 0;
    for (; writes < 4000; ++writes)
    {
        lcg = lcg * 1664525u + 1013904223u;
        const int n = 1 + static_cast<int>((lcg >> 16) % 20);
        const int at = static_cast<int>(written % static_cast<std::uint64_t>(cap));
        if (at + n > cap)
            split[(cap - at) % 4][(at + n - cap) % 4] = true;
        for (int i = 0; i < n; ++i)
        {
            src[static_cast<std::size_t>(i)] = static_cast<float>(writes) + 0.001f * static_cast<float>(i + 1);
            gain[static_cast<std::size_t>(i)] = 0.5f + 0.01f * static_cast<float>(i);
        }
        std::copy(plane, plane + 2 * cap, before.begin());
        const bool flat = writes % 2 == 0;
        r.writeScaled(0, src.data(), flat ? nullptr : gain.data(), 1.5f, n);
        for (int j = 0; j < 2 * cap; ++j)
        {
            const int frame = j % cap, k = (frame - at + cap) % cap; // k: this slot's index in the write, if < n
            float want = before[static_cast<std::size_t>(j)];
            if (k < n)
            {
                const auto i = static_cast<std::size_t>(k);
                want = src[i] * ((flat ? 1.0f : gain[i]) * 1.5f);
            }
            bad += std::bit_cast<std::uint32_t>(plane[j]) != std::bit_cast<std::uint32_t>(want);
        }
        r.commit(n, 0);
        written += static_cast<std::uint64_t>(n);
        r.release(written);
    }
    int alignments = 0;
    for (const auto& row : split)
        for (const bool seen : row)
            alignments += seen ? 1 : 0;
    CHECK(alignments == 16);
    CHECK(bad == 0);
}
