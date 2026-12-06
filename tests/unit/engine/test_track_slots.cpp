// Step 9 with the fork-join (engine/mix/TrackSlot + engine/parallel/ForkJoin, plan §7.3): sixteen sample tracks
// rendered with a helper thread give the bit-identical buses, track blocks and active mask of the single-threaded
// render (dsp_threads = 1 ≡ dsp_threads = 0), for the default and a custom partition; without a helper the fork-join
// runs both parts itself; a stopped helper hands its part back.
#include "NoteRig.h"

#include "engine/mix/TrackSlot.h"
#include "engine/mix/Xfader.h"
#include "engine/parallel/ForkJoin.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>

using engine::mix::TrackSlots;
using engine::parallel::ForkJoin;
using notetest::Rig;

namespace
{
std::vector<float> noise(int frames, std::uint32_t seed)
{
    std::vector<float> v(static_cast<std::size_t>(frames));
    for (auto& x : v)
    {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        x = 0.5f * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f);
    }
    return v;
}

struct Side
{
    std::unique_ptr<Rig> rig = notetest::makeRig();
    std::unique_ptr<engine::BlockBuffers> b = std::make_unique<engine::BlockBuffers>();
    engine::mix::Hooks hooks {};
    TrackSlots slots;

    explicit Side(const voicetest::TestBuffer& buf)
    {
        slots.attach(&rig->sources, nullptr, &rig->mixer);
        for (int t = 0; t < engine::kTracks; ++t)
        {
            rig->src(t).setSample(buf.get());
            engine::mix::StripParams p;
            p.volume = static_cast<std::uint8_t>(60 + 4 * t);
            p.pan = static_cast<std::int8_t>(8 * t - 60);
            p.send = static_cast<std::uint8_t>(t % 4 == 0 ? 40 : 0);
            rig->mixer.setStrip(0, t, p, 0);
        }
    }
    void block(int index)
    {
        // The same notes on both sides: a few tracks start in every block, at different frames and velocities.
        for (int t = 0; t < engine::kTracks; ++t)
            if ((t + index) % 5 == 0)
                rig->router.push(Rig::event(t, engine::notes::NoteKind::On, (t * 7 + index) % engine::kBlockFrames,
                                            engine::notes::NoteSource::Sequencer, 40 + (t * 5) % 80));
        base::rt::ScopedRealtimeThread rt;
        rig->router.process();
        slots.process(*b, hooks);
    }
};

bool same(const void* a, const void* b, std::size_t n) { return std::memcmp(a, b, n) == 0; }
} // namespace

