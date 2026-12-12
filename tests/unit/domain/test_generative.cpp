// GENERATE TO STEPS writes the cell into the pattern as one undoable edit.
#include "domain/StepEdits.h"

#include "edit/CommandBus.h"
#include "engine/seq/Generative.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

TEST_CASE("domain: GENERATE TO STEPS writes the cell and undoes", "[domain][generative]")
{
    edit::CommandBus bus;
    auto& pattern = const_cast<model::Project&>(bus.project()).scenes[0].patterns[0];
    auto& track = const_cast<model::Project&>(bus.project()).scenes[0].tracks[0];
    pattern.length = 16;
    track.seq.gen.enabled = true;
    track.seq.gen.hits = 4;
    track.seq.gen.length = 16;
    track.seq.gen.woggle = 0;
    pattern.cells[0][0].trig = model::Trig::Full;
    pattern.cells[0][0].velocity = 40; // dresses the downbeat
    pattern.cells[0][1].trig = model::Trig::Full;
    pattern.cells[0][1].velocity = 20; // a rest of the cell: cleared

    const int n = domain::writeGenerative(bus, {0, 0, 0}, {});
    CHECK(n == 4); // three bare hits written, one stored rest cleared; the downbeat stays
    CHECK(pattern.cells[0][0].velocity == 40);
    CHECK(pattern.cells[0][1].empty());
    CHECK(pattern.cells[0][4].trig == model::Trig::Full);
    CHECK(pattern.cells[0][8].trig == model::Trig::Full);
    CHECK(pattern.cells[0][12].trig == model::Trig::Full);
    CHECK(pattern.cells[0][2].empty());

    REQUIRE(bus.undo());
    CHECK(pattern.cells[0][1].trig == model::Trig::Full);
    CHECK(pattern.cells[0][1].velocity == 20);
    CHECK(pattern.cells[0][4].empty());
}

TEST_CASE("domain: GENERATE TO STEPS does nothing while GENERATE is off", "[domain][generative]")
{
    edit::CommandBus bus;
    CHECK(domain::writeGenerative(bus, {0, 0, 0}, {}) == 0);
}
