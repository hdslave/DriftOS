#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <random>
#include <utility>
#include <vector>

using edit::CommandBus;
using edit::SetParam;
using params::ParamId;

namespace
{
base::Scope at(int s, int t) { return base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t}); }

edit::StepAt step(int s, int p, int t, int i)
{
    return {base::SceneIndex {s}, base::PatternIndex {p}, base::TrackIndex {t}, i};
}

// A bus with a hand-driven clock.
struct Fixture
{
    double now = 0.0;
    CommandBus bus;
    Fixture() { bus.setClock([this] { return now; }); }
    void set(ParamId id, base::Scope scope, double v) { bus.execute(std::make_unique<SetParam>(id, scope, v)); }
    const model::Track& track(int s, int t) const
    {
        return bus.project().scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
    }
};
} // namespace

TEST_CASE("edit: a parameter edit undoes and redoes", "[edit]")
{
    Fixture f;
    f.set(ParamId::TrackVolume, at(1, 2), 90);
    CHECK(f.track(1, 2).volume == 90);
    CHECK(f.bus.dirty());
    CHECK(f.bus.undoLabel() == "VOLUME");
    REQUIRE(f.bus.undo());
    CHECK(f.track(1, 2).volume == 100);
    CHECK_FALSE(f.bus.dirty());
    REQUIRE(f.bus.redo());
    CHECK(f.track(1, 2).volume == 90);
    CHECK_FALSE(f.bus.redo());
}

TEST_CASE("edit: changes() moves with every edit, undo, redo and document, and only then", "[edit]")
{
    Fixture f;
    auto seen = f.bus.changes();
    const auto moved = [&]
    {
        const auto now = f.bus.changes();
        return std::exchange(seen, now) != now;
    };
    f.set(ParamId::TrackVolume, at(1, 2), 90);
    CHECK(moved());
    f.set(ParamId::ProjectTempo, base::Scope::project(), 133); // a setting of no scene
    CHECK(moved());
    REQUIRE(f.bus.undo());
    CHECK(moved());
    REQUIRE(f.bus.redo());
    CHECK(moved());
    f.bus.flush();
    f.bus.checkpoint();
    CHECK_FALSE(f.bus.redo());
    CHECK_FALSE(moved());
    f.bus.replaceProject(model::newProject());
    CHECK(moved());
}

TEST_CASE("edit: undo restores a value between the knob's steps exactly", "[edit]")
{
    auto p = model::newProject();
    p->scenes[0].tracks[0].ampEnv.attack = 0.123456789; // as an imported file may have it (knob 15.68)
    CommandBus bus(std::move(p));
    bus.execute(std::make_unique<SetParam>(ParamId::EnvAttack, at(0, 0), 100));
    CHECK(bus.project().scenes[0].tracks[0].ampEnv.attack == Catch::Approx(100.0 / 127.0));
    bus.undo();
    CHECK(bus.project().scenes[0].tracks[0].ampEnv.attack == 0.123456789);
}

TEST_CASE("edit: turns of one knob within 1 s coalesce into one step", "[edit]")
{
    Fixture f;
    for (int v = 101; v <= 110; ++v)
    {
        f.set(ParamId::TrackVolume, at(0, 0), v);
        f.now += 300; // each within 1 s of the last
    }
    CHECK(f.bus.history().undoDepth() == 1);
    f.now += 1500;
    f.set(ParamId::TrackVolume, at(0, 0), 50); // after a pause: a new step
    f.set(ParamId::TrackPan, at(0, 0), 10);    // another parameter: a new step
    f.set(ParamId::TrackVolume, at(0, 1), 20); // another track: a new step
    CHECK(f.bus.history().undoDepth() == 4);
    f.bus.undo();
    f.bus.undo();
    f.bus.undo();
    CHECK(f.track(0, 0).volume == 110);
    f.bus.undo();
    CHECK(f.track(0, 0).volume == 100);
    // Turn, undo, turn: the second turn is its own step.
    Fixture g;
    g.set(ParamId::TrackVolume, at(0, 0), 10);
    g.set(ParamId::TrackPan, at(0, 0), 5);
    g.bus.undo();
    g.set(ParamId::TrackVolume, at(0, 0), 20);
    CHECK(g.bus.history().undoDepth() == 2);
}

TEST_CASE("edit: dirty follows the saved state through undo and redo", "[edit]")
{
    Fixture f;
    f.set(ParamId::TrackVolume, at(0, 0), 10);
    f.bus.checkpoint();
    CHECK_FALSE(f.bus.dirty());
    f.set(ParamId::TrackVolume, at(0, 0), 20); // sealed by the checkpoint: its own step
    CHECK(f.bus.dirty());
    f.bus.undo();
    CHECK_FALSE(f.bus.dirty());
    f.bus.undo();
    CHECK(f.bus.dirty());
    f.bus.redo();
    CHECK_FALSE(f.bus.dirty());
}

