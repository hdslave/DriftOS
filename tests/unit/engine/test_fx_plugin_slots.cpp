// PLUGIN FX slots in the engine (engine/fx/FxPlugin.h, FxSlotBank::setPlugin, Engine::setFxPlugin, the bridge's
// InstallKind::FxPlugin): a model slot of type PLUGIN becomes the bank's "plugin" type with its BYPASS moved onto the
// hosted effect (FxModel); the bank gives the current scene's hosted effect to the slot's PLUGIN instance (built, or
// adopted on demand), runs it in FX1 / FX2 / FX3 / SEND / MASTER, passes inserts and MASTER without one and silences the
// SEND return; a scene switch or an uninstall drops the one the bank stops running, on the audio thread; the bridge
// retires the replaced one; a second STOP silences every slot's, the first none.
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/TrackExchange.h"
#include "engine/fx/FxModel.h"
#include "engine/fx/FxPlugin.h"
#include "engine/scene/SceneImage.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Plugin.h"
#include "model/Project.h"

#include "unit/engine/FxBankTestUtil.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <thread>
#include <vector>

using engine::fxbank::FxSlotBank;
using engine::fxbank::kMasterSlot;
using engine::fxbank::kSendSlot;
using fx::effects::Plugin;

namespace
{
constexpr int kN = base::kBlockFrames;
constexpr int kTrack = 3;

// A hosted effect that scales the signal by `gain` and records what it was told, and on which thread it was dropped.
struct Scaler final : fx::HostedEffect
{
    float gain = 0.5f, mix = -1.0f;
    bool bypass = false;
    int processed = 0, drops = 0, silences = 0, latency = 0;
    std::thread::id dropThread{};
    void process(const fx::ProcessContext&, float* l, float* r) noexcept override
    {
        ++processed;
        for (int i = 0; i < kN; ++i)
        {
            l[i] *= gain;
            r[i] *= gain;
        }
    }
    void setMix(float v) noexcept override { mix = v; }
    void setBypass(bool on) noexcept override { bypass = on; }
    int latencySamples() const noexcept override { return latency; }
    void drop(const fx::ProcessContext&) noexcept override
    {
        ++drops;
        dropThread = std::this_thread::get_id();
    }
    void silence() noexcept override { ++silences; }
};

struct Block
{
    alignas(16) std::array<float, kN> l{}, r{};
    static Block ramp()
    {
        Block b;
        for (int i = 0; i < kN; ++i)
        {
            b.l[static_cast<std::size_t>(i)] = 0.01f * static_cast<float>(i + 1);
            b.r[static_cast<std::size_t>(i)] = -0.005f * static_cast<float>(i + 1);
        }
        return b;
    }
    bool scaledBy(float g) const
    {
        const Block in = ramp();
        for (std::size_t i = 0; i < l.size(); ++i)
            if (l[i] != Catch::Approx(g * in.l[i]).margin(1e-7) || r[i] != Catch::Approx(g * in.r[i]).margin(1e-7))
                return false;
        return true;
    }
};

model::EffectSlot pluginSlot(bool bypass = false, double mix = 1.0)
{
    model::EffectSlot s;
    s.type = model::EffectType::Plugin;
    s.params[Plugin::kMix] = mix;
    s.bypass = bypass;
    s.plugin.id = "test.gain";
    return s;
}

// Installs `slot` into bank slots `s` (every other slot Off) as the engine's scene snapshot does.
void apply(FxSlotBank& bank, std::initializer_list<int> slots, const model::EffectSlot& slot)
{
    engine::fxbank::FxSlotState st;
    for (int s : slots)
        st.slot[static_cast<std::size_t>(s)] =
            engine::fxbank::settingsOf(slot, FxSlotBank::kindOf(s), bank.types(FxSlotBank::kindOf(s)));
    bank.applyScene(st);
}
void apply(FxSlotBank& bank, int s, const model::EffectSlot& slot)
{
    apply(bank, {s}, slot);
}

// Blocks of the ramp through slot `s`; returns the last.
Block run(FxSlotBank& bank, int s, int blocks = 8)
{
    Block b;
    base::rt::ScopedRealtimeThread rt;
    for (int k = 0; k < blocks; ++k)
    {
        bank.beginBlock(banktest::context(), false);
        b = Block::ramp();
        if (s == kMasterSlot)
            bank.processMaster(b.l.data(), b.r.data());
        else if (s == kSendSlot)
        {
            if (! bank.processSend(b.l.data(), b.r.data()))
                b = Block{};
        }
        else
            bank.processInsert(s / engine::fxbank::kInsertUnits, b.l.data(), b.r.data());
    }
    return b;
}
} // namespace

