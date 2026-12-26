// CLAP host benches (plan §16 P10 "HIL: example synth on the unit within budget"). Budgets are Cortex-A9 cycles per
// 64-frame block, set here for the PLUGIN track (no plan figure yet): the unit measures them (`bench_plugin 2`
// enforces), a host run ranks and guards regressions only.
//
//   plugin_asleep            an active instance with nothing to do (the common case of an idle PLUGIN track)
//   plugin_transport_rest    a silent CONTINUE instrument that still follows transport during playback
//   plugin_requested_rest    a silent instrument that requests processing under its local transport
//   plugin_host_one_voice    the host's own cost: the behaviour fixture (a trivial voice) with one held note
//   plugin_live_input        stereo input while an instrument holds a note
//   plugin_example_8_voices  the SDK example synth with all 8 voices sounding
//   plugin_motion_2          MOTION RECORD lanes of an XY pad that move in every block
//   plugin_motion_8          every parameter of the example synth the same way
//   plugin_motion_release    eight lanes starting and stopping on alternate blocks
#include "bench/harness/Bench.h"

#include "base/rt/RealtimeContract.h"
#include "engine/BlockContext.h"
#include "fixtures/clap/FixtureIntrospect.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Instance.h"

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace
{
using plugin::clap::Instance;

struct Hosted
{
    plugin::clap::DsoRegistry reg;
    std::unique_ptr<Instance> inst;
    engine::BlockContext ctx {};
    alignas(16) std::array<float, engine::kBlockFrames> l {}, r {};

    Hosted(const char* file, const char* id)
    {
        auto made = Instance::create(reg, std::string(CLAP_FIXTURE_DIR) + "/" + file, id, plugin::clap::Role::Instrument);
        if (made && made.value()->activate(44100.0))
            inst = std::move(made.value());
    }
    void notes(int count)
    {
        for (int k = 0; k < count; ++k)
        {
            engine::notes::NoteEvent e;
            e.kind = engine::notes::NoteKind::On;
            e.semitones = static_cast<std::int8_t>(k * 3 - 12);
            e.key = static_cast<std::uint8_t>(60 + e.semitones);
            e.velocity = 100;
            e.noteId = k + 1;
            inst->pushNote(e);
        }
    }
    // The first `count` parameters as MOTION RECORD lanes, between a quarter and three quarters of their range.
    std::vector<base::PluginMotion> motion(std::size_t count) const
    {
        std::vector<base::PluginMotion> lanes;
        for (const auto& p : inst->params())
            if (lanes.size() < count && ! p.readOnly() && ! p.hidden())
                lanes.push_back({{base::routeToken(inst->info().id), 0, p.id, -1, p.minValue, p.maxValue},
                                 p.minValue + 0.25 * (p.maxValue - p.minValue), p.stepped()});
        return lanes;
    }
    void block()
    {
        inst->process(ctx, nullptr, nullptr, l.data(), r.data());
        bench::doNotOptimize(l[7]);
    }
    // Timed on a thread marked real-time (APP_RT_CHECKS aborts on an allocation there); set-up is not.
    template <typename Fn>
    void timed(Fn&& fn)
    {
        base::rt::ScopedRealtimeThread rt;
        fn();
        for (int k = 0; k < 4 && ! inst->detach(); ++k)
            block(); // stop_processing on this "audio" thread before the instance goes
    }
};

void motionLanes(bench::State& state, std::size_t count)
{
    Hosted h("sp16_example_synth.clap", "org.freesp16.example-synth");
    if (! h.inst)
        return;
    auto lanes = h.motion(count);
    base::ClipBlock clips;
    clips.motion = lanes;
    h.timed([&] {
        h.notes(1);
        double turn = 0.5;
        state.run([&] {
            for (auto& lane : lanes)
                lane.value += turn * (lane.target.high - lane.target.low);
            turn = -turn;
            h.inst->syncClips(clips, -1);
            h.block();
        });
    });
}
} // namespace

BENCH(plugin_asleep, 300)
{
    Hosted h("sp16_example_synth.clap", "org.freesp16.example-synth");
    if (! h.inst)
        return;
    h.timed([&] { state.run([&] { h.block(); }); });
}

BENCH(plugin_transport_rest, 6000)
{
    Hosted h("clap_behaviour_fixture.clap", "test.synth.clap");
    if (! h.inst)
        return;
    h.ctx.playing = true;
    h.timed([&] { state.run([&] { h.block(); }); });
}