TEST_CASE("edit: a group is one undo step, inner inverses merge", "[edit]")
{
    Fixture f;
    f.set(ParamId::TrackVolume, at(0, 0), 10);
    f.bus.beginGroup("RECORD");
    for (int v = 0; v < 50; ++v)
        f.set(ParamId::TrackPan, at(0, 0), v - 25);
    f.bus.execute(std::make_unique<edit::SetStepCell>(step(0, 0, 0, 3), model::StepCell {model::Trig::Full, 90, 0, 0}));
    CHECK(f.bus.undoLabel() == "RECORD");
    CHECK(f.bus.dirty());
    f.bus.endGroup();
    CHECK(f.bus.history().undoDepth() == 2);
    f.bus.undo();
    CHECK(f.track(0, 0).pan == 0);
    CHECK(f.bus.project().scenes[0].patterns[0].cells[0][3].empty());
    CHECK(f.track(0, 0).volume == 10);
    f.bus.redo();
    CHECK(f.track(0, 0).pan == 24);
    CHECK(f.bus.project().scenes[0].patterns[0].cells[0][3].velocity == 90);
    // undo() while a pass is open ends it and undoes it.
    f.bus.beginGroup("RECORD");
    f.set(ParamId::TrackPan, at(0, 0), -5);
    f.bus.undo();
    CHECK_FALSE(f.bus.inGroup());
    CHECK(f.track(0, 0).pan == 24);
    // An empty group leaves no step.
    const auto depth = f.bus.history().undoDepth();
    f.bus.beginGroup("RECORD");
    f.bus.endGroup();
    CHECK(f.bus.history().undoDepth() == depth);
}

TEST_CASE("edit: a group's instrument check sees the instrument an earlier edit brings", "[edit]")
{
    // A later edit that only needs the track's instrument (an unfreeze) does not hide the one a paste brings.
    struct NeedsInstrument final : edit::Command
    {
        NeedsInstrument() : Command(edit::CommandKind::Other) {}
        std::string_view label() const override { return "NEEDS"; }
        void apply(model::Project&) override {}
        std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; }
        void collectChanges(edit::ChangeSet&) const override {}
        std::size_t sizeBytes() const override { return sizeof(*this); }
        void requiredInstruments(edit::InstrumentTracks& slots) const override { slots.require(0, 3); }
    };
    Fixture f;
    auto pasted = std::make_unique<model::Track>();
    pasted->type = model::TrackType::Plugin;
    pasted->plugin.id = "org.example.synth";
    std::string seen = "(none)";
    f.bus.setInstrumentCheck(
        [&](const edit::InstrumentTracks& slots)
        {
            const auto* incoming = slots.incoming[0][3];
            seen = incoming != nullptr ? incoming->id : "(none)";
            return true;
        });
    for (const bool pasteFirst : {true, false})
    {
        auto g = std::make_unique<edit::CommandGroup>("PASTE TRACK");
        auto paste = std::make_unique<edit::Exchange<model::Track>>(
            "PASTE TRACK", edit::trackSlot(base::SceneIndex{0}, base::TrackIndex{3}),
            std::make_unique<model::Track>(*pasted), true);
        if (pasteFirst)
            g->add(std::move(paste));
        g->add(std::make_unique<NeedsInstrument>());
        if (! pasteFirst)
            g->add(std::move(paste));
        seen = "(not checked)";
        REQUIRE(f.bus.execute(std::move(g)));
        CHECK(seen == "org.example.synth");
        REQUIRE(f.bus.undo());
    }
    const auto paste = [](std::string id, bool frozen)
    {
        auto t = std::make_unique<model::Track>();
        t->type = model::TrackType::Plugin;
        t->plugin.id = std::move(id);
        if (frozen)
            t->plugin.frozen.emplace();
        return std::make_unique<edit::Exchange<model::Track>>(
            "PASTE TRACK", edit::trackSlot(base::SceneIndex{0}, base::TrackIndex{3}), std::move(t), true);
    };
    // The last instrument brought is the track's.
    for (const bool aLast : {false, true})
    {
        auto g = std::make_unique<edit::CommandGroup>("PASTE TRACK");
        g->add(paste(aLast ? "org.example.b" : "org.example.a", false));
        g->add(paste(aLast ? "org.example.a" : "org.example.b", false));
        g->add(std::make_unique<NeedsInstrument>());
        seen = "(not checked)";
        REQUIRE(f.bus.execute(std::move(g)));
        CHECK(seen == (aLast ? "org.example.a" : "org.example.b"));
        REQUIRE(f.bus.undo());
    }
    // A frozen track brings its instrument without loading it: a later unfreeze in the group loads that one.
    auto g = std::make_unique<edit::CommandGroup>("PASTE TRACK");
    g->add(paste("org.example.frozen", true));
    g->add(std::make_unique<NeedsInstrument>());
    seen = "(not checked)";
    REQUIRE(f.bus.execute(std::move(g)));
    CHECK(seen == "org.example.frozen");
}

TEST_CASE("edit: step locks set, change and clear, all undoable", "[edit]")
{
    Fixture f;
    const auto s = step(2, 5, 7, 12);
    using Lock = edit::SetStepLock::Lock;
    f.bus.execute(std::make_unique<edit::SetStepLock>(s, model::LockSlot::Volume, Lock {300, model::LockChange::Hold}));
    const auto& pattern = f.bus.project().scenes[2].patterns[5];
    REQUIRE(pattern.lock(12, 7, model::LockSlot::Volume) != nullptr);
    CHECK(pattern.lock(12, 7, model::LockSlot::Volume)->value == 127); // clamped to VOLUME's range
    f.now += 5000;
    f.bus.execute(std::make_unique<edit::SetStepLock>(s, model::LockSlot::Volume, std::nullopt));
    CHECK(pattern.lock(12, 7, model::LockSlot::Volume) == nullptr);
    f.bus.undo();
    CHECK(pattern.lock(12, 7, model::LockSlot::Volume)->change == model::LockChange::Hold);
    f.bus.undo();
    CHECK(pattern.locks.empty());
    CHECK(f.bus.undoLabel().empty());
}

