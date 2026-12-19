// The effect panel's live feed with a running engine: command fx.meter makes the engine meter the slot the panel
// shows (FxMeteredSlot) and view "fx.live" reads its peaks and telemetry back from the UiFeed (the visual zone's
// IN / OUT / GR bars, the duck dot, the LIMIT LED). Without an engine there is no live view.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "base/DynamicEq.h"
#include "base/rt/RealtimeContract.h"
#include "domain/FxEdits.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "fx/EffectRegistryOrder.h"
#include "gui/popups/FxSelectView.h"
#include "gui/screens/effects/FxView.h"
#include "model/Project.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <memory>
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

    explicit Rig(std::unique_ptr<model::Project> project = nullptr) : bus(std::move(project))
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
        host.takeFeed(); // as GuiHost's frame does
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

TEST_CASE("Ducker: DEPTH edits only gain and the source outline follows stopped pad hits", "[app][ducker][fx]")
{
    Rig r;
    app::GuiHost gui {r.bus, &r.host, ""};
    auto& shell = gui.shell();
    shell.selectTrack(5);
    REQUIRE(domain::selectFxType(r.bus, 0, 0, 4, model::EffectType::Ducker));
    REQUIRE(domain::setFxOption(r.bus, 0, 0, 4, "type1", 0));
    REQUIRE(shell.open("track.rack"));
    gui::DrawList dl;
    double now = 1000;
    shell.frame(dl, now); // bind the meter and let the screen transition finish
    const auto outline = [&]() -> std::uint32_t {
        dl.clear();
        shell.frame(dl, now);
        for (const auto& cmd : dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Stroke && cmd.rect.x == 96 && cmd.rect.w == 48)
                return cmd.argb;
        FAIL("Missing SOURCE outline");
        return 0;
    };
    r.run(8);
    now += 1000;
    const auto unlit = outline();
    engine::notes::NoteEvent ev;
    ev.track = 0;
    ev.velocity = 100;
    REQUIRE(r.host.engine().router().push(ev));
    r.run(20);
    now += 30;
    CHECK(shell.dirty(now));
    CHECK(outline() != unlit);
    r.run(100);
    now += 145;
    CHECK(shell.dirty(now));
    CHECK(outline() == unlit);

    const auto& effect = domain::fxSlotOf(r.bus.project(), 0, 0, 4);
    const auto& playback = r.bus.project().scenes[0].tracks[4].playback;
    const auto pitch = playback.pitchCents;
    const auto depth = effect.params[5];
    gui.control({hal::ControlEvent::Kind::Turn, hal::Control::Knob6, -4}, ++now);
    r.bus.flush();
    CHECK(effect.params[5] < depth);
    CHECK(playback.pitchCents == pitch);
}

TEST_CASE("fx live: the bars show every peak since the frame before, and nothing of a muted track", "[app][fx]")
{
    const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> buf(
        dsp::allocateSampleBuffer(44100, 2, 44100.0));
    Rig r;
    const auto* sel = static_cast<const gui::popups::FxSelectView*>(r.router.view("fx.select"));
    REQUIRE(r.cmd("fx.select", 0, 0, choiceOf(*sel, "compressor"))); // FX1 of track 1
    REQUIRE(r.cmd("fx.meter", 0, 0, 0));
    for (int c = 0; c < 2; ++c) // a click every 2000 frames, silence between them
        for (int i = 0; i < 44100; ++i)
            dsp::writableChannel(buf.get(), c)[i] = i % 2000 == 900 ? 0.5f : 0.0f;
    const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0});
    REQUIRE(r.host.bridge().installSample(0, 0, buf.get()));
    r.host.bridge().setParam(params::ParamId::PlaybackLoop, scope, 1.0f);
    r.run(16);
    engine::notes::NoteEvent n;
    n.track = 0;
    n.velocity = 127;
    REQUIRE(r.host.engine().router().push(n));
    r.run(16);
    // A frame takes its snapshot and reads the live view later, with the audio going on in between.
    float heard = 0.0f;
    const auto periods = [&](int count)
    {
        for (int k = 0; k < count; ++k)
        {
            engine::AudioIO io;
            io.in = r.in.data();
            io.numIn = engine::Engine::kInputs;
            io.out = r.out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            base::rt::ScopedRealtimeThread rt;
            r.host.engine().process(io);
            for (const float x : r.bufs[0])
                heard = std::max(heard, std::abs(x));
        }
    };
    int clicks = 0, wrong = 0;
    for (int frame = 0; frame < 600; ++frame)
    {
        const float before = heard;
        r.host.takeFeed();
        heard = 0.0f;
        periods(3);
        const auto* live = r.live();
        REQUIRE(live != nullptr);
        REQUIRE(live->valid);
        if (frame == 0)
        {
            periods(8); // the first snapshot holds what came before the loop
            continue;
        }
        clicks += before > 0.1f ? 1 : 0;
        wrong += (before > 0.1f) != (live->out[0] > 0.1f) || (before > 0.1f) != (live->in[0] > 0.1f) ? 1 : 0;
        periods(8);
    }
    CHECK(clicks > 150);
    CHECK(wrong == 0);
    // Muted in the middle of it: the insert is not run, and its bars do not stay.
    r.host.bridge().setParam(params::ParamId::TrackMute, scope, 1.0f);
    for (int frame = 0; frame < 4; ++frame)
        r.run(11);
    CHECK(r.live()->in[0] == 0.0f);
    CHECK(r.live()->out[0] == 0.0f);
    CHECK(r.live()->telemetry[0] == 0.0f);
    r.host.bridge().installSample(0, 0, nullptr);
    r.run(4);
}

