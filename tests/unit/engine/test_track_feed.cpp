// The tracks' sound for plug-ins that listen to them (base/TrackFeed.h, org.sixteen.track-input/1), through the engine:
// a listener hears a track exactly one block late, after its pan and mute and before its fader; the output is the same
// bits however the tracks are shared out over two threads; nothing is copied while nobody asks; a listener knows the
// track it is on, after SWAP TRACK too; and a track that starts wakes a sleeping insert that listens to it. The
// listeners here stand in for the plug-ins (tests/unit/plugin/test_track_input.cpp has the CLAP side).
#include "base/TrackFeed.h"
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/TrackExchange.h"
#include "engine/fx/FxSlotState.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/scene/SceneImage.h"
#include "fx/FxProcessor.h"
#include "fx/effects/Plugin.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace
{
using base::TrackFeed;
using base::TrackInputs;
using engine::Engine;
using engine::bridge::InstallKind;
using Split = engine::mix::TrackSlots::HelperSplit;
constexpr int kN = base::kBlockFrames;

struct Pair
{
    std::array<float, kN> l {}, r {};
    friend bool operator== (const Pair&, const Pair&) = default;
    bool silent() const { return *this == Pair {}; }
};

// Asks for track `wants` (from 0; −1: none) in every block and keeps what it got.
struct Ear
{
    int wants = -1;
    float gain = 0.0f; // of what it hears, in what it plays
    std::chrono::microseconds busy {0}; // how long it keeps its thread first
    TrackInputs tracks;
    std::optional<Pair> heard; // in the last block it ran
    int runs = 0;

    void listen(float* l, float* r) noexcept
    {
        ++runs;
        heard.reset();
        for (const auto end = std::chrono::steady_clock::now() + busy; std::chrono::steady_clock::now() < end;)
            ;
        if (tracks.feed == nullptr || wants < 0)
            return;
        tracks.feed->want(wants);
        const auto* sound = tracks.heard ? tracks.feed->sound(wants) : nullptr;
        if (sound == nullptr)
            return;
        heard.emplace();
        std::copy_n(sound->l, kN, heard->l.begin());
        std::copy_n(sound->r, kN, heard->r.begin());
        for (int i = 0; i < kN; ++i)
        {
            l[i] += gain * sound->l[i];
            r[i] += gain * sound->r[i];
        }
    }
};

struct EarEffect final : fx::HostedEffect
{
    Ear ear;
    void process(const fx::ProcessContext&, float* l, float* r) noexcept override { ear.listen(l, r); }
    void setMix(float) noexcept override {}
    void setBypass(bool) noexcept override {}
    int latencySamples() const noexcept override { return 0; }
    void drop(const fx::ProcessContext&) noexcept override {}
    void setTracks(const TrackInputs& tracks) noexcept override { ear.tracks = tracks; }
    bool hearsTracks() noexcept override
    {
        if (ear.tracks.feed == nullptr || ear.wants < 0)
            return false;
        ear.tracks.feed->want(ear.wants);
        const auto* sound = ear.tracks.feed->sound(ear.wants);
        const auto loud = [](float x) { return x != 0.0f; };
        return sound != nullptr &&
               (std::any_of(sound->l, sound->l + kN, loud) || std::any_of(sound->r, sound->r + kN, loud));
    }
    int tailFrames() const noexcept override { return 0; }
};

struct EarInstrument final : engine::sources::InstrumentSource
{
    Ear ear;
    void push(const engine::notes::NoteEvent&) noexcept override {}
    void allNotesOff(int) noexcept override {}
    bool render(const engine::BlockContext& ctx, float* l, float* r) noexcept override
    {
        return renderWithInput(ctx, {}, l, r);
    }
    bool renderWithInput(const engine::BlockContext&, engine::sources::LineInput input, float* l,
                         float* r) noexcept override
    {
        ear.tracks = input.tracks;
        std::fill_n(l, kN, 0.0f);
        std::fill_n(r, kN, 0.0f);
        ear.listen(l, r);
        return ear.heard.has_value();
    }
    bool sounding() const noexcept override { return false; }
};

void keep(const void*) noexcept {} // the test owns the listeners

struct Rig
{
    std::unique_ptr<Engine> e = std::make_unique<Engine>();
    std::unique_ptr<engine::bridge::EngineBridge> bridge;
    std::unique_ptr<model::Project> project = model::newProject();
    std::uint32_t seed = 1;
    Pair input; // of the next block; random unless `quiet`
    bool quiet = false;
    Pair main; // the last block's

    explicit Rig(bool fxSleep = false)
    {
        engine::EngineConfig config;
        config.fxSleep = fxSleep;
        e->prepare(config);
        bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
        project->settings.masterVolume = 100; // 0 dB
        for (auto& scene : project->scenes)
            for (auto& track : scene.tracks)
                track.volume = 100;
    }
    ~Rig()
    {
        e->clearFxPlugins();
        bridge.reset();
    }
    model::Track& track(int t) { return project->scenes[0].tracks[static_cast<std::size_t>(t)]; }
    void line(int t) { track(t).type = model::TrackType::Thru; } // LINE IN on the track
    void scene()
    {
        REQUIRE(bridge->install(InstallKind::Scene, 0, 0, engine::scene::buildSceneImage(*project, 0, e->fx())));
    }
    void mount(int slot, const EarEffect& node)
    {
        namespace bank = engine::fxbank;
        const auto unit = static_cast<std::size_t>(slot % bank::kInsertUnits);
        auto& s = slot == bank::kMasterSlot ? project->scenes[0].masterFx
                  : slot == bank::kSendSlot ? project->scenes[0].sendFx
                                            : track(bank::trackOf(slot)).insertFx[unit];
        s.type = model::EffectType::Plugin;
        s.params[fx::effects::Plugin::kMix] = 1.0;
        s.plugin.id = "test.ear";
        REQUIRE(bridge->installRaw(InstallKind::FxPlugin, 0, slot, static_cast<const engine::fxbank::FxPlugin*>(&node),
                                   &keep));
    }
    void mount(int t, const EarInstrument& node)
    {
        track(t).type = model::TrackType::Plugin;
        REQUIRE(bridge->installRaw(InstallKind::Instrument, 0, t,
                                   static_cast<const engine::sources::InstrumentSource*>(&node), &keep));
    }
    void block()
    {
        for (auto* c : {&input.l, &input.r})
            for (auto& v : *c)
            {
                seed = seed * 1664525u + 1013904223u;
                v = quiet ? 0.0f : 0.5f * static_cast<float>(static_cast<std::int32_t>(seed)) / 2147483648.0f;
            }
        std::array<const float*, 2> in {input.l.data(), input.r.data()};
        std::array<float*, Engine::kOutputs> out {};
        out[0] = main.l.data();
        out[1] = main.r.data();
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = kN;
        {
            base::rt::ScopedRealtimeThread rt;
            e->process(io);
        }
        bridge->collect();
    }
};
constexpr int kSource = 6, kListener = 2; // the listener renders before the track it hears
} // namespace

