// EngineHost's exit report with audio diagnostics (app/EngineHost.h, reportDspTiming): the bridge line appears only
// when the engine was timed, and its fields are the bridge's own counts, each in its own place.
#include "app/EngineHost.h"

#include "base/Log.h"
#include "base/os/Time.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/notes/NoteRouter.h"
#include "hal/Audio.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <unistd.h>

namespace
{
std::vector<std::string> linesWith(const std::string& path, const std::string& text)
{
    base::Log::instance().sync();
    std::ifstream file(path);
    std::vector<std::string> found;
    for (std::string line; std::getline(file, line);)
        if (line.find(text) != std::string::npos)
            found.push_back(line);
    return found;
}
} // namespace

TEST_CASE("app: the exit report's bridge line, only when the engine was timed", "[app][diagnostics]")
{
    const std::string log =
        (std::filesystem::temp_directory_path() / ("engine-host-report-" + std::to_string(::getpid()) + ".log"))
            .string();
    std::filesystem::remove(log);
    REQUIRE(base::Log::instance().openFile(log));

    app::EngineHost host(2, 0, 44100);
    std::vector<float> l(256), r(256);
    float* outs[] = {l.data(), r.data()};
    hal::AudioIO io;
    io.outputs = std::span<float* const>(outs, 2);
    io.frames = 256;
    const auto run = [&](int periods) {
        for (int i = 0; i < periods; ++i)
        {
            host.process(io);
            host.collect();
        }
    };
    // A start-up's 1,100 edits, sent before the first block: the limit twice, then 76 that empty the queue in block 2,
    // so the counts start in block 3 (a period is 4 blocks).
    auto& bridge = host.bridge();
    const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {1});
    for (int i = 0; i < 1100; ++i)
        REQUIRE(bridge.setParam(params::ParamId::TrackVolume, scope, static_cast<float>(i & 127)));
    run(4);
    REQUIRE(bridge.countedFromBlock() == 3);
    REQUIRE(bridge.mostInOneBlock() == 0u);

    // Not timed: no drain line (an empty stage is left out) and no bridge line. The 20 edits make apply_calls more
    // than the most in one block below.
    for (int i = 0; i < 20; ++i)
        REQUIRE(bridge.setParam(params::ParamId::TrackVolume, scope, static_cast<float>(i)));
    run(1);
    host.reportDspTiming();
    CHECK(linesWith(log, "dsp: drain: ").empty());
    CHECK(linesWith(log, "dsp: bridge: ").empty());

    const auto expected = [](const engine::bridge::EngineBridge& b, const engine::Engine& e) {
        return "dsp: bridge: apply_calls=" + std::to_string(b.applied()) +
               " deferrals=" + std::to_string(b.deferred()) + " ignored=" + std::to_string(b.ignored()) +
               " dropped=" + std::to_string(b.dropped()) +
               " counted_from_block=" + std::to_string(b.countedFromBlock()) +
               " most_in_one_block=" + std::to_string(b.mostInOneBlock()) +
               " most_at_block=" + std::to_string(b.mostAtBlock()) +
               " blocks_at_limit=" + std::to_string(b.blocksAtLimit()) + " limit=512" +
               " slowest_drain_at_block=" + std::to_string(e.dspTiming().slowestDrainAtBlock);
    };
    // The bridge's drain, and 3 ms more in one chosen block: the slowest drain is then a quiet block, not the busiest.
    struct Slowed
    {
        engine::bridge::EngineBridge* bridge;
        std::uint64_t at;
    };
    Slowed slowed {&bridge, ~std::uint64_t {0}};
    host.engine().setDrainHook(
        [](void* user, engine::Engine& e) noexcept
        {
            auto* w = static_cast<Slowed*>(user);
            w->bridge->drain(e);
            if (e.blocks() == w->at)
            {
                const auto start = base::os::monotonicNs();
                while (base::os::monotonicNs() - start < 3'000'000)
                {
                }
            }
        },
        &slowed);

    // Timed, short of the limit, with every field of the line a different number, so no two can swap unseen: 300
    // edits and 9 that change nothing in one block, 290 live notes for a queue of 256 (the rest dropped; the router
    // takes 48 a block, so the others wait), and the slowest drain in the sixth block, which applies only live notes.
    REQUIRE(bridge.blocksAtLimit() == 0u);
    host.engine().setDspTiming(true);
    for (int i = 0; i < 300; ++i)
        REQUIRE(bridge.setParam(params::ParamId::TrackVolume, scope, static_cast<float>(i & 127)));
    for (int i = 0; i < 9; ++i)
        REQUIRE(bridge.setParam(params::ParamId::TrackColour, scope, 1.0f));
    slowed.at = host.engine().blocks() + 5;
    engine::notes::LiveNote note;
    note.pad = 3;
    note.track = 3;
    note.velocity = 100;
    int refused = 0;
    for (int i = 0; i < 290; ++i)
        refused += bridge.postNote(note) ? 0 : 1;
    run(8);
    host.engine().setDspTiming(false);
    REQUIRE(refused > 0);
    REQUIRE(bridge.mostInOneBlock() >= 309u);
    REQUIRE(bridge.mostInOneBlock() < 512u);
    REQUIRE(host.engine().dspTiming().slowestDrainAtBlock == slowed.at);
    const std::uint64_t fields[] = {bridge.applied(),
                                    bridge.deferred(),
                                    bridge.ignored(),
                                    bridge.dropped(),
                                    static_cast<std::uint64_t>(bridge.countedFromBlock()),
                                    bridge.mostInOneBlock(),
                                    bridge.mostAtBlock(),
                                    bridge.blocksAtLimit(),
                                    512,
                                    host.engine().dspTiming().slowestDrainAtBlock};
    for (std::size_t i = 0; i < std::size(fields); ++i)
        for (std::size_t j = i + 1; j < std::size(fields); ++j)
        {
            INFO("fields " << i << " and " << j);
            REQUIRE(fields[i] != fields[j]);
        }
    host.reportDspTiming();
    CHECK(linesWith(log, "dsp: drain: ").size() == 1);
    auto lines = linesWith(log, "dsp: bridge: ");
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].ends_with(expected(bridge, host.engine())));

    // Timed again, 600 edits in one period: the first block applies the limit, the next the other 88.
    host.engine().setDspTiming(true);
    for (int i = 0; i < 600; ++i)
        REQUIRE(bridge.setParam(params::ParamId::TrackVolume, scope, static_cast<float>(i & 127)));
    run(1);
    host.engine().setDspTiming(false);
    REQUIRE(bridge.mostInOneBlock() == 512u);
    REQUIRE(bridge.blocksAtLimit() == 1u);
    host.reportDspTiming();
    CHECK(linesWith(log, "dsp: drain: ").size() == 2);
    lines = linesWith(log, "dsp: bridge: ");
    REQUIRE(lines.size() == 2);
    CHECK(lines[1].ends_with(expected(bridge, host.engine())));

    // A host whose queue was never found empty: 2,100 edits and one timed period of 4 blocks leave 52 waiting, so the
    // line says counted_from_block=-1.
    app::EngineHost busy(2, 0, 44100);
    auto& queued = busy.bridge();
    for (int i = 0; i < 2100; ++i)
        REQUIRE(queued.setParam(params::ParamId::TrackVolume, scope, static_cast<float>(i & 127)));
    busy.engine().setDspTiming(true);
    busy.process(io);
    busy.collect();
    busy.engine().setDspTiming(false);
    REQUIRE(queued.countedFromBlock() == -1);
    busy.reportDspTiming();
    lines = linesWith(log, "dsp: bridge: ");
    REQUIRE(lines.size() == 3);
    CHECK(lines[2].ends_with(expected(queued, busy.engine())));
    CHECK(lines[2].find(" counted_from_block=-1 ") != std::string::npos);
    std::filesystem::remove(log);
}
