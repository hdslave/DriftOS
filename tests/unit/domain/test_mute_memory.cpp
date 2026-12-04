// MUTE / SOLO MEMORY (model/MuteLayers.h, domain/MuteMemory.h): the rule over a scene's two layers, the edits as exact
// undo steps, and domain::Performer's mute and solo gestures under PATTERN and SCENE memory.
#include "domain/MuteMemory.h"
#include "domain/Performer.h"

#include "edit/CommandBus.h"
#include "model/MuteLayers.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

using domain::Performer;
using model::mutes::Layers;
using model::mutes::Memory;
namespace mutes = domain::mutes;

namespace
{
constexpr std::uint16_t bit(int t) { return static_cast<std::uint16_t>(1u << t); }
const model::Scene& scene0(const edit::CommandBus& bus) { return bus.project().scenes[0]; }
} // namespace

TEST_CASE("mute memory: PATTERN keeps a mute in the playing pattern; SCENE in the track", "[mutes]")
{
    Layers l;
    const auto p = model::mutes::change(l, Memory::Pattern, 2, bit(5), 0);
    CHECK(p.scene == 0);
    CHECK(p.patterns[2] == bit(5));
    CHECK(p.on(2, 5));
    CHECK_FALSE(p.on(3, 5)); // another pattern plays it
    const auto s = model::mutes::change(l, Memory::Scene, 2, bit(5), 0);
    CHECK(s.scene == bit(5));
    CHECK(s.patterns[2] == 0);
    CHECK(s.on(3, 5));
    CHECK(model::mutes::change(l, Memory::Pattern, 0, bit(1), bit(1)) == l); // set and clear: clear wins
    CHECK(model::mutes::memoryOf(0) == Memory::Pattern);
    CHECK(model::mutes::memoryOf(1) == Memory::Scene);
    CHECK(model::mutes::kDefaultMemory == Memory::Pattern);
}

TEST_CASE("mute memory: PATTERN releases a scene-level mute only in the playing pattern; SCENE releases it everywhere",
          "[mutes]")
{
    Layers l;
    l.scene = bit(3);
    l.patterns[7] = bit(4);
    const auto p = model::mutes::change(l, Memory::Pattern, 1, 0, bit(3));
    CHECK(p.scene == 0);
    for (int q = 0; q < base::kPatterns; ++q)
        CHECK(p.on(q, 3) == (q != 1)); // the other patterns keep the mute
    CHECK(p.patterns[7] == (bit(3) | bit(4)));
    // A track muted by the scene layer is not muted again in the pattern.
    CHECK(model::mutes::change(l, Memory::Pattern, 1, bit(3), 0) == l);

    const auto s = model::mutes::change(l, Memory::Scene, 1, 0, bit(4));
    CHECK(s.scene == bit(3));
    CHECK(s.patterns[7] == 0); // a pattern's own mute goes too: the track plays in every pattern
}

TEST_CASE("mute memory: the edit writes both layers and undoes exactly", "[mutes]")
{
    edit::CommandBus bus;
    auto p = model::newProject();
    p->scenes[0].tracks[3].mute = true;
    p->scenes[0].patterns[6].trackMutes[9] = true;
    bus.replaceProject(std::move(p));
    CHECK(mutes::on(bus.project(), mutes::Flag::Mute, 0, 2, 3));
    CHECK(mutes::on(bus.project(), mutes::Flag::Mute, 0, 6, 9));
    CHECK_FALSE(mutes::on(bus.project(), mutes::Flag::Mute, 0, 2, 9));
    CHECK(mutes::set(bus.project(), Memory::Pattern, mutes::Flag::Mute, 0, 2, 3, true) == nullptr); // no change

    auto edit = mutes::set(bus.project(), Memory::Pattern, mutes::Flag::Mute, 0, 2, 3, false);
    REQUIRE(edit != nullptr);
    CHECK(edit->label() == "MUTE");
    bus.execute(std::move(edit));
    CHECK_FALSE(scene0(bus).tracks[3].mute);
    for (int q = 0; q < base::kPatterns; ++q)
        CHECK(scene0(bus).patterns[static_cast<std::size_t>(q)].trackMutes[3] == (q != 2));
    CHECK(bus.undo());
    CHECK(scene0(bus).tracks[3].mute);
    for (int q = 0; q < base::kPatterns; ++q)
        CHECK_FALSE(scene0(bus).patterns[static_cast<std::size_t>(q)].trackMutes[3]);
    CHECK(scene0(bus).patterns[6].trackMutes[9]); // untouched
    CHECK(bus.redo());
    CHECK_FALSE(scene0(bus).tracks[3].mute);
}

