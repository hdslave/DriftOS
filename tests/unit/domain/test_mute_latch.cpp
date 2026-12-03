// domain::Performer's mute latch (freesp16) over a real engine: stopped, the picked tracks change at once (one undo
// step); playing, they are armed (a muted track to unmute, the others to mute) and change in the engine's mixer at the
// end of the pass, the MuteLatch events write them into the model (one undo step); picking nothing or STOP cancels.
#include "domain/Performer.h"

#include "base/rt/RealtimeContract.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <vector>

using domain::Performer;
using engine::Engine;
using engine::EngineEvent;

namespace
{
struct Rig
{
    std::unique_ptr<Engine> engine = [] {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig {});
        return e;
    }();
    engine::bridge::EngineBridge bridge {*engine};
    edit::CommandBus bus;
    Performer perf {bus, &bridge};
    std::vector<EngineEvent> other; // events the performer left alone

    // Runs blocks and hands every event to the performer; stops early once `until` says so.
    template <class Until> int run(int blocks, Until until)
    {
        std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
        std::array<float*, Engine::kOutputs> out {};
        for (int c = 0; c < Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
        std::array<const float*, 2> in {l.data(), r.data()};
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.in = in.data();
            io.numIn = 2;
            io.out = out.data();
            io.numOut = Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                engine->process(io);
            }
            bridge.collect();
            EngineEvent e;
            while (engine->events().pop(e))
                if (! perf.onEngineEvent(e))
                    other.push_back(e);
            const auto f = engine->uiFeed();
            perf.observe(f.playing, f.scene, f.pattern, f.blocks);
            if (until())
                return k + 1;
        }
        return -1;
    }
    int run(int blocks)
    {
        return run(blocks, [] { return false; });
    }
    const model::Track& track(int t) const { return bus.project().scenes[0].tracks[static_cast<std::size_t>(t)]; }
};

constexpr int kPassBlocks = 88200 / engine::kBlockFrames + 1; // 16 steps at 120 BPM, 44.1 kHz
} // namespace

TEST_CASE("mute latch stopped: the picked tracks change at once, one undo step", "[latch]")
{
    Rig r;
    r.perf.toggleMute(0, 3); // track 4 muted
    CHECK(r.perf.armMutes(0, (1u << 1) | (1u << 3)));
    CHECK(r.track(1).mute);
    CHECK_FALSE(r.track(3).mute);
    CHECK_FALSE(r.perf.muteArmed());
    CHECK(r.perf.undo());
    CHECK_FALSE(r.track(1).mute);
    CHECK(r.track(3).mute);
}

TEST_CASE("mute latch playing: armed, changed in the mixer at the pass end, then in the model", "[latch]")
{
    Rig r;
    r.perf.toggleMute(0, 3); // track 4 muted (in the model)
    r.perf.play();
    r.run(200); // into the first pass
    REQUIRE(r.perf.playing());
    CHECK(r.perf.armMutes(0, (1u << 1) | (1u << 3)));
    CHECK(r.perf.muteArmed());
    CHECK(r.perf.armedToMute() == (1u << 1));
    CHECK(r.perf.armedToUnmute() == (1u << 3));
    CHECK_FALSE(r.track(1).mute); // nothing yet
    r.run(10);
    CHECK(r.engine->switcher().armedMute() == (1u << 1));
    CHECK(r.engine->switcher().armedUnmute() == (1u << 3));
    const int blocks = r.run(2 * kPassBlocks, [&] { return ! r.perf.muteArmed(); });
    REQUIRE(blocks > 0);
    CHECK(blocks + 210 <= kPassBlocks + 2); // at the end of the first pass
    CHECK(r.track(1).mute);
    CHECK_FALSE(r.track(3).mute);
    CHECK(r.engine->mixer().strip(0, 1).mute);
    CHECK_FALSE(r.engine->mixer().strip(0, 3).mute);
    CHECK(r.perf.undo()); // the landed latch is one undo step
    CHECK_FALSE(r.track(1).mute);
    CHECK(r.track(3).mute);
}

TEST_CASE("mute latch: a re-pick keeps an armed track's action; picking nothing disarms; STOP cancels", "[latch]")
{
    Rig r;
    r.perf.play();
    r.run(100);
    r.perf.armMutes(0, 1u << 5);
    CHECK(r.perf.armedToMute() == (1u << 5));
    r.perf.armMutes(0, (1u << 5) | (1u << 6));
    CHECK(r.perf.armedToMute() == ((1u << 5) | (1u << 6)));
    CHECK_FALSE(r.perf.takeArmCanceled());
    r.perf.armMutes(0, 0);
    CHECK_FALSE(r.perf.muteArmed());
    CHECK(r.perf.takeArmCanceled());
    CHECK_FALSE(r.perf.takeArmCanceled()); // once
    r.run(10);
    CHECK(r.engine->switcher().armedMute() == 0);

    r.perf.armMutes(0, 1u << 2);
    r.run(10);
    r.perf.stop();
    r.run(40, [&] { return ! r.perf.muteArmed(); });
    CHECK_FALSE(r.perf.muteArmed());
    CHECK(r.perf.takeArmCanceled());
    CHECK_FALSE(r.track(2).mute);
}

TEST_CASE("mute latch: a selection fits in one message and a full queue leaves it unchanged", "[latch]")
{
    using engine::bridge::ControlId;
    using engine::bridge::EngineBridge;
    Rig r;
    r.perf.play();
    r.run(10);

    for (std::size_t i = 1; i < EngineBridge::kMsgCapacity; ++i)
        REQUIRE(r.bridge.control(ControlId::RibbonHold, 0.0f));
    constexpr std::uint16_t picked = (1u << 1) | (1u << 15);
    CHECK(r.perf.armMutes(0, picked));
    CHECK(r.bridge.dropped() == 0);
    r.run(10);
    CHECK(r.engine->switcher().armedMute() == picked);
    CHECK(r.perf.armedToMute() == picked);

    for (std::size_t i = 0; i < EngineBridge::kMsgCapacity; ++i)
        REQUIRE(r.bridge.control(ControlId::RibbonHold, 0.0f));
    CHECK_FALSE(r.perf.armMutes(0, 1u << 2));
    CHECK(r.perf.armedToMute() == picked);
    r.run(10);
    CHECK(r.engine->switcher().armedMute() == picked);
}
