// Effect benches (plan §16 P5: "per-effect cycle budgets on armel"), ported from v1 tests/bench/bench_fx.cpp and
// tests/bench/fx/*.cpp. Budgets are Cortex-A9 cycles per 64-frame stereo block (v1's, from the device budget table);
// the unit measures them (HIL: `bench_fx 2` enforces), a host or qemu-arm run ranks and guards regressions only.
//
//   bench_fx_kernel_*        the DSP kit kernels, one 64-frame stereo block
//   fx_<id>                  every registered effect alone (EffectBase::process), mid-range knobs, a moving signal
//   fx_<id>_<slot>           the same effect through its FxProcessor in each slot kind it allows (shell included):
//                            the 9× envelope of v1 (insert / master ≤ 8 k, Send Delay ≤ 12 k, Reverb ≤ 40 k)
//   fx_reverb_16             16 Reverb instances (the worst case a scene can ask: not reachable, one Send slot), ref.
//   fx_distortion_drive_sweep, fx_reverb_tail_edits  clipper or feedback filter edits on a running insert
//   fx_chorus_phase_edits, fx_flanger_phase_edits, fx_lofi_bits_edits  live delay and bit-depth changes
//   fx_phaser_width_edits, fx_compressor_parallel  fast all-pass sweeps and aligned look-ahead in the shell
//   fx_delay[Bus]_<mode>_sweep  the delays with TIME turning every block, DIGITAL or TAPE (v1's, tests/bench/fx/)
//   fx_bank_idle             the engine's FX slot bank with every slot Off (the common case)
//   fx_bank_lock_ends        every insert of every track ends a lock on each knob in one block: the locks, the return
//                            glides they start and one glide step (lock end modes; the worst case, not a common one).
//                            Its budget is an estimate with headroom (3–4 k on an arm64 host container), not a unit
//                            measurement
//   fx_bank_ring_{live,tail} one track's FX1 DELAY through the bank, without and with a RING tail ringing (FEEDBACK 1,
//                            re-thrown when the tail reaches its limit): the tail's cost is the difference. Budgets:
//                            the insert envelope (8 k) and two instances of it (16 k), estimates, not unit
//                            measurements (about 170 and 390 on an arm64 host container)
#include "bench/harness/Bench.h"

#include "base/DynamicEq.h"
#include "dsp/DelayLine.h"
#include "dsp/Filters.h"
#include "dsp/Oscillator.h"
#include "dsp/Vec.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/Engine.h"
#include "engine/scene/SceneImage.h"
#include "model/Project.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxProcessor.h"
#include "fx/FxShell.h"
#include "fx/Knobs.h"
#include "fx/effects/Chorus.h"
#include "fx/effects/Distortion.h"
#include "fx/effects/Effects.h"
#include "fx/effects/FreqShifter.h"
#include "fx/effects/Flanger.h"
#include "fx/effects/MultiModeFilter.h"
#include "fx/effects/InsertDelay.h"
#include "fx/effects/Limiter.h"
#include "fx/effects/LoFi.h"
#include "fx/effects/PingPong.h"
#include "fx/effects/PlateReverb.h"
#include "fx/effects/Resonator.h"
#include "fx/effects/Reverb.h"
#include "fx/effects/SendDelay.h"
#include "fx/effects/StereoImager.h"
#include "fx/effects/TapeEcho.h"
#include "fx/effects/Transient.h"
#include "fx/effects/VintagePitch.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace
{
constexpr int N = 64;

struct Buffers
{
    alignas(16) float l[N];
    alignas(16) float r[N];
    alignas(16) float cl[N];
    alignas(16) float cr[N];
    Buffers()
    {
        for (int i = 0; i < N; ++i)
        {
            l[i] = 0.5f * std::sin(0.1f * static_cast<float>(i));
            r[i] = 0.4f * std::cos(0.07f * static_cast<float>(i));
            cl[i] = 0.3f * std::sin(0.2f * static_cast<float>(i));
            cr[i] = 0.2f * std::cos(0.3f * static_cast<float>(i));
        }
    }
};

// 8 blocks of a signal whose level alternates across −30 dBFS every 4 blocks (dynamics run attack and release).
struct Signal
{
    static constexpr int kBlocks = 8;
    alignas(16) float l[kBlocks][N];
    alignas(16) float r[kBlocks][N];
    Signal()
    {
        for (int b = 0; b < kBlocks; ++b)
            for (int i = 0; i < N; ++i)
            {
                const float a = b < 4 ? 0.9f : 0.03f;
                const float t = static_cast<float>(b * N + i);
                l[b][i] = a * std::sin(0.071f * t);
                r[b][i] = a * std::cos(0.053f * t);
            }
    }
};

// v1's effect-alone budgets (tests/bench/fx/*.cpp); an effect not listed gets 8000.
double effectBudget(std::string_view id)
{
    struct Row
    {
        std::string_view id;
        double budget;
    };
    static constexpr Row kRows[] =
        {
            {"chorus", 10000},    {"vpitch", 40000}, {"lofi", 12000},        {"oscillator", 1500},
            {"delay", 6000},      {"ducker", 4000},        {"delayBus", 9000},     {"flanger", 10000},
            {"filter", 9000},     {"phaser", 14000},       {"eq2", 9000},          {"distortion", 14000},
            {"reverb", 19000},    {"compressor", 8000},    {"gainTest", 1500},     {"imager", 8000},
            {"freqshift", 12000}, {"resonator", 14000},    {"platereverb", 19000}, // REVERB's: the plate's per-sample
                                                                                   // work is of the FDN's order
            {"pingpong", 6000}, {"trancegate", 4000},
        };
    for (const auto& r : kRows)
        if (r.id == id)
            return r.budget;
    return 8000;
}

::fx::ProcessContext context()
{
    ::fx::ProcessContext ctx {44100.0, 120.0, true, 0u, {}, 0};
    ctx.triggerOffset.fill(-1);
    ctx.triggerMask = 1u; // track 1 triggers every block (a Ducker on track 1 works every block)
    ctx.triggerOffset[0] = 7;
    return ctx;
}

const char* slotName(::fx::SlotKind k)
{
    return k == ::fx::SlotKind::Insert ? "insert" : (k == ::fx::SlotKind::Send ? "send" : "master");
}

// v1's delay sweeps (tests/bench/fx/delay.cpp, delayBus.cpp): its worst cases with TIME turning every block, so
// DIGITAL keeps crossfading taps and TAPE keeps its read head moving (and colours the loop). Insert Delay: 1000 ms,
// feedback 0.9, the hi-cut gliding. Send Delay: 4000 ms, spread 0.5, both filters gliding, the spread ramping every
// 256 blocks.
template <class E> void delaySweep(bench::State& state, bool tape)
{
    constexpr bool bus = std::is_same_v<E, ::fx::SendDelay>;
    alignas(16) float l[N], r[N], inL[N], inR[N];
    for (int i = 0; i < N; ++i) // the stimulus, copied in every block
    {
        inL[i] = 0.5f * std::sin(0.05f * static_cast<float>(i));
        inR[i] = 0.4f * std::cos(0.031f * static_cast<float>(i));
    }
    const auto ctx = context();
    auto e = std::make_unique<E>();
    e->prepare(44100.0, N);
    constexpr float kInsert[6] = {1.0f, 0.9f, 0.3f, 0.0f, 0.0f, 1.0f}, kBus[6] = {1.0f, 0.8f, 0.3f, 0.4f, 0.5f, 1.0f};
    for (int k = 0; k < 6; ++k)
        e->setParam(k, bus ? kBus[k] : kInsert[k]);
    e->setOption(E::kOptMode, tape ? 1 : 0);
    e->reset();
    int iter = 0;
    state.run([&] {
        ++iter;
        e->setParam(0, static_cast<float>(iter & 255) / 255.0f);
        if ((iter & 63) == 0)
        {
            e->setParam(2, (iter & 64) != 0 ? 0.8f : 0.3f);
            if (bus)
                e->setParam(3, (iter & 64) != 0 ? 0.1f : 0.4f);
        }
        if (bus && (iter & 255) == 0)
            e->setParam(4, (iter & 256) != 0 ? 0.6f : 0.5f);
        std::memcpy(l, inL, sizeof l);
        std::memcpy(r, inR, sizeof r);
        e->process(l, r, ctx);
        bench::doNotOptimize(l[3]);
    });
}
} // namespace

