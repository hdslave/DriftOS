#include "base/os/Time.h"
#include "base/rt/RealtimeContract.h"
#include "engine/BlockContext.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Instance.h"
#include "plugin/scan/Scanner.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>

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

std::unique_ptr<Instance> make(plugin::clap::DsoRegistry& registry, const char* id, Role role)
{
    auto found = Instance::create(registry, LV2_FIXTURE_DIR, id, role);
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
    REQUIRE(scan.files().front().plugins.size() == 3);
    const auto* effect = scan.plugin(kGain);
    const auto* synth = scan.plugin(kSynth);
    REQUIRE(effect != nullptr);
    REQUIRE(synth != nullptr);
    CHECK(effect->info.effect);
    CHECK(effect->info.name == "LV2 Gain");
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
    REQUIRE(restored->activate(44100.0));
    REQUIRE(block.run(*restored));
    CHECK(block.outL[20] == Catch::Approx(0.25)); // saved gain 0.25 × the saved worker boost 2 × input 0.5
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
