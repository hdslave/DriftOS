// domain::midifx: the MIDI FX settings edits (type with its defaults, a value clamped, BYPASS, a pattern's MIDI FX
// OFF), each one undo step restored exactly, knob turns of one slot coalescing, refusals as null; a track's MIDI FX
// OFF travels with its pattern column (track copy with its sequence, swap).
#include "domain/MidiFxEdits.h"
#include "domain/SceneOps.h"

#include "edit/ChangeSet.h"
#include "edit/CommandBus.h"
#include "model/Project.h"
#include "params/MidiFx.h"

#include <catch_amalgamated.hpp>

namespace fxp = params::midifx;
namespace mfx = domain::midifx;

namespace
{
bool run(edit::CommandBus& bus, std::unique_ptr<edit::Command> c)
{
    if (! c)
        return false;
    bus.execute(std::move(c));
    return true;
}

const model::MidiFxSlot& slotOf(const edit::CommandBus& bus, int scene, int track, int slot)
{
    return bus.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)]
        .midiFx[static_cast<std::size_t>(slot)];
}
} // namespace

TEST_CASE("MIDI FX edits: type with defaults, values clamped, BYPASS, one undo step each", "[domain][midi-fx]")
{
    edit::CommandBus bus(model::newProject());
    const auto before = bus.project();
    CHECK(mfx::takesMidiFx(model::TrackType::Midi));
    CHECK(mfx::takesMidiFx(model::TrackType::As1));
    CHECK(mfx::takesMidiFx(model::TrackType::Plugin));
    CHECK_FALSE(mfx::takesMidiFx(model::TrackType::Sample));

    REQUIRE(run(bus, mfx::setType(bus.project(), 2, 5, 1, static_cast<int>(fxp::Type::Echo))));
    CHECK(slotOf(bus, 2, 5, 1).type == static_cast<int>(fxp::Type::Echo));
    CHECK(slotOf(bus, 2, 5, 1).values == fxp::defaults(fxp::Type::Echo));
    CHECK_FALSE(mfx::setType(bus.project(), 2, 5, 1, static_cast<int>(fxp::Type::Echo))); // nothing changes
    CHECK_FALSE(mfx::setType(bus.project(), 2, 5, 3, 1));                                  // no slot 4
    CHECK_FALSE(mfx::setType(bus.project(), 2, 5, 0, fxp::kTypes + 1));                    // no such effect

    // Two turns of one knob: one undo step; the value is clamped to its range.
    REQUIRE(run(bus, mfx::setValue(bus.project(), 2, 5, 1, fxp::echo::Repeats, 9)));
    REQUIRE(run(bus, mfx::setValue(bus.project(), 2, 5, 1, fxp::echo::Repeats, 99)));
    CHECK(slotOf(bus, 2, 5, 1).values[fxp::echo::Repeats] == 16);
    CHECK_FALSE(mfx::setValue(bus.project(), 2, 5, 1, fxp::echo::Repeats, 40)); // already 16
    CHECK_FALSE(mfx::setValue(bus.project(), 2, 5, 0, 0, 1));                   // an empty slot has no values
    CHECK_FALSE(mfx::setValue(bus.project(), 2, 5, 1, 8, 1));                   // NOTE ECHO has eight values

    REQUIRE(run(bus, mfx::setBypass(bus.project(), 2, 5, 1, true)));
    CHECK(slotOf(bus, 2, 5, 1).bypass);
    CHECK_FALSE(mfx::setBypass(bus.project(), 2, 5, 0, true)); // an empty slot has no BYPASS
    // A new type: its defaults, BYPASS off.
    REQUIRE(run(bus, mfx::setType(bus.project(), 2, 5, 1, static_cast<int>(fxp::Type::Arp))));
    CHECK_FALSE(slotOf(bus, 2, 5, 1).bypass);
    CHECK(slotOf(bus, 2, 5, 1).values == fxp::defaults(fxp::Type::Arp));

    REQUIRE(bus.undo()); // ARP
    CHECK(slotOf(bus, 2, 5, 1).type == static_cast<int>(fxp::Type::Echo));
    CHECK(slotOf(bus, 2, 5, 1).bypass);
    REQUIRE(bus.undo()); // BYPASS
    REQUIRE(bus.undo()); // both REPEATS turns
    CHECK(slotOf(bus, 2, 5, 1).values == fxp::defaults(fxp::Type::Echo));
    REQUIRE(bus.undo()); // NOTE ECHO
    CHECK(bus.project() == before);
}

TEST_CASE("MIDI FX edits: a pattern's MIDI FX OFF, and it travels with the track's column", "[domain][midi-fx]")
{
    auto p = model::newProject();
    p->scenes[0].patterns[3].cells[4][0].trig = model::Trig::Full;
    edit::CommandBus bus(std::move(p));
    const auto before = bus.project();
    REQUIRE(run(bus, mfx::setPatternOff(bus.project(), 0, 3, 4, true)));
    CHECK(bus.project().scenes[0].patterns[3].midiFxOff[4]);
    CHECK_FALSE(mfx::setPatternOff(bus.project(), 0, 3, 4, true));
    CHECK_FALSE(mfx::setPatternOff(bus.project(), 0, base::kPatterns, 4, true));

    // TRACK SETTING's swap: the flag goes with track 5's column to track 8.
    REQUIRE(run(bus, domain::scenes::exchangeTracks(bus.project(), 0, 4, 7)));
    CHECK_FALSE(bus.project().scenes[0].patterns[3].midiFxOff[4]);
    CHECK(bus.project().scenes[0].patterns[3].midiFxOff[7]);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project() == before);

    const auto column = domain::scenes::columnOf(before.scenes[0].patterns[3], 4);
    CHECK_FALSE(column.midiFxOff);
    model::Pattern pat;
    pat.midiFxOff[2] = true;
    domain::scenes::putColumn(pat, 2, column);
    CHECK_FALSE(pat.midiFxOff[2]);
}

TEST_CASE("Grid Groove keeps the selected step and each cell in sync through edits and undo", "[domain][midi-fx]")
{
    edit::CommandBus bus(model::newProject());
    REQUIRE(run(bus, mfx::setType(bus.project(), 0, 0, 0, static_cast<int>(fxp::Type::Grid))));
    const auto edit = [&](int k, int value) { return run(bus, mfx::setValue(bus.project(), 0, 0, 0, k, value)); };
    REQUIRE(edit(1, 7));
    REQUIRE(edit(0, 16));
    CHECK(slotOf(bus, 0, 0, 0).values[1] == 0);
    REQUIRE(edit(2, -1000));
    REQUIRE(edit(4, 20));
    const auto last = slotOf(bus, 0, 0, 0);
    CHECK(last.groove[0] == 7);
    CHECK(last.groove[61] == -60);
    CHECK(last.groove[63] == 20);
    REQUIRE(edit(0, 1));
    CHECK(slotOf(bus, 0, 0, 0).values[1] == 7);
    CHECK(slotOf(bus, 0, 0, 0).values[2] == 0);
    REQUIRE(bus.undo());
    CHECK(slotOf(bus, 0, 0, 0) == last);
}