TEST_CASE("edit: exchanging a sub-tree undoes bit-exactly and charges its size", "[edit]")
{
    Fixture f;
    f.set(ParamId::TrackVolume, at(4, 9), 33);
    auto track = std::make_unique<model::Track>();
    track->name = std::string(5000, 'x');
    track->motion.push_back({"track.pan", 0, std::vector<model::MotionPoint>(100), {}});
    const auto& oldTrack = f.track(4, 9);
    const auto before = oldTrack;
    const auto overhead = f.bus.history().bytes() + sizeof(edit::Exchange<model::Track>);
    const auto undoBytes = overhead + edit::deepSize(oldTrack);
    const auto redoBytes = overhead + edit::deepSize(*track);
    f.bus.execute(edit::makeExchange("LOAD TRACK", edit::trackSlot(base::SceneIndex {4}, base::TrackIndex {9}),
                                     std::move(track)));
    CHECK(f.track(4, 9).name.size() == 5000);
    CHECK(f.bus.history().bytes() == undoBytes);
    f.bus.undo();
    CHECK(f.track(4, 9) == before);
    CHECK(f.bus.history().bytes() == redoBytes);
    f.bus.redo();
    CHECK(f.track(4, 9).motion.size() == 1);
    CHECK(f.bus.history().bytes() == undoBytes);
    CHECK(edit::deepSize(f.track(4, 9)) >= sizeof(model::Track) + 5000 + 100 * sizeof(model::MotionPoint));
}

TEST_CASE("edit: the cap evicts the oldest history, never the newest", "[edit]")
{
    Fixture f;
    f.bus.history().setCapBytes(4 * sizeof(SetParam));
    for (int t = 0; t < 10; ++t)
        f.set(ParamId::TrackVolume, at(0, t), 1);
    CHECK(f.bus.history().undoDepth() == 4);
    CHECK(f.bus.history().evicted() == 6);
    f.bus.history().setCapBytes(1);
    CHECK(f.bus.history().undoDepth() == 1);
    f.bus.undo();
    CHECK(f.track(0, 9).volume == 100);
    CHECK(f.track(0, 8).volume == 1);
}

TEST_CASE("edit: changes reach the hook at once and observers batched", "[edit]")
{
    Fixture f;
    int hookCalls = 0;
    f.bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project&) { hookCalls += c.empty() ? 0 : 1; });
    std::vector<edit::ChangeSet> seen;
    auto sub = f.bus.subscribe([&](const edit::ChangeSet& c) { seen.push_back(c); });
    for (int i = 0; i < 5; ++i)
        f.set(ParamId::TrackVolume, at(3, 3), i);
    f.set(ParamId::ProjectTempo, base::Scope::project(), 99);
    f.bus.execute(std::make_unique<edit::SetStepCell>(step(3, 1, 3, 0), model::StepCell {model::Trig::Half, 1, 0, 0}));
    CHECK(hookCalls == 7);
    CHECK(seen.empty());
    f.bus.flush();
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].params().size() == 2); // each change once
    CHECK(seen[0].touches(ParamId::ProjectTempo));
    CHECK(seen[0].touches(edit::Structure::Cells));
    const auto d = f.bus.takeDirtyChunks();
    CHECK(d.project);
    CHECK(d.scenes.count() == 1);
    CHECK(d.scenes.test(3));
    CHECK_FALSE(f.bus.takeDirtyChunks().any());
    f.bus.undo(); // undo dirties too
    CHECK(f.bus.dirtyChunks().scenes.test(3));
    f.bus.flush();
    CHECK(seen.size() == 2);
    sub.reset();
    f.set(ParamId::TrackVolume, at(0, 0), 1);
    f.bus.flush();
    CHECK(seen.size() == 2);
}

TEST_CASE("edit: an observer may unsubscribe itself or another during delivery", "[edit]")
{
    Fixture f;
    int a = 0, b = 0;
    edit::Subscription subA, subB;
    subA = f.bus.subscribe([&](const edit::ChangeSet&) { ++a, subB.reset(), subA.reset(); });
    subB = f.bus.subscribe([&](const edit::ChangeSet&) { ++b; });
    f.set(ParamId::TrackVolume, at(0, 0), 1);
    f.bus.flush();
    f.set(ParamId::TrackVolume, at(0, 0), 2);
    f.bus.flush();
    CHECK(a == 1);
    CHECK(b == 0);
}

TEST_CASE("edit: replacing the project clears the history", "[edit]")
{
    Fixture f;
    f.set(ParamId::TrackVolume, at(0, 0), 1);
    int projectChanges = 0;
    auto sub = f.bus.subscribe([&](const edit::ChangeSet& c) { projectChanges += c.touches(edit::Structure::Project); });
    auto next = model::newProject();
    next->settings.tempo = 140;
    f.bus.replaceProject(std::move(next));
    f.bus.flush();
    CHECK(projectChanges == 1);
    CHECK_FALSE(f.bus.canUndo());
    CHECK_FALSE(f.bus.dirty());
    CHECK_FALSE(f.bus.dirtyChunks().any());
    CHECK(f.bus.project().settings.tempo == 140);
}

