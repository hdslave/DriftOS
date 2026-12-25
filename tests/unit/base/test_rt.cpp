#include "base/os/Memory.h"
#include "base/rt/MpscQueue.h"
#include "base/rt/ObjectSwap.h"
#include "base/rt/RealtimeContract.h"
#include "base/rt/SeqLock.h"
#include "base/rt/SequenceSignal.h"
#include "base/rt/SpscQueue.h"
#include "base/rt/TripleBuffer.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <limits>
#include <thread>
#include <vector>

using namespace base::rt;

TEST_CASE("SpscQueue: FIFO order across threads, bounded")
{
    SpscQueue<std::uint32_t, 64> q;
    constexpr std::uint32_t kCount = 200'000;
    std::thread producer([&] {
        for (std::uint32_t i = 0; i < kCount;)
            if (q.push(i))
                ++i;
    });
    std::uint32_t next = 0, v = 0;
    while (next < kCount)
        if (q.pop(v))
        {
            REQUIRE(v == next);
            ++next;
        }
    producer.join();
    REQUIRE_FALSE(q.pop(v));
}

TEST_CASE("SpscQueue: full queue refuses")
{
    SpscQueue<int, 4> q;
    for (int i = 0; i < 4; ++i)
        REQUIRE(q.push(i));
    REQUIRE_FALSE(q.push(9));
    REQUIRE(q.sizeApprox() == 4);
}

TEST_CASE("MpscQueue: every item from every producer arrives once")
{
    MpscQueue<std::uint32_t, 256> q;
    constexpr int kProducers = 4;
    constexpr std::uint32_t kEach = 50'000;
    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p)
        producers.emplace_back([&, p] {
            for (std::uint32_t i = 0; i < kEach;)
                if (q.push(static_cast<std::uint32_t>(p) << 24 | i))
                    ++i;
        });
    std::vector<std::uint32_t> nextOf(kProducers, 0);
    std::uint32_t received = 0, v = 0;
    while (received < kProducers * kEach)
        if (q.pop(v))
        {
            const auto p = v >> 24;
            REQUIRE((v & 0xFFFFFF) == nextOf[p]); // per-producer order is kept
            ++nextOf[p];
            ++received;
        }
    for (auto& t : producers)
        t.join();
}

