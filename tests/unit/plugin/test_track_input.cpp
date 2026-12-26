// A CLAP plug-in that listens to tracks (org.sixteen.track-input/1): told how many there are and which it is on before
// every activation, asked on the audio thread for the track of each of its other inputs, never of its main one, and
// given that track's last block there, or silence for none, its own, one out of range and one that makes no sound; the
// sound of a track it asked for wakes it; a struct that does not fit is refused. The routing through the engine is
// tests/unit/engine/test_track_feed.cpp's.
#include "PluginTestUtil.h"
#include "base/TrackFeed.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotState.h"
#include "plugin/host/PluginFxSlots.h"
#include "plugin/host/PluginTracks.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstring>
#include <memory>
#include <utility>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;
using plugintest::Block;

namespace
{
constexpr int kN = engine::kBlockFrames;
constexpr const char* kId = "test.tracks";

struct Listener
{
    DsoRegistry reg;
    plugintest::AudioThread audio;
    std::unique_ptr<Instance> inst;
    std::unique_ptr<base::TrackFeed> feed = std::make_unique<base::TrackFeed>();
    base::TrackInputs tracks {feed.get(), 9, true};
    engine::BlockContext ctx {};
    std::uint32_t now = 0;
    bool start = false; // the transport starts in the next block, which starts the plug-in

    explicit Listener(Role role = Role::Instrument, int fault = 0)
    {
        auto made = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
        REQUIRE(made);
        plugintest::introspect(*made.value()).reset(); // (the fixture's numbers are the binary's)
        plugintest::introspect(*made.value()).tracksFault = fault;
        made = Instance::create(reg, plugintest::behaviourFixture(), kId, role);
        REQUIRE(made);
        inst = std::move(made.value());
        inst->setTrack(tracks.own);
        REQUIRE(inst->activate(44100.0));
        ctx.frames = kN;
    }
    ~Listener() { seen().reset(); }
    FixtureIntrospect& seen() { return plugintest::introspect(*inst); }
    static float level(int track, int i)
    {
        return 0.01f * static_cast<float>(track + 1) + 0.0001f * static_cast<float>(i);
    }
    // One engine block: the plug-in, then `sound` for each track asked for in the last one.
    Block block(bool sound = true, const float* main = nullptr)
    {
        Block out;
        audio.run(
            [&]
            {
                feed->beginBlock();
                ctx.startedThisBlock = std::exchange(start, false);
                out.wrote = inst->process(ctx, main, main, out.l.data(), out.r.data(), tracks);
                for (int t = 0; t < base::kTracks; ++t)
                    if (sound && feed->captures(t))
                    {
                        auto& b = feed->write(t);
                        for (int i = 0; i < kN; ++i)
                        {
                            b.l[i] = level(t, i);
                            b.r[i] = -0.5f * level(t, i);
                        }
                    }
            });
        return out;
    }
    void idle()
    {
        for (int k = 0; k < 6; ++k)
        {
            inst->idle(now += 16);
            audio.run([&] { inst->process(ctx, nullptr, nullptr, scratch.l.data(), scratch.r.data(), tracks); });
        }
    }
    Block scratch;
};
// What test.tracks plays of a stereo input that hears track a and a mono one that hears track b (−1: silence).
bool plays(const Block& out, int a, int b, int offset = 0, int frames = kN, float main = 0.0f)
{
    for (int i = 0; i < frames; ++i)
    {
        const auto at = static_cast<std::size_t>(i);
        const float l = a >= 0 ? Listener::level(a, offset + i) : 0.0f;
        const float x = b >= 0 ? Listener::level(b, offset + i) : 0.0f;
        const float mono = 0.5f * (x + -0.5f * x);
        if (out.l[at] != main + l + mono || out.r[at] != main + -0.5f * l + mono)
            return false;
    }
    return true;
}
} // namespace