BENCH(plugin_requested_rest, 6000)
{
    Hosted h("clap_behaviour_fixture.clap", "test.synth.clap");
    if (! h.inst)
        return;
    auto* fixture = static_cast<FixtureIntrospect*>(const_cast<void*>(h.inst->extension(FIXTURE_EXT_INTROSPECT)));
    if (! fixture)
        return;
    fixture->localSequence = true;
    h.inst->host()->request_process(h.inst->host());
    h.timed([&] { state.run([&] { h.block(); }); });
    fixture->localSequence = false;
}

BENCH(plugin_host_one_voice, 6000)
{
    Hosted h("clap_behaviour_fixture.clap", "test.synth.clap");
    if (! h.inst)
        return;
    h.timed([&] {
        h.notes(1);
        state.run([&] { h.block(); });
    });
}

BENCH(plugin_live_input, 8000)
{
    Hosted h("clap_behaviour_fixture.clap", "test.live.clap");
    if (! h.inst)
        return;
    std::array<float, engine::kBlockFrames> in;
    in.fill(0.25f);
    h.timed([&] {
        h.notes(1);
        state.run([&] {
            h.inst->process(h.ctx, in.data(), in.data(), h.l.data(), h.r.data());
            bench::doNotOptimize(h.l[7]);
        });
    });
}

BENCH(plugin_example_8_voices, 90000)
{
    Hosted h("sp16_example_synth.clap", "org.freesp16.example-synth");
    if (! h.inst)
        return;
    h.timed([&] {
        h.notes(8);
        state.run([&] { h.block(); });
    });
}

BENCH(plugin_lv2_gain, 8000)
{
    plugin::clap::DsoRegistry registry;
    auto inst = Instance::create(registry, LV2_FIXTURE_DIR, "lv2:urn:hdslave:test:gain", plugin::clap::Role::Effect);
    if (! inst || ! inst.value()->activate(44100.0))
        return;
    engine::BlockContext ctx {};
    std::array<float, engine::kBlockFrames> in, left {}, right {};
    in.fill(0.25f);
    base::rt::ScopedRealtimeThread rt;
    state.run([&] {
        inst.value()->process(ctx, in.data(), in.data(), left.data(), right.data());
        bench::doNotOptimize(left[7]);
    });
}

BENCH(plugin_step_clips, 18000)
{
    Hosted h("sp16_example_synth.clap", "org.freesp16.example-synth");
    if (! h.inst)
        return;
    std::array<base::PluginLane, base::kPluginLanes> lanes {};
    std::array<base::PluginLane::Point, base::kPluginLanes> points {};
    unsigned n = 0;
    for (const auto& p : h.inst->params())
    {
        if (n == lanes.size())
            break;
        if (p.readOnly() || p.hidden())
            continue;
        points[n] = {0, p.defaultValue, true};
        lanes[n] = {-1, h.inst->info().id, {}, p.id, p.minValue, p.maxValue, p.stepped(),
                    std::span<const base::PluginLane::Point>(&points[n], 1)};
        ++n;
    }
    base::ClipBlock clips;
    clips.lanes = std::span<const base::PluginLane>(lanes).first(n);
    clips.add(0, 0, true);
    h.timed([&] { state.run([&] {
        h.inst->syncClips(clips, -1);
        h.block();
    }); });
}

BENCH(plugin_motion_2, 18000)
{
    motionLanes(state, 2);
}

BENCH(plugin_motion_8, 18000)
{
    motionLanes(state, 8);
}

BENCH(plugin_motion_release, 18000)
{
    Hosted h("sp16_example_synth.clap", "org.freesp16.example-synth");
    if (! h.inst)
        return;
    auto lanes = h.motion(8);
    base::ClipBlock clips;
    clips.motion = lanes;
    const base::ClipBlock stopped {};
    h.timed([&] {
        h.notes(1);
        bool playing = false;
        state.run([&] {
            playing = ! playing;
            h.inst->syncClips(playing ? clips : stopped, -1);
            h.block();
        });
    });
}

BENCH(plugin_matrix, 18000)
{
    Hosted h("sp16_example_synth.clap", "org.freesp16.example-synth");
    if (! h.inst)
        return;
    std::array<base::PluginOffset, base::kMatrixTargets> offsets {};
    unsigned n = 0;
    for (const auto& p : h.inst->params())
    {
        if (n == offsets.size())
            break;
        if (! p.readOnly() && ! p.hidden() && ! p.stepped())
            offsets[n++] = {{base::routeToken(h.inst->info().id), 0, p.id, -1, p.minValue, p.maxValue}, 0.25f};
    }
    base::ClipBlock block;
    block.offsets = std::span<const base::PluginOffset>(offsets).first(n);
    h.timed([&] { state.run([&] {
        for (unsigned i = 0; i < n; ++i)
            offsets[i].amount = -offsets[i].amount;
        h.inst->syncClips(block, -1);
        h.block();
    }); });
}
