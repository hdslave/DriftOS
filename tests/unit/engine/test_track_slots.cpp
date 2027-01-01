// Step 9 with the fork-join (engine/mix/TrackSlot + engine/parallel/ForkJoin, plan §7.3): sixteen sample tracks
// rendered with a helper thread give the bit-identical buses, track blocks and active mask of the single-threaded
// render (dsp_threads = 1 ≡ dsp_threads = 0), for the default and a custom partition; without a helper the fork-join
// runs both parts itself; a stopped helper hands its part back. Under the adaptive split the plug-ins of one binary
// render on one thread, a unit worth moving renders on the helper, and the other busy tracks go to whichever thread
// is free (ForkJoin::share).
#include "NoteRig.h"

#include "engine/fx/FxSlotBank.h"
#include "engine/mix/TrackSlot.h"
#include "engine/mix/Xfader.h"
#include "engine/parallel/ForkJoin.h"
#include "fx/effects/LfoGain.h"
#include "fx/effects/Plugin.h"
#include "unit/engine/FxBankTestUtil.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <csignal>
#include <pthread.h>
#endif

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
    void block(int index, int firstTrack = 0)
    {
        // The same notes on both sides: a few tracks start in every block, at different frames and velocities.
        for (int t = firstTrack; t < engine::kTracks; ++t)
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

TEST_CASE("fx sleep: a silent track skipped by the mixer keeps time from the last PLAY", "[engine][fx][sleep]")
{
    auto rig = notetest::makeRig();
    auto buffers = std::make_unique<engine::BlockBuffers>();
    engine::fxbank::FxSlotBank bank;
    banktest::build(bank);
    bank.setSleepWhenSilent(true);
    constexpr int s = engine::fxbank::insertSlot(0, 0);
    const int tremolo = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "tremolo");
    REQUIRE(tremolo >= 0);
    bank.setType(s, tremolo);
    bank.setKnob(s, tremolo, 0, 0.5f);
    TrackSlots tracks;
    tracks.attach(&rig->sources, &bank, &rig->mixer);
    engine::mix::Hooks hooks {};
    const auto block = [&](bool play) {
        base::rt::ScopedRealtimeThread rt;
        bank.beginBlock(banktest::context(), play);
        bank.fillHooks(hooks);
        tracks.process(*buffers, hooks);
    };
    for (int n = 0; n < fx::FxProcessor::kSleepBlocks + 32; ++n)
        block(false);
    REQUIRE(bank.slot(s).asleep());
    block(true);
    block(false);
    constexpr int rest = 137;
    for (int n = 0; n < rest; ++n)
        block(n == 0);
    REQUIRE(bank.slot(s).asleep());
    REQUIRE((buffers->activeTracks & 1u) == 0);

    // Un-bypassing or bypassing wakes the slot before the next audio block.
    bank.setBypass(s, true);
    const auto* effect = static_cast<const fx::Tremolo*>(bank.slot(s).effect(tremolo));
    REQUIRE(effect != nullptr);
    const double cycles = static_cast<double>(effect->lfoHz()) * (rest * engine::kBlockFrames) / 44100.0;
    CHECK(effect->phase() == Catch::Approx(std::fmod(cycles, 1.0)).margin(1.0e-5));
}

TEST_CASE("forkjoin.tracks: silent racks follow this block's inserts and analog return", "[engine][forkjoin][fx]")
{
    auto rig = notetest::makeRig();
    auto buffers = std::make_unique<engine::BlockBuffers>();
    engine::fxbank::FxSlotBank bank;
    banktest::build(bank);
    TrackSlots tracks;
    tracks.attach(&rig->sources, &bank, &rig->mixer);
    engine::mix::Hooks hooks {};
    const auto block = [&](std::uint32_t keepAlive) {
        base::rt::ScopedRealtimeThread rt;
        bank.beginBlock(banktest::context(), false);
        bank.fillHooks(hooks);
        tracks.setKeepAlive(keepAlive);
        tracks.process(*buffers, hooks);
        return buffers->activeTracks;
    };

    constexpr int last = engine::kTracks - 1;
    constexpr int slot = engine::fxbank::insertSlot(last, engine::fxbank::kInsertUnits - 1);
    CHECK(block(0) == 0);
    CHECK(hooks.insert[last] == nullptr);
    const int tremolo = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "tremolo");
    REQUIRE(tremolo >= 0);
    bank.setType(slot, tremolo);
    buffers->track[0].l[0] = buffers->track[last].r[0] = 1.0f;
    CHECK(block(1u) == ((1u << last) | 1u));
    CHECK(hooks.insert[0] == nullptr);
    CHECK(hooks.insert[last] != nullptr);
    CHECK(buffers->track[0].l[0] == 0.0f);
    CHECK(buffers->track[last].r[0] == 0.0f);
    CHECK(block(0) == (1u << last));
    bank.setType(slot, -1);
    for (int i = 0; i < 32; ++i)
        block(0);
    CHECK(hooks.insert[last] == nullptr);
    CHECK(block(0) == 0);
}

TEST_CASE("tracks: layered samples match independent reads across retriggers and pitch changes",
          "[engine][forkjoin][stock-playback][mode2000]")
{
    const auto l = noise(1024, 11), r = noise(1024, 13);
    const voicetest::TestBuffer sample(l, r), copy(l, r);
    for (int mode : {0, 1, 2})
    {
        Side layers(sample), independent(sample);
        // Alternating allocations prevent read sharing even when the voices start in sync.
        for (int t = 1; t < engine::kTracks; t += 2)
            independent.rig->src(t).setSample(copy.get());
        for (auto* side : {&layers, &independent})
        {
            side->rig->sources.setMode2000(mode == 2);
            side->rig->sources.setStockPlayback(mode == 1);
            for (int t = 0; t < engine::kTracks; ++t)
                side->rig->src(t).setPlayback(voicetest::playback(0, 1024, true, 0, false, -900.0f));
        }
        for (int block = 0; block < 64; ++block)
        {
            CAPTURE(mode, block);
            for (auto* side : {&layers, &independent})
            {
                for (int t = 0; t < engine::kTracks; ++t)
                {
                    if (block == 8 && t % 3 == 0)
                        side->rig->src(t).setPlayback(voicetest::playback(0, 1024, true, 0, false, -1200.0f));
                    if (block == 16)
                        side->rig->src(t).setPlayback(voicetest::playback(0, 1024, true, 0, true, -400.0f));
                    if (block == 0 || block == 16 || (block == 12 && t % 2 == 0))
                        side->rig->router.push(Rig::event(t, engine::notes::NoteKind::On, block == 12 ? 27 : 0,
                                                          engine::notes::NoteSource::Sequencer, 50 + t * 4));
                }
                base::rt::ScopedRealtimeThread rt;
                side->rig->router.process();
                side->slots.process(*side->b, side->hooks);
            }
            REQUIRE(layers.b->activeTracks == TrackSlots::kAllTracks);
            CHECK(layers.b->activeTracks == independent.b->activeTracks);
            CHECK(same(&layers.b->mainBus, &independent.b->mainBus, sizeof(engine::StereoBlock)));
            for (std::size_t t = 0; t < engine::kTracks; ++t)
                CHECK(same(&layers.b->track[t], &independent.b->track[t], sizeof(engine::StereoBlock)));
        }
    }
}

