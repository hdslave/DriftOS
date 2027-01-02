// FxProcessor and FxSlotBank behaviour (spec effect-shell.md FX-023…050, parameters.md FX-056/076…094, README.md
// FX-002…009) with the built-in test effects (GainTest, None; flag "fx.test") and a probe effect, and the model →
// bank translation (FxModel.h). Every block runs under base::rt::ScopedRealtimeThread: an allocation on the audio path
// aborts the test (APP_RT_CHECKS).
#include "unit/engine/FxBankTestUtil.h"

#include "base/TranceGatePattern.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/GainLaw.h"
#include "engine/voice/stretch/StretchGovernor.h"
#include "fx/FxShell.h"
#include "fx/effects/InsertDelay.h"
#include "fx/effects/SendDelay.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace ::fx;
using namespace engine::fxbank;

namespace
{
constexpr int N = base::kBlockFrames;
struct Block
{
    alignas(16) float l[N];
    alignas(16) float r[N];
    void fill(float a, float b)
    {
        for (int i = 0; i < N; ++i)
        {
            l[i] = a * std::sin(0.05f * static_cast<float>(i + 1));
            r[i] = b * std::cos(0.03f * static_cast<float>(i + 1));
        }
    }
};
bool equal(const Block& a, const Block& b)
{
    return std::memcmp(&a, &b, sizeof(Block)) == 0;
}
bool silent(const Block& a)
{
    for (int i = 0; i < N; ++i)
        if (a.l[i] != 0.0f || a.r[i] != 0.0f)
            return false;
    return true;
}
int gainTestType(const FxSlotBank& bank)
{
    return typeIndexOf(bank.types(SlotKind::Insert), "gainTest");
}
int noneType(const FxSlotBank& bank)
{
    return typeIndexOf(bank.types(SlotKind::Insert), "none");
}
} // namespace

TEST_CASE("fx.bank: Off slots are idle and leave the buses as they are (FX-023/043)", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    
    Block in, b;
    in.fill(0.5f, -0.4f);
    base::rt::ScopedRealtimeThread rt;
    for (int k = 0; k < 4; ++k)
    {
        b = in;
        CHECK(bank.insertIdle(3));
        bank.processInsert(3, b.l, b.r);
        CHECK(equal(b, in));
        bank.processMaster(b.l, b.r);
        CHECK(equal(b, in));
        CHECK_FALSE(bank.processSend(b.l, b.r)); // Send Off = silent return (the caller skips it)
        CHECK(bank.sendIdle());
    }
    engine::mix::Hooks h;
    CHECK(bank.fillHooks(h) == 0);
    for (auto* p : h.insert)
        CHECK(p == nullptr);
    CHECK(h.sendFx == nullptr);
    CHECK(h.masterFx == nullptr);
}

TEST_CASE("fx.bank: one mixer hook per rack and one stretch charge per active insert", "[fx][bank][stretch]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gain = gainTestType(bank);
    const int controller = typeIndexOf(bank.types(SlotKind::Insert), "afsControl");
    const int reverb = typeIndexOf(bank.types(SlotKind::Send), "reverb");
    const int master = typeIndexOf(bank.types(SlotKind::Master), "gainTest");
    REQUIRE(gain >= 0);
    REQUIRE(controller >= 0);
    REQUIRE(reverb >= 0);
    REQUIRE(master >= 0);
    auto scene = std::make_unique<FxSlotState>();
    constexpr int last = base::kTracks - 1;
    scene->slot[insertSlot(0, 0)].type = static_cast<std::int8_t>(gain);
    scene->slot[insertSlot(0, kInsertUnits - 1)].type = static_cast<std::int8_t>(gain);
    scene->slot[insertSlot(1, 0)].type = static_cast<std::int8_t>(controller);
    scene->slot[insertSlot(last, kInsertUnits - 1)].type = static_cast<std::int8_t>(gain);
    scene->slot[kSendSlot].type = static_cast<std::int8_t>(reverb);
    scene->slot[kMasterSlot].type = static_cast<std::int8_t>(master);

    engine::mix::Hooks hooks {};
    int count = 0;
    engine::voice::stretch::GovernorInput load;
    {
        base::rt::ScopedRealtimeThread rt;
        bank.applyScene(*scene);
        bank.beginBlock(banktest::context(), false);
        count = bank.fillHooks(hooks);
        load = engine::voice::stretch::governorInput(bank, count);
    }
    CHECK(count == 3);
    CHECK(hooks.insert[0] != nullptr);
    CHECK(hooks.insert[1] == nullptr); // a settled analog controller processes no samples
    CHECK(hooks.insert[last] != nullptr);
    CHECK(load.activeInserts == 4); // three inserts plus the master
    CHECK(load.reverb == 1);

    {
        base::rt::ScopedRealtimeThread rt;
        bank.exchangeInserts(0, 2);
        count = bank.fillHooks(hooks);
    }
    CHECK(count == 3);
    CHECK(hooks.insert[0] == nullptr);
    CHECK(hooks.insert[2] != nullptr);
    scene->slot.fill({});
    {
        base::rt::ScopedRealtimeThread rt;
        bank.applyScene(*scene);
        count = bank.fillHooks(hooks);
    }
    // All four outgoing slots stay active through their stop fades, including the retiring controller.
    CHECK(count == 4);
    CHECK(hooks.insert[1] != nullptr);
    {
        base::rt::ScopedRealtimeThread rt;
        for (int block = 0; block < 32; ++block)
        {
            bank.beginBlock(banktest::context(), false);
            bank.fillHooks(hooks);
            for (auto* hook : hooks.insert)
                if (hook != nullptr)
                {
                    Block silence {};
                    hook->process(silence.l, silence.r);
                }
        }
        count = bank.fillHooks(hooks);
    }
    CHECK(count == 0);
    CHECK(hooks.insert[1] == nullptr);
    CHECK(hooks.insert[2] == nullptr);
    CHECK(hooks.insert[last] == nullptr);
}

TEST_CASE("fx.bank: the translator resolves slot, type, internal index and option position", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gt = gainTestType(bank);
    // a knob: the slot's type keeps its own value (FX-006), at the internal index k
    REQUIRE(banktest::post(bank, "fx2.gainTest.gain", 0.375f, 11));
    CHECK(bank.stored(insertSlot(11, 1), gt, 0) == 0.375f);
    CHECK(bank.stored(insertSlot(11, 0), gt, 0) == 0.0f);
    const int mn = typeIndexOf(bank.types(SlotKind::Master), "none");
    REQUIRE(banktest::post(bank, "master.none.mix", 0.25f));
    CHECK(bank.stored(kMasterSlot, mn, 5) == 0.25f); // None's MIX is k = 5
    // options: the descriptor's position (the Compressor lists lookAhead, type2, type1)
    const auto* comp = EffectRegistry::builtin().find("compressor");
    REQUIRE(comp != nullptr);
    CHECK(optionIndexOf(*comp, "compressor", "lookAhead") == 0);
    CHECK(optionIndexOf(*comp, "compressor", "type2") == 1);
    CHECK(optionIndexOf(*comp, "compressor", "type1") == 2);
    CHECK(optionIndexOf(*comp, "compressor", "sync") == -1);
    CHECK(optionIndexOf(*comp, "compress", "type1") == -1);
    CHECK_FALSE(banktest::post(bank, "fx1.gainTest.nothing", 1.0f));
    CHECK_FALSE(banktest::post(bank, "track.volume", 1.0f));
}