TEST_CASE("track feed: asked in one block, copied in the next, heard in the one after", "[engine][track-input]")
{
    const auto feed = std::make_unique<TrackFeed>();
    const auto put = [&](int track, float v)
    {
        REQUIRE(feed->captures(track));
        auto& b = feed->write(track);
        std::fill_n(b.l, kN, v);
        std::fill_n(b.r, kN, -v);
    };
    feed->beginBlock();
    CHECK_FALSE(feed->captures(4)); // nobody asked
    CHECK(feed->sound(4) == nullptr);
    feed->want(4);
    CHECK_FALSE(feed->captures(4)); // the tracks may have rendered already
    feed->beginBlock();
    CHECK(feed->sound(4) == nullptr);
    CHECK_FALSE(feed->captures(5));
    feed->want(4);
    put(4, 0.25f);
    CHECK(feed->sound(4) == nullptr); // this block's sound is nobody's yet
    feed->beginBlock();
    REQUIRE(feed->sound(4) != nullptr);
    CHECK(feed->sound(4)->l[kN - 1] == 0.25f);
    CHECK(feed->sound(4)->r[0] == -0.25f);
    CHECK(feed->sound(5) == nullptr);
    put(4, 0.5f);
    CHECK(feed->sound(4)->l[0] == 0.25f); // written beside what is heard
    feed->beginBlock();                   // nobody asked again
    CHECK_FALSE(feed->captures(4));
    REQUIRE(feed->sound(4) != nullptr);
    CHECK(feed->sound(4)->l[0] == 0.5f);
    feed->want(4);
    feed->beginBlock(); // asked for, but the track makes no sound
    CHECK(feed->captures(4));
    CHECK(feed->sound(4) == nullptr);
    feed->beginBlock();
    CHECK(feed->sound(4) == nullptr);
}