TEST_CASE("fx plugin slots: the model's PLUGIN slot as bank settings", "[engine][fx][plugin]")
{
    FxSlotBank bank;
    banktest::build(bank);
    for (int s : {engine::fxbank::insertSlot(kTrack, 0), kSendSlot, kMasterSlot})
    {
        const auto kind = FxSlotBank::kindOf(s);
        const auto st = engine::fxbank::settingsOf(pluginSlot(true, 0.5), kind, bank.types(kind));
        CHECK(st.type == fx::typeIndexOf(bank.types(kind), "plugin"));
        CHECK(st.bypass == 0); // the hosted effect bypasses, against its latency-aligned dry path
        CHECK(st.options[Plugin::kBypass] == 1);
        CHECK(st.options[Plugin::kSend] == (s == kSendSlot ? 1 : 0));
        CHECK(st.optionMask == 3);
        CHECK(st.params[Plugin::kMix] == 0.5f);
    }
    CHECK(engine::fxbank::effectIdOf(model::EffectType::Plugin) == "plugin");
    CHECK(engine::fxbank::effectTypeOf("plugin") == model::EffectType::Plugin);
}

TEST_CASE("fx plugin slots: the bank runs the hosted effect in every slot kind; without one inserts and MASTER pass, "
          "SEND is silent",
          "[engine][fx][plugin]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int fx1 = engine::fxbank::insertSlot(kTrack, 0), fx2 = engine::fxbank::insertSlot(kTrack, 1);
    const int fx3 = engine::fxbank::insertSlot(kTrack, 2);
    for (int s : {fx1, fx2, fx3, kSendSlot, kMasterSlot})
    {
        INFO("slot " << s);
        apply(bank, s, pluginSlot());
        CHECK_FALSE(bank.slot(s).bypassed());
        if (s == kSendSlot)
            CHECK(run(bank, s).scaledBy(0.0f));
        else
            CHECK(run(bank, s).scaledBy(1.0f));

        Scaler h;
        bank.setPlugin(s, &h);
        CHECK(bank.plugin(s) == &h);
        CHECK(h.mix == 1.0f);
        CHECK(run(bank, s).scaledBy(0.5f));
        CHECK(h.processed >= 8);

        apply(bank, s, pluginSlot(true, 0.25)); // BYPASS and MIX reach it
        CHECK(h.bypass);
        CHECK(h.mix == 0.25f);
        CHECK_FALSE(bank.slot(s).bypassed()); // not the processor's own

        bank.setPlugin(s, nullptr);
        CHECK(h.drops == 1);
        apply(bank, s, {}); // Off again
        run(bank, s);
    }
    // FX1 and FX2 in series.
    Scaler a, b;
    a.gain = 0.5f;
    b.gain = 0.25f;
    apply(bank, {fx1, fx2}, pluginSlot());
    bank.setPlugin(fx1, &a);
    bank.setPlugin(fx2, &b);
    CHECK(run(bank, fx1).scaledBy(0.125f));
}