TEST_CASE("edit: random edits all undo to the start and redo to the end, exactly", "[edit]")
{
    std::mt19937 rng(1234);
    const auto specs = params::catalogue();
    for (int round = 0; round < 4; ++round)
    {
        Fixture f;
        const auto start = std::make_unique<model::Project>(f.bus.project());
        int edits = 0;
        for (int i = 0; i < 400; ++i)
        {
            f.now += static_cast<double>(rng() % 1500);
            const auto& s = specs[rng() % specs.size()];
            const auto scope = at(static_cast<int>(rng() % 16), static_cast<int>(rng() % 16));
            const double v = s.minValue + (s.maxValue - s.minValue) * static_cast<double>(rng() % 1000) / 999.0;
            switch (rng() % 4)
            {
            case 0:
                f.bus.execute(std::make_unique<edit::SetStepLock>(
                    step(scope.scene.value(), static_cast<int>(rng() % 16), scope.track.value(),
                         static_cast<int>(rng() % 64)),
                    static_cast<model::LockSlot>(rng() % model::kLockSlotCount),
                    rng() % 3 == 0 ? std::nullopt : std::optional<edit::SetStepLock::Lock> {{v, {}}}));
                break;
            case 1:
                f.bus.execute(std::make_unique<edit::SetStepCell>(
                    step(scope.scene.value(), static_cast<int>(rng() % 16), scope.track.value(),
                         static_cast<int>(rng() % 64)),
                    model::StepCell {static_cast<model::Trig>(rng() % 4), static_cast<std::uint8_t>(1 + rng() % 127),
                                     0, 0}));
                break;
            default: f.bus.execute(std::make_unique<SetParam>(s.id, scope, v)); break;
            }
            ++edits;
        }
        const auto end = std::make_unique<model::Project>(f.bus.project());
        while (f.bus.undo())
        {
        }
        CHECK(f.bus.project() == *start);
        while (f.bus.redo())
        {
        }
        CHECK(f.bus.project() == *end);
        CHECK(edits == 400);
    }
}

TEST_CASE("edit: the guard refuses a command before it runs, and holds back the undo or redo it refuses", "[edit]")
{
    Fixture f;
    const edit::Command* seen = nullptr;
    bool refuse = false;
    f.bus.setGuard([&](const edit::Command& c) {
        seen = &c;
        return refuse;
    });
    const auto before = f.track(2, 3).name;
    const auto slot = edit::trackSlot(base::SceneIndex {2}, base::TrackIndex {3});
    auto renamed = std::make_unique<model::Track>(f.track(2, 3));
    renamed->name = "KICK";
    REQUIRE(f.bus.execute(edit::makeExchange("PASTE TRACK", slot, std::move(renamed))));
    CHECK(f.track(2, 3).name == "KICK");

    refuse = true;
    auto other = std::make_unique<model::Track>(f.track(2, 3));
    other->name = "SNARE";
    CHECK_FALSE(f.bus.execute(edit::makeExchange("PASTE TRACK", slot, std::move(other))));
    CHECK(f.track(2, 3).name == "KICK"); // nothing ran, nothing recorded
    CHECK(f.bus.history().undoDepth() == 1);
    seen = nullptr;
    CHECK_FALSE(f.bus.undo()); // the guard is asked about the entry undo would run, which stays
    CHECK(seen == f.bus.history().nextUndo());
    CHECK(f.track(2, 3).name == "KICK");
    CHECK(f.bus.history().undoDepth() == 1);
    refuse = false;
    REQUIRE(f.bus.undo());
    CHECK(f.track(2, 3).name == before);
    refuse = true;
    CHECK_FALSE(f.bus.redo());
    CHECK(f.bus.history().redoDepth() == 1);
    refuse = false;
    REQUIRE(f.bus.redo());
    CHECK(f.track(2, 3).name == "KICK");
    f.bus.setGuard(nullptr);
    CHECK(f.bus.undo());
}

namespace
{
// A change without an undo step, as the id of a plug-in's saved state is (domain/PluginState).
struct RecordName final : edit::Command
{
    explicit RecordName(std::string to) : Command(edit::CommandKind::Other), name(std::move(to)) {}
    std::string_view label() const override { return "NAME"; }
    void apply(model::Project& p) override { p.scenes[2].tracks[3].name = name; }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; }
    void collectChanges(edit::ChangeSet& c) const override { c.add(edit::StructuralChange {edit::Structure::Track, at(2, 3), {}}); }
    std::size_t sizeBytes() const override { return sizeof(*this); }
    std::string name;
};
} // namespace