TEST_CASE("TripleBuffer: reader sees a complete, newest snapshot")
{
    struct Snap
    {
        std::uint64_t a = 0, b = 0;
    };
    TripleBuffer<Snap> tb;
    std::atomic<bool> done {false};
    std::thread writer([&] {
        for (std::uint64_t i = 1; i <= 100'000; ++i)
        {
            Snap& s = tb.write();
            s.a = i;
            s.b = i * 3;
            tb.publish();
        }
        done = true;
    });
    std::uint64_t last = 0;
    while (! done || tb.fresh())
    {
        const Snap& s = tb.read();
        REQUIRE(s.b == s.a * 3);
        REQUIRE(s.a >= last);
        last = s.a;
    }
    writer.join();
    REQUIRE(tb.read().a == 100'000);
}

namespace
{
struct Counted
{
    static inline std::atomic<int> alive {0};
    int value;
    explicit Counted(int v) : value(v) { ++alive; }
    ~Counted() { --alive; }
};
} // namespace

TEST_CASE("ObjectSwap: takes the newest offer, frees retired objects after the grace period")
{
    Counted::alive = 0;
    {
        ObjectSwap<Counted> swap(std::make_unique<Counted>(1));
        REQUIRE(swap.current()->value == 1);
        swap.offer(std::make_unique<Counted>(2));
        swap.offer(std::make_unique<Counted>(3)); // replaces 2 before the audio thread saw it
        REQUIRE(Counted::alive == 2);
        REQUIRE(swap.update(10)->value == 3);
        REQUIRE(swap.generation() == 1);
        REQUIRE(swap.collect(11) == 0); // 1 retired at block 10: still within the grace period
        REQUIRE(Counted::alive == 2);
        REQUIRE(swap.collect(12) == 1);
        REQUIRE(Counted::alive == 1);
        REQUIRE(swap.update(13)->value == 3); // nothing offered: unchanged
    }
    REQUIRE(Counted::alive == 0);
}

TEST_CASE("SeqLock: readers never see a torn value")
{
    struct Anchor
    {
        std::int64_t frame, ns, check;
    };
    SeqLock<Anchor> lock(Anchor {0, 0, 0});
    std::atomic<bool> done {false};
    std::thread writer([&] {
        for (std::int64_t i = 1; i < 200'000; ++i)
            lock.store({i, i * 7, i * 7 - i});
        done = true;
    });
    while (! done)
    {
        const Anchor a = lock.load();
        REQUIRE(a.ns == a.frame * 7);
        REQUIRE(a.check == a.ns - a.frame);
    }
    writer.join();
}

TEST_CASE("SequenceSignal: ping-pong between two threads with spin then sleep")
{
    SequenceSignal posted, done;
    constexpr std::uint32_t kRounds = 5'000;
    std::atomic<int> helperFailures {0}; // Catch2 assertions are not thread-safe: count on the helper, check here
    std::thread helper([&] {
        for (std::uint32_t r = 1; r <= kRounds; ++r)
        {
            if (! posted.waitFor(r, r % 2 == 0 ? 0 : 20'000))
                ++helperFailures;
            done.advance();
        }
    });
    for (std::uint32_t r = 1; r <= kRounds; ++r)
    {
        posted.advance();
        REQUIRE(done.waitFor(r, r % 3 == 0 ? 0 : 20'000));
    }
    helper.join();
    REQUIRE(helperFailures == 0);
    REQUIRE(done.value() == kRounds);
}

TEST_CASE("SequenceSignal: timeout")
{
    SequenceSignal s;
    REQUIRE_FALSE(s.waitFor(1, 0, 2'000'000));
    s.advance();
    REQUIRE(s.waitFor(1, 0, 0));
}

TEST_CASE("Realtime contract: allocations on a marked thread are seen")
{
    if (! APP_RT_CHECKS)
        SKIP("built without APP_RT_CHECKS");
    setAbortOnViolation(false);
    const auto before = violationCount();
    {
        ScopedRealtimeThread rt;
        auto* p = new int(3); // a deliberate violation
        delete p;
    }
    REQUIRE(violationCount() >= before + 2);
    {
        ScopedRealtimeThread rt;
        ScopedAllowAllocation allow;
        auto* p = new int(4);
        delete p;
    }
    REQUIRE(violationCount() >= before + 2);
    setAbortOnViolation(true);
}

TEST_CASE("os.memory: lockModuleMemory rejects null and non-module addresses safely", "[base][os]")
{
    CHECK_FALSE(base::os::currentMemoryLocked());
    CHECK_FALSE(base::os::lockModuleMemory(nullptr));
    int stackVar = 0;
    CHECK_FALSE(base::os::lockModuleMemory(&stackVar));
}

TEST_CASE("MpscQueue: neighboring sequence numbers across both counter boundaries", "[queue]")
{
    constexpr std::size_t lastPositive = std::numeric_limits<std::ptrdiff_t>::max();
    constexpr std::size_t last = std::numeric_limits<std::size_t>::max();
    using base::rt::detail::sequenceDistance;
    STATIC_REQUIRE(sequenceDistance(lastPositive, lastPositive + 1) == -1);
    STATIC_REQUIRE(sequenceDistance(lastPositive + 1, lastPositive) == 1);
    STATIC_REQUIRE(sequenceDistance(last, 0) == -1);
    STATIC_REQUIRE(sequenceDistance(0, last) == 1);
}

TEST_CASE("SpscQueue: fill in place skips a full queue and preserves FIFO across wrap")
{
    SpscQueue<int, 2> q;
    int calls = 0;
    const auto fill = [&](int& slot) noexcept { slot = ++calls; };
    REQUIRE(q.push(7));
    REQUIRE(q.pushWith(fill));
    REQUIRE_FALSE(q.pushWith(fill));
    REQUIRE(calls == 1);
    int value = 0;
    REQUIRE(q.pop(value));
    REQUIRE(value == 7);
    REQUIRE(q.pushWith(fill));
    REQUIRE(q.pop(value));
    REQUIRE(value == 1);
    REQUIRE(q.pop(value));
    REQUIRE(value == 2);
    REQUIRE_FALSE(q.pop(value));
}

TEST_CASE("SeqLock: publishing a prefix retains the last complete suffix", "[base][seqlock]")
{
    using Value = std::array<std::uintptr_t, 5>;
    const Value initial {1, 2, 3, 4, 5}, next {6, 7, 8, 9, 10};
    SeqLock<Value> lock(initial);
    lock.storePrefix<2 * sizeof(std::uintptr_t)>(next);
    const Value expected {6, 7, 3, 4, 5};
    CHECK(lock.load() == expected);
    lock.store(next);
    CHECK(lock.load() == next);
}

TEST_CASE("SeqLock: one field is read as it lies in the value", "[base][seqlock]")
{
    struct Mixed
    {
        std::uint64_t count = 0;
        float level = 0;
        bool on = false;
        std::uint8_t scene = 0;
        double at = 0;
        std::uint8_t last = 0;
    };
    SeqLock<Mixed> lock;
    lock.store({.count = 0x1122334455667788ull, .level = 0.25f, .on = true, .scene = 9, .at = -3.5, .last = 7});
    CHECK(lock.loadField<offsetof(Mixed, count), std::uint64_t>() == 0x1122334455667788ull);
    CHECK(lock.loadField<offsetof(Mixed, level), float>() == 0.25f);
    CHECK(lock.loadField<offsetof(Mixed, on), bool>());
    CHECK(lock.loadField<offsetof(Mixed, scene), std::uint8_t>() == 9);
    CHECK(lock.loadField<offsetof(Mixed, at), double>() == -3.5);
    CHECK(lock.loadField<offsetof(Mixed, last), std::uint8_t>() == 7);
    Mixed into;
    lock.load(into);
    CHECK(into.count == 0x1122334455667788ull);
    CHECK(into.at == -3.5);
    CHECK(into.last == 7);
}

TEST_CASE("SeqLock: grouped writes preserve a partial last word and an unaligned source", "[base][seqlock]")
{
    constexpr auto prefix = 5 * sizeof(std::uintptr_t);
    using Packet = std::array<unsigned char, prefix + 3>;
    struct alignas(std::uintptr_t) Bytes
    {
        unsigned char pad;
        Packet data;
    };
    Bytes first {}, next {};
    first.data.fill(0x5a);
    next.data.fill(0xc3);
    SeqLock<Packet> lock(first.data);
    CHECK(lock.load() == first.data);
    lock.storePrefix<prefix>(next.data);
    auto expected = next.data;
    for (std::size_t i = prefix; i < expected.size(); ++i)
        expected[i] = first.data[i];
    CHECK(lock.load() == expected);
    lock.store(next.data);
    CHECK(lock.load() == next.data);
}
