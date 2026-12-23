#include "domain/RollTiming.h"
#include "model/StepCondition.h"
#include <catch_amalgamated.hpp>

TEST_CASE("Roll re-quantizes from the take and restores offset locks across bars", "[roll]")
{
    domain::RollTiming history;
    model::Pattern p;
    p.length = 128;
    int skipped = 0;
    p.cells[0][1] = {model::Trig::Full, 85, 18, 3};
    p.cells[0][113] = {model::Trig::Half, 90, 12};
    p.locks.push_back({113, 0, model::LockSlot::Offset, 17, model::LockChange::Hold});
    const auto original = p;
    const auto all = ~base::StepMask{};
    REQUIRE(history.edit(p, 0, 128, all, 120, 0, skipped));
    CHECK(p.cells[0][1].offset == 0);
    CHECK(p.cells[0][113].offset == 0);
    CHECK(p.locks.empty());
    REQUIRE(history.edit(p, 0, 128, all, 60, 0, skipped));
    CHECK(p.cells[0][1].offset == 24);
    CHECK(p.cells[0][113].offset == 24);
    CHECK_FALSE(history.edit(p, 0, 128, all, 60, 0, skipped));
    p.cells[1][0].trig = model::Trig::Half;
    REQUIRE(history.edit(p, 0, 128, all, 0, 0, skipped));
    CHECK(p.cells[1][0].trig == model::Trig::Half);
    p.cells[1][0] = {};
    CHECK(p == original);
}

TEST_CASE("Roll preserves an occupied destination and never resurrects cleared notes", "[roll]")
{
    domain::RollTiming history;
    model::Pattern p;
    p.cells[0][3] = {model::Trig::Full, 87, -5};
    p.locks.push_back({3, 0, model::LockSlot::MidiNote, 62});
    int skipped = 0;
    const auto all = ~base::StepMask{};
    CHECK(history.edit(p, 0, 16, all, 480, 0, skipped));
    CHECK(p.cells[0][4].velocity == 87);
    CHECK(p.cells[0][3].empty());
    REQUIRE(p.locks.size() == 1);
    CHECK(p.locks[0].step == 4);
    p.cells[0][4] = {};
    CHECK_FALSE(history.edit(p, 0, 16, all, 0, 0, skipped));
    CHECK(p.cells[0][3].empty());
    p.cells[0][3] = {model::Trig::Full, 82};
    CHECK_FALSE(history.edit(p, 0, 16, all, 480, 0, skipped));
    CHECK(skipped == 1);
    CHECK(p.cells[0][3].velocity == 82);
}

TEST_CASE("Roll grid boundaries, triplets, swing and phase locks", "[roll]")
{
    int skipped = 0;
    for (int grid : {1920, 960, 480, 240, 120, 60, 160, 80, 40})
        for (int swing : {-50, 0, 50})
        {
            domain::RollTiming history;
            model::Pattern p;
            p.cells[0][15] = {model::Trig::Full, 95, 46};
            const auto before = p;
            const auto all = ~base::StepMask{};
            if (history.edit(p, 0, 16, all, grid, swing, skipped))
                REQUIRE(history.edit(p, 0, 16, all, 0, 0, skipped));
            CHECK(p == before);
        }
    for (int pass = 0; pass < 12; ++pass)
    {
        CHECK(model::condition::plays(1, pass) == (pass == 0));
        CHECK(model::condition::plays(2, pass) == (pass != 0));
        CHECK(model::condition::plays(11, pass) == (pass % 4 == 3));
    }
}