TEST_CASE("fx plugin slots: a replaced hosted effect is dropped; an on-demand PLUGIN instance gets the slot's",
          "[engine][fx][plugin]")
{
    {
        FxSlotBank bank;
        banktest::build(bank);
        apply(bank, kMasterSlot, pluginSlot());
        Scaler a, b;
        bank.setPlugin(kMasterSlot, &a);
        bank.setPlugin(kMasterSlot, &a); // the same: nothing happens
        CHECK(a.drops == 0);
        bank.setPlugin(kMasterSlot, &b);
        CHECK(a.drops == 1);
        CHECK(b.drops == 0);
        CHECK(run(bank, kMasterSlot).scaledBy(0.5f));
        CHECK(a.processed == 0);
        bank.clearPlugins(); // the teardown: nothing is called
        CHECK(b.drops == 0);
        CHECK(bank.plugin(kMasterSlot) == nullptr);
    }
    {
        FxSlotBank bank;
        bank.build(fx::EffectRegistry::builtin(), banktest::kTestFlags, fx::Instances::OnDemand);
        REQUIRE(bank.prepare(44100.0, kN));
        Scaler h;
        bank.setPlugin(kMasterSlot, &h); // before any instance exists
        apply(bank, kMasterSlot, pluginSlot());
        const int t = fx::typeIndexOf(bank.types(fx::SlotKind::Master), "plugin");
        CHECK(bank.slot(kMasterSlot).missing() == t);
        auto inst = bank.slot(kMasterSlot).makeInstance(t);
        REQUIRE(bank.adopt(kMasterSlot, t, inst.release()) == nullptr);
        CHECK(run(bank, kMasterSlot).scaledBy(0.5f));
        CHECK(h.mix == 1.0f);
    }
}

namespace
{
int gReleased = 0;
void countRelease(const void*) noexcept
{
    ++gReleased;
}

std::unique_ptr<engine::Engine> makeEngine()
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig{});
    return e;
}

void blocks(engine::Engine& e, int n)
{
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(kN));
    std::array<float*, engine::Engine::kOutputs> out{};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    for (int k = 0; k < n; ++k)
    {
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = kN;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
}
} // namespace

TEST_CASE("EXTERNAL MIDI: AUDIO OFF parks a loaded chain until that track has an input again",
          "[engine][fx][plugin][midi-chain]")
{
    using engine::fxbank::insertSlot;
    using engine::notes::TrackField;
    using namespace model::input;
    Scaler synth, neighbour;
    synth.latency = 32;
    auto e = std::make_unique<engine::Engine>();
    engine::EngineConfig cfg;
    cfg.fxInstances = GENERATE(fx::Instances::AllTypes, fx::Instances::OnDemand);
    cfg.fxSleep = cfg.fxInstances == fx::Instances::OnDemand;
    e->prepare(cfg);
    auto& bank = e->fx();
    const int plugin = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "plugin");
    REQUIRE(plugin >= 0);
    const int slot = insertSlot(kTrack, engine::fxbank::kInsertUnits - 1);
    const int other = insertSlot(kTrack + 1, 0);
    e->router().setTrackParam(0, kTrack, TrackField::Type, static_cast<float>(model::TrackType::As1));
    e->setFxPlugin(0, slot, &synth);
    e->setFxPlugin(0, other, &neighbour);
    e->setFxType(0, slot, plugin);
    e->setFxType(0, other, plugin);
    e->setFxKnob(0, slot, plugin, Plugin::kMix, 0.625f);
    if (cfg.fxInstances == fx::Instances::OnDemand)
    {
        blocks(*e, 1); // the unit's prepared instances arrive after the track is already suspended
        for (int s : {slot, other})
        {
            auto ready = bank.slot(s).makeInstance(plugin);
            REQUIRE(ready);
            REQUIRE(bank.adopt(s, plugin, ready.release()) == nullptr);
        }
        CHECK(bank.insertIdle(kTrack));
    }
    blocks(*e, 8);
    CHECK(synth.processed == 0);
    REQUIRE(neighbour.processed > 0);
    const auto* instance = bank.slot(slot).effect(plugin);
    REQUIRE(instance != nullptr);
    for (const int input : {kSynthInputStereo, kSynthInputIn1, kSynthInputIn2})
    {
        CAPTURE(input);
        const auto before = synth.processed;
        e->router().setTrackParam(0, kTrack, TrackField::SynthInput, static_cast<float>(input));
        blocks(*e, 8);
        CHECK(synth.processed > before);
        CHECK(bank.plugin(slot) == &synth);
        CHECK(bank.slot(slot).effect(plugin) == instance);
        CHECK(synth.mix == 0.625f);
        CHECK(bank.insertLatency(kTrack) == 32);

        const auto live = synth.processed, adjacent = neighbour.processed, stops = synth.drops;
        e->router().setTrackParam(0, kTrack, TrackField::SynthInput, kSynthInputOff);
        blocks(*e, 1);
        CHECK(bank.insertIdle(kTrack));
        CHECK_FALSE(bank.insertRings(kTrack));
        CHECK(bank.insertLatency(kTrack) == 0);
        CHECK(synth.drops == stops + 1);
        CHECK(bank.slot(slot).pending() == plugin);
        CHECK(bank.stored(slot, plugin, Plugin::kMix) == 0.625f);
        e->setFxBypass(0, slot, true);
        blocks(*e, 8);
        CHECK(bank.slot(slot).bypassed());
        CHECK(bank.insertIdle(kTrack));
        e->setFxBypass(0, slot, false);
        blocks(*e, 8);
        CHECK(synth.processed == live);
        CHECK(neighbour.processed > adjacent);
    }
    e->exchangeTracks(0, kTrack, kTrack + 1);
    const auto live = synth.processed;
    blocks(*e, 4);
    CHECK(bank.insertIdle(kTrack + 1));
    CHECK_FALSE(bank.insertIdle(kTrack));
    CHECK(synth.processed == live);
    e->router().setTrackParam(0, kTrack + 1, TrackField::SynthInput, kSynthInputStereo);
    blocks(*e, 8);
    CHECK(synth.processed > live);
    CHECK(synth.mix == 0.625f);
}