TEST_CASE("forkjoin.tracks: a helper thread renders bit-identically to one thread", "[engine][forkjoin]")
{
    voicetest::TestBuffer buf(noise(200000, 0x9E3779B9u), noise(200000, 0x7F4A7C15u));
    Side one(buf), two(buf);
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    two.slots.setForkJoin(&fj);

    for (int block = 0; block < 200; ++block)
    {
        if (block == 100)
            two.slots.setHelperTracks(0b1010'0110'1001'0101u); // an uneven partition
        one.block(block);
        two.block(block);
        INFO("block " << block);
        REQUIRE(one.b->activeTracks == two.b->activeTracks);
        REQUIRE(same(&one.b->mainBus, &two.b->mainBus, sizeof one.b->mainBus));
        REQUIRE(one.rig->mixer.sendBusUsed() == two.rig->mixer.sendBusUsed());
        if (one.rig->mixer.sendBusUsed())
            REQUIRE(same(&one.b->sendBus, &two.b->sendBus, sizeof one.b->sendBus));
        for (int t = 0; t < engine::kTracks; ++t)
            if (((one.b->activeTracks >> t) & 1u) != 0)
                REQUIRE(same(&one.b->track[static_cast<std::size_t>(t)], &two.b->track[static_cast<std::size_t>(t)],
                             sizeof(engine::StereoBlock)));
    }
    CHECK(one.b->activeTracks != 0);
    CHECK(fj.forks() == 200);

    fj.stop();
    helper.join();
    CHECK_FALSE(fj.hasWorker());
    // Stopped: both parts run on the caller.
    one.block(200);
    two.block(200);
    CHECK(same(&one.b->mainBus, &two.b->mainBus, sizeof one.b->mainBus));
    CHECK(fj.forks() == 200);
}

TEST_CASE("tracks: taken in pairs through the crossfader's high-pass, the output is the one-at-a-time bits",
          "[engine][forkjoin][xfader]")
{
    // Three renders of the same notes with the crossfader's high-passes on: one track at a time (the reference), in
    // pairs on one thread, and in pairs with a helper thread and the adaptive split (its timed track goes alone).
    voicetest::TestBuffer buf(noise(200000, 0x9E3779B9u), noise(200000, 0x7F4A7C15u));
    Side alone(buf), paired(buf), split(buf);
    engine::mix::Xfader xf[3];
    Side* sides[3] = {&alone, &paired, &split};
    for (int i = 0; i < 3; ++i)
    {
        xf[i].prepare(44100.0);
        sides[i]->hooks.xfader = &xf[i];
    }
    alone.slots.setPairTracks(false);
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    split.slots.setForkJoin(&fj);
    split.slots.setHelperSplit(TrackSlots::HelperSplit::Adaptive);

    engine::BlockContext ctx;
    const auto field = [&](engine::mix::XfField f, float v)
    {
        for (auto& x : xf)
            x.onField(f, v);
    };
    bool sounded = false;
    for (int block = 0; block < 400; ++block)
    {
        using engine::mix::XfField;
        if (block == 20)
            field(XfField::Engage, 1.0f);
        if (block == 40)
            field(XfField::HpA, 55.0f); // group A filtered, B not: pairs form among tracks 1–8 only
        if (block == 120)
            field(XfField::HpB, 30.0f); // both
        if (block == 200)
            for (auto& x : xf)
                x.setGroups(0, 0, 0b0110'1001'1100'0101u); // the groups interleaved
        if (block == 260)
            field(XfField::HpA, 0.0f); // B only
        if (block == 320)
            field(XfField::ResB, 80.0f);
        if (block > 20 && block % 9 == 0)
            field(XfField::Pos, static_cast<float>(block % 100) / 99.0f);
        // Strips that move: a level, pan or send ramp on one track, a mute going on or off on another, so the two
        // tracks of a pair differ in what they carry from their first half to their second (ramps, mute).
        if (block % 2 == 0)
        {
            const int t = (block * 5 + 3) % engine::kTracks;
            engine::mix::StripParams p;
            p.volume = static_cast<std::uint8_t>(40 + (block * 7) % 80);
            p.pan = static_cast<std::int8_t>((block * 13) % 120 - 60);
            p.send = static_cast<std::uint8_t>(block % 3 == 0 ? 30 + block % 50 : 0);
            p.mute = block % 8 == 4;
            for (Side* side : sides)
                side->rig->mixer.setStrip(0, t, p, (block * 11) % engine::kBlockFrames);
        }
        for (auto& x : xf)
            x.beginBlock(0, 0, ctx, 4.0);
        alone.block(block);
        paired.block(block);
        split.slots.wakeHelper();
        split.block(block);
        INFO("block " << block);
        for (Side* side : {&paired, &split})
        {
            REQUIRE(alone.b->activeTracks == side->b->activeTracks);
            REQUIRE(same(&alone.b->mainBus, &side->b->mainBus, sizeof alone.b->mainBus));
            REQUIRE(alone.rig->mixer.sendBusUsed() == side->rig->mixer.sendBusUsed());
            if (alone.rig->mixer.sendBusUsed())
                REQUIRE(same(&alone.b->sendBus, &side->b->sendBus, sizeof alone.b->sendBus));
            REQUIRE(alone.rig->mixer.stripOutputMask() == side->rig->mixer.stripOutputMask());
            for (int t = 0; t < engine::kTracks; ++t)
                if (((alone.b->activeTracks >> t) & 1u) != 0)
                    REQUIRE(same(&alone.b->track[static_cast<std::size_t>(t)],
                                 &side->b->track[static_cast<std::size_t>(t)], sizeof(engine::StereoBlock)));
        }
        sounded = sounded || (block > 40 && alone.b->activeTracks != 0);
    }
    fj.stop();
    helper.join();
    CHECK(sounded);
    CHECK(fj.forks() > 0);
}

TEST_CASE("forkjoin.run: without a helper both parts run on the caller; an empty part does not fork",
          "[engine][forkjoin]")
{
    ForkJoin fj;
    std::uint32_t seen = 0;
    auto job = [](void* ctx, std::uint32_t mask) noexcept { *static_cast<std::uint32_t*>(ctx) |= mask; };
    fj.run(job, &seen, 0x00FFu, 0xFF00u);
    CHECK(seen == 0xFFFFu);
    CHECK(fj.forks() == 0);

    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    std::atomic<std::uint32_t> got {0};
    auto job2 = [](void* ctx, std::uint32_t mask) noexcept {
        static_cast<std::atomic<std::uint32_t>*>(ctx)->fetch_or(mask);
    };
    fj.run(job2, &got, 0x000Fu, 0); // nothing for the helper
    CHECK(fj.forks() == 0);
    for (int i = 0; i < 1000; ++i)
        fj.run(job2, &got, 0x000Fu, 0x00F0u);
    CHECK(got.load() == 0x00FFu);
    CHECK(fj.forks() == 1000);
    fj.stop();
    helper.join();
}

TEST_CASE("forkjoin.stop: waking an idle helper never publishes or replays a job", "[engine][forkjoin]")
{
    // Both threads call the job (the caller with its empty part): only a call with a track counts, atomically.
    std::atomic<unsigned> calls {0};
    for (const bool render : {false, true})
    {
        for (int i = 0; i < 100; ++i)
        {
            ForkJoin fj;
            std::thread helper([&] { fj.workerLoop(); });
            while (! fj.hasWorker())
                std::this_thread::yield();
            if (render)
                fj.run([](void* ctx, std::uint32_t mask) noexcept
                       {
                           if (mask != 0)
                               static_cast<std::atomic<unsigned>*>(ctx)->fetch_add(1);
                       },
                       &calls, 0, 1u);
            fj.wake(); // Early bell, with no published work.
            fj.stop();
            helper.join();
        }
    }
    CHECK(calls.load() == 100);
}

TEST_CASE("forkjoin.wake: a wake that finds nothing to render is counted", "[engine][forkjoin]")
{
    // What the A/B reads against forks(): how often the helper was woken with no track to render yet.
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    for (int i = 0; i < 20; ++i)
    {
        fj.wake();
        std::this_thread::sleep_for(std::chrono::milliseconds(2)); // each bell is heard before the next
    }
    fj.stop();
    helper.join();
    CHECK(fj.idleWakes() >= 1);
    CHECK(fj.idleWakes() <= 21); // the 20 bells and stop()'s
    CHECK(fj.renderedTracks() == 0);
    CHECK(fj.forks() == 0);
}

TEST_CASE("forkjoin.run: caller reclaims unstarted work while the helper finishes a claimed track", "[engine][forkjoin]")
{
    struct State
    {
        std::thread::id caller = std::this_thread::get_id();
        std::atomic<bool> claimed {false}, reclaimed {false}, helperTimedOut {false};
        std::array<std::atomic<int>, 3> calls {};
    } state;

    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();

    fj.run([](void* ctx, std::uint32_t mask) noexcept
           {
               auto& s = *static_cast<State*>(ctx);
               const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
               if ((mask & 1u) != 0)
               {
                   ++s.calls[0];
                   while (! s.claimed.load() && std::chrono::steady_clock::now() < deadline)
                       std::this_thread::yield();
               }
               if ((mask & 2u) != 0)
               {
                   ++s.calls[1];
                   if (std::this_thread::get_id() != s.caller)
                   {
                       s.claimed.store(true);
                       while (! s.reclaimed.load() && std::chrono::steady_clock::now() < deadline)
                           std::this_thread::yield();
                       s.helperTimedOut.store(! s.reclaimed.load());
                   }
               }
               if ((mask & 4u) != 0)
               {
                   ++s.calls[2];
                   s.reclaimed.store(std::this_thread::get_id() == s.caller);
               }
           }, &state, 1u, 6u);
    fj.stop();
    helper.join();

    CHECK(state.claimed.load());
    CHECK(state.reclaimed.load());
    CHECK_FALSE(state.helperTimedOut.load());
    CHECK(fj.takebacks() == 1);
    CHECK(fj.renderedTracks() == 1);
    for (const auto& count : state.calls)
        CHECK(count.load() == 1);
}

TEST_CASE("forkjoin.tracks: adaptive dispatch keeps the same output across active and empty tracks", "[engine][forkjoin]")
{
    struct ProbeInstrument final : engine::sources::InstrumentSource
    {
        void push(const engine::notes::NoteEvent&) noexcept override {}
        void allNotesOff(int) noexcept override {}
        bool sounding() const noexcept override { return true; }
        bool render(const engine::BlockContext&, float*, float*) noexcept override
        {
            onCaller &= std::this_thread::get_id() == caller;
            ++calls;
            return false;
        }
        std::thread::id caller = std::this_thread::get_id();
        bool onCaller = true;
        unsigned calls = 0;
    } instrument;
    voicetest::TestBuffer buf(noise(32768, 7u), noise(32768, 13u));
    Side one(buf), two(buf);
    constexpr int kHostedTrack = engine::kTracks - 1;
    for (auto* side : {&one, &two})
        side->rig->sources.setType(kHostedTrack, engine::notes::TrackType::Plugin);
    two.rig->sources.setInstrument(kHostedTrack, &instrument, false);
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    two.slots.setForkJoin(&fj);
    two.slots.setHelperSplit(TrackSlots::HelperSplit::Adaptive);
    two.slots.setSerialTracks(0xFFu);
    bool identical = true;
    for (int block = 0; block < 128; ++block)
    {
        if (block == 64)
        {
            // Changing the track back to SAMPLE still leaves the outgoing instrument's tail on the caller.
            two.rig->sources.setInstrument(kHostedTrack, nullptr, true);
            for (auto* side : {&one, &two})
                side->rig->sources.setType(kHostedTrack, engine::notes::TrackType::Sample);
        }
        one.block(block);
        two.slots.wakeHelper();
        two.block(block);
        identical &= one.b->activeTracks == two.b->activeTracks;
        identical &= same(&one.b->mainBus, &two.b->mainBus, sizeof one.b->mainBus);
        identical &= same(&one.b->sendBus, &two.b->sendBus, sizeof one.b->sendBus);
    }
    fj.stop();
    helper.join();
    CHECK(identical);
    CHECK(instrument.onCaller);
    CHECK(instrument.calls == 128);
    CHECK(fj.forks() > 0);
}

TEST_CASE("forkjoin.tracks: a fixed partition still keeps a hosted instrument on the audio thread", "[engine][forkjoin]")
{
    struct ProbeInstrument final : engine::sources::InstrumentSource
    {
        void push(const engine::notes::NoteEvent&) noexcept override {}
        void allNotesOff(int) noexcept override {}
        bool sounding() const noexcept override { return true; }
        bool render(const engine::BlockContext&, float*, float*) noexcept override
        {
            onCaller &= std::this_thread::get_id() == caller;
            ++calls;
            return false;
        }
        std::thread::id caller = std::this_thread::get_id();
        bool onCaller = true;
        unsigned calls = 0;
    } instrument;
    voicetest::TestBuffer buf(noise(32768, 5u), noise(32768, 11u));
    Side one(buf), two(buf);
    constexpr int kHostedTrack = engine::kTracks - 1; // in the default helper partition (tracks 9-16)
    REQUIRE(((TrackSlots::kDefaultHelperTracks >> kHostedTrack) & 1u) != 0);
    for (auto* side : {&one, &two})
        side->rig->sources.setType(kHostedTrack, engine::notes::TrackType::Plugin);
    two.rig->sources.setInstrument(kHostedTrack, &instrument, false);
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    two.slots.setForkJoin(&fj);
    bool identical = true;
    for (int block = 0; block < 64; ++block)
    {
        one.block(block);
        two.block(block);
        identical &= one.b->activeTracks == two.b->activeTracks;
        identical &= same(&one.b->mainBus, &two.b->mainBus, sizeof one.b->mainBus);
    }
    fj.stop();
    helper.join();
    CHECK(identical);
    CHECK(instrument.onCaller);
    CHECK(instrument.calls == 64);
    CHECK(fj.forks() == 64); // the other helper tracks still went to the helper
}