BENCH(bench_fx_kernel_mix, 200)
{
    Buffers b;
    state.run([&] {
        dsp::vec::mix(b.l, b.cl, 0.5f, 0.5f, N);
        dsp::vec::mix(b.r, b.cr, 0.5f, 0.5f, N);
        bench::doNotOptimize(b.l[3]);
    });
}

BENCH(bench_fx_kernel_hpf, 700)
{
    Buffers b;
    dsp::Hpf1 h;
    h.prepare(44100.0);
    h.setCutoff(10.0f);
    state.run([&] {
        h.process(b.l, b.r, N);
        bench::doNotOptimize(b.l[3]);
    });
}

BENCH(bench_fx_kernel_biquad, 900)
{
    Buffers b;
    dsp::Biquad2 q;
    q.setCoefs(dsp::BiquadCoefs::design(dsp::BiquadCoefs::Type::Peaking, 44100.0, 1000.0, 0.7, 3.0));
    state.run([&] {
        q.process(b.l, b.r, N);
        bench::doNotOptimize(b.l[3]);
    });
}

BENCH(bench_fx_kernel_svf, 1200)
{
    Buffers b;
    dsp::Svf s;
    s.setParams(44100.0, 1200.0, 0.9);
    state.run([&] {
        s.process(dsp::Svf::Mode::LowPass, b.l, b.r, N);
        bench::doNotOptimize(b.l[3]);
    });
}

BENCH(bench_fx_kernel_delay, 300)
{
    Buffers b;
    auto d = std::make_unique<dsp::DelayLine>();
    d->prepare(44100);
    d->hardClear();
    state.run([&] {
        d->readBlock(b.cl, b.cr, 1000, N);
        d->writeBlock(b.l, b.r, N);
        bench::doNotOptimize(b.cl[3]);
    });
}

BENCH(bench_fx_kernel_delay_frac, 1200)
{
    Buffers b;
    auto d = std::make_unique<dsp::DelayLine>();
    d->prepare(44100);
    d->hardClear();
    const float age = 1000.37f;
    state.run([&] {
        for (int i = 0; i < N; ++i)
            d->readLinear(age + 0.01f * static_cast<float>(i), b.cl[i], b.cr[i]);
        d->writeBlock(b.l, b.r, N);
        bench::doNotOptimize(b.cl[3]);
    });
}

BENCH(bench_fx_kernel_osc, 600)
{
    Buffers b;
    dsp::Oscillator o;
    o.setFrequency(44100.0, 3.7);
    state.run([&] {
        o.render(b.cl, N);
        bench::doNotOptimize(b.cl[3]);
    });
}

// A silent channel strip and a hit on the last frame both need the full scan.
BENCH(fx_silence_scan, 500)
{
    alignas(16) float l[N]{}, r[N]{};
    state.run([&] {
        r[N - 1] = r[N - 1] == 0.0f ? 0.25f : 0.0f;
        bench::clobberMemory();
        bench::doNotOptimize(dsp::vec::silent(l, r, N));
    });
}

// Every registered effect, alone and through its processor in each slot kind (one line each).
BENCH(fx_effects_off_insert, 200)
{
    const auto& reg = ::fx::EffectRegistry::builtin();
    auto sig = std::make_unique<Signal>();
    const auto ctx = context();
    int timed = 0;
    for (const auto& d : reg.all())
    {
        {
            auto fx = d.create();
            fx->prepare(44100.0, N);
            for (int k = 0; k < 6; ++k)
                fx->setParam(k, 0.5f);
            fx->reset();
            alignas(16) float l[N], r[N];
            int b = 0;
            auto st = bench::makeState();
            st.run([&] {
                std::memcpy(l, sig->l[b], sizeof l);
                std::memcpy(r, sig->r[b], sizeof r);
                fx->process(l, r, ctx);
                b = (b + 1) % Signal::kBlocks;
                bench::doNotOptimize(l[5]);
            });
            const std::string name = "fx_" + std::string(d.id); // rt-ok: bench tool
            bench::record(st.result(name.c_str(), effectBudget(d.id)));
        }
        for (auto kind : {::fx::SlotKind::Insert, ::fx::SlotKind::Send, ::fx::SlotKind::Master})
        {
            if (! ::fx::allows(d.slots, kind))
                continue;
            const ::fx::EffectDescriptor* types[] = {&d};
            auto p = std::make_unique<::fx::FxProcessor>();
            p->build(kind, types);
            if (! p->prepare(44100.0, N))
                continue;
            for (int k = 0; k < 6; ++k)
                p->setParam(0, k, 0.5f);
            p->requestType(0);
            Buffers buf;
            for (int k = 0; k < 8; ++k)
                p->process(buf.l, buf.r, ctx);
            auto st = bench::makeState();
            st.run([&] {
                p->process(buf.l, buf.r, ctx);
                bench::doNotOptimize(buf.l[3]);
            });
            // v1's 9× envelope (Reverb ≤ 40 k, Send Delay ≤ 12 k, others ≤ 8 k), or the effect's own budget plus the
            // shell's share (HPF, mix, ramps ≈ 2 k) where that is larger (VINTAGE PITCH).
            const double envelope = d.id == "reverb" ? 40000.0 : (d.id == "delayBus" ? 12000.0 : 8000.0);
            const double budget = std::max(envelope, effectBudget(d.id) + 2000.0);
            const std::string name = "fx_" + std::string(d.id) + "_" + slotName(kind); // rt-ok: bench tool
            bench::record(st.result(name.c_str(), budget));
            ++timed;
        }
    }
    // The line of this BENCH itself: the count of processor benches as "measured" against budget 0 would read OVER;
    // time one Off processor instead (the idle path).
    const ::fx::EffectDescriptor* types[] = {&reg.all().front()};
    auto off = std::make_unique<::fx::FxProcessor>();
    off->build(::fx::SlotKind::Insert, types);
    off->prepare(44100.0, N);
    Buffers b;
    state.run([&] {
        off->process(b.l, b.r, ctx);
        bench::doNotOptimize(b.l[3]);
    });
    std::printf("BENCH fx_effects: %d processor benches above; the line below is an Off insert\n", timed);
}

