// The effect panel's live feed with a running engine: command fx.meter makes the engine meter the slot the panel
// shows (FxMeteredSlot) and view "fx.live" reads its peaks and telemetry back from the UiFeed (the visual zone's
// IN / OUT / GR bars, the duck dot, the LIMIT LED). Without an engine there is no live view.
#include "app/EngineHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "base/rt/RealtimeContract.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "fx/EffectRegistryOrder.h"
#include "gui/popups/FxSelectView.h"
#include "gui/screens/effects/FxView.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <vector>

namespace
{
struct Rig
{
    app::EngineHost host {2, 0, 44100.0};
    edit::CommandBus bus;
    app::AppContext context;
    app::UiRouter router;
    std::vector<std::vector<float>> bufs = std::vector<std::vector<float>>(engine::Engine::kOutputs,
                                                                           std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::vector<float> silence = std::vector<float>(engine::kBlockFrames);
    std::array<const float*, engine::Engine::kInputs> in {};
    double now = 0;

    Rig()
    {
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& pr) { host.sync().apply(c, pr); });
        host.sync().installProject(bus.project());
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (auto& i : in)
            i = silence.data();
        context.bus = &bus;
        context.engine = &host;
        app::registerTrackArea(router, context);
    }
    void run(int blocks)
    {
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.in = in.data();
            io.numIn = engine::Engine::kInputs;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                host.engine().process(io);
            }
        }
        host.collect();
        bus.flush();
        router.frame(now += 16);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0) { return router.command({id, a, b, c}); }
    const gui::screens::FxLiveView* live() const
    {
        return static_cast<const gui::screens::FxLiveView*>(router.view("fx.live"));
    }
};

int choiceOf(const gui::popups::FxSelectView& v, std::string_view icon)
{
    for (std::size_t i = 0; i < v.insert.size(); ++i)
        if (v.insert[i].icon == icon)
            return static_cast<int>(i);
    return -1;
}
} // namespace

TEST_CASE("fx live: fx.meter meters the panel's slot and fx.live reads it back from the engine", "[app][fx]")
{
    Rig r;
    CHECK(r.live() == nullptr); // nothing metered yet

    const auto* sel = static_cast<const gui::popups::FxSelectView*>(r.router.view("fx.select"));
    REQUIRE(sel != nullptr);
    const int comp = choiceOf(*sel, "compressor");
    REQUIRE(comp > 0);
    REQUIRE(r.cmd("fx.select", 0, 2, comp)); // FX1 of track 3 (scene 1)
    const auto* slots = static_cast<const gui::screens::FxSlotsView*>(r.router.view("fx.slots"));
    REQUIRE(slots != nullptr);

    REQUIRE(r.cmd("fx.meter", 0, 0, 2));
    r.run(8);
    const auto* live = r.live();
    REQUIRE(live != nullptr);
    CHECK(live->valid);
    CHECK(r.host.feed().fx.meteredSlot == engine::fxbank::insertSlot(2, 0));
    CHECK(live->in[0] == 0.0f); // silence in

    // The bus page: the send slot.
    REQUIRE(r.cmd("fx.meter", 2, 0, 2));
    r.run(8);
    CHECK(r.host.feed().fx.meteredSlot == engine::fxbank::kSendSlot);
    REQUIRE(r.live() != nullptr);
    CHECK(r.live()->valid);
}

TEST_CASE("fx live: no engine, no live view", "[app][fx]")
{
    edit::CommandBus bus;
    app::AppContext ctx;
    ctx.bus = &bus;
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    CHECK_FALSE(router.command({"fx.meter", 0, 0, 0}));
    CHECK(router.view("fx.live") == nullptr);
}

TEST_CASE("fx live: an insert knob's live value is what its effect hears now, for the engine's selected track",
          "[app][fx][fx-live]")
{
    Rig r;
    const auto* sel = static_cast<const gui::popups::FxSelectView*>(r.router.view("fx.select"));
    REQUIRE(sel != nullptr);
    const int comp = choiceOf(*sel, "compressor");
    REQUIRE(comp > 0);
    REQUIRE(r.cmd("fx.select", 0, 0, comp)); // FX1 of track 1 (scene 1): the selected track without a shell
    r.run(4);
    const auto* slots = static_cast<const gui::screens::FxSlotsView*>(r.router.view("fx.slots"));
    REQUIRE(slots != nullptr);
    const auto key = slots->slots[0].columns[0];
    REQUIRE(! key.empty());
    auto& values = r.router.values();
    constexpr std::uint16_t scope = 0; // scene 1, track 1
    float v = -1.0f;
    REQUIRE(values.liveOf(key, scope, v)); // a live parameter, not moved: the knob's own value
    CHECK(v == values.get(key, scope));
    CHECK_FALSE(values.liveOf("track.volume", scope, v)); // not an FX knob
    const auto serial = values.liveSerial();

    // A step lock on every knob of FX1 (as the sequencer applies one; the engine is not running here).
    auto& bank = r.host.engine().fx();
    engine::fxbank::FxStepLocks lk;
    lk.type[0] = static_cast<std::int8_t>(fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "compressor"));
    lk.mask[0] = 0x3F;
    for (auto& x : lk.value[0])
        x = 0.9f;
    bank.applyStepLocks(0, lk);
    for (int i = 0; i < 3; ++i) // the live values are polled ≈ 30 times a second
        r.run(1);
    CHECK(values.liveSerial() != serial);
    int moved = 0;
    for (const auto k : slots->slots[0].columns)
        if (! k.empty() && values.liveOf(k, scope, v))
        {
            CHECK(v == Catch::Approx(0.9f));
            moved += values.get(k, scope) != Catch::Approx(0.9f) ? 1 : 0;
        }
    CHECK(moved > 0);
    CHECK_FALSE(values.liveOf(key, 1, v));          // track 2: the engine reports the selected track only
    CHECK_FALSE(values.liveOf(key, 1u << 4, v));    // scene 2: the engine plays scene 1

    bank.applyStepLocks(0, engine::fxbank::FxStepLocks {}); // the next trigger without a lock
    for (int i = 0; i < 3; ++i)
        r.run(1);
    REQUIRE(values.liveOf(key, scope, v));
    CHECK(v == values.get(key, scope));
}