TEST_CASE("fx.model: EffectType ↔ effect id, model slots and a whole scene as bank data", "[fx][bank]")
{
    for (int i = 1; i <= static_cast<int>(model::EffectType::PlateReverb); ++i) // PLUGIN and the SP-16 APP effects too
    {
        const auto t = static_cast<model::EffectType>(i);
        INFO("type " << i);
        REQUIRE_FALSE(effectIdOf(t).empty());
        CHECK(effectTypeOf(effectIdOf(t)) == t);
        CHECK(EffectRegistry::builtin().find(effectIdOf(t)) != nullptr); // every model type has an effect
    }
    CHECK(effectIdOf(model::EffectType::Off).empty());
    CHECK(effectTypeOf("gainTest") == model::EffectType::Off);

    FxSlotBank bank;
    banktest::build(bank);
    auto p = std::make_unique<model::Project>();
    auto& sc = p->scenes[3];
    sc.routing.fxMode = model::FxMode::Master;
    auto& ins = sc.tracks[5].insertFx[1];
    ins.type = model::EffectType::Compressor;
    ins.params = {0.1, 0.2, 0.3, 0.4, 0.5, 1.5}; // k order; out of range → clamped
    ins.type1 = 1;
    ins.type2 = 2;
    ins.lookAhead = true; // the insert compressor has no look-ahead option
    ins.bypass = true;
    sc.sendFx.type = model::EffectType::Compressor;
    sc.sendFx.lookAhead = true;
    sc.masterFx.type = model::EffectType::InsertDelay; // a track delay can also run on a bus
    sc.masterFx.bypass = true;
    const auto st = sceneState(*p, 3, bank, kQuirkProfileReference);
    CHECK(st.scene == 3);
    CHECK(st.fxMode == static_cast<std::uint8_t>(FxMode::Master));
    CHECK(st.quirkMask == kQuirkProfileReference);
    const auto& a = st.slot[static_cast<std::size_t>(insertSlot(5, 1))];
    CHECK(a.type == typeIndexOf(bank.types(SlotKind::Insert), "compressor"));
    CHECK(a.bypass == 1);
    CHECK(a.params[0] == 0.1f);
    CHECK(a.params[5] == 1.0f);
    CHECK(a.optionMask == 0b110); // type2 at 1, type1 at 2
    CHECK(a.options[1] == 2);
    CHECK(a.options[2] == 1);
    const auto& snd = st.slot[kSendSlot];
    CHECK(snd.type == typeIndexOf(bank.types(SlotKind::Send), "compressor"));
    CHECK((snd.optionMask & 1u) == 1u);
    CHECK(snd.options[0] == 1);
    CHECK(st.slot[kMasterSlot].type == typeIndexOf(bank.types(SlotKind::Master), "delay"));
    CHECK(st.slot[kMasterSlot].bypass == 1);
    CHECK(st.slot[static_cast<std::size_t>(insertSlot(0, 0))].type == -1);
    // installed: the bank runs what the model says
    {
        base::rt::ScopedRealtimeThread rt;
        bank.applyScene(st);
    }
    CHECK(bank.slot(insertSlot(5, 1)).pending() == a.type);
    CHECK(bank.slot(insertSlot(5, 1)).bypassed());
    CHECK(bank.stored(insertSlot(5, 1), a.type, 3) == 0.4f);
    CHECK(bank.fxMode() == FxMode::Master);
}

TEST_CASE("retired scene rack and second send devices stay out of the live track and bus slots", "[fx][bank][device-rack]")
{
    FxSlotBank bank;
    banktest::build(bank);
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    for (auto& retired : scene.rackFx)
        retired.type = model::EffectType::Compressor;
    scene.sendFxExtra.back().type = model::EffectType::Chorus;
    scene.sendBFx.back().type = model::EffectType::Chorus;
    scene.masterFxExtra.back().type = model::EffectType::Chorus;
    const auto state = sceneState(*project, 0, bank, kQuirkProfileReference);
    int active = 0;
    for (const auto& settings : state.slot)
        active += settings.type >= 0;
    CHECK(active == 2);
    for (auto address : {base::FxSlot::Send4, base::FxSlot::Master6})
    {
        const int index = busSlot(address);
        const int chorus = typeIndexOf(bank.types(FxSlotBank::kindOf(index)), "chorus");
        REQUIRE(chorus >= 0);
        CHECK(busAddress(index) == address);
        CHECK(state.slot[static_cast<std::size_t>(index)].type == chorus);
    }
}

TEST_CASE("fx.model: the SP-16 APP effects run in inserts and buses; CLIP and SYNC reach their option", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const auto ins = bank.types(SlotKind::Insert), snd = bank.types(SlotKind::Send);
    for (auto t : {model::EffectType::RingMod, model::EffectType::Tremolo, model::EffectType::AutoPan,
                   model::EffectType::AutoWah, model::EffectType::Limiter, model::EffectType::ChannelEq,
                   model::EffectType::Transient, model::EffectType::TapeEcho, model::EffectType::ParametricEqFour,
                   model::EffectType::PlateReverb})
    {
        INFO("type " << static_cast<int>(t));
        model::EffectSlot s;
        s.type = t;
        CHECK(settingsOf(s, SlotKind::Insert, ins).type == typeIndexOf(ins, effectIdOf(t)));
        CHECK(settingsOf(s, SlotKind::Insert, ins).type >= 0);
        CHECK(settingsOf(s, SlotKind::Send, snd).type == typeIndexOf(snd, effectIdOf(t)));
        CHECK(settingsOf(s, SlotKind::Send, snd).type >= 0);
    }
    // TRANSIENT's CLIP is the model's type1, the descriptor's option 0 (fx::Transient::kOptClip)
    model::EffectSlot tr;
    tr.type = model::EffectType::Transient;
    tr.type1 = 1;
    const auto a = settingsOf(tr, SlotKind::Insert, ins);
    CHECK(a.optionMask == 1u);
    CHECK(a.options[0] == 1);
    // TAPE ECHO's SYNC is the model's sync, option 0 (fx::TapeEcho::kOptSync)
    model::EffectSlot te;
    te.type = model::EffectType::TapeEcho;
    te.sync = true;
    const auto b = settingsOf(te, SlotKind::Insert, ins);
    CHECK(b.optionMask == 1u);
    CHECK(b.options[0] == 1);
}