// Every registered effect under live editing, with a fresh signal and one
// knob moving per block. The host numbers compare builds; only HIL is a budget verdict.
BENCH(fx_live_parameter_sweeps, 200)
{
    const auto& reg = ::fx::EffectRegistry::builtin();
    const auto ctx = context();
    const Signal signal;
    for (const auto& d : reg.all())
    {
        if (d.id == "plugin")
            continue;
        for (const auto kind : {::fx::SlotKind::Insert, ::fx::SlotKind::Send, ::fx::SlotKind::Master})
        {
            if (! ::fx::allows(d.slots, kind))
                continue;
            const ::fx::EffectDescriptor* types[] = {&d};
            auto proc = std::make_unique<::fx::FxProcessor>();
            proc->build(kind, types);
            if (! proc->prepare(44100.0, N))
                continue;
            std::array<int, base::kEffectKnobs> knobs{};
            int count = 0;
            for (int k = 0; k < base::kEffectKnobs; ++k)
                if (! d.params[static_cast<std::size_t>(k)].empty())
                {
                    proc->setParam(0, k, 0.5f);
                    knobs[static_cast<std::size_t>(count++)] = k;
                }
            if (count == 0)
                continue;
            proc->requestType(0);
            alignas(16) float l[N], r[N];
            unsigned b = 0;
            auto st = bench::makeState();
            st.run([&] {
                const auto block = b++;
                const int k = knobs[static_cast<std::size_t>(block % static_cast<unsigned>(count))];
                proc->setParam(0, k, static_cast<float>((block * 17u) & 127u) / 127.0f);
                const auto i = block % Signal::kBlocks;
                std::memcpy(l, signal.l[i], sizeof l);
                std::memcpy(r, signal.r[i], sizeof r);
                proc->process(l, r, ctx);
                bench::doNotOptimize(l[5]);
            });
            const std::string name = "fx_sweep_" + std::string(d.id) + "_" + slotName(kind); // rt-ok: bench tool
            const double budget = std::max(d.id == "reverb" ? 40000.0 : 8000.0, effectBudget(d.id) + 2000.0);
            bench::record(st.result(name.c_str(), budget));
        }
    }
    // The aggregate row only represents the harness overhead, not a sum of all FX.
    Buffers b;
    state.run([&] { bench::doNotOptimize(b.l[5]); });
}

// Direct apples-to-apples control-path comparison: the old scene install
// versus the new one-slot update. Neither benchmark renders audio; it isolates
// the additional work the encoder event puts onto the callback.
void liveEditCost(bench::State& state, bool wholeScene)
{
    auto engine = std::make_unique<engine::Engine>();
    engine::EngineConfig config;
    config.fxInstances = ::fx::Instances::OnDemand;
    engine->prepare(config);
    auto project = model::newProject();
    for (auto& track : project->scenes[0].tracks)
        track.insertFx[0].type = model::EffectType::InsertDelay;
    project->scenes[0].sendFx.type = model::EffectType::Reverb;
    project->scenes[0].masterFx.type = model::EffectType::Compressor;
    auto image = engine::scene::buildSceneImage(*project, 0, engine->fx());
    for (int s = 0; s < engine::fxbank::kFxSlots; ++s)
    {
        const int type = image->fx.slot[static_cast<std::size_t>(s)].type;
        if (type >= 0)
        {
            auto instance = engine->fx().slot(s).makeInstance(type);
            if (auto* rejected = engine->fx().adopt(s, type, instance.release()))
                delete rejected; // rt-ok: benchmark setup, not timed
        }
    }
    engine->installScene(*image);
    unsigned turn = 0;
    state.run([&] {
        auto& slot = image->fx.slot[0];
        slot.params[0] = static_cast<float>((++turn * 17u) & 127u) / 127.0f;
        if (wholeScene)
            engine->installScene(*image);
        else
            engine->setFxSettings(0, 0, slot);
        bench::doNotOptimize(engine->fx().effective(0, 0));
    });
}
BENCH(fx_live_edit_whole_scene, 50000) { liveEditCost(state, true); }
BENCH(fx_live_edit_one_slot, 1000) { liveEditCost(state, false); }

// CHANNEL EQ and PARAM EQ with every band working. The per-effect rows above leave their gains at 0 dB, where a
// band is skipped, so they time one cut at most. Budgets: twice the insert envelope, until the unit measures them.
void eqBusy(bench::State& state, std::string_view id, int params, int liveGain = -1)
{
    const auto* d = ::fx::EffectRegistry::builtin().find(id);
    if (d == nullptr)
        return;
    auto fx = d->create();
    fx->prepare(44100.0, N);
    for (int k = 0; k < params; ++k)
        fx->setParam(k, k % 2 != 0 ? 0.8f : 0.3f);
    if (id == "dynamiceq")
        for (int b = 0; b < base::deq::kBands; ++b)
        {
            fx->setParam(base::deq::index(b, base::deq::Threshold), 0.5f);
            fx->setParam(base::deq::index(b, base::deq::Gain), b % 2 ? 0.55f : 0.45f);
        }
    fx->reset();
    auto sig = std::make_unique<Signal>();
    const auto ctx = context();
    alignas(16) float l[N], r[N];
    int b = 0;
    state.run([&] {
        std::memcpy(l, sig->l[b], sizeof l);
        std::memcpy(r, sig->r[b], sizeof r);
        if (liveGain >= 0)
            fx->setParam(liveGain, b % 2 == 0 ? 0.9f : 0.1f);
        fx->process(l, r, ctx);
        b = (b + 1) % Signal::kBlocks;
        bench::doNotOptimize(l[5]);
    });
}