TEST_CASE("forkjoin.tracks: a helper thread renders bit-identically to one thread", "[engine][forkjoin]")
{
    const bool automate = GENERATE(false, true);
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
        // Move every strip at a different frame while both threads are using their ramp buffers.
        if (automate && block % 2 == 0)
            for (int t = 0; t < engine::kTracks; ++t)
            {
                engine::mix::StripParams p;
                p.volume = static_cast<std::uint8_t>((block + 7 * t) % 128);
                p.pan = static_cast<std::int8_t>((block + 3 * t) % 129 - 64);
                p.send = static_cast<std::uint8_t>((block + 11 * t) % 128);
                p.sendPostFader = (t & 1) != 0;
                p.mute = (block / 4 + t) % 9 == 0;
                const int frame = (block + 5 * t) % engine::kBlockFrames;
                one.rig->mixer.setStrip(0, t, p, frame);
                two.rig->mixer.setStrip(0, t, p, frame);
            }
        one.block(block);
        two.block(block);
        INFO("block " << block);
        REQUIRE(one.b->activeTracks == two.b->activeTracks);
        REQUIRE(same(&one.b->mainBus, &two.b->mainBus, sizeof one.b->mainBus));
        const auto& serial = one.rig->mixer.meters();
        const auto& parallel = two.rig->mixer.meters();
        CHECK(same(serial.peak, parallel.peak, sizeof serial.peak));
        CHECK(same(serial.sumSq, parallel.sumSq, sizeof serial.sumSq));
        CHECK(serial.clip == parallel.clip);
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

TEST_CASE("forkjoin.tracks: alternating assigns every second eligible track to the helper", "[engine][forkjoin]")
{
    for (std::uint32_t busy = 0; busy <= TrackSlots::kAllTracks; ++busy)
    {
        std::uint32_t expected = 0;
        bool helper = false;
        for (int track = 0; track < base::kTracks; ++track)
        {
            const auto bit = 1u << track;
            if ((busy & bit) == 0)
                continue;
            if (helper)
                expected |= bit;
            helper = ! helper;
        }
        // Exercise both a sparse set of sounding voices and a fully busy set with exclusions.
        if (TrackSlots::helperPart(busy, TrackSlots::kAllTracks) != expected ||
            TrackSlots::helperPart(TrackSlots::kAllTracks, busy) != expected)
            FAIL("wrong helper split for eligible mask " << busy);
    }
    CHECK(TrackSlots::helperPart(0b11011111u, 0b11110101u) == 0b01000100u);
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

TEST_CASE("forkjoin.wake: coalesced early notifications preserve every job across parked and active periods",
          "[engine][forkjoin]")
{
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    std::array<std::atomic<unsigned>, 16> visits {};
    const auto visit = [](void* ctx, std::uint32_t tracks) noexcept {
        auto& counters = *static_cast<decltype(visits)*>(ctx);
        for (std::size_t i = 0; i < counters.size(); ++i)
            if ((tracks & (1u << i)) != 0)
                counters[i].fetch_add(1, std::memory_order_relaxed);
    };
    constexpr unsigned rounds = 4096;
    bool exactlyOnce = true;
    for (unsigned i = 0; i < rounds; ++i)
    {
        if (i % 64 == 0)
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        if (i % 3 != 0)
        {
            fj.wake();
            fj.wake();
        }
        if ((i & 1u) != 0)
            fj.run(visit, &visits, 0x5555u, 0xaaaau);
        else
            fj.share(visit, &visits, 0x3u, 0xcu, 0xfff0u, (i & 2u) ? 2 : 1);
        for (const auto& count : visits)
            if (count.load(std::memory_order_relaxed) != i + 1)
                exactlyOnce = false;
    }
    fj.stop();
    helper.join();
    CHECK(fj.forks() == rounds);
    CHECK(exactlyOnce);
}

TEST_CASE("forkjoin.run: caller reclaims unstarted work while the helper finishes a claimed track",
          "[engine][forkjoin][serial]")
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

TEST_CASE("forkjoin.tracks: adaptive dispatch keeps the same output across active and empty tracks",
          "[engine][forkjoin][serial]")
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

TEST_CASE("forkjoin.expect: a fork, or release(), ends the announcement, and a wait for nothing ends by itself",
          "[engine][forkjoin]")
{
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    std::atomic<std::uint32_t> got {0};
    const auto job = [](void* ctx, std::uint32_t mask) noexcept
    { static_cast<std::atomic<std::uint32_t>*>(ctx)->fetch_or(mask); };
    CHECK_FALSE(fj.expecting());
    fj.expect();
    CHECK(fj.expecting());
    fj.share(job, &got, 0x1u, 0x2u, 0xCu, 1);
    CHECK_FALSE(fj.expecting());
    CHECK(got.exchange(0) == 0xFu);
    fj.expect();
    fj.run(job, &got, 0x3u, 0xCu);
    CHECK_FALSE(fj.expecting());
    CHECK(got.exchange(0) == 0xFu);
    fj.expect();
    fj.release();
    CHECK_FALSE(fj.expecting());
    fj.stop();
    helper.join();

    // The work never comes and nobody says so: the helper gives up and hears the next bell. One that waited for ever
    // would count a single idle wake, stop()'s end of it. A loaded machine gets more time.
    std::uint64_t idle = 0;
    for (int ms = 5; ms <= 640 && idle < 2; ms *= 2)
    {
        ForkJoin alone;
        std::thread waiting([&] { alone.workerLoop(); });
        while (! alone.hasWorker())
            std::this_thread::yield();
        for (int bell = 0; bell < 2; ++bell)
        {
            alone.expect();
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        }
        alone.stop();
        waiting.join();
        idle = alone.idleWakes();
    }
    CHECK(idle == 2);
}

TEST_CASE("forkjoin.wake: notes that will bring the helper work wake it before they are routed", "[engine][forkjoin]")
{
    using engine::notes::NoteKind;
    voicetest::TestBuffer buf(noise(4096, 7u), noise(4096, 13u));
    Side side(buf);
    std::vector<engine::notes::NoteEvent> pending;
    const auto add = [&](int track, NoteKind kind)
    { pending.push_back(Rig::event(track, kind, 0, engine::notes::NoteSource::Sequencer, 0)); };
    // Out of silence, tracks never timed: each counts its note's allowance and 20 us.
    constexpr int kEnough = 70 / static_cast<int>(TrackSlots::kNoteStartUs + 20) + 1;
    static_assert(kEnough == 3);
    CHECK_FALSE(side.slots.notesNeedHelper(pending));
    for (int i = 0; i < 8; ++i)
        add(0, NoteKind::On); // the same track again: a stutter, not a crowd
    add(1, NoteKind::On);
    for (int t = 2; t < engine::kTracks; ++t)
        add(t, NoteKind::LockOnly);
    CHECK_FALSE(side.slots.notesNeedHelper(pending));
    side.rig->sources.setType(2, engine::notes::TrackType::Midi);
    add(2, NoteKind::On); // a MIDI track renders nothing
    CHECK_FALSE(side.slots.notesNeedHelper(pending));
    add(3, NoteKind::On);
    CHECK(side.slots.notesNeedHelper(pending));
    // MUTE MODE = STOP STEPS: the router drops a muted track's steps.
    engine::mix::StripParams muted;
    muted.mute = true;
    muted.stopSteps = true;
    side.rig->mixer.setStrip(0, 3, muted, 0);
    REQUIRE(side.rig->mixer.stepsMuted(3));
    CHECK_FALSE(side.slots.notesNeedHelper(pending));
    add(4, NoteKind::On);
    CHECK(side.slots.notesNeedHelper(pending));

    // Without a helper, or with another split, nothing is announced.
    side.slots.wakeForNotes(pending);
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    side.slots.setForkJoin(&fj);
    side.slots.setHelperSplit(TrackSlots::HelperSplit::Fixed);
    side.slots.wakeForNotes(pending);
    CHECK_FALSE(fj.expecting());
    side.slots.setHelperSplit(TrackSlots::HelperSplit::Adaptive);
    side.slots.wakeForNotes({});
    CHECK_FALSE(fj.expecting());
    side.slots.wakeForNotes(pending);
    CHECK(fj.expecting());
    // The notes never reach the tracks: the block that finds nothing to share lets the helper go.
    side.slots.process(*side.b, side.hooks);
    CHECK(fj.forks() == 0);
    CHECK_FALSE(fj.expecting());
    bool letGo = true;
    for (int block = 0; block < 64; ++block) // an idle block too, once the strips have settled
    {
        side.slots.wakeForNotes(pending);
        letGo &= fj.expecting();
        side.slots.process(*side.b, side.hooks, true);
        letGo &= ! fj.expecting();
    }
    CHECK(letGo);
    fj.stop();
    helper.join();
}

TEST_CASE("forkjoin.tracks: a block in which many notes start calls the helper, though the blocks before needed none",
          "[engine][forkjoin]")
{
    voicetest::TestBuffer buf(noise(200000, 0x9E3779B9u), noise(200000, 0x7F4A7C15u));
    Side one(buf), two(buf);
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    two.slots.setForkJoin(&fj);
    two.slots.setHelperSplit(TrackSlots::HelperSplit::Adaptive);
    bool identical = true, asked = false, early = false, agree = true;
    // One block on both sides, `notes` of the tracks starting (or cutting off) a note; true = the helper was called.
    const auto run = [&](int notes, engine::notes::NoteKind kind = engine::notes::NoteKind::On)
    {
        for (auto* side : {&one, &two})
        {
            for (int t = 0; t < notes; ++t)
                side->rig->router.push(Rig::event(t, kind, 3 * t, engine::notes::NoteSource::Sequencer, 40 + 5 * t));
            if (side == &two)
                early = two.slots.notesNeedHelper(side->rig->router.pendingEvents());
            base::rt::ScopedRealtimeThread rt;
            side->rig->router.process();
        }
        asked = two.slots.startsNeedHelper();
        agree &= early == asked; // the notes still to be routed give the same answer as the queued starts
        const auto before = fj.forks();
        for (auto* side : {&one, &two})
        {
            base::rt::ScopedRealtimeThread rt;
            side->slots.wakeHelper();
            side->slots.process(*side->b, side->hooks);
        }
        identical &= one.b->activeTracks == two.b->activeTracks;
        identical &= same(&one.b->mainBus, &two.b->mainBus, sizeof one.b->mainBus);
        return fj.forks() != before;
    };
    run(engine::kTracks);
    for (int pass = 0; pass < 8; ++pass)
    {
        for (int block = 0; block < 4 * engine::kTracks; ++block) // every track's cost is known, and steady
        {
            run(0);
            CHECK_FALSE(asked); // no note, no early wake for one
        }
        CAPTURE(pass);
        CHECK(run(engine::kTracks));
        CHECK(asked);
        // The notes cut off above still fade. Sixteen of them alone are nearly enough for a fork.
        static_assert(engine::kTracks * TrackSlots::kNoteFadeUs + engine::kTracks > 70);
        CHECK(run(0));
    }
    // Eight notes out of silence: their allowance alone falls short of a fork, with the tracks' own cost they reach it.
    static_assert(8 * TrackSlots::kNoteStartUs < 70 && 8 * TrackSlots::kNoteStartUs + 8 >= 70);
    for (int pass = 0; pass < 4; ++pass)
    {
        run(engine::kTracks, engine::notes::NoteKind::Choke);
        for (int block = 0; block < 64; ++block)
            run(0);
        for (int t = 0; t < engine::kTracks; ++t)
            REQUIRE_FALSE(two.rig->src(t).sounding());
        CAPTURE(pass);
        CHECK(run(8));
        CHECK(asked);
    }
    for (int block = 0; block < 256; ++block) // some notes over whatever still plays
        run((block * 7) % 5 == 0 ? (block * 11) % (engine::kTracks + 1) : 0);
    fj.stop();
    helper.join();
    CHECK(agree);
    CHECK(identical);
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

TEST_CASE("forkjoin.share: pinned work renders in one call on one thread, the shared bits go to whichever is free",
          "[engine][forkjoin][serial]")
{
    // Every bit rendered once per call; the pinned bits never split (so never on both threads in one fork); the
    // caller's own bit never on the helper. The caller's own work waits (up to 2 s, for a busy machine) until the
    // helper has claimed the pinned work, which then waits until the caller has taken shared bits: the caller works
    // while the helper renders its pinned bits.
    constexpr std::uint32_t kMine = 0x8000u, kPinned = 0x0F00u, kShared = 0x00FFu;
    struct State
    {
        std::thread::id caller = std::this_thread::get_id();
        std::array<std::atomic<int>, 16> renders {};
        std::atomic<std::uint32_t> byCaller {0}, byHelper {0};
        std::atomic<bool> pinnedSplit {false};
        std::atomic<int> pinnedOnHelper {0}, mineCalls {0}, pinnedStarts {0}, sharedCall {0};
    } state;
    const auto job = [](void* ctx, std::uint32_t mask) noexcept
    {
        auto& s = *static_cast<State*>(ctx);
        const bool onCaller = std::this_thread::get_id() == s.caller;
        (onCaller ? s.byCaller : s.byHelper).fetch_or(mask);
        if ((mask & kPinned) != 0 && (mask & kPinned) != kPinned)
            s.pinnedSplit.store(true);
        if ((mask & kPinned) != 0)
        {
            ++s.pinnedStarts;
            if (! onCaller)
                ++s.pinnedOnHelper;
        }
        for (std::uint32_t m = mask; m != 0; m &= m - 1)
            ++s.renders[static_cast<std::size_t>(__builtin_ctz(m))];
        if ((mask & kMine) != 0)
        {
            const int call = ++s.mineCalls;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (s.pinnedStarts.load() < call && std::chrono::steady_clock::now() < deadline)
                std::this_thread::yield();
        }
        if ((mask & kShared) != 0 && onCaller)
            s.sharedCall.store(s.mineCalls.load());
        if ((mask & kPinned) != 0 && ! onCaller)
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (s.sharedCall.load() < s.mineCalls.load() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::yield();
        }
    };

    ForkJoin solo; // no helper: one call with everything
    std::uint32_t seen = 0;
    solo.share([](void* ctx, std::uint32_t mask) noexcept { *static_cast<std::uint32_t*>(ctx) |= mask; }, &seen, kMine,
               kPinned, kShared, 1);
    CHECK(seen == (kMine | kPinned | kShared));
    CHECK(solo.forks() == 0);

    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    constexpr int kCalls = 200;
    for (int i = 0; i < kCalls; ++i)
        fj.share(job, &state, kMine, kPinned, kShared, 1);
    fj.stop();
    helper.join();

    for (int bit = 0; bit < 16; ++bit)
    {
        INFO("bit " << bit);
        const int expected = ((kMine | kPinned | kShared) >> bit) & 1u ? kCalls : 0;
        CHECK(state.renders[static_cast<std::size_t>(bit)].load() == expected);
    }
    CHECK((state.byHelper.load() & kMine) == 0);
    CHECK_FALSE(state.pinnedSplit.load());
    CHECK(state.pinnedOnHelper.load() + static_cast<int>(fj.pinnedTakebacks()) == kCalls);
    CHECK(state.pinnedOnHelper.load() > kCalls / 2); // all, unless the helper took over 2 s to wake
    CHECK((state.byCaller.load() & kShared) != 0); // the caller worked while the helper ran its pinned bits
    CHECK(fj.forks() == kCalls);
    CHECK(fj.pinnedForks() == kCalls);
    const auto pinnedByHelper = 4u * static_cast<unsigned>(state.pinnedOnHelper.load());
    CHECK(fj.takebacks() + (fj.renderedTracks() - pinnedByHelper) == 8u * kCalls); // each shared bit by one of them
}

TEST_CASE("forkjoin.share: the caller renders pinned work the helper has not started, all of it in one call",
          "[engine][forkjoin][serial]")
{
    // Only pinned work: the caller has nothing else, so a helper still waking up finds the work gone. Whichever thread
    // renders it renders all of it, once per fork.
    struct State
    {
        std::thread::id caller = std::this_thread::get_id();
        std::atomic<int> onCaller {0}, onHelper {0}, wrong {0};
    } state;
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    const auto share = [&] {
        fj.share([](void* ctx, std::uint32_t mask) noexcept
                 {
                     auto& s = *static_cast<State*>(ctx);
                     if (mask != 0b1110u)
                         ++s.wrong;
                     ++(std::this_thread::get_id() == s.caller ? s.onCaller : s.onHelper);
                 },
                 &state, 0, 0b1110u, 0, 1);
    };
    int calls = 0;
    for (; calls < 200; ++calls)
        share();
    // So close together the helper can be up every time, as on a busy machine under QEMU. With a pause it sleeps, and a
    // futex wake takes far longer than the caller's next instruction.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (; state.onCaller.load() == 0 && std::chrono::steady_clock::now() < deadline; ++calls)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        share();
    }
    fj.stop();
    helper.join();
    CHECK(state.wrong.load() == 0);
    CHECK(state.onCaller.load() + state.onHelper.load() == calls);
    CHECK(static_cast<int>(fj.pinnedTakebacks()) == state.onCaller.load());
    CHECK(state.onCaller.load() > 0);
}

TEST_CASE("forkjoin.share: with width 2 the shared bits go two at a time, lowest first", "[engine][forkjoin]")
{
    struct State
    {
        std::atomic<bool> wrong {false};
        std::array<std::atomic<int>, 8> renders {};
    } state;
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    for (int i = 0; i < 200; ++i)
        fj.share([](void* ctx, std::uint32_t mask) noexcept
                 {
                     auto& s = *static_cast<State*>(ctx);
                     // A claim of the six shared bits is two neighbours: 0b11, 0b1100 or 0b110000.
                     if (mask != 0b11u && mask != 0b1100u && mask != 0b11'0000u && mask != 0b1100'0000u)
                         s.wrong.store(true);
                     for (std::uint32_t m = mask; m != 0; m &= m - 1)
                         ++s.renders[static_cast<std::size_t>(__builtin_ctz(m))];
                 },
                 &state, 0b1100'0000u, 0, 0b11'1111u, 2);
    fj.stop();
    helper.join();
    CHECK_FALSE(state.wrong.load());
    for (const auto& n : state.renders)
        CHECK(n.load() == 200);
}

TEST_CASE("forkjoin.share: the caller takes the pinned work only while every bit of it is unclaimed",
          "[engine][forkjoin]")
{
    // A helper that has started the pinned work cleared some of its bits (it claims them all at once, but the word is
    // read between claims of the shared bits): the audio thread must then leave all of it alone.
    CHECK(ForkJoin::reclaimablePinned(0b1110u, 0b1110u) == 0b1110u);
    CHECK(ForkJoin::reclaimablePinned(0b1'1111u, 0b1110u) == 0b1110u); // other bits do not matter
    CHECK(ForkJoin::reclaimablePinned(0b0110u, 0b1110u) == 0);
    CHECK(ForkJoin::reclaimablePinned(0b1000u, 0b1110u) == 0);
    CHECK(ForkJoin::reclaimablePinned(0b0001u, 0b1110u) == 0);
    CHECK(ForkJoin::reclaimablePinned(0b1111u, 0) == 0);
}

#if defined(__linux__)
TEST_CASE("forkjoin.share: the caller waits for the helper's work through signals that end its sleep",
          "[engine][forkjoin][serial]")
{
    // A signal handler installed without SA_RESTART ends a futex wait with EINTR: join must wait again until the
    // helper is done. The caller's own work waits until the helper has started the pinned work (20 ms), so the caller
    // cannot take it back and sleeps in join while another thread signals it every millisecond.
    struct State
    {
        std::atomic<bool> started {false}, done {false};
    } state;
    struct sigaction quiet {}, old {};
    quiet.sa_handler = [](int) {};
    sigemptyset(&quiet.sa_mask);
    quiet.sa_flags = 0;
    REQUIRE(sigaction(SIGUSR2, &quiet, &old) == 0);
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    const auto caller = pthread_self();
    std::atomic<bool> stopSignals {false};
    std::thread signaller(
        [&]
        {
            while (! stopSignals.load())
            {
                pthread_kill(caller, SIGUSR2);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    int early = 0;
    constexpr int kCalls = 5;
    for (int i = 0; i < kCalls; ++i)
    {
        state.started.store(false);
        state.done.store(false);
        fj.share([](void* ctx, std::uint32_t mask) noexcept
                 {
                     auto& s = *static_cast<State*>(ctx);
                     if (mask == 0b10u)
                     {
                         s.started.store(true);
                         std::this_thread::sleep_for(std::chrono::milliseconds(20));
                         s.done.store(true);
                         return;
                     }
                     const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                     while (! s.started.load() && std::chrono::steady_clock::now() < deadline)
                         std::this_thread::yield();
                 },
                 &state, 0b1u, 0b10u, 0, 1);
        early += state.done.load() ? 0 : 1;
    }
    stopSignals.store(true);
    signaller.join();
    fj.stop();
    helper.join();
    sigaction(SIGUSR2, &old, nullptr);
    CHECK(early == 0);
    CHECK(fj.pinnedTakebacks() == 0);
    CHECK(fj.sleeps() >= kCalls);
}
#endif

namespace
{
// A plug-in binary as the fork-join sees it (its library() key), with a check that no two of its instances ever run
// at once.
struct Binary
{
    std::atomic<int> inside {0};
    std::atomic<bool> overlapped {false};
};

// A hosted instrument that costs a fixed time per block and writes a level of its own.
struct TimedInstrument final : engine::sources::InstrumentSource
{
    TimedInstrument(Binary& b, int us, float lvl) : binary(&b), cost(us), level(lvl) {}
    void push(const engine::notes::NoteEvent&) noexcept override {}
    void allNotesOff(int) noexcept override {}
    bool sounding() const noexcept override { return true; }
    const void* library() const noexcept override { return keyless ? nullptr : binary; }
    bool render(const engine::BlockContext&, float* l, float* r) noexcept override
    {
        if (binary->inside.fetch_add(1) != 0)
            binary->overlapped.store(true);
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(cost.load());
        while (std::chrono::steady_clock::now() < until)
        {
        }
        binary->inside.fetch_sub(1);
        lastThread.store(std::this_thread::get_id());
        ++calls;
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            l[i] = level;
            r[i] = -0.5f * level;
        }
        return true;
    }
    Binary* binary;
    std::atomic<int> cost;
    float level;
    std::atomic<std::thread::id> lastThread {};
    std::atomic<unsigned> calls {0};
    bool keyless = false; // a plug-in without a key (an LV2 plug-in): library() is null
};

// First measure placement with only the two plug-in units. Then repeat the full mixed workload and check
// grouping and audio throughout. Busy sample tracks can legitimately fill the helper on their own.
constexpr int kPlacementBlocks = 120;
constexpr int kMixedBlocks = 120;

// Track t's home in the last block's plan: 1 on the helper.
unsigned homeOf(const TrackSlots& slots, int t) { return (slots.helperHomes() >> t) & 1u; }
} // namespace

TEST_CASE("forkjoin.tracks: plug-ins of one binary share a thread; another binary's moves to the helper",
          "[engine][forkjoin]")
{
    // Track 13 runs binary A (600 µs), track 14 binary B (200 µs), and track 15 runs C (light) with A's second
    // instance still fading on it (300 µs). A's two instances are one unit (900 µs) on the audio thread; B's unit is
    // worth moving (the block shortens from about 1.1 ms to 0.9 ms), so it renders on the helper. Without the joined
    // unit A's fading instance would go to the helper beside B and run while A's first one does.
    voicetest::TestBuffer buf(noise(200000, 0x9E3779B9u), noise(200000, 0x7F4A7C15u));
    Side one(buf), two(buf);
    Binary binA, binB, binC, oneA, oneB, oneC;
    TimedInstrument a1(binA, 600, 0.25f), b(binB, 200, 0.125f), a2(binA, 300, 0.0625f), c(binC, 5, 0.03125f);
    TimedInstrument oa1(oneA, 600, 0.25f), ob(oneB, 200, 0.125f), oa2(oneA, 300, 0.0625f), oc(oneC, 5, 0.03125f);
    for (auto* side : {&one, &two})
        for (int t = 13; t < engine::kTracks; ++t)
            side->rig->sources.setType(t, engine::notes::TrackType::Plugin);
    two.rig->sources.setInstrument(13, &a1, false);
    two.rig->sources.setInstrument(14, &b, false);
    two.rig->sources.setInstrument(15, &a2, false);
    two.rig->sources.setInstrument(15, &c, true); // a2 fades on track 15
    one.rig->sources.setInstrument(13, &oa1, false);
    one.rig->sources.setInstrument(14, &ob, false);
    one.rig->sources.setInstrument(15, &oa2, false);
    one.rig->sources.setInstrument(15, &oc, true);
    REQUIRE(two.rig->sources.fadingInstruments(15) == 1);

    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    two.slots.setForkJoin(&fj);
    two.slots.setHelperSplit(TrackSlots::HelperSplit::Adaptive);
    int apart = 0, aTogether = 0, together = 0;
    constexpr int kBlocks = kPlacementBlocks + kMixedBlocks;
    for (int block = 0; block < kBlocks; ++block)
    {
        const int firstTrack = block < kPlacementBlocks ? 13 : 0;
        one.block(block, firstTrack);
        two.slots.wakeHelper();
        two.block(block, firstTrack);
        INFO("block " << block);
        REQUIRE(one.b->activeTracks == two.b->activeTracks);
        REQUIRE(same(&one.b->mainBus, &two.b->mainBus, sizeof one.b->mainBus));
        for (int t = 0; t < engine::kTracks; ++t)
            if (((one.b->activeTracks >> t) & 1u) != 0)
                REQUIRE(same(&one.b->track[static_cast<std::size_t>(t)], &two.b->track[static_cast<std::size_t>(t)],
                             sizeof(engine::StereoBlock)));
        if (block >= 10)
        {
            if (block < kPlacementBlocks)
                apart += homeOf(two.slots, 13) != homeOf(two.slots, 14) ? 1 : 0;
            aTogether += homeOf(two.slots, 13) == homeOf(two.slots, 15) ? 1 : 0;
            together += a1.lastThread.load() == a2.lastThread.load() ? 1 : 0;
        }
    }
    fj.stop();
    helper.join();
    CHECK_FALSE(binA.overlapped.load());
    CHECK_FALSE(binB.overlapped.load());
    CHECK(together == kBlocks - 10);
    CHECK(aTogether == kBlocks - 10);
    CHECK(apart >= (kPlacementBlocks - 10) * 9 / 10);
    CHECK(a1.calls.load() == kBlocks);
    CHECK(a2.calls.load() == kBlocks);
    CHECK(fj.pinnedForks() >= static_cast<std::uint64_t>(apart));
}

TEST_CASE("forkjoin.tracks: the busy tracks go to the helper while a quiet plug-in suddenly costs a lot",
          "[engine][forkjoin][serial]")
{
    // A plug-in that has cost a few µs for many blocks strikes (100 ms in one block, so that the helper gets through its
    // work on a slow machine and under qemu too). Its estimate was made before the strike, but the other busy tracks are
    // shared: the helper renders all of them while the audio thread is held up.
    voicetest::TestBuffer buf(noise(200000, 0x9E3779B9u), noise(200000, 0x7F4A7C15u));
    Side side(buf);
    Binary bin;
    TimedInstrument quiet(bin, 2, 0.25f);
    constexpr int kHostedTrack = 0;
    side.rig->sources.setType(kHostedTrack, engine::notes::TrackType::Plugin);
    side.rig->sources.setInstrument(kHostedTrack, &quiet, false);
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    side.slots.setForkJoin(&fj);
    side.slots.setHelperSplit(TrackSlots::HelperSplit::Adaptive);
    for (int block = 0; block < 300; ++block) // every sample track sounding, every track timed several times
    {
        side.slots.wakeHelper();
        side.block(block);
    }
    const auto busy = static_cast<unsigned>(std::popcount(side.b->activeTracks & ~(1u << kHostedTrack)));
    REQUIRE(busy >= 8);
    const auto forks = fj.forks(), rendered = fj.renderedTracks(), taken = fj.takebacks();
    quiet.cost.store(100000);
    side.slots.wakeHelper();
    side.block(300);
    fj.stop();
    helper.join();
    CHECK(fj.forks() == forks + 1);
    CHECK(fj.takebacks() == taken);                // the audio thread rendered no shared track …
    CHECK(fj.renderedTracks() - rendered >= busy); // … the helper all of them
    CHECK(quiet.lastThread.load() == std::this_thread::get_id());
}

TEST_CASE("forkjoin.tracks: an insert plug-in joins its binary's unit", "[engine][forkjoin]")
{
    // Track 13 runs binary A (600 µs), track 14 binary B (200 µs), and track 15 a light instrument C with an insert
    // of binary A. The insert joins track 15 to A's unit, so C renders where A does (usually the audio thread);
    // without the insert's key, C would be a unit of its own and follow B to the other thread.
    struct Insert final : fx::HostedEffect
    {
        explicit Insert(const void* key) : key_(key) {}
        void process(const fx::ProcessContext&, float*, float*) noexcept override {}
        void setMix(float) noexcept override {}
        void setBypass(bool) noexcept override {}
        int latencySamples() const noexcept override { return 0; }
        void drop(const fx::ProcessContext&) noexcept override {}
        const void* library() const noexcept override { return key_; }
        const void* key_;
    };
    // A second insert keeps the track pinned after the first slot is cleared.
    engine::fxbank::FxSlotBank bank;
    banktest::build(bank);
    Insert first(&bank), last(&bank);
    bank.setPlugin(engine::fxbank::insertSlot(2, 0), &first);
    bank.setPlugin(engine::fxbank::insertSlot(2, engine::fxbank::kInsertUnits - 1), &last);
    bank.setPlugin(engine::fxbank::insertSlot(2, 0), nullptr);
    CHECK(bank.hostedInserts() == (1u << 2));
    bank.exchangeInserts(2, 15);
    CHECK(bank.hostedInserts() == (1u << 15));
    bank.clearPlugins();
    CHECK(bank.hostedInserts() == 0);

    voicetest::TestBuffer buf(noise(200000, 0x9E3779B9u), noise(200000, 0x7F4A7C15u));
    Side one(buf), two(buf);
    engine::fxbank::FxSlotBank bankOne, bankTwo;
    banktest::build(bankOne);
    banktest::build(bankTwo);
    one.slots.attach(&one.rig->sources, &bankOne, &one.rig->mixer);
    two.slots.attach(&two.rig->sources, &bankTwo, &two.rig->mixer);
    Binary binA, binB, binC, oneA, oneB, oneC;
    TimedInstrument a(binA, 600, 0.25f), b(binB, 200, 0.125f), c(binC, 5, 0.0625f);
    TimedInstrument oa(oneA, 600, 0.25f), ob(oneB, 200, 0.125f), oc(oneC, 5, 0.0625f);
    Insert insertTwo(&binA), insertOne(&oneA);
    for (auto* side : {&one, &two})
        for (int t = 13; t < engine::kTracks; ++t)
            side->rig->sources.setType(t, engine::notes::TrackType::Plugin);
    two.rig->sources.setInstrument(13, &a, false);
    two.rig->sources.setInstrument(14, &b, false);
    two.rig->sources.setInstrument(15, &c, false);
    bankTwo.setPlugin(engine::fxbank::insertSlot(15, 0), &insertTwo);
    one.rig->sources.setInstrument(13, &oa, false);
    one.rig->sources.setInstrument(14, &ob, false);
    one.rig->sources.setInstrument(15, &oc, false);
    bankOne.setPlugin(engine::fxbank::insertSlot(15, 0), &insertOne);

    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    two.slots.setForkJoin(&fj);
    two.slots.setHelperSplit(TrackSlots::HelperSplit::Adaptive);
    int cWithA = 0, apart = 0;
    constexpr int kBlocks = kPlacementBlocks + kMixedBlocks;
    for (int block = 0; block < kBlocks; ++block)
    {
        const int firstTrack = block < kPlacementBlocks ? 13 : 0;
        one.block(block, firstTrack);
        two.slots.wakeHelper();
        two.block(block, firstTrack);
        INFO("block " << block);
        REQUIRE(one.b->activeTracks == two.b->activeTracks);
        REQUIRE(same(&one.b->mainBus, &two.b->mainBus, sizeof one.b->mainBus));
        if (block >= 10)
        {
            const bool sameHome = homeOf(two.slots, 15) == homeOf(two.slots, 13);
            cWithA += c.lastThread.load() == a.lastThread.load() && sameHome ? 1 : 0;
            if (block < kPlacementBlocks)
                apart += homeOf(two.slots, 13) != homeOf(two.slots, 14) ? 1 : 0;
        }
    }
    fj.stop();
    helper.join();
    CHECK(cWithA == kBlocks - 10);
    CHECK(apart >= (kPlacementBlocks - 10) * 9 / 10); // planned apart (see the test before)
    bankOne.clearPlugins();
    bankTwo.clearPlugins();
}

TEST_CASE("tracks: a plug-in unit moves to the helper only for a block 0.1 ms shorter, and stays where it was",
          "[engine][forkjoin]")
{
    using Unit = TrackSlots::UnitCost;
    const auto homes = [](std::initializer_list<Unit> units, unsigned serialUs = 0, unsigned poolUs = 0)
    { return TrackSlots::chooseHomes(units.begin(), static_cast<int>(units.size()), serialUs, poolUs); };

    // Even with no hosted instrument, the shared pool starts after the handoff and rounds up.
    CHECK(homes({}, 85, 201).spanUs == 151);
    CHECK(homes({}, 85, 0).spanUs == 85);
    CHECK(homes({{310, true, true}, {170, true}}, 20, 70).spanUs == 500);
    // The swapped placement excludes both fixed groups and the serial work outside them.
    const auto swap = homes({{900}, {230, true}, {210, true}, {190}}, 40, 0);
    CHECK(swap.onHelper == 0b0001u);
    CHECK(swap.spanUs == 950);
    CHECK(homes({{900, false, true}, {230, true}, {210, true}, {190}}, 40, 0).onHelper == swap.onHelper);
    // Nothing to gain from a lone unit: the helper would only add its start.
    CHECK(homes({{300}}).onHelper == 0);
    CHECK(homes({{300}}).spanUs == 300);
    // B moves when the block gets more than 100 µs shorter (420 → 300 µs), not when it gains 80 µs (380 → 300 µs).
    CHECK(homes({{300}, {120}}).onHelper == 0b10u);
    CHECK(homes({{300}, {120}}).spanUs == 300);
    CHECK(homes({{300}, {80}}).onHelper == 0);
    CHECK(homes({{300}, {80}}).spanUs == 380);
    // Once on the helper it stays there, and back on the audio thread it stays there, until another choice is 100 µs
    // better.
    CHECK(homes({{300}, {80, false, true}}).onHelper == 0b10u);
    CHECK(homes({{300, false, true}, {280}}).onHelper == 0b01u);
    CHECK(homes({{300, false, true}, {80}}).onHelper == 0b01u);
    CHECK(homes({{1000, false, true}, {80}}).onHelper == 0b01u); // back home would gain only the helper's start
    CHECK(homes({{1000, false, true}, {900, false, true}}).onHelper == 0b10u); // both there: the heavier comes back
    // The heaviest stays on the audio thread; the others go to the helper when that balances the block.
    CHECK(homes({{200}, {900}, {600}}).onHelper == 0b101u);
    // A unit with a serial track never moves, even if it was on the helper.
    CHECK(homes({{600, true}, {300}}).onHelper == 0b10u);
    CHECK(homes({{600, true, true}}).onHelper == 0);
    // A lighter plug-in tied to the analog filter still needs the caller. Leaving both there costs 1230 µs.
    CHECK(homes({{920}, {310, true}}).onHelper == 0b01u);
    CHECK(homes({{920}, {310, true}}).spanUs == 970);
    CHECK(homes({{310, true}, {920}}).onHelper == 0b10u);
    CHECK(homes({{920}, {150, true}}).onHelper == 0); // exactly 100 µs saved
    CHECK(homes({{920}, {151, true}}).onHelper == 0b01u);
    CHECK(homes({{920}, {310, true}}, 0, 2000).onHelper == 0);
    CHECK(homes({{920, true}, {310, true}}).onHelper == 0);
    CHECK(homes({{920}, {310, true}, {200}}).onHelper == 0b001u);
    // The helper's start (50 µs) counts on its side: 300 against 50 + 260 is 310 µs, and a 230 µs block split as
    // 120 against 50 + 110 gains only 70 µs.
    CHECK(homes({{300}, {260}}).onHelper == 0b10u);
    CHECK(homes({{300}, {260}}).spanUs == 310);
    CHECK(homes({{120}, {110}}).onHelper == 0);
    // Serial tracks count on the audio thread.
    CHECK(homes({{300}}, 500).onHelper == 0b1u);
    // A big shared pool fills the helper anyway: the units stay.
    CHECK(homes({{300}, {120}}, 0, 2000).onHelper == 0);
}

TEST_CASE("tracks: a plug-in's peak cost holds for seconds after it goes quiet", "[engine][forkjoin]")
{
    std::uint32_t peak = 0;
    peak = TrackSlots::heldPeak(peak, 1'000'000); // 1 ms
    CHECK(peak == 1'000'000);
    peak = TrackSlots::heldPeak(peak, 1'000);
    CHECK(peak > 999'000);
    for (int block = 1; block < 2840; ++block) // about 4 s of 64-frame blocks
        peak = TrackSlots::heldPeak(peak, 1'000);
    CHECK(peak > 450'000);
    CHECK(peak < 550'000);
    CHECK(TrackSlots::heldPeak(peak, 2'000'000) == 2'000'000); // a louder block raises it at once
    std::uint32_t small = 3'000;
    for (int block = 0; block < 100'000; ++block)
        small = TrackSlots::heldPeak(small, 1);
    CHECK(small == 1); // even a small peak decays to the block's time
    CHECK(TrackSlots::heldPeak(0, -5) == 1);
}

TEST_CASE("tracks: the shared tracks are handed out heaviest first", "[engine][forkjoin]")
{
    std::array<unsigned, engine::kTracks> weight {};
    weight[2] = 5;
    weight[5] = 9;
    weight[7] = 5;
    weight[9] = 1;
    std::array<std::uint8_t, engine::kTracks> order {};
    const int n = TrackSlots::heaviestFirst(0x0002'0AA4u, weight.data(), order.data()); // 2, 5, 7, 9, 11 and bit 17
    REQUIRE(n == 5);
    CHECK(order[0] == 5);
    CHECK(order[1] == 2); // the lower of two equal weights first
    CHECK(order[2] == 7);
    CHECK(order[3] == 9);
    CHECK(order[4] == 11);
    CHECK(TrackSlots::heaviestFirst(0, weight.data(), order.data()) == 0);

    for (const bool equal : {false, true})
    {
        for (unsigned i = 0; i < weight.size(); ++i)
            weight[i] = equal ? 10u : i;
        REQUIRE(TrackSlots::heaviestFirst(TrackSlots::kAllTracks, weight.data(), order.data()) == engine::kTracks);
        for (unsigned i = 0; i < order.size(); ++i)
            CHECK(order[i] == (equal ? i : order.size() - i - 1));
    }
}

namespace
{
// Two plug-in tracks, 13 and 14, with the adaptive split and a helper thread, on top of Side's sample tracks.
struct Hosted
{
    voicetest::TestBuffer buf {noise(200000, 0x9E3779B9u), noise(200000, 0x7F4A7C15u)};
    Side side {buf};
    ForkJoin fj;
    std::thread helper;
    int block = 0;

    Hosted(engine::sources::InstrumentSource* on13, engine::sources::InstrumentSource* on14)
    {
        for (int t = 13; t < 15; ++t)
            side.rig->sources.setType(t, engine::notes::TrackType::Plugin);
        side.rig->sources.setInstrument(13, on13, false);
        side.rig->sources.setInstrument(14, on14, false);
        helper = std::thread([this] { fj.workerLoop(); });
        while (! fj.hasWorker())
            std::this_thread::yield();
        side.slots.setForkJoin(&fj);
        side.slots.setHelperSplit(TrackSlots::HelperSplit::Adaptive);
    }
    ~Hosted()
    {
        fj.stop();
        helper.join();
    }
    void run(int blocks)
    {
        for (int i = 0; i < blocks; ++i)
        {
            side.slots.wakeHelper();
            side.block(block++);
        }
    }
};
} // namespace

TEST_CASE("forkjoin.tracks: peak sampling follows shared and independent plug-in binaries", "[engine][forkjoin]")
{
    Binary shared, other;
    TimedInstrument a(shared, 0, 0.25f), b(shared, 0, 0.125f), c(other, 0, 0.125f);
    Hosted h(&a, &b);
    // One binary on tracks 13 and 14. Only the track whose turn it is gets timed.
    h.run(13);
    auto& slots = h.side.slots;
    CHECK(slots.peakNs(13) == 0);
    CHECK(slots.peakNs(14) == 0);
    h.run(1);
    CHECK(slots.peakNs(13) > 0);
    CHECK(slots.peakNs(14) == 0);

    // A second binary starts on track 14. Both tracks are sampled even as the rotation wraps.
    h.side.rig->sources.setInstrument(14, &c, false);
    h.run(2);
    CHECK(slots.peakNs(14) > 0);
    h.side.rig->sources.setInstrument(14, &b, false);
    h.run(1);
    CHECK(slots.peakNs(14) == 0); // new instance, one binary again, rotation now on track zero
    h.side.rig->sources.setInstrument(14, &c, false);
    h.run(1);
    CHECK(slots.peakNs(14) > 0);
    CHECK_FALSE(shared.overlapped.load());
}

TEST_CASE("forkjoin.tracks: a serial track's plug-in stays on the audio thread", "[engine][forkjoin]")
{
    // B (200 µs, track 14) would move to the helper beside A (600 µs), but its track runs through the analog filter
    // (a serial track), so its unit stays on the audio thread.
    Binary binA, binB;
    TimedInstrument a(binA, 600, 0.25f), b(binB, 200, 0.125f);
    Hosted h(&a, &b);
    h.side.slots.setSerialTracks(1u << 14);
    const auto caller = std::this_thread::get_id();
    int bAway = 0;
    for (int i = 0; i < 60; ++i)
    {
        h.run(1);
        bAway += homeOf(h.side.slots, 14) != 0 || b.lastThread.load() != caller ? 1 : 0;
    }
    CHECK(bAway == 0);
    CHECK(b.calls.load() == 60);
    CHECK_FALSE(binA.overlapped.load());
}

TEST_CASE("forkjoin.tracks: plug-ins without a key are one unit", "[engine][forkjoin]")
{
    // Two LV2 instances (library() is null: one binary as far as anyone can tell), 600 and 300 µs: split, the block
    // would be shorter, but they must never run at once.
    Binary bin;
    TimedInstrument a(bin, 600, 0.25f), b(bin, 300, 0.125f);
    a.keyless = b.keyless = true;
    Hosted h(&a, &b);
    int together = 0;
    for (int i = 0; i < 60; ++i)
    {
        h.run(1);
        together += a.lastThread.load() == b.lastThread.load() &&
                            homeOf(h.side.slots, 13) == homeOf(h.side.slots, 14)
                        ? 1
                        : 0;
    }
    CHECK(together == 60);
    CHECK_FALSE(bin.overlapped.load());
}

TEST_CASE("forkjoin.tracks: a unit on the helper stays there until another home is 0.1 ms better",
          "[engine][forkjoin][serial]")
{
    // A (1 ms) on the audio thread, B (300 µs) on the helper. B then costs 1.1 ms: swapping the two would gain only
    // 50 µs (1.15 ms against 1.1 ms), so B stays on the helper.
    Binary binA, binB;
    TimedInstrument a(binA, 1000, 0.25f), b(binB, 300, 0.125f);
    Hosted h(&a, &b);
    h.run(40);
    if (homeOf(h.side.slots, 14) == 0)
        SKIP("a timing spike made B look the heavier: nothing to test on this machine now");
    b.cost.store(1100);
    int stayed = 0;
    for (int i = 0; i < 40; ++i)
    {
        h.run(1);
        stayed += homeOf(h.side.slots, 14) != 0 && homeOf(h.side.slots, 13) == 0 ? 1 : 0;
    }
    CHECK(stayed == 40);
}

TEST_CASE("forkjoin.tracks: an exchange of two tracks carries their costs and homes", "[engine][forkjoin]")
{
    Binary binA, binB;
    TimedInstrument a(binA, 600, 0.25f), b(binB, 200, 0.125f);
    Hosted h(&a, &b);
    h.run(40);
    auto& slots = h.side.slots;
    const auto peak13 = slots.peakNs(13), peak14 = slots.peakNs(14);
    const auto home13 = homeOf(slots, 13), home14 = homeOf(slots, 14);
    REQUIRE(peak13 > 0);
    REQUIRE(peak14 > 0);
    REQUIRE(peak13 != peak14);
    REQUIRE(home13 != home14);
    slots.exchangeTracks(13, 14);
    CHECK(slots.peakNs(13) == peak14);
    CHECK(slots.peakNs(14) == peak13);
    CHECK(homeOf(slots, 13) == home14);
    CHECK(homeOf(slots, 14) == home13);
    // The instruments follow their tracks (as Engine::exchangeTracks moves them): nothing is measured anew.
    h.side.rig->sources.setInstrument(13, &b, false);
    h.side.rig->sources.setInstrument(14, &a, false);
    h.run(1);
    CHECK(slots.peakNs(14) >= peak13 - peak13 / 1000);
}

TEST_CASE("tracks: a plug-in that replaces another starts with its own peak", "[engine][forkjoin]")
{
    // Track 13's 2 ms instrument is replaced by a 5 µs one: its weight is the new one's from the next block on, not
    // the old peak decaying for seconds.
    Binary binA, binB, binL;
    TimedInstrument heavy(binA, 2000, 0.25f), b(binB, 200, 0.125f), light(binL, 5, 0.5f);
    Hosted h(&heavy, &b);
    h.run(20);
    REQUIRE(h.side.slots.peakNs(13) > 1'500'000);
    h.side.rig->sources.setInstrument(13, &light, false);
    h.run(5);
    CHECK(h.side.slots.peakNs(13) < 1'000'000);
    CHECK(light.calls.load() == 5);
    // With two units every plug-in track is timed in every block, so a cost that rises shows at once.
    b.cost.store(2000);
    h.run(1);
    CHECK(h.side.slots.peakNs(14) > 1'500'000);
}

TEST_CASE("tracks: settled silence and the first note match rendering every strip", "[engine][forkjoin][idle]")
{
    voicetest::TestBuffer buf(noise(1024, 7u), noise(1024, 13u));
    Side reference(buf), fast(buf);
    constexpr int t = 15;
    constexpr unsigned bit = 1u << t;
    int shortcuts = 0;
    for (int i = 0; i < 42; ++i)
    {
        for (auto* side : {&reference, &fast})
        {
            auto& rig = *side->rig;
            auto& mixer = rig.mixer;
            auto& b = *side->b;
            if (i == 4 || i == 6)
            {
                auto params = mixer.strip(0, t);
                params.mute = i == 4;
                params.volume = 100;
                mixer.setStrip(0, t, params, 33);
            }
            if (i == 8)
                mixer.hardMute(t);
            mixer.setMainExcluded(i == 11 ? bit : 0);
            side->slots.setKeepAlive(i == 9 ? bit : 0);
            if (i == 12 || i == 37)
                rig.router.push(Rig::event(t, engine::notes::NoteKind::On, 47));
            rig.router.process();
            const bool idle = side == &fast && rig.sources.renderIdle();
            if (side == &fast && (i == 12 || i == 37))
                CHECK_FALSE(idle);
            shortcuts += idle ? 1 : 0;
            side->slots.process(b, side->hooks, idle);
            mixer.processSend(b, side->hooks);
            mixer.processMaster(b, side->hooks);
        }
        CAPTURE(i);
        CHECK(reference.b->activeTracks == fast.b->activeTracks);
        CHECK(reference.rig->mixer.stripOutputMask() == fast.rig->mixer.stripOutputMask());
        CHECK(same(&reference.b->master, &fast.b->master, sizeof(fast.b->master)));
        CHECK(same(&reference.rig->mixer.meters(), &fast.rig->mixer.meters(), sizeof(engine::mix::MeterBlock)));
        if (i == 9)
            CHECK((fast.b->activeTracks & bit) != 0);
        if (i == 13)
            CHECK(fast.rig->mixer.meters().peak[t][0] > 0.0f);
    }
    CHECK(shortcuts > 10);
}

TEST_CASE("tracks: THRU wakes before its first nonzero sample and stays awake through its fade", "[engine][idle]")
{
    auto rig = notetest::makeRig();
    REQUIRE(rig->sources.renderIdle());
    rig->sources.thru(14).setActive(true);
    CHECK_FALSE(rig->sources.renderIdle());
    const auto input = notetest::dc(engine::kBlockFrames);
    rig->block(input.data());
    rig->sources.thru(14).setActive(false);
    CHECK_FALSE(rig->sources.renderIdle());
    for (int i = 0; i < 4; ++i)
        rig->block(input.data());
    CHECK(rig->sources.renderIdle());
}
