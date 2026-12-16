#include "domain/MidiImport.h"
#include "edit/CommandBus.h"
#include "base/Limits.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <iterator>
#include <utility>

namespace
{
constexpr unsigned char kChord[] {
    'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
    'M', 'T', 'r', 'k', 0, 0, 0, 17,
    0, 0x90, 60, 100, 0, 67, 90,
    96, 60, 0, 0, 67, 0, 0, 0xff, 0x2f, 0
};
// Note 60 at step 0 and note 62 at step 64 (bar 5): 96 ticks a beat, four steps a beat.
constexpr unsigned char kBarFive[] {
    'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
    'M', 'T', 'r', 'k', 0, 0, 0, 18,
    0, 0x90, 60, 100, 0x60, 60, 0,
    0x8B, 0x20, 62, 100, 0x60, 62, 0, 0, 0xff, 0x2f, 0
};
}

TEST_CASE("SMF running status imports a chord and undoes only the destination track", "[midi-import]")
{
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    scene.tracks[1].type = model::TrackType::Midi;
    scene.patterns[0].cells[0][1].trig = model::Trig::Full;
    scene.patterns[0].cells[1][7].trig = model::Trig::Full;
    scene.patterns[0].setLock({7, 1, model::LockSlot::MidiNote, 34});
    edit::CommandBus bus(std::move(project));

    const auto imported = domain::importMidiFile(bus, std::as_bytes(std::span{kChord}), 0, 0, 1);
    REQUIRE(imported);
    CHECK(imported.value().notes == 2);
    CHECK(imported.value().patterns == 1);
    CHECK(imported.value().steps == 1);
    CHECK(imported.value().dropped == 0);
    const auto& pattern = bus.project().scenes[0].patterns[0];
    CHECK(pattern.cells[0][1].trig == model::Trig::Full);
    CHECK(pattern.cells[1][0].trig == model::Trig::Full);
    CHECK(pattern.cells[1][7].trig != model::Trig::Full);
    REQUIRE(pattern.lock(0, 1, model::LockSlot::MidiNote));
    CHECK(pattern.lock(0, 1, model::LockSlot::MidiNote)->value == 60);
    REQUIRE(pattern.lock(0, 1, model::LockSlot::Note2));
    CHECK(pattern.lock(0, 1, model::LockSlot::Note2)->value == 7);
    REQUIRE(pattern.lock(0, 1, model::LockSlot::MidiLength));
    CHECK(pattern.lock(0, 1, model::LockSlot::MidiLength)->value == 4);

    REQUIRE(bus.undo());
    const auto& restored = bus.project().scenes[0].patterns[0];
    CHECK(restored.cells[1][7].trig == model::Trig::Full);
    REQUIRE(restored.lock(7, 1, model::LockSlot::MidiNote));
    CHECK(restored.lock(7, 1, model::LockSlot::MidiNote)->value == 34);
    CHECK_FALSE(bus.undo());
}

TEST_CASE("SMF truncation leaves the destination and undo history intact", "[midi-import]")
{
    edit::CommandBus bus(model::newProject());
    const auto bytes = std::as_bytes(std::span{kChord}).first(std::size(kChord) - 1);
    CHECK_FALSE(domain::importMidiFile(bus, bytes, 0, 0, 0));
    CHECK_FALSE(bus.undo());
}

TEST_CASE("SMF import fills the steps BAR MODE plays: 64 a pattern in 4 BARS", "[midi-import][bar-mode]")
{
    const auto run = [](int maxSteps) {
        auto project = model::newProject();
        auto& scene = project->scenes[0];
        scene.tracks[1].type = model::TrackType::Midi;
        scene.patterns[0].length = base::kStepsPerPattern; // made in 8 BARS
        scene.patterns[1].length = base::kStepsPerPattern;
        edit::CommandBus bus(std::move(project));
        const auto imported = domain::importMidiFile(bus, std::as_bytes(std::span{kBarFive}), 0, 0, 1, maxSteps);
        REQUIRE(imported);
        return std::pair {imported.value(), bus.project().scenes[0]};
    };
    const auto [eight, eightScene] = run(base::kStepsPerPattern);
    CHECK(eight.patterns == 1);
    CHECK(eightScene.patterns[0].cells[1][0].trig == model::Trig::Full);
    CHECK(eightScene.patterns[0].cells[1][64].trig == model::Trig::Full);

    const auto [four, fourScene] = run(64);
    CHECK(four.patterns == 2);
    CHECK(four.notes == 2);
    CHECK(fourScene.patterns[0].cells[1][0].trig == model::Trig::Full);
    CHECK(fourScene.patterns[0].cells[1][64].trig != model::Trig::Full); // would be silent in 4 BARS
    CHECK(fourScene.patterns[1].cells[1][0].trig == model::Trig::Full);
    CHECK(fourScene.patterns[0].length == base::kStepsPerPattern); // the stored length is not touched
}