BENCH(fx_channeleq_busy, 16000)
{
    eqBusy(state, "channeleq", 10); // lint-ok: CHANNEL EQ's parameters, its SHIFT row included
}

BENCH(fx_parameq_busy, 16000)
{
    eqBusy(state, "parameq", 12); // lint-ok: PARAM EQ's four bands of three
}

BENCH(fx_channeleq_gain_sweep, 16000)
{
    eqBusy(state, "channeleq", 10, 4); // lint-ok: turn HIGH with all ten controls active
}

BENCH(fx_parameq_gain_sweep, 16000)
{
    eqBusy(state, "parameq", 12, 10); // lint-ok: turn band four gain with all four bands active
}

// Exercise actual step boundaries. The generic registry bench parks PPQ at zero.
static void gateSequence(bench::State& state, bool stereo)
{
    auto effect = ::fx::EffectRegistry::builtin().find("trancegate")->create();
    effect->prepare(44100.0, N);
    auto ctx = context();
    ctx.bpm = stereo ? 198 : 133;
    if (stereo)
    {
        effect->setOption(0, 1); // R one step late
        effect->setParam(0, 1);  // 1/64
        effect->setParam(10, 0.88f); // 72% swing
    }
    effect->reset();
    const Buffers input;
    alignas(16) float l[N], r[N];
    unsigned block = 0;
    state.run([&] {
        std::memcpy(l, input.l, sizeof l);
        std::memcpy(r, input.r, sizeof r);
        if (stereo)
            effect->setParam(5, static_cast<float>(block++ & 255u) / 255.0f);
        effect->process(l, r, ctx);
        ctx.ppqStart += N * ctx.bpm / (60 * ctx.sampleRate);
        bench::doNotOptimize(l[0]);
        bench::doNotOptimize(r[0]);
    });
}
BENCH(fx_trancegate_pattern, 4000) { gateSequence(state, false); }
BENCH(fx_trancegate_stereo_edits, 6000) { gateSequence(state, true); }

BENCH(fx_dynamiceq_busy, 31000)
{
    eqBusy(state, "dynamiceq", base::deq::kBands); // all four signed ranges active
}

// Keep all four bells active while one detector retunes every window.
BENCH(fx_dynamiceq_bell_retune, 31000)
{
    eqBusy(state, "dynamiceq", base::deq::kBands, base::deq::index(1, base::deq::Frequency));
}

// Use the insert shell to measure full parameter replay and the first wet
// fade on every iteration. A separate pass measures the same preset running.
void dynamicEqInsert(bench::State& state, bool activate)
{
    namespace deq = base::deq;
    const auto* d = ::fx::EffectRegistry::builtin().find("dynamiceq");
    if (d == nullptr)
        return;
    auto effect = d->create();
    effect->prepare(44100.0, N);
    Buffers buf;
    ::fx::FxShell shell;
    shell.prepare(effect.get(), d->shell, 44100.0, ::fx::SlotKind::Insert, buf.cl, buf.cr, base::kEffectKnobs);
    for (const auto& p : ::fx::kDynamicEqParamSet.params)
        shell.setParam(p.k, p.defInsert);
    for (int b = 0; b < deq::kBands; ++b)
    {
        shell.setParam(b, b % 2 ? 0.8f : 0.3f);
        shell.setParam(deq::index(b, deq::Threshold), 0.5f);
        shell.setParam(deq::index(b, deq::Gain), b % 2 ? 0.55f : 0.45f);
    }
    shell.setParam(deq::index(0, deq::Shape), 0);
    shell.setParam(deq::index(3, deq::Shape), 1);
    shell.setParam(deq::kMix, 0.5f);
    const auto ctx = context();
    auto signal = std::make_unique<Signal>();
    int block = 0;
    if (! activate)
        shell.activate();
    state.run([&] {
        std::memcpy(buf.l, signal->l[block], sizeof buf.l);
        std::memcpy(buf.r, signal->r[block], sizeof buf.r);
        if (activate)
            shell.activate();
        shell.process(buf.l, buf.r, ctx);
        block = (block + 1) % Signal::kBlocks;
        bench::doNotOptimize(buf.l[5]);
    });
}

BENCH(fx_dynamiceq_mixed, 31000) { dynamicEqInsert(state, false); }
BENCH(fx_dynamiceq_activate, 31000) { dynamicEqInsert(state, true); }

// Alternate two saved inserts on one prepared effect. Every activation misses
// the time cache on all eight continuous controls, including during warm-up.
BENCH(fx_dynamiceq_fallback, 31000)
{
    namespace deq = base::deq;
    const auto* d = ::fx::EffectRegistry::builtin().find("dynamiceq");
    if (! d)
        return;
    auto effect = d->create();
    effect->prepare(44100.0, N);
    Buffers buf;
    ::fx::FxShell slots[2];
    for (int i = 0; i < 2; ++i)
    {
        auto& slot = slots[i];
        slot.prepare(nullptr, d->shell, 44100.0, ::fx::SlotKind::Insert, buf.cl, buf.cr, base::kEffectKnobs);
        const float offset = i ? 0.0021f : 0.0f;
        for (int b = 0; b < deq::kBands; ++b)
        {
            const auto set = [&](deq::Control k, float v) { slot.setParam(deq::index(b, k), v); };
            slot.setParam(b, (b % 2 ? 0.8f : 0.3f) + offset);
            set(deq::Frequency, 0.3521f + 0.0087f * b + offset);
            set(deq::Gain, 0.72f - 0.043f * b + offset);
            set(deq::Q, 0.0634f + 0.017f * b + offset);
            set(deq::Threshold, 0.9615f - offset);
            set(deq::Ratio, 0.371f + 0.081f * b + offset);
            set(deq::Attack, 0.00261f + 0.00179f * b + offset);
            set(deq::Release, 0.0367f + 0.259f * b + offset);
            set(deq::Mode, 0.5f);
            set(deq::Shape, i && b % 2 ? 0.0f : 1.0f);
        }
        slot.setParam(deq::kOutput, 0.44f + offset);
        slot.setParam(deq::kMix, 0.5f);
        slot.attach(effect.get());
    }
    const auto ctx = context();
    Buffers input;
    for (int j = 0; j < N; ++j)
    {
        input.l[j] = (j % 2 ? -1.0f : 1.0f) * (0.15f + 0.012f * j);
        input.r[j] = input.l[j] * 0.5f + std::sin(0.17f * j) * (0.15f + 0.01f * j);
    }
    int which = 0;
    state.run([&] {
        std::memcpy(buf.l, input.l, sizeof buf.l);
        std::memcpy(buf.r, input.r, sizeof buf.r);
        auto& slot = slots[which];
        slot.activate();
        slot.process(buf.l, buf.r, ctx);
        which ^= 1;
        bench::doNotOptimize(buf.l[5]);
    });
}