TEST_CASE("fx.model: old CHANNEL EQ defaults and SHIFT values reach the processor", "[fx][bank][fx-shift]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const auto types = bank.types(SlotKind::Insert);
    model::EffectSlot modelSlot;
    modelSlot.type = model::EffectType::ChannelEq;
    modelSlot.params = {0.0, 0.5, 0.5, 0.5, 0.5, 0.5};
    const auto legacy = settingsOf(modelSlot, SlotKind::Insert, types);
    CHECK(legacy.params[base::kKnobs] == 1.0f);
    CHECK(legacy.params[base::kKnobs + 1] == 0.5f);
    CHECK(legacy.params[base::kKnobs + 2] == 0.5f);
    CHECK(legacy.params[base::kKnobs + 3] == 0.75f);

    const int slot = insertSlot(0, 0);
    FxSlotState scene;
    scene.slot[static_cast<std::size_t>(slot)] = legacy;
    Block in, out;
    in.fill(0.5f, -0.4f);
    bank.applyScene(scene);
    for (int i = 0; i < 12; ++i)
    {
        out = in;
        bank.processInsert(0, out.l, out.r);
    }
    CHECK(equal(in, out));

    modelSlot.shiftParams = std::array<double, base::kKnobs>{0.0, 0.5, 0.5, 0.75};
    scene.slot[static_cast<std::size_t>(slot)] = settingsOf(modelSlot, SlotKind::Insert, types);
    bank.applyScene(scene);
    bank.setModulation(0, 0, legacy.type, base::kKnobs, 1.0f);
    bank.applyStepLocks(0, {});
    for (int i = 0; i < 12; ++i)
    {
        out = in;
        bank.processInsert(0, out.l, out.r);
    }
    CHECK(bank.stored(slot, legacy.type, base::kKnobs) == 0.0f);
    CHECK_FALSE(equal(in, out));
}

TEST_CASE("fx.model: the delays' MODE is type1 and KILL INPUT is type2, options 1 and 2, in every slot kind",
          "[fx][bank]")
{
    static_assert(InsertDelay::kOptMode == 1 && SendDelay::kOptMode == 1);
    static_assert(InsertDelay::kOptKill == 2 && SendDelay::kOptKill == 2);
    FxSlotBank bank;
    banktest::build(bank);
    struct Case
    {
        SlotKind kind;
        model::EffectType type;
        std::string_view id;
    };
    for (const auto& c : {Case {SlotKind::Insert, model::EffectType::InsertDelay, "delay"},
                          Case {SlotKind::Send, model::EffectType::SendDelay, "delayBus"},
                          Case {SlotKind::Master, model::EffectType::SendDelay, "delayBus"}})
    {
        INFO(c.id << " in slot kind " << static_cast<int>(c.kind));
        const auto* d = EffectRegistry::builtin().find(c.id);
        REQUIRE(d != nullptr);
        CHECK(optionIndexOf(*d, c.id, "sync") == InsertDelay::kOptSync);
        CHECK(optionIndexOf(*d, c.id, "type1") == InsertDelay::kOptMode);
        CHECK(optionIndexOf(*d, c.id, "type2") == InsertDelay::kOptKill);
        const auto types = bank.types(c.kind);
        model::EffectSlot s;
        s.type = c.type;
        const auto digital = settingsOf(s, c.kind, types);
        CHECK(digital.type == typeIndexOf(types, c.id));
        CHECK(digital.optionMask == 7u); // SYNC, MODE and KILL INPUT are all sent, their off values included
        CHECK(digital.options[InsertDelay::kOptMode] == 0);
        CHECK(digital.options[InsertDelay::kOptKill] == 0);
        s.type1 = 1;
        s.type2 = 1;
        s.sync = true;
        const auto tape = settingsOf(s, c.kind, types);
        CHECK(tape.options[InsertDelay::kOptMode] == 1);
        CHECK(tape.options[InsertDelay::kOptKill] == 1);
        CHECK(tape.options[InsertDelay::kOptSync] == 1);
    }
}

TEST_CASE("fx.bank: activation fade-in, sequential type change 3 blocks later, bypass (FX-024/041/044)", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    
    const int gt = gainTestType(bank), none = noneType(bank);
    Block in, b;
    in.fill(0.5f, 0.5f);
    const int track = 5;
    banktest::post(bank, "fx1.gainTest.gain", 0.0f, track); // index 0: silence
    banktest::post(bank, "fx1.type", static_cast<float>(gt + 1), track);
    auto& proc = bank.slot(insertSlot(5, 0));
    CHECK(proc.current() == gt); // from Off: current at once
    {
        base::rt::ScopedRealtimeThread rt;
        for (int k = 0; k < 4; ++k)
        {
            b = in;
            bank.processInsert(5, b.l, b.r);
            if (k == 0)
                CHECK(b.l[0] == in.l[0]); // the first ramp sample is the start value: dry
            if (k >= 3)
                CHECK(silent(b)); // after N_shell = 147: wet only, gain 0 (GainLaw index 0)
        }
    }
    CHECK(dsp::GainLaw::gain(0) == 0.0f);
    banktest::post(bank, "fx1.type", static_cast<float>(none + 1), track);
    CHECK(proc.pending() == none);
    int swapBlock = -1;
    {
        base::rt::ScopedRealtimeThread rt;
        for (int k = 0; k < 6; ++k)
        {
            b = in;
            bank.processInsert(5, b.l, b.r);
            if (proc.current() == none && swapBlock < 0)
                swapBlock = k;
        }
    }
    CHECK(swapBlock == 3); // FX-041: the swap happens 3 blocks after the request
    // None at its default Mix 0 (CrossfadeK5, dry 1 wet 0) passes the input; the processed path must be exact
    b = in;
    bank.processInsert(5, b.l, b.r);
    CHECK(equal(b, in));
    // GainTest back (gain still 0, kept per type, FX-006), then bypass: exactly dry after N_mute
    banktest::post(bank, "fx1.type", static_cast<float>(gt + 1), track);
    banktest::post(bank, "fx1.bypass", 1.0f, track);
    base::rt::ScopedRealtimeThread rt;
    for (int k = 0; k < 10; ++k)
    {
        b = in;
        bank.processInsert(5, b.l, b.r);
    }
    CHECK(proc.current() == gt);
    CHECK(bank.stored(insertSlot(5, 0), gt, 0) == 0.0f);
    CHECK(equal(b, in));              // bypassed: the dry input, bit for bit
    CHECK(proc.shell(gt)->running()); // the effect keeps running behind the bypass
}

TEST_CASE("fx.bank: Send Off mutes, Send runs on the bus; FX mode disables the other slot (FX-008/043/047)",
          "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    
    const int none = typeIndexOf(bank.types(SlotKind::Send), "none");
    banktest::post(bank, "send.none.mix", 1.0f, 0); // wet only = the bus (None is the identity)
    banktest::post(bank, "send.type", static_cast<float>(none + 1), 0);
    banktest::post(bank, "master.type", static_cast<float>(none + 1), 0);
    Block in, b;
    in.fill(0.3f, 0.6f);
    base::rt::ScopedRealtimeThread rt;
    for (int k = 0; k < 8; ++k)
    {
        b = in;
        CHECK(bank.processSend(b.l, b.r));
    }
    CHECK(equal(b, in));
    banktest::post(bank, "fx.mode", 2.0f, 0); // Master mode: the Send FX is disabled
    CHECK(bank.fxMode() == FxMode::Master);
    CHECK(bank.slot(kSendSlot).disabled());
    CHECK_FALSE(bank.slot(kMasterSlot).disabled());
    bool silentFrom147 = true;
    for (int k = 0; k < 6; ++k)
    {
        b = in;
        const bool audible = bank.processSend(b.l, b.r);
        if (k >= 3 && audible && ! silent(b))
            silentFrom147 = false;
    }
    CHECK(silentFrom147);
    CHECK(bank.sendIdle());
    banktest::post(bank, "fx.mode", 1.0f, 0); // Send mode: Master disabled, Send re-activated
    CHECK(bank.slot(kMasterSlot).disabled());
    CHECK_FALSE(bank.slot(kSendSlot).disabled());
    for (int k = 0; k < 8; ++k)
    {
        b = in;
        bank.processSend(b.l, b.r);
    }
    CHECK(equal(b, in));
    CHECK(bank.slot(kSendSlot).shell(none)->running());
    for (int k = 0; k < 4; ++k)
    {
        b = in;
        bank.processMaster(b.l, b.r);
    }
    CHECK(equal(b, in)); // a disabled Master passes the bus bit for bit after its stop fade
    CHECK(bank.masterIdle());
}