TEST_CASE("mute memory: the performer's mutes and solos follow the memory; without it, the tracks' own", "[mutes]")
{
    edit::CommandBus bus;
    Performer perf {bus, nullptr};
    CHECK(perf.muteMemory() == Memory::Scene); // no setting: what it always did
    perf.toggleMute(0, 1);
    CHECK(scene0(bus).tracks[1].mute);
    CHECK(perf.undo());

    perf.setMuteMemory(Memory::Pattern);
    perf.observe(true, 0, 0, 1); // pattern 1 plays
    CHECK(perf.toggleMute(0, 1));
    CHECK_FALSE(scene0(bus).tracks[1].mute);
    CHECK(scene0(bus).patterns[0].trackMutes[1]);
    CHECK(perf.track(0, 1).muted);
    CHECK(perf.toggleSolo(0, 4));
    CHECK(scene0(bus).patterns[0].trackSolos[4]);
    CHECK(perf.anySolo(0));
    perf.observe(true, 0, 1, 2); // pattern 2 plays: its own mutes and solos (none)
    CHECK_FALSE(perf.track(0, 1).muted);
    CHECK_FALSE(perf.track(0, 4).soloed);
    CHECK_FALSE(perf.anySolo(0));
    CHECK(perf.muteOthers(0, 7)); // pattern 2: every track but 8
    for (int t = 0; t < base::kTracks; ++t)
        CHECK(scene0(bus).patterns[1].trackMutes[static_cast<std::size_t>(t)] == (t != 7));
    CHECK(scene0(bus).patterns[0].trackMutes[1]); // pattern 1 kept its own
    CHECK_FALSE(scene0(bus).patterns[0].trackMutes[0]);
    perf.observe(true, 0, 0, 3);
    CHECK(perf.track(0, 1).muted);
    CHECK_FALSE(perf.track(0, 0).muted);

    // SCENE: an unmute clears the pattern-level mutes of the track as well, so it plays in every pattern.
    perf.setMuteMemory(Memory::Scene);
    CHECK(perf.toggleMute(0, 1));
    for (int q = 0; q < base::kPatterns; ++q)
        CHECK_FALSE(scene0(bus).patterns[static_cast<std::size_t>(q)].trackMutes[1]);
    CHECK_FALSE(scene0(bus).tracks[1].mute);
    CHECK(perf.toggleMute(0, 2));
    CHECK(scene0(bus).tracks[2].mute);
}

TEST_CASE("mute memory: the mute latch while stopped writes the memory's layer", "[mutes][latch]")
{
    edit::CommandBus bus;
    Performer perf {bus, nullptr};
    perf.setMuteMemory(Memory::Pattern);
    perf.observe(false, 0, 3, 1);
    CHECK(perf.armMutes(0, bit(2) | bit(6)));
    CHECK(scene0(bus).patterns[3].trackMutes[2]);
    CHECK(scene0(bus).patterns[3].trackMutes[6]);
    CHECK_FALSE(scene0(bus).tracks[2].mute);
    CHECK(perf.undo());
    CHECK_FALSE(scene0(bus).patterns[3].trackMutes[2]);
}
