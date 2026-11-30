// The state of a plug-in without clap.state (plugin/clap/ParamsState.h): params-v1 double round-trips, legacy
// inputs, and valid states with unknown IDs; applied
// by a main-thread flush before activation and as audio-thread edits while active; through the state store and the
// PLUGIN tracks' autosave and remount.
#include "PluginTestUtil.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "plugin/clap/ParamsState.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/host/PluginTracks.h"

#include "fixtures/clap/Screen1Introspect.h"

#include <clap/ext/params.h>

#include <catch_amalgamated.hpp>

#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::ParamValue;
using plugin::clap::Role;

namespace
{
constexpr clap_id kGain = 42; // the effect fixture's instrument: no clap.state, Gain 0–100 stepped, 25

std::vector<std::byte> bytes(const std::string& s)
{
    const auto* b = reinterpret_cast<const std::byte*>(s.data());
    return {b, b + s.size()};
}
std::string text(const std::vector<std::byte>& b)
{
    return {reinterpret_cast<const char*>(b.data()), b.size()};
}

std::unique_ptr<Instance> make(DsoRegistry& reg, const std::string& path, const char* id)
{
    auto r = Instance::create(reg, path, id, Role::Instrument);
    REQUIRE(r);
    return std::move(r.value());
}

double pluginGain(const Instance& i)
{
    const auto* p = static_cast<const clap_plugin_params_t*>(i.extension(CLAP_EXT_PARAMS));
    double v = -1.0;
    REQUIRE(p->get_value(i.plugin(), kGain, &v));
    return v;
}

struct TempDir
{
    std::string path;
    TempDir()
    {
        path = (std::filesystem::temp_directory_path() /
                ("params-state-" + std::to_string(reinterpret_cast<std::uintptr_t>(this))))
                   .string();
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~TempDir() { std::filesystem::remove_all(path); }
};
} // namespace

TEST_CASE("params state: numbers round-trip as JSON", "[plugin][state][params-v1]")
{
    using plugin::clap::encodeParamsState;
    const std::vector<ParamValue> v = {{42, 25.0}, {1, 0.5}, {2, 0.1}, {3, -0.0}, {4, -0.75},
                                       {5, 0.000012345678901234567}, {6, 1e20}, {7, -1e-300},
                                       {8, std::numeric_limits<double>::denorm_min()},
                                       {9, std::numeric_limits<double>::max()}, {CLAP_INVALID_ID - 1, 1.0}};
    CHECK(encodeParamsState(std::vector<ParamValue> {{1, 0.5}, {2, 3.0}}) ==
          "params-v1:[[1, 0.5], [2, 3]]");
    CHECK(encodeParamsState({}) == "params-v1:[]");
    const std::vector<ParamValue> odd = {{1, std::numeric_limits<double>::quiet_NaN()}, {2, 1.5}, {CLAP_INVALID_ID, 0}};
    CHECK(encodeParamsState(odd) == "params-v1:[[2, 1.5]]"); // PR #16 wrote null, which it then refused

    // Every value reads back to the same double.
    std::vector<ParamValue> back;
    REQUIRE(plugin::clap::decodeParamsState(encodeParamsState(v), back));
    REQUIRE(back.size() == v.size());
    for (std::size_t k = 0; k < v.size(); ++k)
    {
        CHECK(back[k].id == v[k].id);
        CHECK(std::memcmp(&back[k].value, &v[k].value, sizeof(double)) == 0);
    }
}

TEST_CASE("params state: what is read, what is refused", "[plugin][state][params-v1]")
{
    using plugin::clap::decodeParamsState;
    std::vector<ParamValue> out;
    REQUIRE(decodeParamsState("params-v1:[ [7,1], [8 , -2.5e-3]\n,[9,1E2] ]  ", out));
    REQUIRE(out.size() == 3);
    CHECK((out[0].id == 7 && out[0].value == 1.0));
    CHECK((out[1].id == 8 && out[1].value == -2.5e-3));
    CHECK((out[2].id == 9 && out[2].value == 100.0));
    REQUIRE(decodeParamsState("params-v1:[]", out));
    CHECK(out.empty());
    REQUIRE(decodeParamsState(
        "params-v1:[[1.5, 1], [1e2, 0.5], [-1, 2], [42.0, 3], [4294967295, 1], [4294967296, 1],"
        " [1.000000000000000001, 9], [-1e-9999, 99]]", out));
    REQUIRE(out.size() == 2);
    CHECK((out[0].id == 100 && out[0].value == 0.5));
    CHECK((out[1].id == 42 && out[1].value == 3.0));
    for (const char* bad : {"", "params-v1:", "params-v2:[[1, 1.0]]", "[[1, 1.0]]", "params-v1:[[1, null]]",
                            "params-v1:[[1, 1.0, 2.0]]", "params-v1:[[1, 1.0]", "params-v1:[[1, 1.0]] x",
                            "params-v1:[[1, 01]]", "params-v1:[[1, 1.]]",
                            "params-v1:[[1, \"1\"]]", "params-v1:[[1, true]]", "params-v1:[[1, +1]]",
                            "params-v1:[[1, 1.0],]"})
    {
        INFO(bad);
        CHECK_FALSE(decodeParamsState(bad, out));
        CHECK(out.empty());
    }
    CHECK(plugin::clap::isParamsState(bytes("params-v1:[]")));
    CHECK_FALSE(plugin::clap::isParamsState(bytes("params-v")));
}

TEST_CASE("params state: a plug-in without clap.state saves and loads its writable parameters",
          "[plugin][state][params-v1]")
{
    DsoRegistry reg;
    auto a = make(reg, plugintest::effectFixture(), "test.instrument");
    auto saved = a->saveState();
    REQUIRE(saved);
    CHECK(text(saved.value()) == "params-v1:[[42, 25]]");
    REQUIRE(a->setValue(kGain, 70.0)); // inactive: flushed on the main thread
    CHECK(a->stateDirty());
    saved = a->saveState();
    REQUIRE(saved);
    CHECK(text(saved.value()) == "params-v1:[[42, 70]]");
    CHECK_FALSE(a->stateDirty());

    SECTION("into an instance not yet active: one main-thread flush")
    {
        auto b = make(reg, plugintest::effectFixture(), "test.instrument");
        REQUIRE(b->loadState(saved.value()));
        CHECK(pluginGain(*b) == 70.0);
        CHECK(b->value(kGain) == 70.0);
        CHECK_FALSE(b->stateDirty());
        // What PR #16 wrote for it reads the same way; out-of-range values are clamped, unknown ids skipped.
        REQUIRE(b->loadState(bytes("params-v1:[[42, 64.0]]")));
        CHECK(pluginGain(*b) == 64.0);
        REQUIRE(b->loadState(bytes("params-v1:[[99, 1.0], [42, 1e999]]")));
        CHECK(pluginGain(*b) == 100.0);
        REQUIRE(b->loadState(bytes("params-v1:[[42, -1e999], [42.0, 1e999]]")));
        CHECK(pluginGain(*b) == 100.0); // clamp both values and apply them in file order
        REQUIRE(b->loadState(bytes("params-v1:[[99, 1.0]]"))); // valid no-op
        REQUIRE(b->loadState(bytes("params-v1:[]")));
        CHECK_FALSE(b->loadState(bytes("params-v1:[[42, null]]")));
        CHECK(pluginGain(*b) == 100.0); // a refused state changes nothing
        CHECK_FALSE(b->loadState(bytes("not a state")));
        CHECK(b->hostThreadViolations() == 0);
    }
    SECTION("into an active instance: edits the audio thread delivers")
    {
        plugintest::Hosted h(plugintest::effectFixture(), "test.instrument");
        REQUIRE(h.inst->loadState(saved.value()));
        CHECK(h.inst->value(kGain) == 70.0);
        CHECK(h.inst->editsPending());
        CHECK(pluginGain(*h.inst) == 25.0); // not before the plug-in's next block
        h.block();
        CHECK_FALSE(h.inst->editsPending());
        CHECK(pluginGain(*h.inst) == 70.0);
        CHECK(h.inst->hostThreadViolations() == 0);
    }
}

TEST_CASE("params state: the /1 fixture's parameters, read-only ones left out; a rescan marks it dirty",
          "[plugin][state][params-v1]")
{
    plugintest::Hosted h(plugintest::fixture("clap_screen1_fixture.clap"), "test.screen1");
    auto saved = h.inst->saveState();
    REQUIRE(saved);
    CHECK(text(saved.value()) == "params-v1:[[10, 0.5], [11, 0.25], [12, 1], [13, 0], [14, 0.80000000000000004], "
                                 "[15, 0], [16, 0.10000000000000001]]");
    CHECK_FALSE(h.inst->stateDirty());
    // The plug-in says its values moved (it has no state of its own to mark dirty): the host's copy is stale.
    const auto* host =
        static_cast<const clap_host_params_t*>(h.inst->host()->get_extension(h.inst->host(), CLAP_EXT_PARAMS));
    host->rescan(h.inst->host(), CLAP_PARAM_RESCAN_VALUES);
    h.inst->idle(0);
    CHECK(h.inst->stateDirty());
}

TEST_CASE("params state: through the state store, autosave and a remount of a PLUGIN track",
          "[plugin][state][params-v1][engine]")
{
    TempDir dir;
    const plugin::clap::StateStore store(dir.path);
    DsoRegistry reg;
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig());
    engine::bridge::EngineBridge bridge(*e);
    {
        plugin::host::PluginTracks tracks(reg, bridge, 44100.0);
        REQUIRE(tracks.mount(0, 3, plugintest::effectFixture(), "test.instrument", bytes("params-v1:[[42, 40.0]]")));
        REQUIRE(tracks.live(0, 3));
        auto& inst = tracks.node(0, 3)->instance();
        CHECK(pluginGain(inst) == 40.0); // loaded before activation
        auto written = tracks.saveDirty(store);
        REQUIRE(written);
        CHECK(written.value() == 1); // the mounted state itself, not stored yet
        const auto first = tracks.ref(0, 3)->stateFile;
        REQUIRE(inst.setValue(kGain, 55.0));
        written = tracks.saveDirty(store);
        REQUIRE(written);
        CHECK(written.value() == 1);
        const auto ref = tracks.ref(0, 3);
        REQUIRE(ref);
        CHECK(ref->stateFile != first);
        auto blob = store.get(ref->stateFile);
        REQUIRE(blob);
        CHECK(text(blob.value()) == "params-v1:[[42, 55]]");
        tracks.unmount(0, 3); // never processed: down at once
        CHECK_FALSE(tracks.mounted(0, 3));

        // A project's reference: the store's blob, applied before the instance is activated.
        const auto stored = store.get(ref->stateFile);
        REQUIRE(stored);
        REQUIRE(tracks.mount(1, 3, plugintest::effectFixture(), "test.instrument", stored.value()));
        tracks.setScenes(1, -1);
        REQUIRE(tracks.live(1, 3));
        CHECK(pluginGain(tracks.node(1, 3)->instance()) == 55.0);
        CHECK(tracks.node(1, 3)->instance().hostThreadViolations() == 0);
    }
    bridge.collect();
}