TEST_CASE("fx live: GuiHost's frame takes the snapshot the live view shows", "[app][fx]")
{
    Rig r;
    app::GuiHost gui {r.bus, &r.host, APP_SOURCE_DIR "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    r.run(3);
    const auto shown = r.host.shownFeed().publishes;
    engine::AudioIO io;
    io.in = r.in.data();
    io.numIn = engine::Engine::kInputs;
    io.out = r.out.data();
    io.numOut = engine::Engine::kOutputs;
    io.frames = engine::kBlockFrames;
    r.host.engine().process(io);
    CHECK(r.host.shownFeed().publishes == shown);
    REQUIRE(gui.frame(surface, 1000));
    CHECK(r.host.shownFeed().publishes == shown + 1);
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
    REQUIRE(r.cmd("fx.select", 1, 0, comp)); // ... and its FX2
    r.run(4);
    const auto* slots = static_cast<const gui::screens::FxSlotsView*>(r.router.view("fx.slots"));
    REQUIRE(slots != nullptr);
    const auto key = slots->slots[0].columns[0], key2 = slots->slots[1].columns[0];
    REQUIRE(! key.empty());
    REQUIRE(! key2.empty());
    auto& values = r.router.values();
    constexpr std::uint16_t scope = 0; // scene 1, track 1
    float v = -1.0f;
    REQUIRE(values.liveOf(key, scope, v)); // a live parameter, not moved: the knob's own value
    CHECK(v == values.get(key, scope));
    CHECK_FALSE(values.liveOf("track.mute", scope, v)); // neither an FX knob nor a heard track value
    const auto serial = values.liveSerial();
    const auto knobSerial = values.liveSerialOf(key), volumeSerial = values.liveSerialOf("track.volume");
    const auto fx2Serial = values.liveSerialOf(key2);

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
    CHECK(values.liveSerialOf(key) != knobSerial);
    CHECK(values.liveSerialOf("track.volume") == volumeSerial); // MIXER and HOME do not redraw for an FX knob
    CHECK(values.liveSerialOf(key2) == fx2Serial);             // nor the FX2 page for FX1's
    CHECK(values.liveSerialAt(key2, scope) == fx2Serial);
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
    // A continuous knob glides back from its lock (lock end modes) and the live value follows it there.
    for (int i = 0; i < 3 + engine::fxbank::FxSlotBank::kGlideBlocks; ++i)
        r.run(1);
    REQUIRE(bank.glideMask(0) == 0u);
    REQUIRE(values.liveOf(key, scope, v));
    CHECK(v == values.get(key, scope));
}

TEST_CASE("fx live: an FX knob's motion lane moves its live value while it plays", "[app][fx][fx-live][motion]")
{
    struct Case
    {
        int slot; // FxSlot order: FX1, FX2, SEND, MASTER, FX3
        const char* key;
    };
    for (const auto& c : {Case {0, "fx1.p1"}, Case {1, "fx2.p1"}, Case {4, "fx3.p1"}})
    {
        CAPTURE(c.key);
        auto project = model::newProject();
        model::MotionLane lane; // the insert's first knob on track 1 at 0.9 throughout
        lane.param = c.key;
        lane.pattern = 0;
        lane.points = {{0.0, 0.9, {}}};
        project->scenes[0].tracks[0].motion.push_back(lane);
        Rig r(std::move(project));
        const auto* sel = static_cast<const gui::popups::FxSelectView*>(r.router.view("fx.select"));
        REQUIRE(sel != nullptr);
        const int comp = choiceOf(*sel, "compressor");
        REQUIRE(comp > 0);
        REQUIRE(r.cmd("fx.select", c.slot, 0, comp)); // track 1 (scene 1): the selected track without a shell
        r.run(4);
        const auto* slots = static_cast<const gui::screens::FxSlotsView*>(r.router.view("fx.slots"));
        REQUIRE(slots != nullptr);
        auto& values = r.router.values();
        constexpr std::uint16_t scope = 0;
        // The knobs whose effect hears 0.9 while their own value is another.
        const auto moved = [&] {
            int n = 0;
            for (const auto k : slots->slots[static_cast<std::size_t>(c.slot)].columns)
                if (float v = 0; ! k.empty() && values.liveOf(k, scope, v))
                    n += v == Catch::Approx(0.9f).margin(0.002) && values.get(k, scope) != Catch::Approx(0.9f) ? 1 : 0;
            return n;
        };
        for (int i = 0; i < 3; ++i)
            r.run(4);
        CHECK(moved() == 0); // stopped: the lane does not play
        const auto serial = values.liveSerial();

        REQUIRE(r.host.bridge().transport(engine::TransportCmd::Play));
        for (int i = 0; i < 3; ++i)
            r.run(4);
        CHECK(values.liveSerial() != serial);
        CHECK(moved() == 1); // the lane's knob: its marker follows the recording

        REQUIRE(r.host.bridge().transport(engine::TransportCmd::Stop, 1.0));
        for (int i = 0; i < 3; ++i)
            r.run(4);
        CHECK(moved() == 0);
    }
}

TEST_CASE("fx live: dynamic EQ meters the selected slot and retains anti-phase input in the spectrum",
          "[app][fx][dynamiceq]")
{
    Rig r;
    const auto* sel = static_cast<const gui::popups::FxSelectView*>(r.router.view("fx.select"));
    REQUIRE(sel != nullptr);
    const int choice = choiceOf(*sel, "dynamiceq");
    REQUIRE(choice > 0);
    REQUIRE(r.cmd("fx.select", 0, 0, choice));
    REQUIRE(r.cmd("fx.meter", 0, 0, 0));
    // A cut in band one must stay negative through the frame's peak carry.
    REQUIRE(domain::setFxKnob(r.bus, 0, 0, 0, 0, 0.25));
    REQUIRE(domain::setFxKnob(r.bus, 0, 0, 0, base::deq::index(0, base::deq::Frequency), 2.0 / 3.0));
    REQUIRE(domain::setFxKnob(r.bus, 0, 0, 0, 2, 0.25));
    const auto shape = base::deq::index(3, base::deq::Shape);
    REQUIRE(domain::setFxKnob(r.bus, 0, 0, 0, shape, 1));
    r.run(10);
    auto& bank = r.host.engine().fx();
    const int type = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "dynamiceq");
    REQUIRE(type >= 0);
    REQUIRE(bank.slot(0).pending() == type);
    CHECK(bank.stored(0, type, shape) == 1);
    CHECK(bank.effective(0, shape) == 1);
    const auto first = bank.eqInput().head();
    for (int b = 0; b < 96; ++b)
    {
        alignas(16) float l[engine::kBlockFrames], right[engine::kBlockFrames];
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            l[i] = 0.5f * static_cast<float>(std::sin(2 * std::numbers::pi * 2000 * (b * engine::kBlockFrames + i) / 44100));
            right[i] = -l[i];
        }
        base::rt::ScopedRealtimeThread rt;
        bank.processInsert(0, l, right);
    }
    CHECK(bank.eqInput().head() == first + 96 * engine::kBlockFrames);
    r.run(1);
    const auto* live = r.live();
    REQUIRE(live != nullptr);
    REQUIRE(live->valid);
    CHECK(live->telemetry[0] < -8.5f);
    CHECK(live->telemetry[2] < -8.5f);
    CHECK(live->in[0] > 0.49f);
    CHECK(live->in[1] > 0.49f);
    const auto& spectrum = live->spectrum;
    const auto peak = std::max_element(spectrum.begin(), spectrum.end());
    CHECK(*peak > 0.85f);
    CHECK(peak - spectrum.begin() == Catch::Approx(85).margin(2));
    REQUIRE(r.cmd("fx.meter", 1, 0, 0));
    r.run(4);
    const auto end = bank.eqInput().head();
    r.run(4);
    CHECK(end == bank.eqInput().head());
}