// Full-wet sends have a fixed -3 dB wet gain once the activation ramp ends.
void wetReverb(bench::State& state, std::string_view id, bool clear = false)
{
    const auto* d = ::fx::EffectRegistry::builtin().find(id);
    auto effect = d->create();
    effect->prepare(44100.0, N);
    Buffers buf;
    ::fx::FxShell slot;
    slot.prepare(*effect, d->shell, 44100.0, ::fx::SlotKind::Send, buf.cl, buf.cr);
    for (int k = 0; k < 6; ++k)
        slot.setParam(k, k == 5 ? 1.0f : 0.5f);
    slot.activate(false);
    const auto ctx = context();
    const Buffers input;
    state.run([&] {
        std::memcpy(buf.l, input.l, sizeof buf.l);
        std::memcpy(buf.r, input.r, sizeof buf.r);
        if (clear)
            effect->setOption(::fx::kClearState, 1);
        slot.process(buf.l, buf.r, ctx);
        bench::doNotOptimize(buf.l[0]);
    });
}

BENCH(fx_reverb_wet_send, 40000) { wetReverb(state, "reverb"); }
BENCH(fx_reverb_after_clear, 40000) { wetReverb(state, "reverb", true); }
BENCH(fx_platereverb_wet_send, 19000) { wetReverb(state, "platereverb"); }
BENCH(fx_reversereverb_wet_send, 12000) { wetReverb(state, "reversereverb"); }

// Repeated throws start with every delay cursor at the boundary and no valid history.
BENCH(fx_reversereverb_after_reset, 12000)
{
    auto effect = ::fx::EffectRegistry::builtin().find("reversereverb")->create();
    effect->prepare(44100.0, N);
    const auto ctx = context();
    const Buffers input;
    Buffers buf;
    state.run([&] {
        effect->reset();
        std::memcpy(buf.l, input.l, sizeof buf.l);
        std::memcpy(buf.r, input.r, sizeof buf.r);
        effect->process(buf.l, buf.r, ctx);
        bench::doNotOptimize(buf.l[0]);
    });
}

// Repeated TIME edits keep both tap positions running while SHAPE and TONE are automated.
BENCH(fx_reversereverb_sweep, 12000)
{
    const auto* d = ::fx::EffectRegistry::builtin().find("reversereverb");
    auto effect = d->create();
    effect->prepare(44100.0, N);
    const auto ctx = context();
    const Buffers input;
    alignas(16) float l[N], r[N];
    unsigned block = 0;
    state.run([&] {
        const float value = static_cast<float>(++block & 255u) / 255.0f;
        effect->setParam(0, value);
        effect->setParam(1, value);
        effect->setParam(2, value);
        std::memcpy(l, input.l, sizeof l);
        std::memcpy(r, input.r, sizeof r);
        effect->process(l, r, ctx);
        bench::doNotOptimize(l[0]);
    });
}

// Time adjacent blocks together, with tap changes spaced far enough apart for the fade to finish.
BENCH(fx_vpitch_feedback_pairs, 80000)
{
    auto effect = std::make_unique<::fx::VintagePitch>();
    effect->prepare(44100.0, N);
    effect->setParam(0, 0.75f);
    effect->setParam(3, 0.9f);
    effect->reset();
    Signal input;
    const auto ctx = context();
    alignas(16) float l[N], r[N];
    unsigned block = 0;
    state.run([&] {
        if (block % 96 == 0)
            effect->setParam(2, block % 192 == 0 ? 0.15f : 0.45f);
        for (int i = 0; i < 2; ++i)
        {
            const unsigned b = block++ % Signal::kBlocks;
            std::memcpy(l, input.l[b], sizeof l);
            std::memcpy(r, input.r[b], sizeof r);
            effect->process(l, r, ctx);
            bench::doNotOptimize(l[5]);
        }
    });
}

// Keep the input and the tail alive, including when the controls cross the clean setting.
template <class E> void liveKnobEdits(bench::State& state)
{
    constexpr bool drive = std::is_same_v<E, ::fx::Distortion>;
    auto effect = std::make_unique<E>();
    effect->prepare(44100.0, N);
    if constexpr (drive)
    {
        effect->setParam(1, 1.0f);
        effect->setParam(3, 1.0f);
        effect->setParam(4, 0.5f);
    }
    else if constexpr (std::is_same_v<E, ::fx::LoFi>)
        effect->setParam(1, 1.0f);
    effect->reset();
    Signal input;
    const auto ctx = context();
    alignas(16) float l[N], r[N];
    unsigned block = 0;
    state.run([&] {
        const unsigned b = block % Signal::kBlocks;
        std::memcpy(l, input.l[b], sizeof l);
        std::memcpy(r, input.r[b], sizeof r);
        const float value = static_cast<float>(block++ & 63u) / 63.0f;
        if constexpr (std::is_same_v<E, ::fx::LoFi>)
            effect->setParam(2, (block & 1u) ? 0.08f : 0.84f);
        else if constexpr (std::is_same_v<E, ::fx::Transient>)
        {
            effect->setOption(::fx::Transient::kOptClip, static_cast<int>(block & 1u));
            effect->setParam(0, value);
        }
        else if constexpr (std::is_same_v<E, ::fx::PingPong>)
            effect->setOption(::fx::PingPong::kOptMode, static_cast<int>(block & 1u));
        else if constexpr (std::is_same_v<E, ::fx::PlateReverb>)
            effect->setParam(1, value);
        else if constexpr (std::is_same_v<E, ::fx::Resonator>)
            effect->setParam(0, value);
        else
            effect->setParam(drive ? 0 : 2, value);
        if constexpr (std::is_same_v<E, ::fx::Reverb>)
            effect->setParam(4, 1.0f - value);
        effect->process(l, r, ctx);
        bench::doNotOptimize(l[5]);
    });
}
BENCH(fx_transient_clip_edits, 8000) { liveKnobEdits<::fx::Transient>(state); }
BENCH(fx_pingpong_mode_edits, 6000) { liveKnobEdits<::fx::PingPong>(state); }
BENCH(fx_plate_room_sweep, 19000) { liveKnobEdits<::fx::PlateReverb>(state); }
BENCH(fx_distortion_drive_sweep, 14000) { liveKnobEdits<::fx::Distortion>(state); }
// Sweep both rotation steps and the delayed feedback together.
BENCH(fx_freqshift_stereo_edits, 12000)
{
    ::fx::FreqShifter effect;
    effect.prepare(44100.0, N);
    effect.reset();
    Signal input;
    const auto ctx = context();
    alignas(16) float l[N], r[N];
    unsigned block = 0;
    state.disableBatching();
    state.run([&] {
        const auto i = block % Signal::kBlocks;
        std::memcpy(l, input.l[i], sizeof l);
        std::memcpy(r, input.r[i], sizeof r);
        for (int k = 0; k < 5; ++k)
        {
            const unsigned step = (block * 23u + static_cast<unsigned>(k) * 7u) % 82u;
            effect.setParam(k, static_cast<float>(9u + step) / 100.0f);
        }
        ++block;
        effect.process(l, r, ctx);
        bench::doNotOptimize(l[5]);
    });
}