TEST_CASE("fx.bank: a bypassed Master passes the main bus dry, a bypassed Send the send bus (FX-046)", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    
    const int mt = typeIndexOf(bank.types(SlotKind::Master), "gainTest"), st = typeIndexOf(bank.types(SlotKind::Send), "gainTest");
    for (const char* slot : {"master", "send"}) // GainTest at index 0: the effect alone is silence
    {
        banktest::post(bank, std::string(slot) + ".gainTest.gain", 0.0f, 0);
        banktest::post(bank, std::string(slot) + ".type", static_cast<float>((slot[0] == 'm' ? mt : st) + 1));
    }
    Block in, m, s;
    in.fill(0.4f, 0.7f);
    auto blocks = [&](int n) {
        base::rt::ScopedRealtimeThread rt;
        for (int k = 0; k < n; ++k)
        {
            m = in;
            s = in;
            bank.processMaster(m.l, m.r);
            CHECK(bank.processSend(s.l, s.r));
        }
    };
    blocks(6);
    CHECK(silent(m));
    CHECK(silent(s));
    banktest::post(bank, "master.bypass", 1.0f, 0);
    banktest::post(bank, "send.bypass", 1.0f, 0);
    CHECK(bank.slot(kMasterSlot).bypassed());
    CHECK(bank.slot(kSendSlot).bypassed());
    blocks(1); // N_mute = 132 > 64: the first block is part of the crossfade, never a step to the dry signal
    CHECK(m.l[0] == 0.0f);
    CHECK(m.l[N - 1] != 0.0f);
    CHECK_FALSE(equal(m, in));
    CHECK(s.l[0] == 0.0f);
    CHECK_FALSE(equal(s, in));
    blocks(3); // the ramp ends at frame 132: the last block (192…255) is dry
    CHECK(equal(m, in)); // bypassed: the dry bus, bit for bit
    CHECK(equal(s, in));
    CHECK(bank.slot(kMasterSlot).shell(mt)->running()); // the effects keep running behind the bypass
    CHECK(bank.slot(kSendSlot).shell(st)->running());
    banktest::post(bank, "master.bypass", 0.0f, 0);
    banktest::post(bank, "send.bypass", 0.0f, 0);
    blocks(4);
    CHECK(silent(m));
    CHECK(silent(s));
    // An Off Master stays idle once its bypass ramp has settled
    banktest::post(bank, "master.type", 0.0f, 0);
    banktest::post(bank, "master.bypass", 1.0f, 0);
    blocks(8);
    CHECK(equal(m, in));
    CHECK(bank.masterIdle());
}

TEST_CASE("fx.bank: step locks, edits during a lock, type-tagged locks, LFO amount (FX-079…085)", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gt = gainTestType(bank), none = noneType(bank);
    const int track = 2;
    const int s = insertSlot(2, 1);
    banktest::post(bank, "fx2.type", static_cast<float>(gt + 1), track);
    banktest::post(bank, "fx2.gainTest.gain", 0.25f, track);
    CHECK(bank.effective(s, 0) == 0.25f);
    FxStepLocks lk;
    lk.type[1] = static_cast<std::int8_t>(gt);
    lk.mask[1] = 1u;
    lk.value[1][0] = 0.75f;
    bank.applyStepLocks(2, lk);
    CHECK(bank.effective(s, 0) == 0.75f);
    CHECK(bank.slot(s).shell(gt)->param(0) == 0.75f);
    banktest::post(bank, "fx2.gainTest.gain", 0.5f, track); // FX-081: stored only
    CHECK(bank.stored(s, gt, 0) == 0.5f);
    CHECK(bank.effective(s, 0) == 0.75f);
    bank.applyStepLocks(2, FxStepLocks{}); // next trigger without a lock: back to the stored value (FX-079)
    CHECK(bank.effective(s, 0) == 0.5f);
    CHECK(bank.slot(s).shell(gt)->param(0) == 0.75f); // gliding back from the lock (lock end modes)
    for (int b = 0; b < FxSlotBank::kGlideBlocks; ++b)
        bank.beginBlock(banktest::context(), false);
    CHECK(bank.slot(s).shell(gt)->param(0) == 0.5f);
    FxStepLocks other = lk;
    other.type[1] = static_cast<std::int8_t>(none); // FX-080: a lock of another type does nothing
    bank.applyStepLocks(2, other);
    CHECK(bank.effective(s, 0) == 0.5f);
    bank.setModulation(2, 1, gt, 0, 0.75f); // FX-084: clamp(base + amount)
    CHECK(bank.slot(s).shell(gt)->param(0) == 1.0f);
    bank.setModulation(2, 1, gt, 0, -0.25f);
    CHECK(bank.slot(s).shell(gt)->param(0) == 0.25f);
    bank.setModulation(2, 1, none, 0, 0.5f); // FX-085: another type's destination
    CHECK(bank.slot(s).shell(gt)->param(0) == 0.5f);
}

TEST_CASE("fx.bank: applyScene installs types, parameters, bypass and FX mode (FX-004/045)", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gt = gainTestType(bank);
    auto st = std::make_unique<FxSlotState>();
    st->scene = 4;
    st->fxMode = 2;
    st->slot[static_cast<std::size_t>(insertSlot(7, 0))].type = static_cast<std::int8_t>(gt);
    st->slot[static_cast<std::size_t>(insertSlot(7, 0))].bypass = 1;
    st->slot[static_cast<std::size_t>(insertSlot(7, 0))].params[0] = 0.3f;
    st->slot[kMasterSlot].type = static_cast<std::int8_t>(typeIndexOf(bank.types(SlotKind::Master), "gainTest"));
    {
        base::rt::ScopedRealtimeThread rt;
        bank.applyScene(*st);
    }
    const auto& p = bank.slot(insertSlot(7, 0));
    CHECK(p.current() == gt);
    CHECK(p.bypassed());
    CHECK(p.shell(gt)->param(0) == 0.3f);
    CHECK(bank.fxMode() == FxMode::Master);
    CHECK(bank.slot(kSendSlot).disabled());
    banktest::post(bank, "fx1.gainTest.gain", 0.6f, 7);
    CHECK(bank.stored(insertSlot(7, 0), gt, 0) == 0.6f);
}