TEST_CASE("edit: the before-history hook records what the way back needs, before an undo or a redo runs", "[edit]")
{
    Fixture f;
    const auto slot = edit::trackSlot(base::SceneIndex {2}, base::TrackIndex {3});
    const auto before = f.track(2, 3).name;
    auto pasted = std::make_unique<model::Track>(f.track(2, 3));
    pasted->name = "KICK";
    REQUIRE(f.bus.execute(edit::makeExchange("PASTE TRACK", slot, std::move(pasted))));
    int steps = 0;
    bool refuse = false;
    f.bus.setGuard([&](const edit::Command&) { return refuse; });
    f.bus.setBeforeHistory([&](const edit::Command& step) { // a value newer than the document's, without an undo step
        ++steps;
        edit::ChangeSet changes;
        step.collectChanges(changes);
        CHECK(changes.structural().size() == 1);
        if (f.track(2, 3).name == "KICK")
            f.bus.execute(std::make_unique<RecordName>("SNARE"));
        return true;
    });
    REQUIRE(f.bus.undo());
    CHECK(steps == 1);
    CHECK(f.track(2, 3).name == before);
    REQUIRE(f.bus.redo()); // it left the redo in place, and that brings the newer value
    CHECK(steps == 2);
    CHECK(f.track(2, 3).name == "SNARE");

    refuse = true;
    CHECK_FALSE(f.bus.undo());
    CHECK(steps == 2); // a refused step is none
    refuse = false;
    REQUIRE(f.bus.undo());
    CHECK_FALSE(f.bus.undo());
    CHECK(steps == 3); // nor is an empty history
    f.bus.setBeforeHistory({});
    CHECK(f.bus.redo());
    CHECK(steps == 3);
}

TEST_CASE("edit: collectExchanged names the scenes and tracks a command replaces whole, also inside groups", "[edit]")
{
    Fixture f;
    auto g = std::make_unique<edit::CommandGroup>("SWAP SCENE");
    g->add(edit::makeExchange("SWAP SCENE", edit::sceneSlot(base::SceneIndex {1}),
                              std::make_unique<model::Scene>(f.bus.project().scenes[4])));
    g->add(edit::makeExchange("SWAP SCENE", edit::trackSlot(base::SceneIndex {4}, base::TrackIndex {7}),
                              std::make_unique<model::Track>(f.track(1, 7))));
    g->add(std::make_unique<SetParam>(ParamId::TrackVolume, at(5, 5), 90)); // a value edit: not an exchange
    edit::ChangeSet out;
    edit::collectExchanged(*g, out);
    REQUIRE(out.structural().size() == 2);
    CHECK(out.structural()[0].kind == edit::Structure::Scene);
    CHECK(out.structural()[0].scope.scene.value() == 1);
    CHECK(out.structural()[1].kind == edit::Structure::Track);
    CHECK(out.structural()[1].scope.scene.value() == 4);
    CHECK(out.structural()[1].scope.track.value() == 7);
    CHECK(out.params().empty());
    out.clear();
    edit::collectExchanged(SetParam(ParamId::TrackVolume, at(1, 1), 50), out);
    CHECK(out.empty());
    // An exchange's inverse is an exchange of the same slot: the history entry names it too.
    f.bus.execute(std::move(g));
    out.clear();
    REQUIRE(f.bus.history().nextUndo() != nullptr);
    edit::collectExchanged(*f.bus.history().nextUndo(), out);
    CHECK(out.structural().size() == 2);
}