// Retune all eight strings with the input and their previous tails still active.
BENCH(fx_resonator_retune, 14000)
{
    auto effect = std::make_unique<::fx::Resonator>();
    effect->prepare(44100.0, N);
    effect->reset();
    Signal input;
    const auto ctx = context();
    alignas(16) float l[N], r[N];
    unsigned block = 0;
    state.disableBatching();
    state.run([&] {
        const unsigned b = block % Signal::kBlocks;
        std::memcpy(l, input.l[b], sizeof l);
        std::memcpy(r, input.r[b], sizeof r);
        for (int k = 0; k < 5; ++k)
        {
            const unsigned step = (block * 23u + static_cast<unsigned>(k) * 7u) % 82u;
            effect->setParam(k, static_cast<float>(9u + step) / 100.0f);
        }
        ++block;
        effect->process(l, r, ctx);
        bench::doNotOptimize(l[5]);
    });
}
BENCH(fx_resonator_note_sweep, 14000) { liveKnobEdits<::fx::Resonator>(state); }
BENCH(fx_reverb_tail_edits, 40000) { liveKnobEdits<::fx::Reverb>(state); }
BENCH(fx_chorus_phase_edits, 10000) { liveKnobEdits<::fx::Chorus>(state); }
BENCH(fx_flanger_phase_edits, 10000) { liveKnobEdits<::fx::Flanger>(state); }
// Exercise both tap glides and the feedback ramp together.
BENCH(fx_flanger_moving_taps, 10000)
{
    ::fx::Flanger flanger;
    flanger.prepare(44100, N);
    flanger.reset();
    const auto ctx = context();
    const Signal signal;
    unsigned block = 0;
    state.disableBatching();
    state.run([&] {
        const auto index = block % Signal::kBlocks;
        alignas(16) float l[N], r[N];
        std::memcpy(l, signal.l[index], sizeof l);
        std::memcpy(r, signal.r[index], sizeof r);
        flanger.setParam(1, (block & 4u) ? 0.95f : 0.1f);
        flanger.setParam(2, (block & 8u) ? 1.0f : 0.0f);
        flanger.setParam(4, (block++ & 2u) ? 0.95f : 0.4f);
        flanger.process(l, r, ctx);
        bench::doNotOptimize(l[3]);
    });
}

BENCH(fx_lofi_bits_edits, 12000) { liveKnobEdits<::fx::LoFi>(state); }

static void sweepOrParallelMix(bench::State& state, bool phaser, int sweepKnob = 1)
{
    const auto& d = phaser ? ::fx::effects::kPhaserEffect : ::fx::effects::kCompressorEffect;
    auto effect = d.create();
    effect->prepare(44100.0, N);
    Buffers b;
    ::fx::FxShell shell;
    shell.prepare(*effect, d.shell, 44100.0, ::fx::SlotKind::Master, b.cl, b.cr);
    const float sweep[] = {0.0f, 1.0f, 1.0f, 1.0f, 0.7f, 1.0f};
    const float parallel[] = {0.5f, 0.1f, 0.01f, 0.03f, 0.1f, 0.5f};
    for (int k = 0; k < 6; ++k)
        shell.setParam(k, phaser ? sweep[k] : parallel[k]);
    shell.setOption(0, phaser ? 0 : 1);
    shell.activate(false);
    Signal input;
    const auto ctx = context();
    unsigned block = 0;
    state.run([&] {
        const unsigned i = block++ % Signal::kBlocks;
        std::memcpy(b.l, input.l[i], sizeof b.l);
        std::memcpy(b.r, input.r[i], sizeof b.r);
        if (phaser)
            shell.setParam(sweepKnob, (i & 1u) ? 1.0f : 0.0f);
        shell.process(b.l, b.r, ctx);
        bench::doNotOptimize(b.r[5]);
    });
}
BENCH(fx_phaser_width_edits, 14000) { sweepOrParallelMix(state, true); }
BENCH(fx_phaser_stereo_phase_edits, 14000) { sweepOrParallelMix(state, true, 2); }
BENCH(fx_compressor_parallel, 8000) { sweepOrParallelMix(state, false); }

static void compressorBench(bench::State& state, int detect, float scHpf, bool metered, bool belowThr)
{
    const auto& d = ::fx::effects::kCompressorEffect;
    auto effect = d.create();
    effect->prepare(44100.0, N);
    effect->setParam(0, belowThr ? 1.0f : 0.4f);
    effect->setParam(1, 0.2f);
    effect->setParam(2, 0.02f);
    effect->setParam(3, 0.05f);
    effect->setParam(4, 0.0f);
    effect->setParam(5, 1.0f);
    effect->setParam(6, scHpf);
    effect->setOption(1, detect);
    effect->reset();
    Signal input;
    alignas(16) float l[N], r[N];
    const auto ctx = context();
    unsigned block = 0;
    state.run([&] {
        const unsigned i = block++ % Signal::kBlocks;
        const float scale = belowThr ? 0.1f : 1.0f;
        for (int k = 0; k < N; ++k)
        {
            l[k] = input.l[i][k] * scale;
            r[k] = input.r[i][k] * scale;
        }
        effect->process(l, r, ctx);
        if (metered)
        {
            bench::doNotOptimize(effect->telemetry(0));
            bench::doNotOptimize(effect->telemetry(1));
        }
        bench::doNotOptimize(l[5]);
    });
}
BENCH(fx_compressor_rms, 10000) { compressorBench(state, 1, 0.0f, false, false); }
BENCH(fx_compressor_sc_hpf_peak, 12000) { compressorBench(state, 0, 0.53f, false, false); }
BENCH(fx_compressor_sc_hpf_rms, 14000) { compressorBench(state, 1, 0.53f, false, false); }
BENCH(fx_compressor_metered, 8000) { compressorBench(state, 0, 0.0f, true, false); }
BENCH(fx_compressor_idle_below_thr, 8000) { compressorBench(state, 0, 0.0f, false, true); }