TEST_CASE("fx plugin slots: installed per scene through the bridge; a scene switch drops the outgoing scene's on "
          "the audio thread; replaced ones are retired",
          "[engine][fx][plugin][bridge]")
{
    gReleased = 0;
    auto e = makeEngine();
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    Scaler s0, s1, s1b;
    const auto install = [&](int scene, Scaler* h)
    {
        REQUIRE(bridge->installRaw(engine::bridge::InstallKind::FxPlugin, scene, kMasterSlot,
                                   static_cast<const engine::fxbank::FxPlugin*>(h),
                                   h != nullptr ? &countRelease : nullptr));
    };
    install(0, &s0);
    install(1, &s1);
    CHECK(bridge->installRaw(engine::bridge::InstallKind::FxPlugin, 0, engine::fxbank::kFxSlots, nullptr,
                             nullptr)); // out of range: taken and ignored
    blocks(*e, 1);
    CHECK(e->fxPlugin(0, kMasterSlot) == &s0);
    CHECK(e->fxPlugin(1, kMasterSlot) == &s1);
    CHECK(e->fx().plugin(kMasterSlot) == &s0); // scene 1 is current
    CHECK(s0.drops == 0);

    // The audio thread here is the one blocks() runs on: this test's.
    REQUIRE(bridge->post(engine::bridge::SwitchMsg{engine::bridge::SwitchOp::Request, 1, 0}));
    for (int k = 0; k < 8 && e->currentScene() != 1; ++k)
        blocks(*e, 1);
    REQUIRE(e->currentScene() == 1);
    CHECK(e->fx().plugin(kMasterSlot) == &s1);
    CHECK(s0.drops == 1);
    CHECK(s0.dropThread == std::this_thread::get_id());

    install(1, &s1b); // replaced in the current scene: the old one is dropped and retired
    blocks(*e, 1);
    CHECK(s1.drops == 1);
    CHECK(e->fx().plugin(kMasterSlot) == &s1b);
    blocks(*e, 4);
    bridge->collect();
    CHECK(gReleased == 1);

    install(1, nullptr); // uninstalled
    blocks(*e, 5);
    bridge->collect();
    CHECK(s1b.drops == 1);
    CHECK(gReleased == 2);
    CHECK(e->fx().plugin(kMasterSlot) == nullptr);

    bridge.reset(); // the teardown releases what is held, calling nothing
    CHECK(gReleased == 3);
    CHECK(s0.drops == 1);
}