TEST_CASE("edit: coalescing CommandGroup merges gesture lock batches across axes without losing undo fidelity",
          "[edit]")
{
    Fixture f;
    const auto lockCmd = [](int st, model::LockSlot slot, double v, edit::Coalesce c = edit::Coalesce::Yes) {
        return std::make_unique<edit::SetStepLock>(step(0, 0, 0, st), slot, edit::SetStepLock::Lock {v, {}}, c);
    };
    const auto batch = [&](std::uint64_t gesture, std::vector<std::unique_ptr<edit::Command>> cmds,
                           edit::Coalesce c = edit::Coalesce::Yes) {
        f.bus.execute(edit::asOne(std::move(cmds), c, gesture));
    };

    // 1. 1-axis-first then 2-axis diagonal drag with same gesture -> 1 undo step, exact undo/redo.
    {
        std::vector<std::unique_ptr<edit::Command>> t1;
        t1.push_back(lockCmd(2, model::LockSlot::Fx1P1, 0.30));
        batch(10, std::move(t1));
        std::vector<std::unique_ptr<edit::Command>> t2;
        t2.push_back(lockCmd(2, model::LockSlot::Fx1P1, 0.35));
        t2.push_back(lockCmd(2, model::LockSlot::Fx1P2, 0.70));
        batch(10, std::move(t2));
        // Even after a pause > 1s inside the same continuous gesture, gesture merge still holds.
        f.now += 1500;
        std::vector<std::unique_ptr<edit::Command>> t3;
        t3.push_back(lockCmd(2, model::LockSlot::Fx1P2, 0.80));
        batch(10, std::move(t3));
    }
    CHECK(f.bus.history().undoDepth() == 1);
    const auto& pat = f.bus.project().scenes[0].patterns[0];
    REQUIRE(pat.lock(2, 0, model::LockSlot::Fx1P1) != nullptr);
    REQUIRE(pat.lock(2, 0, model::LockSlot::Fx1P2) != nullptr);
    CHECK(pat.lock(2, 0, model::LockSlot::Fx1P1)->value == Catch::Approx(0.35));
    CHECK(pat.lock(2, 0, model::LockSlot::Fx1P2)->value == Catch::Approx(0.80));
    REQUIRE(f.bus.undo());
    CHECK(pat.lock(2, 0, model::LockSlot::Fx1P1) == nullptr);
    CHECK(pat.lock(2, 0, model::LockSlot::Fx1P2) == nullptr);
    REQUIRE(f.bus.redo());
    CHECK(pat.lock(2, 0, model::LockSlot::Fx1P1)->value == Catch::Approx(0.35));
    CHECK(pat.lock(2, 0, model::LockSlot::Fx1P2)->value == Catch::Approx(0.80));

    // 2. Stair-stepped alternating axes ([F], [G], [F], [G]) with a new gesture -> 1 additional undo step.
    for (int i = 0; i < 4; ++i)
    {
        std::vector<std::unique_ptr<edit::Command>> xOnly, yOnly;
        xOnly.push_back(lockCmd(2, model::LockSlot::Fx1P1, 0.40 + i * 0.05));
        batch(11, std::move(xOnly));
        yOnly.push_back(lockCmd(2, model::LockSlot::Fx1P2, 0.60 - i * 0.05));
        batch(11, std::move(yOnly));
    }
    CHECK(f.bus.history().undoDepth() == 2);

    // 3. Distinct gesture IDs stay separate, Coalesce::No never merges, and undo seals the previous entry.
    {
        std::vector<std::unique_ptr<edit::Command>> g12, noCoalesce;
        g12.push_back(lockCmd(2, model::LockSlot::Fx1P1, 0.90));
        batch(12, std::move(g12));
        noCoalesce.push_back(lockCmd(2, model::LockSlot::Fx1P1, 0.95));
        batch(12, std::move(noCoalesce), edit::Coalesce::No);
    }
    CHECK(f.bus.history().undoDepth() == 4);
    REQUIRE(f.bus.undo()); // undoes noCoalesce -> top is sealed gesture 12
    {
        std::vector<std::unique_ptr<edit::Command>> afterUndo;
        afterUndo.push_back(lockCmd(2, model::LockSlot::Fx1P1, 0.10));
        batch(12, std::move(afterUndo)); // sealed -> must NOT merge with pre-undo gesture 12
    }
    CHECK(f.bus.history().undoDepth() == 4);

    // 4. Non-lock command mixed into a group refuses merge/absorb (commutativity invariant).
    auto mixed = std::make_unique<edit::CommandGroup>("MIXED", edit::Coalesce::Yes, 99);
    mixed->add(lockCmd(2, model::LockSlot::Fx1P1, 0.25));
    mixed->add(std::make_unique<edit::SetStepCell>(step(0, 0, 0, 2), model::StepCell {model::Trig::Full, 100, 0, 0}));
    auto next99 = std::make_unique<edit::CommandGroup>("MIXED", edit::Coalesce::Yes, 99);
    next99->add(lockCmd(2, model::LockSlot::Fx1P1, 0.30));
    CHECK_FALSE(mixed->absorbs(*next99));
    CHECK_FALSE(mixed->merge(*next99));

    // 5. Inside beginGroup("RECORD"), consecutive gesture batches collapse via addOrMerge.
    f.bus.beginGroup("RECORD");
    for (int i = 0; i < 6; ++i)
    {
        std::vector<std::unique_ptr<edit::Command>> xOnly, yOnly;
        xOnly.push_back(lockCmd(4, model::LockSlot::Fx1P1, 0.20 + i * 0.05));
        batch(20, std::move(xOnly));
        yOnly.push_back(lockCmd(4, model::LockSlot::Fx1P2, 0.75 - i * 0.05));
        batch(20, std::move(yOnly));
    }
    f.bus.endGroup();
    const auto* top = f.bus.history().nextUndo();
    REQUIRE(top != nullptr);
    REQUIRE(top->kind() == edit::CommandKind::Group);
    CHECK(static_cast<const edit::CommandGroup*>(top)->size() == 1);
    REQUIRE(f.bus.undo());
    CHECK(pat.lock(4, 0, model::LockSlot::Fx1P1) == nullptr);
    CHECK(pat.lock(4, 0, model::LockSlot::Fx1P2) == nullptr);
}

TEST_CASE("edit: closing a recorded pass keeps its saved state", "[edit]")
{
    Fixture f;
    f.bus.beginGroup("RECORD");
    REQUIRE(f.bus.execute(std::make_unique<edit::SetStepLock>(step(0, 0, 0, 2), model::LockSlot::Fx1P1,
                                                           edit::SetStepLock::Lock {0.40, {}}, edit::Coalesce::Yes)));
    const auto savedState = f.bus.beginCheckpoint();
    f.bus.endGroup();
    f.bus.checkpointAt(savedState);
    CHECK_FALSE(f.bus.dirty());
    REQUIRE(f.bus.undo());
    CHECK(f.bus.dirty());
    REQUIRE(f.bus.redo());
    CHECK_FALSE(f.bus.dirty());
}

