#include "LockedMappings.h"
#include "base/os/Memory.h"
#include "base/os/Time.h"
#include "base/rt/RealtimeContract.h"
#include "engine/BlockContext.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Instance.h"
#include "plugin/clap/ParamsState.h"
#include "plugin/scan/Scanner.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <filesystem>
#include <memory>
#include <span>

namespace
{
constexpr auto kGain = "lv2:urn:hdslave:test:gain";
constexpr auto kSynth = "lv2:urn:hdslave:test:synth";
using plugin::clap::Instance;
using plugin::clap::Role;
using Buf = std::array<float, engine::kBlockFrames>;

struct Block
{
    engine::BlockContext ctx{};
    Buf inL, inR, outL{}, outR{};
    Block()
    {
        inL.fill(0.5f);
        inR.fill(-0.25f);
    }
    bool run(Instance& inst)
    {
        base::rt::ScopedRealtimeThread rt;
        return inst.process(ctx, inL.data(), inR.data(), outL.data(), outR.data());
    }
};

std::unique_ptr<Instance> make(plugin::clap::DsoRegistry& registry, const char* id, Role role,
                               const char* path = LV2_FIXTURE_DIR)
{
    auto found = Instance::create(registry, path, id, role);
    INFO((found ? "" : found.error().message + ": " + found.error().detail));
    REQUIRE(found);
    return std::move(found.value());
}
} // namespace

TEST_CASE("LV2 scans bundle Turtle and classifies effects, instruments and unsupported features")
{
    plugin::scan::Scanner scan({});
    scan.scanLv2({LV2_FIXTURE_DIR});
    REQUIRE(scan.files().size() == 1);
    REQUIRE(scan.files().front().plugins.size() == 4);
    const auto* effect = scan.plugin(kGain);
    const auto* synth = scan.plugin(kSynth);
    REQUIRE(effect != nullptr);
    REQUIRE(synth != nullptr);
    CHECK(effect->info.effect);
    CHECK(effect->info.name == "LV2 Gain");
    CHECK(effect->info.version == "2.4");
    CHECK(synth->info.version.empty()); // it declares none
    CHECK(effect->inChannels == 2);
    CHECK_FALSE(effect->info.instrument);
    CHECK(synth->info.instrument);
    CHECK(synth->notes);
    CHECK(scan.plugin("lv2:urn:hdslave:test:unsupported") == nullptr);
}

TEST_CASE("LV2 loads MIDI with sample offsets and duplicates a mono instrument to stereo")
{
    plugin::clap::DsoRegistry registry;
    auto inst = make(registry, kSynth, Role::Instrument);
    REQUIRE(inst->activate(44100.0));
    CHECK(inst->value(2) == Catch::Approx(0.25));
    engine::notes::NoteEvent note{};
    note.kind = engine::notes::NoteKind::On;
    note.key = 60;
    note.velocity = 100;
    note.frame = 13;
    inst->pushNote(note);
    Block block;
    REQUIRE(block.run(*inst));
    CHECK(block.outL[12] == 0.0f);
    CHECK(block.outL[13] == Catch::Approx(0.25));
    CHECK(block.outR == block.outL);
    note.kind = engine::notes::NoteKind::Off;
    note.frame = 7;
    inst->pushNote(note);
    REQUIRE(block.run(*inst));
    CHECK(block.outL[6] == Catch::Approx(0.25));
    CHECK(block.outL[7] == 0.0f);
}

TEST_CASE("LV2 keeps transport-aware plug-ins running across quiet passages")
{
    const bool timed = GENERATE(false, true);
    plugin::clap::DsoRegistry registry;
    auto inst = timed ? make(registry, kSynth, Role::Instrument) : make(registry, kGain, Role::Effect);
    REQUIRE(inst->activate(44100.0));
    Block block;
    block.ctx.playing = true;
    block.inL.fill(0.0f);
    block.inR.fill(0.0f);
    REQUIRE(block.run(*inst));
    for (int i = 0; i < Instance::kIdleBlocks; ++i)
        block.run(*inst);
    CHECK(inst->processingNow() == timed);
}

