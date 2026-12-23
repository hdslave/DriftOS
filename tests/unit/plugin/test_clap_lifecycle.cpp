// The CLAP instance's processing lifecycle (plan §10.2): stop_processing when the plug-in may sleep (each process
// status, the tail extension, note-end events), waking on notes and edits, latency queried at activation and a
// latency change restarting an active plug-in, request_restart (the detach handshake with a fade out / fade in), the
// registry's one load and init per binary, and two hosts (live + offline render) running instances of one binary at
// the same time.
#include "LockedMappings.h"
#include "PluginTestUtil.h"
#include "base/os/Memory.h"
#include "plugin/clap/DsoRegistry.h"

#include <clap/ext/latency.h>

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <thread>
#include <vector>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;
using plugintest::AudioThread;
using plugintest::Block;
using NK = engine::notes::NoteKind;

namespace
{
struct Rig
{
    DsoRegistry reg;
    AudioThread audio;
    std::unique_ptr<Instance> inst;
    FixtureIntrospect* fx = nullptr;
    engine::BlockContext ctx {};
    Block out;

    explicit Rig(const char* id = "test.synth.clap", int statusMode = 0)
    {
        auto r = Instance::create(reg, plugintest::behaviourFixture(), id, Role::Instrument);
        REQUIRE(r);
        inst = std::move(r.value());
        fx = &plugintest::introspect(*inst);
        fx->reset();
        fx->statusMode = statusMode;
    }
    void activate() { REQUIRE(inst->activate(44100.0)); }
    // One block with `events`; returns whether the plug-in wrote audio.
    bool block(std::initializer_list<engine::notes::NoteEvent> events = {})
    {
        out = Block {};
        audio.run([&] {
            for (const auto& e : events)
                inst->pushNote(e);
            out.wrote = inst->process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
        return out.wrote;
    }
    int blocksUntilAsleep(int limit)
    {
        for (int k = 1; k <= limit; ++k)
        {
            block();
            if (! inst->processingNow())
                return k;
        }
        return -1;
    }
};
} // namespace

TEST_CASE("clap: stop_processing when the plug-in may sleep", "[plugin][clap][tail]")
{
    const auto on = plugintest::note(NK::On, 0, 60, 127, 1);
    const auto off = plugintest::note(NK::Off, 0, 60, 0, 1);

    SECTION("CONTINUE_IF_NOT_QUIET: after the first quiet block with no note held")
    {
        Rig rig("test.synth.clap", 1);
        rig.activate();
        rig.fx->releaseFrames = 100; // 1.6 blocks of release
        CHECK_FALSE(rig.block());    // nothing to do: not even started
        CHECK(rig.fx->starts == 0);
        REQUIRE(rig.block({on}));
        CHECK(rig.inst->sounding());
        rig.block({off});
        CHECK(rig.inst->processingNow());
        rig.block(); // the release ends in this block (frame 36): not quiet yet
        CHECK(rig.inst->processingNow());
        rig.block(); // quiet
        CHECK_FALSE(rig.inst->processingNow());
        CHECK_FALSE(rig.inst->sounding());
        CHECK(rig.fx->stops == 1);
        CHECK_FALSE(rig.block()); // asleep: no process call
        const int processes = rig.fx->processes;
        rig.block();
        CHECK(rig.fx->processes == processes);
        REQUIRE(rig.block({on})); // a note wakes it
        CHECK(rig.fx->starts == 2);
        rig.block({off});
        REQUIRE(rig.blocksUntilAsleep(4) > 0);
        rig.ctx.playing = true;
        CHECK(rig.block()); // starting transport also wakes it, even with no notes
        CHECK(rig.fx->starts == 3);
        CHECK_FALSE(rig.block()); // remaining in PLAY is not another start
        CHECK(rig.fx->wrongThread == 0);
    }
    SECTION("TAIL: the tail extension's frames of quiet")
    {
        Rig rig("test.synth.clap", 2);
        rig.fx->tail = 640; // 10 blocks
        rig.fx->releaseFrames = 0;
        rig.activate();
        rig.block({on});
        rig.block({off});
        CHECK(rig.blocksUntilAsleep(100) == 9); // the note-off block is the first quiet one (no release)
    }
    SECTION("SLEEP: at once (once no note is held)")
    {
        Rig rig("test.synth.clap", 3);
        rig.fx->releaseFrames = 0;
        rig.activate();
        rig.block({on});
        rig.block();
        CHECK(rig.inst->processingNow()); // a note is held
        rig.block({off});
        CHECK_FALSE(rig.inst->processingNow());
    }
    SECTION("CONTINUE: 5 s of quiet, including when a note-end was reported")
    {
        Rig rig("test.synth.clap", 0);
        rig.fx->releaseFrames = 10;
        rig.activate();
        rig.block({on});
        rig.block({off}); // the release and its NOTE_END in this block
        CHECK(rig.inst->processingNow());
        CHECK(rig.blocksUntilAsleep(Instance::kIdleBlocks + 10) == Instance::kIdleBlocks);

        rig.fx->sendNoteEnd = false;
        rig.block({on});
        rig.block({off});
        CHECK(rig.blocksUntilAsleep(Instance::kIdleBlocks + 10) == Instance::kIdleBlocks);
    }
    SECTION("an edit wakes a sleeping plug-in for one block")
    {
        Rig rig("test.synth.clap", 1);
        rig.activate();
        REQUIRE(rig.inst->setValue(1, 0.5));
        rig.block();
        CHECK(rig.fx->paramValues == 1);
        CHECK(rig.fx->stops == 1); // quiet: back to sleep at once
    }
}

TEST_CASE("clap: latency at activation; a change restarts the active plug-in", "[plugin][clap][latency][restart]")
{
    Rig rig;
    rig.fx->latency = 32;
    const auto* hostLatency =
        static_cast<const clap_host_latency_t*>(rig.inst->host()->get_extension(rig.inst->host(), CLAP_EXT_LATENCY));
    REQUIRE(hostLatency != nullptr);
    hostLatency->changed(rig.inst->host()); // an early notification must not cause an inactive latency query
    rig.inst->idle(0);
    CHECK(rig.inst->latency() == 0);
    rig.activate();
    CHECK(rig.inst->latency() == 32);
    const auto on = plugintest::note(NK::On, 0, 60, 127, 1);
    REQUIRE(rig.block({on}));

    rig.fx->latency = 48;
    hostLatency->changed(rig.inst->host());
    rig.inst->idle(0); // asks the audio side to let go
    CHECK(rig.inst->restartPending());
    REQUIRE(rig.block()); // the last block fades out, then stop_processing on the audio thread
    CHECK(rig.out.l[0] > 0.45f);
    CHECK(rig.out.l[63] == 0.0f);
    CHECK(rig.fx->stops == 1);
    const auto lastBlockTime = rig.fx->lastSteadyTime.load();
    rig.inst->idle(1); // deactivate, re-query, activate
    CHECK_FALSE(rig.inst->restartPending());
    CHECK(rig.inst->restarts() == 1);
    CHECK(rig.inst->latency() == 48);
    CHECK(rig.fx->deactivates == 1);
    CHECK(rig.fx->activates == 2);
    REQUIRE(rig.block({on}));
    CHECK(rig.fx->lastSteadyTime >= lastBlockTime + engine::kBlockFrames);
    CHECK(rig.fx->wrongThread == 0);
    CHECK(rig.inst->hostThreadViolations() == 0);
}

TEST_CASE("clap: a sequencer plays after a silent rest longer than the idle timeout", "[plugin][clap][tail]")
{
    Rig rig;
    rig.activate();
    const int rest = Instance::kIdleBlocks + 8;
    rig.fx->sequenceRestBlocks = rest;
    rig.ctx.playing = true;
    for (int i = 0; i < rest; ++i)
        rig.block();
    CHECK(rig.fx->processes == rest);
    CHECK(rig.out.l[0] == 0.0f);
    REQUIRE(rig.block());
    CHECK(rig.out.l[0] == 0.5f); // the pulse is generated without a note event or wake request
    CHECK(rig.fx->starts == 1);

    rig.ctx.playing = false;
    CHECK(rig.blocksUntilAsleep(Instance::kIdleBlocks + 1) == Instance::kIdleBlocks);
}

TEST_CASE("clap: a local sequencer can request processing through a long rest", "[plugin][clap][tail]")
{
    Rig rig;
    rig.activate();
    const int rest = Instance::kIdleBlocks + 8;
    rig.fx->sequenceRestBlocks = rest;
    rig.fx->localSequence = true;
    rig.inst->host()->request_process(rig.inst->host());
    for (int i = 0; i < rest; ++i)
        rig.block();
    REQUIRE(rig.fx->processes == rest);
    CHECK(rig.out.l[0] == 0.0f);
    REQUIRE(rig.block());
    CHECK(rig.out.l[0] == 0.5f);
    CHECK(rig.fx->starts == 1);

    rig.fx->releaseFrames = 10;
    REQUIRE(rig.block({plugintest::note(NK::On, 0, 60, 127, 1)}));
    rig.block({plugintest::note(NK::Off, 0, 60, 0, 1)});
    CHECK_FALSE(rig.inst->ringOutFinished()); // the release was audible in this block
    rig.block();
    CHECK(rig.inst->processingNow());
    CHECK(rig.inst->ringOutFinished()); // NOTE_END still permits a scene to detach after ring-out

    rig.fx->localSequence = false;
    CHECK(rig.blocksUntilAsleep(Instance::kIdleBlocks + 1) == Instance::kIdleBlocks);
}

TEST_CASE("clap: request_restart detaches, re-activates and fades back in", "[plugin][clap][restart]")
{
    Rig rig;
    rig.activate();
    const auto on = plugintest::note(NK::On, 0, 60, 127, 1);
    REQUIRE(rig.block({on}));
    REQUIRE(rig.inst->beginEdit(2));
    REQUIRE(rig.inst->edit(2, 1.0)); // the fixture calls request_restart from process()
    REQUIRE(rig.block());
    CHECK(rig.fx->gestures == 1);
    rig.inst->idle(0);
    CHECK(rig.inst->restartPending());
    REQUIRE(rig.block()); // fade out + stop
    CHECK(rig.out.l[63] == 0.0f);
    rig.inst->idle(1);
    CHECK(rig.inst->restarts() == 1);
    CHECK(rig.fx->activates == 2);

    // While the restart re-activates, notes are not lost afterwards: the next note wakes it and fades in.
    REQUIRE(rig.inst->edit(2, 0.0));
    REQUIRE(rig.block({on}));
    CHECK(rig.out.l[0] < 0.05f); // the first block after a restart fades in
    CHECK(rig.out.l[63] == 0.5f);
    CHECK(rig.fx->gestures == 2); // begin was sent again after reactivation
    REQUIRE(rig.inst->endEdit(2));
    REQUIRE(rig.block());
    CHECK(rig.fx->gestures == 3);
    CHECK(rig.out.l[0] == 0.5f);

    SECTION("an instance the audio thread does not use restarts at once")
    {
        Rig idle;
        idle.activate();
        idle.inst->requestRestart();
        idle.inst->idle(0);
        CHECK(idle.inst->restarts() == 1);
        CHECK(idle.fx->starts == 0);
    }
}

TEST_CASE("clap: reject invalid ports on restart and resume with a valid layout", "[plugin][clap][restart]")
{
    Rig rig;
    rig.activate();
    const auto on = plugintest::note(NK::On, 0, 60, 127, 1);
    REQUIRE(rig.block({on}));

    rig.fx->outputChannels = 0;
    rig.inst->requestRestart();
    rig.inst->idle(0);
    REQUIRE(rig.inst->restartPending());
    rig.block(); // finish with the old, still active layout
    rig.inst->idle(1);
    CHECK_FALSE(rig.inst->restartPending());
    CHECK_FALSE(rig.inst->active());
    CHECK(rig.fx->deactivates == 1);
    CHECK(rig.fx->activates == 1);
    CHECK_FALSE(rig.inst->activate(44100.0));
    const int processes = rig.fx->processes.load();
    CHECK_FALSE(rig.block({on}));
    CHECK(rig.fx->processes == processes);

    rig.fx->outputChannels = 1;
    rig.inst->requestRestart();
    rig.inst->idle(2);
    CHECK_FALSE(rig.inst->restartPending());
    REQUIRE(rig.inst->active());
    CHECK(rig.inst->ports().outChannels == 1);
    CHECK(rig.fx->activates == 2);
    REQUIRE(rig.block({on}));
    CHECK(rig.out.l.back() == 0.5f);
    CHECK(rig.out.r == rig.out.l);
    CHECK(rig.inst->processErrors() == 0);
    CHECK(rig.fx->wrongThread == 0);
}

TEST_CASE("clap: detach lets the audio thread stop processing before an unmount", "[plugin][clap][threads]")
{
    Rig rig;
    rig.activate();
    REQUIRE(rig.block({plugintest::note(NK::On, 0, 60, 127, 1)}));
    CHECK_FALSE(rig.inst->detach());
    rig.block();
    CHECK(rig.inst->detach());
    CHECK(rig.fx->stops == 1);
    CHECK_FALSE(rig.block({plugintest::note(NK::On, 0, 62, 127, 2)})); // detached: dropped
    rig.inst->attach();
    REQUIRE(rig.block({plugintest::note(NK::On, 0, 62, 127, 3)}));
    CHECK_FALSE(rig.inst->detach());
    rig.block();
    REQUIRE(rig.inst->detach());
    rig.inst.reset();
    CHECK(rig.fx->wrongThread == 0); // every stop_processing ran on the audio thread
}

TEST_CASE("clap: one load and init per binary; live and offline hosts run instances side by side",
          "[plugin][clap][registry][concurrency]")
{
    DsoRegistry reg;
    std::vector<std::unique_ptr<Instance>> keep;
    for (const char* id : {"test.synth.clap", "test.synth.midi", "test.synth.clap"})
    {
        auto r = Instance::create(reg, plugintest::behaviourFixture(), id, Role::Instrument);
        REQUIRE(r);
        keep.push_back(std::move(r.value()));
    }
    const int* inits = static_cast<const int*>(keep.front()->dso().factory("org.freesp16.test.init-count"));
    REQUIRE(inits != nullptr);
    CHECK(*inits == 1);
    CHECK(reg.loaded() == 1);
    keep.clear();
    auto missing = Instance::create(reg, plugintest::fixture("no-such.clap"), "", Role::Instrument);
    CHECK_FALSE(missing);
    auto wrongId = Instance::create(reg, plugintest::behaviourFixture(), "test.nothing", Role::Instrument);
    CHECK_FALSE(wrongId);

    // Two threads, each the main and the audio thread of its own instances (the offline render worker and the live
    // host), create, play and destroy instances of the same binary at once: init and create are serialised by the
    // registry, the outputs are identical.
    std::vector<float> sums(2, 0.0f);
    std::vector<std::uint64_t> violations(2, 0);
    auto worker = [&](int w) {
        for (int round = 0; round < 20; ++round)
        {
            auto r = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.both", Role::Instrument);
            if (! r || ! r.value()->activate(44100.0))
                return;
            auto& inst = *r.value();
            Block out;
            engine::BlockContext ctx;
            {
                base::rt::ScopedRealtimeThread rt; // the same thread is "audio" for process()
                for (int k = 0; k < 8; ++k)
                {
                    if (k == 0)
                        inst.pushNote(plugintest::note(NK::On, 5, 60, 100, 1));
                    if (inst.process(ctx, nullptr, nullptr, out.l.data(), out.r.data()))
                        for (float v : out.l)
                            sums[static_cast<std::size_t>(w)] += v;
                }
            }
            violations[static_cast<std::size_t>(w)] += inst.hostThreadViolations();
        }
    };
    std::thread a(worker, 0), b(worker, 1);
    a.join();
    b.join();
    CHECK(sums[0] > 0.0f);
    CHECK(sums[0] == sums[1]);
    CHECK(violations[0] == 0);
    CHECK(violations[1] == 0);
    CHECK(reg.loaded() == 1);
}

TEST_CASE("clap: a restart resumes a gesture before pending edits or its end", "[plugin][clap][restart]")
{
    Rig rig;
    rig.activate();
    constexpr clap_id gain = 1;
    REQUIRE(rig.inst->beginEdit(gain));
    REQUIRE(rig.block());
    REQUIRE(rig.fx->gestures == 1);
    rig.inst->requestRestart();
    rig.inst->idle(0);
    REQUIRE(rig.inst->restartPending());
    REQUIRE(rig.block()); // fade out and detach before another UI edit
    REQUIRE(rig.inst->edit(gain, 0.6));
    bool ended = false;
    SECTION("the edit ends before the restart")
    {
        REQUIRE(rig.inst->endEdit(gain));
        ended = true;
    }
    SECTION("the edit ends after the restart") {}
    rig.inst->idle(1);
    REQUIRE(rig.inst->restarts() == 1);
    REQUIRE(rig.block());
    CHECK(rig.fx->gesturesBeforeLastValue == 2);
    if (! ended)
    {
        REQUIRE(rig.inst->endEdit(gain));
        REQUIRE(rig.block());
    }
    CHECK(rig.fx->gestures == 3);
}

// After start-up the app has locked its memory (mlockall(MCL_CURRENT)); a library opened later is not covered, so the
// registry locks its segments (W1.1). The test process need not lock its own memory: it only reports it as locked.
// The fixture holds a GNU unique symbol, so glibc keeps it loaded after its registry closes: the case without the
// lock runs first, before anything has locked its pages.
TEST_CASE("clap: a library loaded after the app locked its memory is locked while loaded", "[plugin][clap][registry]")
{
    if (const char* why = plugintest::lockedMappingsUnavailable())
        SKIP(why);
    const std::string path = std::filesystem::canonical(plugintest::behaviourFixture()).string();
    struct Reset
    {
        ~Reset() { base::os::assumeCurrentMemoryLocked(false); }
    } reset;
    {
        // Not locked when the app has not locked its memory (the probe process, a desktop run without the privilege).
        DsoRegistry reg;
        REQUIRE(reg.acquire(path));
        const auto unlocked = plugintest::lockedMappings(path);
        REQUIRE(unlocked.mappings > 0);
        REQUIRE(unlocked.lockedKiB == 0);
    }
    base::os::assumeCurrentMemoryLocked(true);
    DsoRegistry reg;
    REQUIRE(reg.acquire(path));
    const auto loaded = plugintest::lockedMappings(path);
    REQUIRE(loaded.mappings > 0);
    CHECK(loaded.rssKiB > 0);
    CHECK(loaded.lockedKiB == loaded.rssKiB);
}

TEST_CASE("clap: a warm-up runs the first blocks on the message thread, marked as the audio thread",
          "[plugin][clap][threads][warmup]")
{
    Rig rig;
    CHECK_FALSE(rig.inst->warmUp(3)); // not active: nothing runs
    CHECK(rig.fx->starts.load() == 0);
    rig.activate();
    REQUIRE(rig.inst->warmUp(3));
    CHECK(rig.fx->starts.load() == 1);
    CHECK(rig.fx->processes.load() == 3);
    CHECK(rig.fx->stops.load() == 1);
    CHECK(rig.fx->wrongThread.load() == 0); // start, process and stop asked is_audio_thread and got yes
    CHECK(rig.fx->lastSteadyTime.load() == -1);
    CHECK(rig.fx->lastFrames.load() == static_cast<std::uint32_t>(engine::kBlockFrames));
    CHECK_FALSE(rig.inst->processingNow()); // stopped again: the audio thread starts it on demand
    CHECK_FALSE(rig.inst->onAudioThread()); // and this thread is no longer its audio thread

    // The audio thread then starts it as before; the message thread is no longer the audio thread.
    CHECK(rig.block({plugintest::note(NK::On, 0, 60, 100, 1)}));
    CHECK(rig.fx->starts.load() == 2);
    CHECK(rig.fx->noteOns.load() == 1);
    CHECK(rig.fx->lastSteadyTime.load() >= 0);
    CHECK(rig.fx->wrongThread.load() == 0);
    CHECK(rig.inst->processingNow());
    CHECK_FALSE(rig.inst->warmUp(1)); // processing: not again
    CHECK(rig.fx->starts.load() == 2);
}

TEST_CASE("clap: a value the plug-in reports in its warm-up reaches the cache", "[plugin][clap][warmup]")
{
    Rig rig;
    rig.activate();
    rig.fx->selfGain = 0.25; // its next process() sets Gain and reports it
    REQUIRE(rig.inst->warmUp(1));
    rig.inst->idle(0);
    CHECK(rig.inst->value(1) == Catch::Approx(0.25));
    // The audio thread pushes the next reports (its side of the queue is free again).
    rig.fx->selfGain = 0.5;
    rig.block({plugintest::note(NK::On, 0, 60, 100, 1)});
    rig.inst->idle(16);
    CHECK(rig.inst->value(1) == Catch::Approx(0.5));
}

TEST_CASE("clap: a process request a plug-in makes in its warm-up does not wake it", "[plugin][clap][warmup]")
{
    Rig rig;
    rig.activate();
    rig.fx->localSequence = true; // asks for process() in every block it runs
    REQUIRE(rig.inst->warmUp(2));
    CHECK(rig.fx->starts.load() == 1);
    for (int k = 0; k < 4; ++k)
        CHECK_FALSE(rig.block()); // no note, no edit, no PLAY: it sleeps, as it did before the warm-up existed
    CHECK(rig.fx->starts.load() == 1);
    CHECK_FALSE(rig.inst->processingNow());
    CHECK(rig.block({plugintest::note(NK::On, 0, 60, 100, 1)})); // a note wakes it
    CHECK(rig.fx->starts.load() == 2);
    rig.fx->localSequence = false;
}

TEST_CASE("clap: an instrument that takes TRANSPOSE is told before its first block, at a change, a reset and a restart",
          "[plugin][clap][transpose]")
{
    Rig rig("test.synth.transpose", 1); // it sleeps once it is quiet
    auto& inst = *rig.inst;
    auto& fx = *rig.fx;
    fx.releaseFrames = 0;
    const auto on = plugintest::note(NK::On, 0, 60, 127, 1), off = plugintest::note(NK::Off, 0, 60, 0, 1);
    CHECK(inst.takesTranspose());
    rig.activate();
    CHECK(fx.transposeCalls == 0); // not on the message thread
    REQUIRE(inst.warmUp(2));       // its first blocks: 0, the track's value is not known yet
    CHECK(fx.transposeCalls == 1);
    CHECK(fx.transpose == 0);

    // The value alone does not wake it; it has it before the note that does.
    rig.audio.run([&] { inst.setTranspose(7); });
    CHECK_FALSE(rig.block());
    CHECK(fx.transposeCalls == 1);
    REQUIRE(rig.block({on}));
    CHECK(fx.transposeCalls == 2);
    CHECK(fx.lastKey == 60);
    CHECK(fx.lastPitch == 67);
    rig.block();
    rig.audio.run([&] { inst.setTranspose(7); });
    rig.block();
    CHECK(fx.transposeCalls == 2); // once a change
    rig.audio.run([&] { inst.setTranspose(-12); });
    rig.block({off, on});
    CHECK(fx.transposeCalls == 3);
    CHECK(fx.lastPitch == 48);
    rig.audio.run([&] { inst.setTranspose(0); }); // back to 0 is a change too
    rig.block({off, on});
    CHECK(fx.transposeCalls == 4);
    CHECK(fx.lastPitch == 60);

    rig.audio.run([&] {
        inst.setTranspose(5);
        inst.resetNow();
    });
    CHECK(fx.resets == 1);
    rig.block({on});
    CHECK(fx.lastPitch == 65);
    CHECK(fx.transposeCalls == 5);
    rig.audio.run([&] { inst.resetNow(); }); // the same value: told again
    rig.block({on});
    CHECK(fx.lastPitch == 65);
    CHECK(fx.transposeCalls == 6);

    inst.requestRestart();
    inst.idle(0);
    rig.block();
    inst.idle(1);
    REQUIRE(inst.restarts() == 1);
    REQUIRE(fx.activates == 2);
    rig.block({on});
    CHECK(fx.lastPitch == 65);
    CHECK(fx.transposeCalls == 7);

    CHECK(fx.untoldBlocks == 0);
    CHECK(fx.wrongThread == 0);
    CHECK(inst.hostThreadViolations() == 0);
}

TEST_CASE("clap: a wrong track-transpose struct counts as none, and a restart asks the plug-in again",
          "[plugin][clap][transpose]")
{
    CHECK_FALSE(Rig("test.synth.clap").inst->takesTranspose());
    CHECK_FALSE(Rig("test.synth.sequencer").inst->takesTranspose());
    Rig rig("test.synth.transpose");
    REQUIRE(rig.inst->takesTranspose());
    rig.activate();
    const auto on = plugintest::note(NK::On, 0, 60, 127, 1);
    const auto restart = [&] {
        rig.inst->requestRestart();
        rig.inst->idle(0);
        rig.block();
        rig.inst->idle(1);
        REQUIRE_FALSE(rig.inst->restartPending());
    };
    rig.audio.run([&] { rig.inst->setTranspose(3); });
    REQUIRE(rig.block({on}));
    CHECK(rig.fx->lastPitch == 63);
    for (const int fault : {1, 2, 3}) // another version, too short, no callback
    {
        CAPTURE(fault);
        rig.fx->transposeFault = fault;
        auto fresh = Instance::create(rig.reg, plugintest::behaviourFixture(), "test.synth.transpose", Role::Instrument);
        REQUIRE(fresh);
        CHECK_FALSE(fresh.value()->takesTranspose());
        restart();
        CHECK_FALSE(rig.inst->takesTranspose());
        const int calls = rig.fx->transposeCalls;
        REQUIRE(rig.block({on})); // it plays on without, and is never called
        CHECK(rig.fx->lastPitch == 60);
        CHECK(rig.fx->transposeCalls == calls);
    }
    rig.fx->transposeFault = 0;
    restart();
    CHECK(rig.inst->takesTranspose());
    REQUIRE(rig.block({on}));
    CHECK(rig.fx->lastPitch == 63);
}