TEST_CASE("track feed: a track is heard one block late, after its pan and mute, before its fader",
          "[engine][track-input]")
{
    // Two engines of the same input. In both a listener on another track hears the source track and plays nothing; in
    // the second the source's fader moves. The first one's MAIN is therefore the source at unity: what both listeners
    // must hear a block later, to the bit.
    Rig plain, faded;
    EarEffect insert[2];
    EarInstrument instrument[2];
    Rig* const rigs[] = {&plain, &faded};
    for (int i = 0; i < 2; ++i)
    {
        rigs[i]->line(kSource);
        insert[i].ear.wants = instrument[i].ear.wants = kSource;
        rigs[i]->mount(engine::fxbank::insertSlot(kListener, 0), insert[i]);
        rigs[i]->mount(kListener + 8, instrument[i]);
        rigs[i]->scene();
    }
    Pair last;
    const auto run = [&](int blocks)
    {
        for (int k = 0; k < blocks; ++k)
        {
            for (auto* rig : rigs)
                rig->block();
            for (int i = 0; i < 2; ++i)
            {
                INFO("listener " << i << ", block " << k);
                REQUIRE(insert[i].ear.heard.value_or(Pair {}) == last);
                REQUIRE(instrument[i].ear.heard.value_or(Pair {}) == last);
            }
            last = plain.main;
        }
    };
    const auto both = [&](auto change)
    {
        for (auto* rig : rigs)
        {
            change(*rig);
            rig->scene();
        }
    };
    for (int k = 0; k < 3; ++k) // the track fades in; the first request is answered from the third block on
        for (auto* rig : rigs)
            rig->block();
    last = plain.main;
    run(20); // unity
    REQUIRE_FALSE(plain.main.silent());
    both([](Rig& rig) { rig.track(kSource).pan = -30; });
    run(20); // its ramp, then steady
    REQUIRE(plain.main.l != plain.main.r);
    faded.track(kSource).volume = 0;
    faded.scene();
    run(20);
    CHECK(faded.main.silent()); // the fader hides the track from the mix, not from the listeners
    CHECK_FALSE(insert[1].ear.heard->silent());
    both([](Rig& rig) { rig.track(kSource).mute = true; });
    run(20);
    CHECK(plain.main.silent()); // MUTE = STOP SOUND stops the track: nothing to hear
    CHECK_FALSE(insert[0].ear.heard.has_value());
    CHECK_FALSE(instrument[0].ear.heard.has_value());
    both([](Rig& rig) { rig.track(kSource).muteMode = model::MuteMode::Steps; });
    run(20);
    CHECK_FALSE(plain.main.silent()); // MUTE = STOP STEPS leaves a sounding track sounding
    CHECK(insert[0].ear.heard.has_value());
    both(
        [](Rig& rig)
        {
            rig.track(kSource).mute = false;
            rig.track(kSource).muteMode = model::MuteMode::Sound;
            rig.track(kListener).solo = true;
        });
    run(20);
    CHECK_FALSE(insert[0].ear.heard.has_value()); // SOLO of another track mutes it
}