// Four independent stereo limiters. Keep the input hot while GAIN moves.
BENCH(fx_limiter_driven_four, 32000)
{
    std::array<::fx::Limiter, 4> limiters;
    for (auto& lim : limiters)
    {
        lim.prepare(44100, N);
        lim.setParam(0, 0.75f);
        lim.setParam(1, 0.5f);
        lim.reset();
    }
    const auto ctx = context();
    const Signal signal;
    unsigned block = 0;
    state.run([&] {
        for (auto& lim : limiters)
        {
            const auto index = block % 4;
            alignas(16) float l[N], r[N];
            std::memcpy(l, signal.l[index], sizeof l);
            std::memcpy(r, signal.r[index], sizeof r);
            lim.setParam(0, (block & 8u) ? 0.75f : 0.5f);
            lim.process(l, r, ctx);
            bench::doNotOptimize(l[3]);
        }
        ++block;
    });
}

BENCH(fx_imager_active_side, 8000)
{
    ::fx::StereoImager imager;
    imager.prepare(44100, N);
    imager.setParam(1, 0.45f);
    imager.setParam(2, 0.6f);
    imager.setParam(3, 0.5f);
    imager.reset();
    const auto ctx = context();
    const Signal signal;
    unsigned block = 0;
    state.run([&] {
        const auto index = block++ % Signal::kBlocks;
        alignas(16) float l[N], r[N];
        std::memcpy(l, signal.l[index], sizeof l);
        std::memcpy(r, signal.r[index], sizeof r);
        imager.setParam(0, (block & 8u) ? 0.75f : 0.5f);
        imager.process(l, r, ctx);
        bench::doNotOptimize(l[3]);
    });
}

// Retarget the cutoff and resonance while changing the glide speed every block.
BENCH(fx_filter_glide_edits, 9000)
{
    ::fx::effects::MultiModeFilter filter;
    filter.prepare(44100, N);
    filter.setOption(::fx::effects::MultiModeFilter::kOptSlope, ::fx::effects::MultiModeFilter::k24dB);
    filter.reset();
    const auto ctx = context();
    const Signal signal;
    unsigned block = 0;
    state.disableBatching();
    state.run([&] {
        const auto index = block % Signal::kBlocks;
        alignas(16) float l[N], r[N];
        std::memcpy(l, signal.l[index], sizeof l);
        std::memcpy(r, signal.r[index], sizeof r);
        filter.setParam(0, (block & 1u) ? 0.7f : 0.3f);
        filter.setParam(2, (block & 2u) ? 0.8f : 0.2f);
        filter.setParam(3, static_cast<float>(block++ % 101u) / 100.0f);
        filter.process(l, r, ctx);
        bench::doNotOptimize(l[3]);
    });
}

BENCH(fx_delay_digital_sweep, 6000)
{
    delaySweep<::fx::InsertDelay>(state, false);
}

// Repeatedly cross the first recorded tap, keeping the record path active.
BENCH(fx_tapeecho_first_repeat, 9000)
{
    ::fx::TapeEcho tape;
    tape.prepare(44100, N);
    tape.setOption(::fx::TapeEcho::kOptSync, 0);
    tape.setParam(0, 0.0f);
    tape.setParam(1, 0.9f);
    const auto ctx = context();
    const Signal signal;
    unsigned block = 0;
    state.disableBatching();
    state.run([&] {
        if ((block & 15u) == 0)
            tape.reset();
        const auto index = block++ % Signal::kBlocks;
        alignas(16) float l[N], r[N];
        std::memcpy(l, signal.l[index], sizeof l);
        std::memcpy(r, signal.r[index], sizeof r);
        tape.process(l, r, ctx);
        bench::doNotOptimize(l[3]);
    });
}

BENCH(fx_tapeecho_feedback_sweep, 9000)
{
    ::fx::TapeEcho tape;
    tape.prepare(44100, N);
    tape.setParam(1, 0.9f);
    tape.reset();
    const auto ctx = context();
    int block = 0;
    state.run([&] {
        if ((block++ & 127) == 0)
            tape.setParam(1, (block & 128) != 0 ? 0.0f : 0.9f);
        alignas(16) float l[N] {}, r[N] {};
        l[0] = r[0] = 0.2f;
        tape.process(l, r, ctx);
        bench::doNotOptimize(l[3]);
    });
}

// Simultaneous edits while both heads play recorded tape, including the
// crossfade between two record curves. Keep the ordinary Tape Echo budget.
BENCH(fx_tapeecho_drive_flutter, 9000)
{
    ::fx::TapeEcho tape;
    tape.prepare(44100, N);
    tape.setOption(::fx::TapeEcho::kOptSync, 0);
    tape.setParam(0, 0.0f);
    tape.reset();
    const auto ctx = context();
    const Signal signal;
    unsigned block = 0;
    auto process = [&] {
        const auto index = block++ % Signal::kBlocks;
        alignas(16) float l[N], r[N];
        std::memcpy(l, signal.l[index], sizeof l);
        std::memcpy(r, signal.r[index], sizeof r);
        tape.setParam(3, static_cast<float>(block & 1u));
        tape.setParam(4, static_cast<float>((block >> 4) & 1u));
        tape.process(l, r, ctx);
        bench::doNotOptimize(l[3]);
    };
    for (int b = 0; b < 32; ++b)
        process();
    state.run(process);
}

BENCH(fx_delay_tape_sweep, 6000)
{
    delaySweep<::fx::InsertDelay>(state, true);
}

BENCH(fx_delayBus_digital_sweep, 9000)
{
    delaySweep<::fx::SendDelay>(state, false);
}

BENCH(fx_delayBus_tape_sweep, 9000)
{
    delaySweep<::fx::SendDelay>(state, true);
}

BENCH(fx_sleep_delay_window, 9000)
{
    const auto* delay = ::fx::EffectRegistry::builtin().find("delayBus");
    ::fx::FxProcessor slot;
    slot.build(::fx::SlotKind::Send, {&delay, 1});
    slot.prepare(44100.0, N);
    slot.setSleepWhenSilent(true);
    slot.requestType(0);
    const auto ctx = context();
    float l[N]{}, r[N]{};
    int silent = 0;
    state.run([&] {
        // Retrigger a short burst before the four-second observation window expires.
        if (++silent == 2000)
        {
            l[0] = r[0] = 0.5f;
            silent = 0;
        }
        bench::doNotOptimize(slot.process(l, r, ctx));
        std::fill_n(l, N, 0.0f);
        std::fill_n(r, N, 0.0f);
    });
}

