// edit::SetValue<T>: a model value replaced through the bus, undone exactly; consecutive edits of one target coalesce
// within the window, other targets and other value types never merge with it, Coalesce::No stays one step each.
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

namespace
{
edit::ExchangeSlot<model::Lfo> lfoAt(int scene, int track)
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> model::Lfo& {
                return p.scenes[static_cast<std::size_t>(w.scope.scene.value())]
                    .tracks[static_cast<std::size_t>(w.scope.track.value())]
                    .lfo;
            },
            {edit::Structure::LfoTarget, base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track}), {}}};
}
edit::ExchangeSlot<double> lfoSpeedAt(int scene, int track)
{
    return {[](model::Project& p, const edit::StructuralChange& w) noexcept -> double& {
                return p.scenes[static_cast<std::size_t>(w.scope.scene.value())]
                    .tracks[static_cast<std::size_t>(w.scope.track.value())]
                    .lfo.speed;
            },
            {edit::Structure::Track, base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track}), {}}};
}
model::Lfo withDestination(const model::Project& p, std::string d)
{
    auto l = p.scenes[0].tracks[2].lfo;
    l.destination = std::move(d);
    return l;
}
} // namespace

TEST_CASE("edit: SetValue replaces a value, undo and redo are exact, edits of one target coalesce", "[edit]")
{
    edit::CommandBus bus;
    double now = 0;
    bus.setClock([&] { return now; });
    std::vector<edit::Structure> seen;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project&) {
        for (const auto& s : c.structural())
            seen.push_back(s.kind);
    });
    const auto before = bus.project().scenes[0].tracks[2].lfo;
    bus.execute(edit::makeSetValue("LFO DEST", lfoAt(0, 2), withDestination(bus.project(), "track.pan")));
    now = 100;
    bus.execute(edit::makeSetValue("LFO DEST", lfoAt(0, 2), withDestination(bus.project(), "track.volume")));
    CHECK(bus.project().scenes[0].tracks[2].lfo.destination == "track.volume");
    CHECK(seen == std::vector<edit::Structure> {edit::Structure::LfoTarget, edit::Structure::LfoTarget});
    CHECK(bus.history().undoDepth() == 1); // one coalesced step
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[0].tracks[2].lfo == before);
    REQUIRE(bus.redo());
    CHECK(bus.project().scenes[0].tracks[2].lfo.destination == "track.volume");

    // Another track, a field inside the same struct (same address, other type) and Coalesce::No: separate steps.
    now = 200;
    bus.execute(edit::makeSetValue("LFO DEST", lfoAt(0, 3), withDestination(bus.project(), "track.pan")));
    bus.execute(edit::makeSetValue("SPEED", lfoSpeedAt(0, 3), 40.0));
    bus.execute(edit::makeSetValue("LFO DEST", lfoAt(0, 2), withDestination(bus.project(), "x"), edit::Coalesce::No));
    bus.execute(edit::makeSetValue("LFO DEST", lfoAt(0, 2), withDestination(bus.project(), "y"), edit::Coalesce::No));
    CHECK(bus.history().undoDepth() == 5);
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[0].tracks[2].lfo.destination == "x");
}

TEST_CASE("edit: SetValue subkeys keep distinct edits separate and cancel round-trips", "[edit]")
{
    edit::CommandBus bus;
    double now = 0;
    bus.setClock([&] { return now; });
    bus.checkpoint();

    bus.execute(edit::makeSetValue("DEST A", lfoAt(0, 2), withDestination(bus.project(), "track.pan"),
                                   edit::Coalesce::Yes, 1));
    now = 100;
    bus.execute(edit::makeSetValue("DEST B", lfoAt(0, 2), withDestination(bus.project(), "track.volume"),
                                   edit::Coalesce::Yes, 2));
    CHECK(bus.history().undoDepth() == 2); // distinct subkeys do not coalesce

    now = 200;
    bus.execute(edit::makeSetValue("DEST B", lfoAt(0, 2), withDestination(bus.project(), "track.send"),
                                   edit::Coalesce::Yes, 2));
    CHECK(bus.history().undoDepth() == 2); // same subkey coalesces

    now = 300;
    bus.execute(edit::makeSetValue("DEST B", lfoAt(0, 2), withDestination(bus.project(), "track.pan"),
                                   edit::Coalesce::Yes, 2));
    CHECK(bus.history().undoDepth() == 1); // round-trip cancels only the top entry
    CHECK(bus.dirty());

    now = 400;
    bus.execute(edit::makeSetValue("DEST A", lfoAt(0, 2), withDestination(bus.project(), ""),
                                   edit::Coalesce::Yes, 1));
    CHECK(bus.history().undoDepth() == 0);
    CHECK_FALSE(bus.dirty());
}

TEST_CASE("edit: the edits of one gesture are one undo step however long it pauses", "[edit]")
{
    edit::CommandBus bus;
    double now = 0;
    bus.setClock([&] { return now; });
    const auto drag = [&](std::string to, std::uint64_t gesture, double pause = 60000) {
        now += pause;
        auto next = withDestination(bus.project(), std::move(to));
        REQUIRE(bus.execute(edit::makeGestureValue("DRAG", lfoAt(0, 2), std::move(next), gesture)));
        return bus.history().undoDepth();
    };
    const auto turn = [&](std::string to, std::uint64_t subkey, double pause) {
        now += pause;
        auto next = withDestination(bus.project(), std::move(to));
        REQUIRE(bus.execute(edit::makeSetValue("TURN", lfoAt(0, 2), std::move(next), edit::Coalesce::Yes, subkey)));
        return bus.history().undoDepth();
    };
    const auto before = bus.project().scenes[0].tracks[2].lfo;
    CHECK(drag("a", 1) == 1);
    CHECK(drag("b", 1) == 1);
    CHECK(drag("c", 2) == 2); // the next gesture

    // An edit that is not one does not join, whatever its subkey: that is only compared.
    CHECK(turn("d", 2, 0) == 3);
    CHECK(drag("e", 2, 0) == 4);
    CHECK(turn("f", std::uint64_t {1} << 63, 0) == 5);
    CHECK(turn("g", std::uint64_t {1} << 63, 60000) == 6);

    for (int i = 0; i < 6; ++i)
        REQUIRE(bus.undo());
    CHECK(bus.project().scenes[0].tracks[2].lfo == before);
    CHECK_FALSE(bus.canUndo());
}