TEST_CASE("edit: UndoStack setMaxEntries(4) bounds undo and redo depth and keeps dirty() accurate", "[edit]")
{
    Fixture f;
    f.bus.history().setMaxEntries(4);
    f.bus.checkpoint();
    for (int i = 1; i <= 6; ++i)
    {
        f.now += 2000;
        REQUIRE(f.bus.execute(std::make_unique<edit::SetParam>(
            params::ParamId::TrackVolume, at(0, 0), static_cast<double>(i * 10), edit::Coalesce::No)));
    }
    CHECK(f.bus.history().undoDepth() == 4);
    CHECK(f.bus.project().scenes[0].tracks[0].volume == 60);

    for (int i = 0; i < 4; ++i)
        REQUIRE(f.bus.undo());
    CHECK_FALSE(f.bus.undo());
    CHECK(f.bus.history().undoDepth() == 0);
    CHECK(f.bus.history().redoDepth() == 4);
    // The 1st and 2nd edits (10, 20) were evicted, so undoing 4 steps stops at 20.
    CHECK(f.bus.project().scenes[0].tracks[0].volume == 20);
    CHECK(f.bus.dirty());

    for (int i = 0; i < 4; ++i)
        REQUIRE(f.bus.redo());
    CHECK_FALSE(f.bus.redo());
    CHECK(f.bus.history().undoDepth() == 4);
    CHECK(f.bus.history().redoDepth() == 0);
    CHECK(f.bus.project().scenes[0].tracks[0].volume == 60);

    // Lowering setMaxEntries evicts oldest entries immediately.
    f.bus.history().setMaxEntries(2);
    CHECK(f.bus.history().undoDepth() == 2);
    REQUIRE(f.bus.undo());
    REQUIRE(f.bus.undo());
    CHECK_FALSE(f.bus.undo());
    CHECK(f.bus.project().scenes[0].tracks[0].volume == 40);
}