TEST_CASE("fx.bank: MIDI tracks disable both inserts; tails keep a silent track running (FX-002)", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gt = gainTestType(bank);
    banktest::post(bank, "fx1.type", static_cast<float>(gt + 1), 9);
    auto ctx = bank.beginBlock(banktest::context(), false);
    auto b = std::make_unique<engine::BlockBuffers>();
    b->activeTracks = 0;
    CHECK(bank.claimTailTracks(*b) == (1u << 9)); // FX1 of track 9 is starting: it runs although the source is silent
    engine::mix::Hooks h;
    bank.fillHooks(h);
    CHECK(h.insert[9] != nullptr);
    CHECK(h.insert[8] == nullptr);
    {
        base::rt::ScopedRealtimeThread rt;
        for (int k = 0; k < 4; ++k)
            h.insert[9]->process(b->track[9].l, b->track[9].r);
    }
    ctx = bank.beginBlock(banktest::context(44100.0, 120.0, false, static_cast<std::uint16_t>(1u << 9)), false);
    CHECK(ctx.midiTrackMask == (1u << 9));
    CHECK(bank.slot(insertSlot(9, 0)).disabled());
    CHECK(bank.slot(insertSlot(9, 1)).disabled());
    Block blk;
    blk.fill(0.5f, 0.5f);
    for (int k = 0; k < 4; ++k)
        bank.processInsert(9, blk.l, blk.r);
    CHECK(bank.insertIdle(9));
    bank.beginBlock(banktest::context(), false);
    CHECK_FALSE(bank.slot(insertSlot(9, 0)).disabled());
}

namespace
{
struct ProbeLog
{
    int resets = 0, clears = 0, retriggers = 0, params = 0;
    std::uint32_t quirks = 0;
    float last[6]{};
};
ProbeLog gProbe;

class Probe final : public EffectBase
{
public:
    void prepare(double, int) override {}
    void reset() noexcept override { ++gProbe.resets; }
    void setParam(int k, float v) noexcept override
    {
        ++gProbe.params;
        gProbe.last[k] = v;
    }
    void setOption(int which, int v) noexcept override
    {
        if (which == kClearState && v != 0)
            ++gProbe.clears;
    }
    void process(float* l, float* r, const ProcessContext&) noexcept override
    {
        for (int i = 0; i < N; ++i)
        {
            l[i] *= 2.0f;
            r[i] *= 2.0f;
        }
    }
    void retrigger() noexcept override { ++gProbe.retriggers; }
    void setQuirkProfile(std::uint32_t m) noexcept override { gProbe.quirks = m; }
};
} // namespace

TEST_CASE("fx.shell: activation sends the full parameter set and resets; quirk and clear at activation", "[fx][shell]")
{
    gProbe = {};
    Probe probe;
    FxShell shell;
    alignas(16) float cl[N], cr[N];
    shell.prepare(probe, ShellPolicy{0, static_cast<std::uint8_t>(MixLaw::CrossfadeK5), false, false, false}, 48000.0,
                  SlotKind::Insert, cl, cr);
    CHECK_FALSE(shell.running());
    shell.setParam(5, 0.25f);
    shell.setParam(2, 7.0f); // FX-057: clamped
    CHECK(shell.param(2) == 1.0f);
    CHECK(shell.dry() == 0.75f);
    CHECK(shell.wet() == 0.25f);
    const int duplicateBefore = gProbe.params;
    shell.setParam(5, 0.25f);
    shell.setParam(2, 1.0f);
    CHECK(gProbe.params == duplicateBefore); // redundant modulation must not dirty the DSP
    shell.setQuirkProfile(kQuirkProfileReference);
    shell.clearOnNextActivation();
    const int before = gProbe.params;
    shell.activate();
    CHECK(gProbe.params - before == 6); // FX-056
    CHECK(gProbe.resets == 1);
    CHECK(gProbe.clears == 1);
    CHECK(gProbe.quirks == kQuirkProfileReference);
    CHECK(gProbe.last[2] == 1.0f);
    Block b, in;
    in.fill(0.5f, 0.5f);
    for (int k = 0; k < 4; ++k)
    {
        b = in;
        shell.process(b.l, b.r, banktest::context(48000.0));
    }
    for (int i = 0; i < N; ++i) // steady: f32(f32(x·0.75) + f32(2x·0.25))
    {
        const float p = in.l[i] * 0.75f, q = (in.l[i] * 2.0f) * 0.25f;
        CHECK(b.l[i] == p + q);
    }
    shell.stop();
    for (int k = 0; k < 3; ++k) // 160 samples at 48 kHz
    {
        b = in;
        shell.process(b.l, b.r, banktest::context(48000.0));
    }
    CHECK_FALSE(shell.running());
    b = in;
    CHECK_FALSE(shell.process(b.l, b.r, banktest::context(48000.0)));
    CHECK(equal(b, in));
}

TEST_CASE("fx.bank: second STOP fades out, clears the effects and fades back in (FX-036); transport restart (FX-089)",
          "[fx][bank]")
{
    gProbe = {};
    EffectRegistry reg;
    reg.add({.id = "probe",
             .name = "PROBE",
             .slots = kAllSlotKinds,
             .params = {},
             .options = {},
             .visual = {},
             .shell = {0, static_cast<std::uint8_t>(MixLaw::WetOnly), false, false, false},
             .create = &make<Probe>});
    FxSlotBank bank;
    bank.build(reg);
    REQUIRE(bank.prepare(44100.0, N));
    bank.setType(kMasterSlot, 0);      // master.type = probe
    bank.setType(insertSlot(0, 0), 0); // fx1.type of track 0
    
    Block b, in;
    in.fill(0.5f, 0.5f);
    for (int k = 0; k < 4; ++k)
    {
        b = in;
        bank.processMaster(b.l, b.r);
    }
    CHECK(b.l[10] == in.l[10] * 2.0f);
    bank.beginBlock(banktest::context(44100.0, 120.0, true), true);
    CHECK(gProbe.retriggers == 2); // both running instances (FX-089)
    bank.silenceAndClear();
    bool reachedSilence = false;
    base::rt::ScopedRealtimeThread rt;
    for (int k = 0; k < 8; ++k)
    {
        b = in;
        bank.processMaster(b.l, b.r);
        reachedSilence = reachedSilence || (b.l[63] == 0.0f && b.r[63] == 0.0f);
    }
    CHECK(reachedSilence);
    CHECK(gProbe.clears >= 1);
    CHECK(b.l[10] == in.l[10] * 2.0f); // faded back in
    FxMeterFeed feed;
    bank.setMeteredSlot(kMasterSlot);
    b = in;
    for (float& x : b.r) // each channel has its own bar
        x *= 0.5f;
    bank.processMaster(b.l, b.r);
    bank.publish(feed);
    CHECK(feed.meteredSlot == kMasterSlot);
    const auto near = [](float x, float y) { return std::fabs(x - y) < 1e-3f; }; // the fade is landing still
    CHECK(near(feed.inPeak[0], 0.5f));
    CHECK(near(feed.inPeak[1], 0.25f));
    CHECK(near(feed.outPeak[0], 1.0f));
    CHECK(near(feed.outPeak[1], 0.5f));
    CHECK(feed.running[kMasterSlot]);
    CHECK(feed.current[kMasterSlot] == 0);
    CHECK(feed.current[kSendSlot] == -1);
    // A period of several blocks shows the highest of them, and one in which the slot did not run nothing.
    for (const float level : {0.1f, 0.4f, 0.2f})
    {
        b.fill(level, 0.5f * level);
        bank.processMaster(b.l, b.r);
    }
    bank.publish(feed);
    CHECK(near(feed.inPeak[0], 0.4f));
    CHECK(near(feed.inPeak[1], 0.2f));
    CHECK(near(feed.outPeak[0], 0.8f));
    bank.publish(feed);
    CHECK(feed.inPeak[0] == 0.0f);
    CHECK(feed.outPeak[0] == 0.0f);
}

