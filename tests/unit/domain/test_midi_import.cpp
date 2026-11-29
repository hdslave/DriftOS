#include "domain/MidiImport.h"
#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <iterator>

namespace
{
constexpr unsigned char kChord[] {
    'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
    'M', 'T', 'r', 'k', 0, 0, 0, 17,
    0, 0x90, 60, 100, 0, 67, 90,
    96, 60, 0, 0, 67, 0, 0, 0xff, 0x2f, 0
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