TEST_CASE("track feed: the same bits however the tracks are shared out", "[engine][track-input][forkjoin]")
{
    // Listeners of every kind, some rendering before the track they hear and some after it, one hearing another and two
    // hearing each other. Tracks that host a plug-in stay on one thread, so the ones that hear a plain track (d, a) are
    // those whose order against it depends on the helper.
    struct Side
    {
        Rig rig;
        EarInstrument a, b;
        EarEffect c, d, send, master;
        Side()
        {
            rig.line(0);
            rig.line(3);
            rig.line(11);
            rig.line(12);
            rig.track(0).pan = -20;
            rig.track(0).send.amount = 60;
            rig.track(11).pan = 35;
            const auto wire = [](Ear& ear, int wants)
            {
                ear.wants = wants;
                ear.gain = 0.4f;
            };
            wire(a.ear, 11);
            wire(b.ear, 10); // the feedback loop: 10 hears 1
            wire(c.ear, 1);
            wire(d.ear, 12);
            d.ear.busy = std::chrono::microseconds(100); // the first track: the helper's are done before it listens
            wire(send.ear, 11);
            wire(master.ear, 5);
            rig.mount(5, a);
            rig.mount(1, b);
            rig.mount(engine::fxbank::insertSlot(10, 1), c);
            rig.line(10);
            rig.mount(engine::fxbank::insertSlot(0, 0), d);
            rig.mount(engine::fxbank::kSendSlot, send);
            rig.mount(engine::fxbank::kMasterSlot, master);
            rig.scene();
        }
    };
    Side one;
    struct Shared
    {
        Side side;
        engine::parallel::ForkJoin fj;
        std::thread helper {[this] { fj.workerLoop(); }};
        explicit Shared(Split split)
        {
            while (! fj.hasWorker())
                std::this_thread::yield();
            side.rig.e->setForkJoin(&fj, split);
        }
        ~Shared()
        {
            side.rig.e->setForkJoin(nullptr);
            fj.stop();
            helper.join();
        }
    };
    Shared fixed(Split::Fixed), alternating(Split::Alternating), adaptive(Split::Adaptive);
    for (int k = 0; k < 400; ++k)
    {
        one.rig.block();
        for (auto* two : {&fixed, &alternating, &adaptive})
        {
            two->side.rig.block();
            INFO("block " << k);
            REQUIRE(two->side.rig.main == one.rig.main);
            REQUIRE(two->side.master.ear.heard == one.master.ear.heard);
        }
    }
    CHECK(fixed.fj.forks() > 0);
    for (const auto* ear : {&one.a.ear, &one.b.ear, &one.c.ear, &one.d.ear, &one.send.ear, &one.master.ear})
    {
        REQUIRE(ear->heard.has_value());
        CHECK_FALSE(ear->heard->silent());
    }
}

TEST_CASE("track feed: nothing is copied while no plug-in asks, and only what is asked for", "[engine][track-input]")
{
    Rig rig;
    EarEffect effect;
    rig.line(kSource);
    rig.line(kSource + 1);
    rig.mount(engine::fxbank::insertSlot(kListener, 0), effect);
    rig.scene();
    const auto copied = [&]
    {
        std::uint32_t tracks = 0;
        for (int t = 0; t < engine::kTracks; ++t)
            if (rig.e->buffers().trackFeed.captures(t) || rig.e->buffers().trackFeed.sound(t) != nullptr)
                tracks |= 1u << t;
        return tracks;
    };
    for (int k = 0; k < 10; ++k)
    {
        rig.block();
        REQUIRE(copied() == 0);
    }
    REQUIRE(effect.ear.runs == 10);
    REQUIRE_FALSE(rig.main.silent());
    effect.ear.wants = kSource;
    for (int k = 0; k < 4; ++k)
        rig.block();
    CHECK(copied() == 1u << kSource);
    effect.ear.wants = -1;
    for (int k = 0; k < 3; ++k)
        rig.block();
    CHECK(copied() == 0);
}