TEST_CASE("fx plugin slots: a track exchange moves a PLUGIN insert's hosted effect with its processor; nothing is "
          "dropped",
          "[engine][fx][plugin][track-exchange]")
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig{});
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    auto project = model::newProject();
    constexpr int kOther = kTrack + 5;
    project->scenes[0].tracks[kTrack].insertFx[0] = pluginSlot();
    const int from = engine::fxbank::insertSlot(kTrack, 0), to = engine::fxbank::insertSlot(kOther, 0);
    REQUIRE(bridge->install(engine::bridge::InstallKind::Scene, 0, 0,
                            engine::scene::buildSceneImage(*project, 0, e->fx())));
    Scaler hosted;
    REQUIRE(bridge->installRaw(engine::bridge::InstallKind::FxPlugin, 0, from,
                               static_cast<const engine::fxbank::FxPlugin*>(&hosted), &countRelease));
    blocks(*e, 2);
    REQUIRE(e->fx().plugin(from) == &hosted);
    REQUIRE(hosted.drops == 0);

    // The model's exchange, as domain::EngineSync posts it (no patterns or motion sets: none play here).
    std::swap(project->scenes[0].tracks[kTrack], project->scenes[0].tracks[kOther]);
    auto x = std::make_unique<engine::bridge::TrackExchange>();
    x->scene = 0;
    x->a = kTrack;
    x->b = kOther;
    x->image = *engine::scene::buildSceneImage(*project, 0, e->fx());
    REQUIRE(bridge->installTrackExchange(std::move(x)));
    const int before = hosted.processed;
    blocks(*e, 2);
    CHECK(e->fxPlugin(0, to) == &hosted);
    CHECK(e->fxPlugin(0, from) == nullptr);
    CHECK(e->fx().plugin(to) == &hosted);
    CHECK(e->fx().plugin(from) == nullptr);
    CHECK(hosted.drops == 0); // the scene's image found it where it now is
    CHECK(hosted.processed > before);
    e->clearFxPlugins();
    bridge.reset();
}

TEST_CASE("fx plugin slots: a second STOP silences the hosted effects of inserts, SEND and MASTER, the first does not",
          "[engine][fx][plugin][transport][stop]")
{
    auto e = makeEngine();
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    auto project = model::newProject();
    project->scenes[0].tracks[kTrack].insertFx[1] = pluginSlot();
    project->scenes[0].sendFx = pluginSlot();
    project->scenes[0].masterFx = pluginSlot();
    REQUIRE(bridge->install(engine::bridge::InstallKind::Scene, 0, 0,
                            engine::scene::buildSceneImage(*project, 0, e->fx())));
    const std::array<int, 3> slots{engine::fxbank::insertSlot(kTrack, 1), kSendSlot, kMasterSlot};
    std::array<Scaler, 3> hosted;
    for (std::size_t k = 0; k < slots.size(); ++k)
        REQUIRE(bridge->installRaw(engine::bridge::InstallKind::FxPlugin, 0, slots[k],
                                   static_cast<const engine::fxbank::FxPlugin*>(&hosted[k]), &countRelease));
    const auto silences = [&] { return std::array{hosted[0].silences, hosted[1].silences, hosted[2].silences}; };
    using Kind = engine::TransportCmd::Kind;
    blocks(*e, 20);
    REQUIRE(bridge->transport(Kind::Play));
    blocks(*e, 20);
    REQUIRE(bridge->transport(Kind::Stop, 1));
    blocks(*e, 20);
    CHECK(silences() == std::array{0, 0, 0});
    REQUIRE(bridge->transport(Kind::Stop, 1));
    blocks(*e, 20);
    CHECK(silences() == std::array{1, 1, 1});
    REQUIRE(bridge->transport(Kind::Play));
    blocks(*e, 20);
    CHECK(silences() == std::array{1, 1, 1});
    REQUIRE(bridge->transport(Kind::HardStop, 1)); // GATE PLAY's release cuts tails too
    blocks(*e, 20);
    CHECK(silences() == std::array{2, 2, 2});
    for (const auto& h : hosted)
        CHECK(h.drops == 0);
    e->clearFxPlugins();
    bridge.reset();
}