TEST_CASE("track input: a plug-in is told its tracks before every activation, while it is inactive",
          "[plugin][track-input][clap-rules]")
{
    Listener rig;
    auto& fx = rig.seen();
    CHECK(fx.trackCalls == 1);
    CHECK(fx.trackCount == base::kTracks);
    CHECK(fx.trackOwn == 9);
    rig.inst->deactivate();
    REQUIRE(rig.inst->activate(44100.0));
    CHECK(fx.trackCalls == 2);
    rig.inst->requestRestart();
    rig.idle();
    CHECK(fx.trackCalls == 3);

    // SWAP TRACK: a sounding plug-in is not cut off to be told; it learns of the move once it rests.
    rig.start = true;
    rig.block();
    REQUIRE(rig.inst->processingNow());
    rig.inst->setTrack(4);
    rig.tracks.own = 4;
    for (int k = 0; k < 6; ++k)
    {
        rig.inst->idle(rig.now += 16);
        rig.block();
    }
    CHECK(fx.trackOwn == 9);
    fx.statusMode = 3; // SLEEP
    rig.block(false);
    rig.block(false);
    REQUIRE_FALSE(rig.inst->processingNow());
    rig.idle();
    CHECK(fx.trackOwn == 4);
    CHECK(fx.trackCalls == 4);
    rig.idle();
    CHECK(fx.trackCalls == 4); // once
    CHECK(rig.inst->active());
    CHECK(fx.untoldActivates == 0);
    CHECK(fx.trackCallsActive == 0);
    CHECK(fx.wrongThread == 0);
}

TEST_CASE("track input: each other input gets the last block of the track it asks for", "[plugin][track-input]")
{
    const auto role = GENERATE(Role::Instrument, Role::Effect);
    CAPTURE(role == Role::Effect);
    Listener rig(role);
    auto& fx = rig.seen();
    fx.wantTrack[0] = 3; // stereo: track 3
    fx.wantTrack[1] = 6; // mono: the average of track 6
    std::array<float, kN> main {};
    main.fill(0.125f);
    const float own = role == Role::Effect ? 0.125f : 0.0f; // an instrument's main input stays silent
    const auto next = [&](bool sound = true) { return rig.block(sound, main.data()); };
    rig.start = true;
    CHECK(plays(next(), -1, -1, 0, kN, own)); // asked
    CHECK(fx.sideConstant[0]);
    CHECK(fx.sideConstant[1]);
    CHECK(plays(next(), -1, -1, 0, kN, own)); // copied
    CHECK(plays(next(), 2, 5, 0, kN, own));   // heard
    CHECK_FALSE(fx.sideConstant[0]);
    CHECK_FALSE(fx.sideConstant[1]);
    fx.wantTrack[0] = 16;
    next();
    next();
    CHECK(plays(next(), 15, 5, 0, kN, own));

    for (const std::uint32_t none : {0u, 9u, 17u, 0xffffffffu}) // no track, its own, out of range
    {
        CAPTURE(none);
        fx.wantTrack[0] = none;
        for (int k = 0; k < 3; ++k)
            CHECK(plays(next(), -1, 5, 0, kN, own));
        CHECK(fx.sideConstant[0]);
        CHECK_FALSE(rig.feed->captures(8));
    }
    next(false);
    CHECK(plays(next(), -1, -1, 0, kN, own)); // a track that makes no sound
    CHECK(fx.sideConstant[1]);

    // Part of a block (UNFREEZE's handover): the same frames of the track. Unheard: asked for, and silence.
    next();
    rig.ctx.offset = 40;
    rig.ctx.frames = kN - 40;
    CHECK(plays(next(), -1, 5, 40, kN - 40, own));
    rig.ctx.offset = 0;
    rig.ctx.frames = kN;
    rig.tracks.heard = false;
    CHECK(plays(next(), -1, -1, 0, kN, own));
    CHECK(rig.feed->captures(5));
    rig.tracks.heard = true;
    CHECK(plays(next(), -1, 5, 0, kN, own)); // there at once
    CHECK(fx.wantedMain == 0);
    CHECK(fx.wrongThread == 0);

    // A caller with no tracks to give (an old instrument fading out, the warm-up): not asked, silence.
    const int asked = fx.wantedCalls;
    rig.tracks = {};
    CHECK(plays(next(), -1, -1, 0, kN, own));
    CHECK(fx.wantedCalls == asked);
}