TEST_CASE("fx.bank: FX3, SEND and MASTER run the new effects on their own signals", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    model::EffectSlot effect;
    effect.type = model::EffectType::ChannelEq;
    effect.params = {0.0, 0.5, 0.5, 0.5, 0.5, 0.75}; // Output alone adds 7.5 dB.
    FxSlotState scene;
    scene.slot[static_cast<std::size_t>(insertSlot(1, 2))] =
        settingsOf(effect, SlotKind::Insert, bank.types(SlotKind::Insert));
    scene.slot[kSendSlot] = settingsOf(effect, SlotKind::Send, bank.types(SlotKind::Send));
    scene.slot[kMasterSlot] = settingsOf(effect, SlotKind::Master, bank.types(SlotKind::Master));
    bank.applyScene(scene);

    Block input, insert, send, master, other;
    input.fill(0.1f, -0.05f);
    for (int block = 0; block < 16; ++block)
    {
        insert = send = master = other = input;
        bank.processInsert(1, insert.l, insert.r);
        bank.processInsert(0, other.l, other.r);
        bank.processSend(send.l, send.r);
        bank.processMaster(master.l, master.r);
    }
    const float expected = input.l[17] * std::pow(10.0f, 7.5f / 20.0f);
    CHECK(insert.l[17] == Catch::Approx(expected));
    CHECK(send.l[17] == Catch::Approx(expected));
    CHECK(master.l[17] == Catch::Approx(expected));
    CHECK(equal(input, other));
}

TEST_CASE("fx.bank: publishInserts reports what a track's inserts hear: the knob, a step lock, the modulation",
          "[fx][bank][fx-live]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gt = gainTestType(bank);
    const int s = insertSlot(2, 1);
    banktest::post(bank, "fx2.type", static_cast<float>(gt + 1), 2);
    banktest::post(bank, "fx2.gainTest.gain", 0.25f, 2);
    FxInsertLive live;
    bank.publishInserts(2, live);
    CHECK(live.track == 2);
    CHECK(live.type[0] == -1); // FX1 Off
    CHECK(live.type[1] == gt);
    CHECK(live.value[1][0] == 0.25f);
    CHECK(live.moved[1] == 0); // the knob as set

    FxStepLocks lk;
    lk.type[1] = static_cast<std::int8_t>(gt);
    lk.mask[1] = 1u;
    lk.value[1][0] = 0.75f;
    bank.applyStepLocks(2, lk);
    bank.publishInserts(2, live);
    CHECK(live.value[1][0] == 0.75f); // the lock until the next trigger
    CHECK(live.moved[1] == 1u);

    bank.applyStepLocks(2, FxStepLocks {});
    bank.setModulation(2, 1, gt, 0, 0.5f); // FX-084: clamp(effective + amount)
    // GAIN glides back from its lock (lock end modes): the report follows the glide, as the effect hears it.
    REQUIRE(bank.glideMask(s) == 1u);
    for (int b = 0; b <= FxSlotBank::kGlideBlocks; ++b)
    {
        bank.publishInserts(2, live);
        INFO("block " << b);
        CHECK(live.value[1][0] == bank.slot(s).shell(gt)->param(0));
        bank.beginBlock(banktest::context(), false);
    }
    REQUIRE(bank.glideMask(s) == 0u);
    bank.publishInserts(2, live);
    CHECK(live.value[1][0] == 0.75f);
    CHECK(live.value[1][0] == bank.slot(s).shell(gt)->param(0)); // exactly what the effect has
    CHECK(live.moved[1] == 1u);
    bank.setModulation(2, 1, gt, 0, 0.9f); // clamped
    bank.publishInserts(2, live);
    CHECK(live.value[1][0] == 1.0f);

    bank.setModulation(2, 1, gt, 0, 0.0f);
    bank.publishInserts(2, live);
    CHECK(live.value[1][0] == 0.25f);
    CHECK(live.moved[1] == 0);
    bank.publishInserts(-1, live); // no track: nothing
    CHECK(live.track == -1);
    CHECK(live.moved[1] == 0);
}

TEST_CASE("TRANCE GATE returns straight to the stored clock and glides the depth", "[engine][fx][bank][trancegate]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const auto types = bank.types(SlotKind::Insert);
    model::EffectSlot device;
    device.type = model::EffectType::TranceGate;
    device.params = {1, 1, 1, 0, 0, 1};
    device.type1 = 1;
    device.shiftParams = std::array<double, base::kKnobs>{0, 0, 0, 1, 0, 0};
    const auto settings = settingsOf(device, SlotKind::Insert, types);
    REQUIRE(settings.type >= 0);
    FxSlotState scene;
    const int index = insertSlot(0, 0);
    scene.slot[index] = settings;
    scene.slot[kSendSlot] = settingsOf(device, SlotKind::Send, bank.types(SlotKind::Send));
    scene.slot[kMasterSlot] = settingsOf(device, SlotKind::Master, bank.types(SlotKind::Master));
    bank.applyScene(scene);
    Block in, out, send, master;
    in.fill(0.5f, -0.5f);
    for (int i = 0; i < 12; ++i)
    {
        bank.beginBlock(banktest::context(44100, 120, true), false);
        out = in;
        bank.processInsert(0, out.l, out.r);
        send = in;
        master = in;
        REQUIRE(bank.processSend(send.l, send.r));
        bank.processMaster(master.l, master.r);
    }
    CHECK(send.l[10] == 0);
    CHECK(send.r[10] == in.r[10]);
    CHECK(master.l[10] == 0);
    CHECK(master.r[10] == in.r[10]);
    CHECK(out.l[10] == 0); // step 1
    CHECK(out.r[10] == in.r[10]); // R +1 reads step 16

    // The display polls after several audio blocks. Both cursors must wrap
    // together even when the first block showed the higher step number.
    bank.setMeteredSlot(index);
    for (double ppq : {15.0 / 16, 1.0})
    {
        auto ctx = banktest::context(44100, 120, true);
        ctx.ppqStart = ppq;
        bank.beginBlock(ctx, false);
        out = in;
        bank.processInsert(0, out.l, out.r);
    }
    FxMeterFeed feed;
    bank.publish(feed);
    const auto heads = base::trance::playheads(feed.telemetry[1]);
    CHECK(heads.left == 0);
    CHECK(heads.right == 15);
    CHECK(base::trance::playheads(0).left == -1);
    FxStepLocks locks;
    locks.type[0] = settings.type;
    locks.mask[0] = 0x23; // division, length, depth to zero
    bank.applyStepLocks(0, locks);
    bank.applyStepLocks(0, {});
    CHECK(bank.glideMask(index) == 0x20);
}