TEST_CASE("edit: the app undoes and redoes 16 steps, fewer only when they fill their memory", "[edit]")
{
    Fixture f;
    auto& history = f.bus.history();
    history.setAppLimits();
    for (int i = 1; i <= 18; ++i)
    {
        f.now += 2000;
        f.set(ParamId::TrackVolume, at(0, 0), i);
    }
    REQUIRE(history.undoDepth() == 16);
    for (int i = 0; i < 16; ++i)
        REQUIRE(f.bus.undo());
    CHECK_FALSE(f.bus.undo());
    CHECK(f.track(0, 0).volume == 2);
    for (int i = 0; i < 16; ++i)
        REQUIRE(f.bus.redo());
    CHECK_FALSE(f.bus.redo());
    CHECK(f.track(0, 0).volume == 18);

    // Sixteen scenes with every track on every step fit.
    CHECK(16 * edit::deepSize(f.bus.project().scenes[0]) < edit::UndoStack::kAppMaxMemory / 8);
    const auto load = [&](int number)
    {
        auto track = std::make_unique<model::Track>();
        track->name = std::string(100'000, static_cast<char>('a' + number));
        REQUIRE(f.bus.execute(edit::makeExchange(
            "LOAD TRACK", edit::trackSlot(base::SceneIndex {0}, base::TrackIndex {0}), std::move(track))));
    };
    history.setMaxMemory(1'000'000);
    for (int i = 0; i < 14; ++i)
        load(i);
    CHECK(history.bytes() <= 1'000'000);
    CHECK(history.undoDepth() == 9);
    while (f.bus.undo())
        CHECK(history.bytes() <= 1'000'000);
    CHECK(f.track(0, 0).name.front() == 'a' + 4); // the oldest ones went
    CHECK(history.redoDepth() == 9);
    history.setMaxMemory(1); // the step just taken stays
    CHECK(history.redoDepth() == 1);
    CHECK(f.bus.redo());
    CHECK(f.track(0, 0).name.front() == 'a' + 5);

    // Steps that grow as they are undone: what can still be undone stays, and the farthest redo goes.
    history.clear();
    const auto small = [&](int number)
    {
        auto track = std::make_unique<model::Track>();
        track->name = std::to_string(number);
        REQUIRE(f.bus.execute(edit::makeExchange(
            "LOAD TRACK", edit::trackSlot(base::SceneIndex {0}, base::TrackIndex {number}), std::move(track))));
        auto big = std::make_unique<model::Track>(f.track(0, number));
        big->name = std::string(300'000, 'x');
        REQUIRE(f.bus.execute(edit::makeExchange(
            "PASTE TRACK", edit::trackSlot(base::SceneIndex {0}, base::TrackIndex {number}), std::move(big))));
    };
    history.setMaxMemory(1'000'000);
    for (int i = 1; i <= 8; ++i)
        small(i);
    REQUIRE(history.undoDepth() == 16);
    for (int i = 0; i < 16; ++i)
    {
        CAPTURE(i);
        REQUIRE(f.bus.undo());
        CHECK(history.bytes() <= 1'000'000);
    }
    CHECK(f.track(0, 1).name.size() < 100);
    CHECK(history.redoDepth() < 16);
    CHECK(history.redoDepth() >= 5);
}

TEST_CASE("edit: the history counts a recording's file once, and only while nothing else holds it", "[edit]")
{
    Fixture f;
    constexpr std::size_t kUnit = 1'000'000; // far more than what the steps themselves take
    const auto files = [&] { return f.bus.history().bytes() / kUnit; };
    const auto recording = [](std::size_t size)
    { return model::FreezeAudio {std::to_string(size), std::make_shared<const std::string>("take.wav"), size * kUnit}; };
    const auto load = [&](const model::FreezeAudio* audio)
    {
        auto track = std::make_unique<model::Track>();
        if (audio != nullptr)
            track->plugin.frozen.emplace().audio = *audio;
        REQUIRE(f.bus.execute(edit::makeExchange(
            "LOAD TRACK", edit::trackSlot(base::SceneIndex {0}, base::TrackIndex {0}), std::move(track))));
    };
    auto a = recording(1), b = recording(2), c = recording(4);
    load(&a);
    load(&b);
    load(&a);
    a = b = {};
    CHECK(files() == 2); // b; the track itself has a
    load(&c);
    CHECK(files() == 3); // two steps have a, one has b between them
    load(nullptr);
    CHECK(files() == 3); // c is held here too
    c = {};
    CHECK(files() == 7);
    REQUIRE(f.bus.undo());
    CHECK(files() == 3);
    while (f.bus.undo())
    {
    }
    CHECK(files() == 7);
    f.bus.history().clear();
    CHECK(files() == 0);
}

TEST_CASE("edit: markModified keeps dirty() true across undo of earlier edits", "[edit]")
{
    Fixture f;
    f.bus.checkpoint();
    REQUIRE_FALSE(f.bus.dirty());
    REQUIRE(f.bus.execute(
        std::make_unique<edit::SetParam>(params::ParamId::TrackVolume, at(0, 0), 80.0, edit::Coalesce::No)));
    CHECK(f.bus.dirty());
    // Simulate an out-of-band non-undoable change (e.g. live plug-in state autosave).
    f.bus.markModified({});
    CHECK(f.bus.dirty());
    REQUIRE(f.bus.undo());
    CHECK(f.bus.project().scenes[0].tracks[0].volume == 100);
    // Undoing the volume edit must not report the project clean while markModified() is unsaved.
    CHECK(f.bus.dirty());
    f.bus.checkpoint();
    CHECK_FALSE(f.bus.dirty());
}

TEST_CASE("edit: coalesced round-trip back to start drops the dead undo step and restores clean state", "[edit]")
{
    Fixture f;
    f.bus.checkpoint();
    REQUIRE_FALSE(f.bus.dirty());

    f.set(ParamId::TrackVolume, at(0, 0), 115);
    CHECK(f.bus.history().undoDepth() == 1);
    CHECK(f.bus.dirty());
    f.now += 200;
    f.set(ParamId::TrackVolume, at(0, 0), 100);
    CHECK(f.bus.history().undoDepth() == 0);
    CHECK_FALSE(f.bus.dirty());

    // After a checkpoint seals the earlier turn, returning to 100 is a new real edit and stays dirty.
    f.set(ParamId::TrackVolume, at(0, 0), 115);
    f.bus.checkpoint();
    REQUIRE_FALSE(f.bus.dirty());
    f.now += 200;
    f.set(ParamId::TrackVolume, at(0, 0), 100);
    CHECK(f.bus.history().undoDepth() == 2); // did NOT merge into the sealed entry
    CHECK(f.bus.dirty());
}

TEST_CASE("edit: coalescing SetParam CommandGroup merges gesture and window groups and cancels round-trips", "[edit]")
{
    Fixture f;
    f.bus.checkpoint();
    const auto pCmd = [](ParamId id, double v) {
        return std::make_unique<edit::SetParam>(id, at(0, 0), v, edit::Coalesce::Yes);
    };
    const auto batch = [&](std::uint64_t gesture, std::vector<std::unique_ptr<edit::Command>> cmds) {
        f.bus.execute(edit::asOne(std::move(cmds), edit::Coalesce::Yes, gesture));
    };

    // Gesture-scoped multi-axis SetParam drag survives > 1 s pause and cancels on round-trip.
    {
        std::vector<std::unique_ptr<edit::Command>> t1;
        t1.push_back(pCmd(ParamId::TrackVolume, 90));
        batch(30, std::move(t1));
        f.now += 1500;
        std::vector<std::unique_ptr<edit::Command>> t2;
        t2.push_back(pCmd(ParamId::TrackVolume, 80));
        t2.push_back(pCmd(ParamId::TrackPan, 20));
        batch(30, std::move(t2));
    }
    CHECK(f.bus.history().undoDepth() == 1);
    CHECK(f.track(0, 0).volume == 80);
    CHECK(f.track(0, 0).pan == 20);
    {
        std::vector<std::unique_ptr<edit::Command>> t3;
        t3.push_back(pCmd(ParamId::TrackVolume, 100));
        t3.push_back(pCmd(ParamId::TrackPan, 0));
        batch(30, std::move(t3));
    }
    CHECK(f.bus.history().undoDepth() == 0);
    CHECK_FALSE(f.bus.dirty());

    // Window-merged gesture==0 SetParam groups with same label merge when overlapping, stay separate otherwise.
    auto g1 = std::make_unique<edit::CommandGroup>("MASTER KEY", edit::Coalesce::Yes);
    g1->add(pCmd(ParamId::TrackVolume, 95));
    REQUIRE(f.bus.execute(std::move(g1)));
    f.now += 200;
    auto g2 = std::make_unique<edit::CommandGroup>("MASTER KEY", edit::Coalesce::Yes);
    g2->add(pCmd(ParamId::TrackVolume, 85));
    g2->add(pCmd(ParamId::TrackPan, 10));
    REQUIRE(f.bus.execute(std::move(g2)));
    CHECK(f.bus.history().undoDepth() == 1);
    REQUIRE(f.bus.undo());
    CHECK(f.track(0, 0).volume == 100);
    CHECK(f.track(0, 0).pan == 0);
}