TEST_CASE("track input: a sleeping plug-in is woken by the track it listens to", "[plugin][track-input][clap-rules]")
{
    const auto role = GENERATE(Role::Instrument, Role::Effect);
    Listener rig(role);
    auto& fx = rig.seen();
    fx.wantTrack[0] = 3;
    fx.statusMode = 3; // SLEEP after every block
    for (int k = 0; k < 4; ++k)
        rig.block(false);
    REQUIRE_FALSE(rig.inst->processingNow());
    const int runs = fx.processes, asked = fx.wantedCalls;
    CHECK_FALSE(rig.block(false).wrote);
    CHECK(fx.processes == runs);
    CHECK(fx.wantedCalls > asked); // asleep it is asked all the same
    CHECK_FALSE(rig.block(true).wrote);
    bool heard = false; // the FX slot asks without running it
    rig.audio.run([&] { heard = rig.inst->hearsTracks(rig.tracks); });
    CHECK_FALSE(heard);
    const auto out = rig.block(true);
    CHECK(out.wrote);
    CHECK(plays(out, 2, -1));
    CHECK(fx.processes == runs + 1);
    rig.audio.run([&] { heard = rig.inst->hearsTracks(rig.tracks); });
    CHECK(heard);
    CHECK(fx.wrongThread == 0);
}

TEST_CASE("track input: a struct that does not fit is refused, and the ports stay silent", "[plugin][track-input]")
{
    const int fault = GENERATE(1, 2, 3, 4); // another version, too short, no set_tracks, no wanted
    CAPTURE(fault);
    Listener rig(Role::Instrument, fault);
    auto& fx = rig.seen();
    fx.wantTrack[0] = 3;
    rig.start = true;
    for (int k = 0; k < 4; ++k)
        CHECK(plays(rig.block(), -1, -1));
    CHECK(fx.processes == 4);
    CHECK(fx.sideConstant[0]);
    CHECK(fx.trackCalls == 0);
    CHECK(fx.wantedCalls == 0);
}

TEST_CASE("track input: the hosts say which track an instrument or effect is on, after SWAP TRACK too",
          "[plugin][track-input][engine]")
{
    namespace bank = engine::fxbank;
    DsoRegistry reg;
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig {});
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    const auto lib = plugintest::behaviourFixture();
    {
        plugin::host::PluginTracks tracks(reg, *bridge, 44100.0);
        plugin::host::PluginFxSlots slots(reg, *bridge, 44100.0);
        REQUIRE(tracks.mount(0, 4, lib, kId));
        auto& fx = plugintest::introspect(tracks.node(0, 4)->instance());
        CHECK(fx.trackOwn == 5);
        tracks.exchange(0, 4, 11);
        tracks.idle(16);
        tracks.idle(32);
        CHECK(fx.trackOwn == 12);
        REQUIRE(slots.mount(0, bank::insertSlot(7, 2), lib, kId));
        CHECK(fx.trackOwn == 8);
        slots.exchange(0, 7, 1);
        slots.idle(16);
        slots.idle(32);
        CHECK(fx.trackOwn == 2);
        REQUIRE(slots.mount(0, bank::insertSlot(15, 0), lib, kId));
        CHECK(fx.trackOwn == 16);
        REQUIRE(slots.mount(0, bank::kSendSlot, lib, kId));
        CHECK(fx.trackOwn == 0);
        fx.trackOwn = -1;
        REQUIRE(slots.mount(0, bank::kMasterSlot, lib, kId));
        CHECK(fx.trackOwn == 0);
        CHECK(fx.untoldActivates == 0);
        fx.reset();
    }
    bridge.reset();
}