TEST_CASE("fx.bank: the activity feed follows direct requests, rack swaps, disables and tails", "[fx][bank][idle]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const auto verify = [&] {
        FxMeterFeed feed {};
        bank.publish(feed);
        engine::mix::Hooks hooks {};
        bank.fillHooks(hooks);
        for (int s = 0; s < kFxSlots; ++s)
        {
            REQUIRE(feed.current[s] == bank.slot(s).current());
            REQUIRE(feed.running[s] == ! bank.slot(s).idle());
        }
        for (int t = 0; t < base::kTracks; ++t)
            REQUIRE((hooks.insert[t] == nullptr) == bank.insertIdle(t));
    };
    verify();
    const int gain = gainTestType(bank);
    REQUIRE(gain >= 0);
    bank.slot(insertSlot(0, 5)).requestType(gain);
    verify();
    bank.exchangeInserts(0, 15);
    verify();
    for (int block = 0; block < 32; ++block)
    {
        if (block == 12)
            bank.setType(insertSlot(15, 5), -1);
        const auto midi = static_cast<std::uint16_t>(block >= 4 && block < 9 ? 1u << 15 : 0u);
        bank.beginBlock(banktest::context(44100.0, 120.0, false, midi), false);
        Block b {};
        bank.processInsert(15, b.l, b.r);
        verify();
    }
    CHECK(bank.insertIdle(15));
}

namespace
{
// A scene whose SEND and MASTER hold the given devices in their first places.
FxSlotState busScene(const FxSlotBank& bank, std::initializer_list<model::EffectSlot> devices)
{
    FxSlotState st;
    std::size_t place = 0;
    for (const auto& d : devices)
    {
        st.slot[static_cast<std::size_t>(busSlot(base::kSendFxSlots[place]))] =
            settingsOf(d, SlotKind::Send, bank.types(SlotKind::Send));
        st.slot[static_cast<std::size_t>(busSlot(base::kMasterFxSlots[place]))] =
            settingsOf(d, SlotKind::Master, bank.types(SlotKind::Master));
        ++place;
    }
    return st;
}
// Gain into a clipper is not the clipper into gain.
model::EffectSlot louder()
{
    model::EffectSlot s;
    s.type = model::EffectType::ChannelEq;
    s.params = {0.0, 0.5, 0.5, 0.5, 0.5, 1.0};
    return s;
}
model::EffectSlot distortion()
{
    model::EffectSlot s;
    s.type = model::EffectType::Distortion;
    s.params = {0.8, 0.5, 0.5, 0.5, 0.0, 1.0}; // DYNAMICS off: that gain keeps some of what the last order played
    return s;
}
// One bus of a bank fed a steady sine, a block at a time, as the engine runs it.
struct BusRun
{
    FxSlotBank bank;
    bool send = false;
    int at = 0;
    std::vector<float> out;
    void blocks(int n, float gain = 0.4f)
    {
        out.reserve(out.size() + static_cast<std::size_t>(n * N));
        for (int k = 0; k < n; ++k)
        {
            Block b;
            for (int i = 0; i < N; ++i, ++at)
                b.l[i] = b.r[i] = gain * std::sin(0.03f * static_cast<float>(at));
            engine::mix::Hooks hooks;
            {
                base::rt::ScopedRealtimeThread rt;
                bank.beginBlock(banktest::context(), false);
                bank.fillHooks(hooks);
                if (auto* hook = send ? hooks.sendFx : hooks.masterFx)
                    hook->process(b.l, b.r);
            }
            out.insert(out.end(), b.l, b.l + N);
        }
    }
    void order(const base::SendOrder& s, const base::MasterOrder& m)
    {
        base::rt::ScopedRealtimeThread rt;
        bank.setBusOrder(s, m);
    }
};
float peakOf(const std::vector<float>& v, std::size_t from, std::size_t to)
{
    float m = 0;
    for (auto i = from; i < std::min(to, v.size()); ++i)
        m = std::max(m, std::fabs(v[i]));
    return m;
}
constexpr base::SendOrder kSendSwapped {1, 0, 2, 3};
constexpr base::MasterOrder kMasterSwapped {1, 0, 2, 3, 4, 5};
} // namespace

TEST_CASE("fx.bank: SEND and MASTER run their devices in the order set, as if the scene had been built that way",
          "[fx][bank][bus-order]")
{
    const bool send = GENERATE(true, false);
    CAPTURE(send);
    // Three banks: never moved, moved while it plays, and opened with the other order.
    std::array<BusRun, 3> run;
    for (std::size_t i = 0; i < run.size(); ++i)
    {
        run[i].send = send;
        banktest::build(run[i].bank);
        auto scene = busScene(run[i].bank, {louder(), distortion()});
        if (i == 2)
        {
            scene.sendOrder = kSendSwapped;
            scene.masterOrder = kMasterSwapped;
        }
        run[i].bank.applyScene(scene);
        run[i].blocks(100);
    }
    auto& [still, moved, built] = run;
    // How far apart two of them are over their last 20 blocks.
    const auto apart = [](const BusRun& a, const BusRun& b) {
        float m = 0;
        for (std::size_t i = a.out.size() - 20 * N; i < a.out.size(); ++i)
            m = std::max(m, std::fabs(a.out[i] - b.out[i]));
        return m;
    };
    CHECK(apart(still, moved) == 0.0f);
    CHECK(apart(still, built) > 0.05f);
    moved.order(kSendSwapped, kMasterSwapped);
    for (auto& r : run)
        r.blocks(400);
    CHECK(apart(moved, built) < 1e-4f);
    CHECK(apart(moved, still) > 0.05f);
    // Back again: the first order's sound.
    moved.order(base::kDefaultSendOrder, base::kDefaultMasterOrder);
    for (auto& r : run)
        r.blocks(400);
    CHECK(apart(moved, still) < 1e-4f);
}