TEST_CASE("track feed: a listener knows its own track, after SWAP TRACK too; SEND and MASTER are on none",
          "[engine][track-input][track-exchange]")
{
    Rig rig;
    EarEffect insert, third, send, master;
    EarInstrument instrument;
    rig.mount(engine::fxbank::insertSlot(kListener, 0), insert);
    rig.mount(engine::fxbank::insertSlot(kSource, 2), third);
    rig.mount(engine::fxbank::kSendSlot, send);
    rig.mount(engine::fxbank::kMasterSlot, master);
    rig.mount(kListener, instrument);
    rig.scene();
    rig.block();
    CHECK(insert.ear.tracks.own == kListener + 1);
    CHECK(third.ear.tracks.own == kSource + 1);
    CHECK(send.ear.tracks.own == 0);
    CHECK(master.ear.tracks.own == 0);
    CHECK(instrument.ear.tracks.own == kListener + 1);
    for (const auto* ear : {&insert.ear, &third.ear, &send.ear, &master.ear, &instrument.ear})
        CHECK(ear->tracks.feed == &rig.e->buffers().trackFeed);

    std::swap(rig.track(kListener), rig.track(kSource)); // as domain::EngineSync posts it
    auto x = std::make_unique<engine::bridge::TrackExchange>();
    x->scene = 0;
    x->a = kListener;
    x->b = kSource;
    x->image = *engine::scene::buildSceneImage(*rig.project, 0, rig.e->fx());
    REQUIRE(rig.bridge->installTrackExchange(std::move(x)));
    rig.block();
    CHECK(insert.ear.tracks.own == kSource + 1);
    CHECK(third.ear.tracks.own == kListener + 1);
    CHECK(instrument.ear.tracks.own == kSource + 1);
}

TEST_CASE("track feed: a track that starts wakes the sleeping insert that listens to it", "[engine][track-input]")
{
    Rig rig(true);
    EarEffect effect;
    effect.ear.wants = kSource;
    effect.ear.gain = 1.0f;
    rig.line(kSource);
    rig.track(kSource).volume = 0; // MAIN is the listener alone, on a track with no sound of its own
    const int slot = engine::fxbank::insertSlot(kListener, 0);
    rig.mount(slot, effect);
    rig.scene();
    rig.quiet = true;
    for (int k = 0; k < 2 * fx::FxProcessor::kSleepBlocks; ++k)
        rig.block();
    REQUIRE(rig.e->fx().slot(slot).asleep());
    const int runs = effect.ear.runs;
    rig.block();
    REQUIRE(effect.ear.runs == runs);
    rig.quiet = false;
    for (int k = 0; k < 8; ++k)
        rig.block();
    CHECK_FALSE(rig.e->fx().slot(slot).asleep());
    CHECK(effect.ear.runs > runs);
    CHECK_FALSE(rig.main.silent());
}

TEST_CASE("track feed: a dry print gives its plug-in no other track", "[engine][track-input][pluginfreeze]")
{
    // Freeze prints one instrument alone (Engine::processInstrumentBlock): no strip runs, so there is nothing to hear.
    auto e = std::make_unique<Engine>();
    e->prepareInstrumentPrint();
    engine::bridge::EngineBridge bridge(*e);
    EarInstrument listener;
    listener.ear.wants = kSource;
    REQUIRE(bridge.installRaw(InstallKind::Instrument, 0, kListener,
                              static_cast<const engine::sources::InstrumentSource*>(&listener), &keep));
    e->router().setTrackParam(0, kListener, engine::notes::TrackField::Type,
                              static_cast<float>(model::TrackType::Plugin));
    for (int k = 0; k < 8; ++k)
    {
        {
            base::rt::ScopedRealtimeThread rt;
            e->processInstrumentBlock();
        }
        REQUIRE_FALSE(listener.ear.heard.has_value());
    }
    CHECK(listener.ear.runs == 8);
    CHECK(listener.ear.tracks.own == kListener + 1);
}
