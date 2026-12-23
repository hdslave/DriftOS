// The XY pad fixture (fixtures/clap/PadFixture.cpp) in one hosted instance, with the engine's automation of a block:
// MOTION RECORD lanes, matrix offsets and step locks.
#pragma once

#include "PluginTestUtil.h"
#include "base/PluginClips.h"
#include "plugin/clap/PluginScreen.h"

#include "fixtures/clap/PadIntrospect.h"

#include <initializer_list>
#include <vector>

namespace plugintest
{
inline std::string padFixture() { return fixture("clap_pad_fixture.clap"); }
inline PadIntrospect& pad(const plugin::clap::Instance& i)
{
    return *static_cast<PadIntrospect*>(const_cast<void*>(i.extension(PAD_EXT_INTROSPECT)));
}

struct PadRig : Hosted
{
    static constexpr auto X = PadIntrospect::X, Y = PadIntrospect::Y, Mode = PadIntrospect::Mode,
                          Drift = PadIntrospect::Drift;
    PadIntrospect& pad;
    std::vector<base::PluginMotion> lanes;
    std::vector<base::PluginOffset> offsets;
    std::vector<base::PluginLane> locks;
    std::uint32_t now = 0;

    PadRig() : Hosted(padFixture(), "test.pad"), pad(plugintest::pad(*inst)) {}

    base::RouteTarget target(int param, int insert = -1) const
    {
        const auto* p = inst->param(PadIntrospect::id(param));
        return {base::routeToken(inst->info().id), 0, p->id, insert, p->minValue, p->maxValue};
    }
    void lane(int param, double value) // plays from here on
    {
        const auto to = target(param);
        for (auto& l : lanes)
            if (l.target == to)
            {
                l.value = value;
                return;
            }
        lanes.push_back({to, value, inst->param(PadIntrospect::id(param))->stepped()});
    }
    void stop(int param)
    {
        const auto to = target(param);
        std::erase_if(lanes, [&](const auto& l) { return l.target == to; });
    }
    // n blocks as the engine renders them (a step edge in the first), then a UI frame.
    void run(int n = 1, int step = -1)
    {
        Block out;
        audio.run([&] {
            for (int k = 0; k < n; ++k)
            {
                base::ClipBlock clips;
                clips.lanes = locks;
                clips.offsets = offsets;
                clips.motion = lanes;
                if (k == 0 && step >= 0)
                    clips.add(step, 0, true);
                inst->syncClips(clips, -1);
                inst->process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
            }
        });
        inst->idle(now += 16);
    }
    void frames(int n) // UI frames of a block each
    {
        for (int k = 0; k < n; ++k)
            run();
    }
    double own(int param) const { return inst->value(PadIntrospect::id(param)); }
    std::size_t sent(int param) const { return pad.count[static_cast<std::size_t>(param)]; }
    double held(int param) const { return pad.values[static_cast<std::size_t>(param)]; }
    // What the player moved since the last call.
    std::vector<plugin::clap::ParamValue> moved()
    {
        std::vector<plugin::clap::ParamValue> out;
        inst->takeMoved(out);
        return out;
    }
};
} // namespace plugintest