BENCH(fx_sleep_play, 2000)
{
    const auto* chorus = ::fx::EffectRegistry::builtin().find("chorus");
    ::fx::FxProcessor slot;
    slot.build(::fx::SlotKind::Insert, {&chorus, 1});
    slot.prepare(44100.0, N);
    slot.setSleepWhenSilent(true);
    slot.requestType(0);
    const auto ctx = context();
    float l[N]{}, r[N]{};
    for (int i = 0; i < ::fx::FxProcessor::kSleepBlocks + 32; ++i)
        slot.process(l, r, ctx);
    state.run([&] {
        slot.retrigger();
        slot.process(l, r, ctx);
        bench::doNotOptimize(slot.asleep());
    });
}

BENCH(fx_bank_idle, 2000)
{
    auto bank = std::make_unique<engine::fxbank::FxSlotBank>();
    bank->build(::fx::EffectRegistry::builtin(), {});
    bank->prepare(44100.0, N);
    const auto ctx = context();
    state.run([&] {
        bank->beginBlock(ctx, false);
        bench::doNotOptimize(bank->insertIdle(0));
    });
}

BENCH(fx_bank_ducker_flash, 4000)
{
    auto bank = std::make_unique<engine::fxbank::FxSlotBank>();
    bank->build(::fx::EffectRegistry::builtin(), {}, ::fx::Instances::OnDemand);
    bank->prepare(base::kEngineRate, N);
    auto ctx = context();
    ctx.triggerMask = (1u << base::kTracks) - 1u;
    engine::fxbank::FxMeterFeed feed;
    state.run([&] {
        bank->beginBlock(ctx, false);
        bank->publish(feed);
        bench::doNotOptimize(feed.triggerFlash);
    });
}

BENCH(fx_bank_lock_ends, 60000)
{
    auto bank = std::make_unique<engine::fxbank::FxSlotBank>();
    bank->build(::fx::EffectRegistry::builtin(), {});
    bank->prepare(44100.0, N);
    // The insert type with the most knobs whose lock end glides, in every insert slot.
    const auto types = bank->types(fx::SlotKind::Insert);
    int best = -1, most = -1;
    std::uint8_t mask = 0;
    for (std::size_t i = 0; i < types.size(); ++i)
        if (const auto* set = types[i] != nullptr ? ::fx::effectParams(types[i]->id, ::fx::kSlotInsert) : nullptr)
        {
            std::uint8_t m = 0;
            for (const auto& def : set->params)
                if (def.k >= 0 && def.k < base::kKnobs && ! def.discrete &&
                    ! ::fx::hasSync(def.family) && def.free.span() > 8)
                    m = static_cast<std::uint8_t>(m | 1u << def.k);
            if (std::popcount(m) > most)
            {
                most = std::popcount(m);
                best = static_cast<int>(i);
                mask = m;
            }
        }
    engine::fxbank::FxStepLocks locked, none;
    for (int u = 0; u < engine::fxbank::kInsertUnits; ++u)
    {
        locked.type[u] = none.type[u] = static_cast<std::int8_t>(best);
        locked.mask[u] = mask;
        for (int k = 0; k < base::kKnobs; ++k)
            locked.value[u][k] = 0.9f;
    }
    for (int s = 0; s < engine::fxbank::kInsertSlots; ++s)
        bank->setType(s, best);
    const auto ctx = context();
    state.run([&] {
        for (int t = 0; t < base::kTracks; ++t)
        {
            bank->applyStepLocks(t, locked);
            bank->applyStepLocks(t, none);
        }
        bank->beginBlock(ctx, false);
        bench::doNotOptimize(bank->glideMask(0));
    });
}

// One track's FX1 DELAY in a bank (FEEDBACK 1, MIX 0), and with `tail` a RING throw on MIX ringing out.
void ringBench(bench::State& state, bool tail)
{
    auto bank = std::make_unique<engine::fxbank::FxSlotBank>();
    bank->build(::fx::EffectRegistry::builtin(), {});
    bank->prepare(44100.0, N);
    const int delay = ::fx::typeIndexOf(bank->types(::fx::SlotKind::Insert), "delay");
    constexpr int track = 0, kFeedback = 1, kMix = 5;
    const int s = engine::fxbank::insertSlot(track, 0);
    bank->setType(s, delay);
    bank->setKnob(s, delay, kFeedback, 1.0f);
    bank->setKnob(s, delay, kMix, 0.0f);
    engine::fxbank::FxStepLocks lock, none;
    lock.type[0] = none.type[0] = static_cast<std::int8_t>(delay);
    lock.mask[0] = lock.ring[0] = 1u << kMix;
    lock.value[0][kMix] = 1.0f;
    const auto ctx = context();
    Buffers in;
    alignas(16) float l[N], r[N];
    const auto block = [&] {
        std::memcpy(l, in.l, sizeof l);
        std::memcpy(r, in.r, sizeof r);
        bank->beginBlock(ctx, false);
        bank->processInsert(track, l, r);
    };
    for (int i = 0; i < 4; ++i)
        block();
    if (tail)
    {
        bank->applyStepLocks(track, lock);
        if (auto e = bank->slot(s).makeInstance(delay)) // the message thread's part
            delete bank->adoptSpare(s, delay, e.release());
        block();
        bank->applyStepLocks(track, none);
    }
    state.run([&] {
        if (tail && ! bank->slot(s).ringing()) // the 10 s limit: the spare is back, throw again
        {
            bank->applyStepLocks(track, lock);
            bank->applyStepLocks(track, none);
        }
        block();
        bench::doNotOptimize(l[0]);
    });
}

BENCH(fx_bank_ring_live, 8000)
{
    ringBench(state, false);
}

BENCH(fx_bank_ring_tail, 16000)
{
    ringBench(state, true);
}

BENCH(fx_analog_control_modulated, 2000)
{
    auto bank = std::make_unique<engine::fxbank::FxSlotBank>();
    bank->build(::fx::EffectRegistry::builtin(), {}, fx::Instances::OnDemand);
    bank->prepare(44100.0, N);
    const int type = fx::typeIndexOf(bank->types(fx::SlotKind::Insert), "afsControl");
    bank->setType(0, type);
    float offset = 0.25f;
    state.run([&] {
        offset = -offset;
        bank->setModulation(0, 0, type, 0, offset);
        bench::doNotOptimize(bank->analogFilterControls().highpass);
    });
}