TEST_CASE("fx.bank: a bus reorder preserves the main signal while fading the effects",
          "[fx][bank][bus-order]")
{
    const bool send = GENERATE(true, false);
    CAPTURE(send);
    BusRun run;
    run.send = send;
    banktest::build(run.bank);
    run.bank.applyScene(busScene(run.bank, {louder(), distortion()}));
    run.blocks(100);
    const auto steepest = [&](std::size_t from, std::size_t to) {
        float m = 0;
        for (auto i = from; i < to; ++i)
            m = std::max(m, std::fabs(run.out[i] - run.out[i - 1]));
        return m;
    };
    const auto move = run.out.size();
    // The next block starts near the peak of the wave, where a change of order alone would step.
    run.order(kSendSwapped, kMasterSwapped);
    run.blocks(20);
    const float level = peakOf(run.out, move - 10 * N, move);
    const auto fade = static_cast<std::size_t>(dsp::muteFadeSamples(44100.0));
    if (send)
        CHECK(peakOf(run.out, move + fade, move + 3 * N) == 0.0f);
    else
        CHECK(peakOf(run.out, move + fade, move + 3 * N) > 0.05f);
    CHECK(peakOf(run.out, move + 3 * N + fade, move + 20 * N) > 0.2f * level);
    run.blocks(100);
    // No sample steps further from the last than the louder of the two orders does on its own.
    const float before = steepest(move - 50 * N, move), after = steepest(run.out.size() - 50 * N, run.out.size());
    CAPTURE(before, after);
    CHECK(steepest(move, move + 20 * N) < 1.1f * std::max(before, after));

    // Moved back before the fade has closed: nothing changes over and the sound returns.
    const auto undo = run.out.size();
    run.order(base::kDefaultSendOrder, base::kDefaultMasterOrder);
    run.blocks(1);
    run.order(kSendSwapped, kMasterSwapped);
    run.blocks(20);
    CHECK(peakOf(run.out, undo, undo + 4 * N) > 0.2f * level);
    int silentFrames = 0;
    for (auto i = undo; i < undo + 4 * N; ++i)
        silentFrames += run.out[i] == 0.0f && run.out[i - 1] == 0.0f;
    CHECK(silentFrames == 0);
}

TEST_CASE("fx.bank: a delay does not play the change of order back in its echo", "[fx][bank][bus-order]")
{
    const bool send = GENERATE(true, false);
    CAPTURE(send);
    model::EffectSlot delay;
    delay.type = model::EffectType::PingPong;
    delay.params = {0.4, 0.5, 0.5, 0.5, 0.5, 0.5};
    BusRun run;
    run.send = send;
    banktest::build(run.bank);
    // The move puts the gain before the delay: its input jumps, and no echo it already holds gets louder.
    run.bank.applyScene(busScene(run.bank, {delay, louder()}));
    run.blocks(3000);
    const auto steepest = [&](std::size_t from, std::size_t to) {
        float m = 0;
        for (auto i = from; i < to; ++i)
            m = std::max(m, std::fabs(run.out[i] - run.out[i - 1]));
        return m;
    };
    const auto move = run.out.size();
    run.order(kSendSwapped, kMasterSwapped);
    run.blocks(3000);
    // The bus is open again long before the first echo: only a fade of what the delay recorded can hide the step.
    const float before = steepest(move - 50 * N, move), after = steepest(run.out.size() - 50 * N, run.out.size());
    const float echoes = steepest(move + 20 * N, run.out.size());
    CAPTURE(before, after, echoes);
    CHECK(echoes < 1.5f * std::max(before, after));
}

TEST_CASE("fx.bank: a full chain's fade is no steeper than one device's", "[fx][bank][bus-order]")
{
    // The effect that passes its input, in every place: the output is the sine and the fades alone.
    BusRun run;
    banktest::build(run.bank);
    const int none = typeIndexOf(run.bank.types(SlotKind::Master), "none");
    for (const auto address : base::kMasterFxSlots)
        run.bank.setType(busSlot(address), none);
    run.blocks(100);
    const auto move = run.out.size();
    run.order(base::kDefaultSendOrder, kMasterSwapped);
    run.blocks(20);
    const auto fade = static_cast<std::size_t>(dsp::muteFadeSamples(44100.0));
    for (auto i = move; i < run.out.size(); ++i)
        REQUIRE(run.out[i] == Catch::Approx(0.4f * std::sin(0.03f * static_cast<float>(i))).margin(0.00001f));
    // How sharply the wave bends from one sample to the next. A straight fade starts with a bend of level / fade, and
    // one for each input and the output would start with seven times that.
    float bend = 0;
    for (auto i = move; i < run.out.size(); ++i)
        bend = std::max(bend, std::fabs(run.out[i] - 2 * run.out[i - 1] + run.out[i - 2]));
    const float level = peakOf(run.out, move - 10 * N, move);
    CAPTURE(bend, level);
    CHECK(bend < level / static_cast<float>(fade));
}

TEST_CASE("fx.bank: a delay's tail rings on across a move", "[fx][bank][bus-order]")
{
    model::EffectSlot delay;
    delay.type = model::EffectType::PingPong;
    delay.params = {0.4, 0.7, 0.5, 0.5, 0.5, 1.0};
    BusRun moved, still;
    for (auto* r : {&moved, &still})
    {
        banktest::build(r->bank);
        r->bank.applyScene(busScene(r->bank, {delay, louder()}));
        r->blocks(200);
        r->blocks(1, 0.0f);
    }
    const auto from = moved.out.size();
    moved.order(kSendSwapped, kMasterSwapped);
    moved.blocks(600, 0.0f);
    still.blocks(600, 0.0f);
    const float tail = peakOf(still.out, from + 200 * N, from + 600 * N);
    REQUIRE(tail > 0.001f);
    CHECK(peakOf(moved.out, from + 200 * N, from + 600 * N) > 0.1f * tail);
}

TEST_CASE("fx.bank: an idle bus changes over at once, and one that stops in mid-move is not left closed",
          "[fx][bank][bus-order]")
{
    BusRun run;
    banktest::build(run.bank);
    const int master = busSlot(base::FxSlot::Master);
    const int none = typeIndexOf(run.bank.types(SlotKind::Master), "none"); // an effect that passes its input
    const auto silentFrames = [&](std::size_t from) {
        int n = 0;
        for (auto i = from; i < run.out.size(); ++i)
            n += run.out[i] == 0.0f && run.out[i - 1] == 0.0f;
        return n;
    };
    run.blocks(4);
    run.order(kSendSwapped, kMasterSwapped);
    run.blocks(4);
    run.bank.setType(master, none); // the first device: no dip is left over from the move
    run.blocks(20);
    CHECK(silentFrames(4 * N) == 0);
    REQUIRE_FALSE(run.bank.masterIdle());

    run.order(base::kDefaultSendOrder, base::kDefaultMasterOrder);
    run.blocks(1); // the fade is still closing
    run.bank.setType(master, -1);
    run.blocks(60);
    run.bank.setType(master, none);
    run.blocks(20);
    CHECK(peakOf(run.out, run.out.size() - 10 * N, run.out.size()) > 0.1f);
    CHECK(silentFrames(run.out.size() - 10 * N) == 0);
}

TEST_CASE("fx.bank: a scene brings its bus orders; a damaged one runs in the default order", "[fx][bank][bus-order]")
{
    auto project = model::newProject();
    auto& scene = project->scenes[1];
    scene.masterFx = louder();
    scene.masterFxExtra[0] = distortion();
    const auto hear = [&](const base::MasterOrder& order) {
        scene.masterOrder = order;
        BusRun run;
        banktest::build(run.bank);
        run.bank.applyScene(sceneState(*project, 0, run.bank, 0));
        run.blocks(10);
        run.bank.applyScene(sceneState(*project, 1, run.bank, 0)); // a scene switch
        run.blocks(100);
        return std::vector<float>(run.out.end() - 20 * N, run.out.end());
    };
    const auto standard = hear(base::kDefaultMasterOrder);
    CHECK(hear(kMasterSwapped) != standard);
    CHECK(hear({1, 1, 2, 3, 4, 5}) == standard);
    CHECK(hear({1, 0, 2, 3, 4, 9}) == standard);
}