TEST_CASE("LV2 runs the Worker and restores its portable state with the encoder values")
{
    plugin::clap::DsoRegistry registry;
    auto inst = make(registry, kGain, Role::Effect);
    const bool offline = GENERATE(false, true);
    if (offline)
        REQUIRE(inst->setOfflineRender(true));
    REQUIRE(inst->activate(44100.0));
    Block block;
    REQUIRE(block.run(*inst));
    CHECK(block.outL[20] == Catch::Approx(0.25));
    CHECK(block.outR[20] == Catch::Approx(-0.125));
    REQUIRE(inst->setValue(4, 0.8));
    const auto due = base::os::monotonicNs() + 1'000'000'000;
    do
    {
        REQUIRE(block.run(*inst));
        if (block.outL[20] > 0.7f)
            break;
        base::os::sleepForNs(100'000);
    } while (base::os::monotonicNs() < due);
    REQUIRE(block.outL[20] == Catch::Approx(0.8));
    REQUIRE(inst->setValue(4, 0.25)); // queued until a block; a save must still capture it
    auto saved = inst->saveSettledState(0);
    REQUIRE(saved);
    auto restored = make(registry, kGain, Role::Effect);
    REQUIRE(restored->loadState(saved.value()));
    CHECK(restored->value(4) == Catch::Approx(0.25));
    if (offline)
        REQUIRE(restored->setOfflineRender(true));
    REQUIRE(restored->activate(44100.0));
    REQUIRE(block.run(*restored));
    CHECK(block.outL[20] == Catch::Approx(0.25)); // saved gain 0.25 × the saved worker boost 2 × input 0.5
}

TEST_CASE("LV2 plug-ins get no warm-up: their Worker queues belong to the audio thread", "[warmup]")
{
    plugin::clap::DsoRegistry registry;
    auto inst = make(registry, kGain, Role::Effect);
    REQUIRE(inst->activate(44100.0));
    CHECK_FALSE(inst->warmUp(4));
    Block block;
    REQUIRE(block.run(*inst)); // the first block is the audio thread's, as before
    CHECK(block.outL[20] == Catch::Approx(0.25));
}

TEST_CASE("LV2 restores a parameter-only synth state")
{
    plugin::clap::DsoRegistry registry;
    auto inst = make(registry, kSynth, Role::Instrument);
    REQUIRE(inst->setValue(2, 0.75));
    auto state = inst->saveState();
    REQUIRE(state);
    auto restored = make(registry, kSynth, Role::Instrument);
    REQUIRE(restored->loadState(state.value()));
    REQUIRE(restored->activate(44100.0));
    CHECK(restored->value(2) == Catch::Approx(0.75));
}

TEST_CASE("LV2 starts clean with saved controls when the plug-in rejects its native state")
{
    plugin::clap::DsoRegistry registry;
    auto inst = make(registry, kGain, Role::Effect);
    REQUIRE(inst->setValue(4, 0.05));
    REQUIRE(inst->activate(44100.0));
    Block block;
    REQUIRE(block.run(*inst));
    REQUIRE(block.outL[20] == Catch::Approx(0.075));
    REQUIRE(inst->setValue(4, 0.375));
    REQUIRE(block.run(*inst));
    REQUIRE(block.outL[20] == Catch::Approx(0.5625)); // saved state with the fixture's incompatible boost of 3
    auto state = inst->saveState();
    REQUIRE(state);

    auto restored = make(registry, kGain, Role::Effect);
    REQUIRE(restored->loadState(state.value()));
    REQUIRE(restored->activate(44100.0));
    CHECK(restored->value(4) == Catch::Approx(0.375));
    REQUIRE(block.run(*restored));
    CHECK(block.outL[20] == Catch::Approx(0.1875)); // saved gain × the fresh instance's boost of 1 × input
}

TEST_CASE("LV2 forwards Worker responses and StateChanged events to the host's dirty flag")
{
    plugin::clap::DsoRegistry registry;
    auto inst = make(registry, kGain, Role::Effect);
    const bool worker = GENERATE(false, true);
    REQUIRE(inst->setValue(4, worker ? 0.8 : 0.05));
    REQUIRE(inst->activate(44100.0));
    REQUIRE(inst->saveState());
    REQUIRE_FALSE(inst->stateDirty());

    Block block;
    const float changed = worker ? 0.8f : 0.075f;
    const auto due = base::os::monotonicNs() + 1'000'000'000;
    do
    {
        REQUIRE(block.run(*inst));
        if (block.outL[20] == Catch::Approx(changed))
            break;
        base::os::sleepForNs(100'000);
    } while (base::os::monotonicNs() < due);
    REQUIRE(block.outL[20] == Catch::Approx(changed));
    CHECK_FALSE(inst->stateDirty());
    inst->idle(1);
    CHECK(inst->stateDirty());
    REQUIRE(inst->saveState());
    REQUIRE(block.run(*inst));
    inst->idle(2);
    CHECK_FALSE(inst->stateDirty());
}

TEST_CASE("matrix: insert targets use the LV2 symbol after a port moves", "[matrix]")
{
    plugin::clap::DsoRegistry registry;
    const bool moved = GENERATE(false, true);
    auto inst = make(registry, kGain, Role::Effect, moved ? LV2_REINDEXED_DIR : LV2_FIXTURE_DIR);
    REQUIRE(inst->activate(44100.0));
    const auto* p = inst->param(moved ? 5 : 4);
    REQUIRE(p);
    base::PluginOffset offset {{base::routeToken(kGain), base::routeToken("gain"), UINT32_MAX, 2,
                                p->minValue, p->maxValue}, 0.25f};
    base::ClipBlock clip;
    clip.offsets = {&offset, 1};
    Block block;
    inst->syncClips(clip, 2);
    REQUIRE(block.run(*inst));
    CHECK(block.outL[20] == Catch::Approx(0.375));
    CHECK(inst->value(p->id) == Catch::Approx(0.5));
    inst->syncClips({}, 2);
    REQUIRE(block.run(*inst));
    CHECK(block.outL[20] == Catch::Approx(0.25));
}

TEST_CASE("plug-in motion: a lane finds its LV2 control by symbol after a port moves", "[motion]")
{
    plugin::clap::DsoRegistry registry;
    const bool moved = GENERATE(false, true);
    auto inst = make(registry, kGain, Role::Effect, moved ? LV2_REINDEXED_DIR : LV2_FIXTURE_DIR);
    REQUIRE(inst->activate(44100.0));
    const auto* p = inst->param(moved ? 5 : 4);
    REQUIRE(p);
    base::PluginMotion lane {{base::routeToken(kGain), base::routeToken("gain"), UINT32_MAX, 2, p->minValue, p->maxValue},
                             0.75, false};
    base::ClipBlock clip;
    clip.motion = {&lane, 1};
    Block block;
    inst->syncClips(clip, 2);
    REQUIRE(block.run(*inst));
    CHECK(block.outL[20] == Catch::Approx(0.375));
    CHECK(inst->value(p->id) == Catch::Approx(0.5));
    inst->syncClips({}, 2);
    REQUIRE(block.run(*inst));
    CHECK(block.outL[20] == Catch::Approx(0.25));
}

TEST_CASE("LV2 saves control symbols across port index changes")
{
    plugin::clap::DsoRegistry registry;
    const bool effect = GENERATE(false, true);
    const auto* id = effect ? kGain : kSynth;
    const auto role = effect ? Role::Effect : Role::Instrument;
    auto inst = make(registry, id, role);
    REQUIRE(inst->setValue(effect ? 4 : 2, 0.75));
    REQUIRE(inst->activate(44100.0));
    auto state = inst->saveState();
    REQUIRE(state);

    auto restored = make(registry, id, role, LV2_REINDEXED_DIR);
    REQUIRE(restored->loadState(state.value()));
    REQUIRE(restored->activate(44100.0));
    CHECK(restored->value(effect ? 5 : 1) == Catch::Approx(0.75));
}

TEST_CASE("LV2 still reads numbered controls from both previous state formats")
{
    plugin::clap::DsoRegistry registry;
    const bool wrapped = GENERATE(false, true);
    const std::array<plugin::clap::ParamValue, 1> values{{{2, 0.69}}};
    std::string state = plugin::clap::encodeParamsState(values);
    if (wrapped)
    {
        std::string header = "SP16lv2-1";
        REQUIRE(state.size() < 128);
        header.push_back(static_cast<char>(state.size()));
        header.append(3, '\0');
        state = header + state + std::string(4, '\0'); // no native LV2 properties
    }
    auto inst = make(registry, kSynth, Role::Instrument);
    REQUIRE(inst->loadState(std::as_bytes(std::span(state))));
    CHECK(inst->value(2) == Catch::Approx(0.69));
}

TEST_CASE("LV2 transport reports song frames only when the seconds timeline is available")
{
    plugin::clap::DsoRegistry registry;
    auto inst = make(registry, kSynth, Role::Instrument);
    REQUIRE(inst->activate(44100.0));
    constexpr auto flags = CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_TEMPO;
    clap_event_transport_t transport{};
    transport.flags = flags | CLAP_TRANSPORT_IS_PLAYING;
    Block block;
    float* channels[] = {block.outL.data()};
    clap_audio_buffer_t out{};
    out.data32 = channels;
    out.channel_count = 1;
    clap_process_t process{};
    process.steady_time = 44100;
    process.frames_count = engine::kBlockFrames;
    process.transport = &transport;
    process.audio_outputs = &out;
    process.audio_outputs_count = 1;
    const auto run = [&] {
        base::rt::ScopedRealtimeThread rt;
        return inst->plugin()->process(inst->plugin(), &process);
    };

    REQUIRE(run() == CLAP_PROCESS_CONTINUE);
    CHECK(block.outL[0] == 0.0f);
    transport.flags |= CLAP_TRANSPORT_HAS_SECONDS_TIMELINE;
    transport.song_pos_seconds = CLAP_SECTIME_FACTOR / 2;
    REQUIRE(run() == CLAP_PROCESS_CONTINUE);
    CHECK(block.outL[0] == Catch::Approx(0.5));
    transport.flags &= ~static_cast<std::uint32_t>(CLAP_TRANSPORT_IS_PLAYING);
    process.steady_time += engine::kBlockFrames;
    REQUIRE(run() == CLAP_PROCESS_CONTINUE);
    CHECK(block.outL[0] == Catch::Approx(0.5));
    transport.song_pos_seconds = CLAP_SECTIME_FACTOR / 4;
    REQUIRE(run() == CLAP_PROCESS_CONTINUE);
    CHECK(block.outL[0] == Catch::Approx(0.25));
}

// As for a CLAP library: an LV2 binary opened after the app locked its memory gets its segments locked.
TEST_CASE("LV2 locks its library's pages when the app has locked its memory")
{
    if (const char* why = plugintest::lockedMappingsUnavailable())
        SKIP(why);
    const std::string folder = std::filesystem::canonical(LV2_FIXTURE_DIR).string() + "/";
    struct Reset
    {
        ~Reset() { base::os::assumeCurrentMemoryLocked(false); }
    } reset;
    base::os::assumeCurrentMemoryLocked(true);
    plugin::clap::DsoRegistry registry;
    auto inst = make(registry, kGain, Role::Effect);
    const auto loaded = plugintest::lockedMappings(folder);
    REQUIRE(loaded.mappings > 0);
    CHECK(loaded.rssKiB > 0);
    CHECK(loaded.lockedKiB == loaded.rssKiB);
}
