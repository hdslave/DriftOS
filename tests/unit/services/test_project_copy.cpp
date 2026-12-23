// The copy a background save is written from (services/store/ProjectCopy.h): made a small piece at a time, always equal
// to the project when it is taken, and holding no recording between saves.
#include "base/Limits.h"
#include "base/os/Time.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"
#include "services/store/Autosave.h"
#include "services/store/Bundle.h"
#include "services/store/ProjectCopy.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <memory>
#include <random>
#include <string>

using namespace services::store;
namespace fs = std::filesystem;
using params::ParamId;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "services" / ("copy-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

base::Scope at(int s, int t) { return base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t}); }

void volume(edit::CommandBus& bus, int scene, int track, double v)
{
    REQUIRE(bus.execute(std::make_unique<edit::SetParam>(ParamId::TrackVolume, at(scene, track), v)));
}

// Steps until every scene had its turn.
int steps(ProjectCopy& copy)
{
    int n = 1;
    while (! copy.step())
        REQUIRE(++n < 1000);
    return n;
}

constexpr int kScenePieces = static_cast<int>(sizeof(model::Scene) / ProjectCopy::kPieceBytes) + 1;

// Any edit, anywhere.
void editSomething(edit::CommandBus& bus, std::mt19937& rng)
{
    const auto pick = [&rng](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
    const int s = pick(base::kScenes), t = pick(base::kTracks), p = pick(base::kPatterns);
    const edit::StepAt step {base::SceneIndex {s}, base::PatternIndex {p}, base::TrackIndex {t},
                             pick(base::kStepsPerPattern)};
    const auto scene = static_cast<std::size_t>(s), track = static_cast<std::size_t>(t),
               pattern = static_cast<std::size_t>(p);
    const auto& project = bus.project();
    switch (pick(12))
    {
    case 0: volume(bus, s, t, pick(128)); break;
    case 1:
        bus.execute(std::make_unique<edit::SetParam>(ParamId::ProjectTempo, base::Scope::project(), 60 + pick(100)));
        break;
    case 2:
        bus.execute(std::make_unique<edit::SetStepCell>(
            step, model::StepCell {model::Trig::Full, static_cast<std::uint8_t>(1 + pick(127)), 0, 0}));
        break;
    case 3:
        bus.execute(std::make_unique<edit::SetStepLock>(step, model::LockSlot::Volume,
                                                        edit::SetStepLock::Lock {static_cast<double>(pick(128))}));
        break;
    case 4:
    {
        auto next = std::make_unique<model::Scene>(project.scenes[static_cast<std::size_t>(pick(base::kScenes))]);
        next->name = std::to_string(pick(1000));
        next->unknown.fields.emplace_back(900 + pick(9), std::vector<std::byte>(3, std::byte {1}));
        bus.execute(edit::makeExchange("SCENE", edit::sceneSlot(base::SceneIndex {s}), std::move(next)));
        break;
    }
    case 5:
    {
        auto next = std::make_unique<model::Track>(project.scenes[scene].tracks[track]);
        next->name = std::to_string(pick(1000));
        next->motion.resize(static_cast<std::size_t>(pick(4)));
        bus.execute(edit::makeExchange("TRACK", edit::trackSlot(base::SceneIndex {s}, base::TrackIndex {t}),
                                       std::move(next)));
        break;
    }
    case 6:
    {
        auto next = std::make_unique<model::Pattern>(project.scenes[scene].patterns[pattern]);
        next->length = 1 + pick(128);
        bus.execute(edit::makeExchange("PATTERN", edit::patternSlot(base::SceneIndex {s}, base::PatternIndex {p}),
                                       std::move(next)));
        break;
    }
    case 7:
    case 8: bus.undo(); break;
    case 9: bus.redo(); break;
    case 10: bus.markModified({.project = true, .scenes = {}}); break;
    default:
        if (pick(8) == 0)
            bus.replaceProject(std::make_unique<model::Project>(project));
        else if (pick(8) == 0)
            bus.replaceProject(nullptr);
        break;
    }
}
} // namespace

TEST_CASE("project copy: equal to the project whatever was edited while it was made", "[services][autosave][copy]")
{
    edit::CommandBus bus;
    ProjectCopy copy(bus);
    std::mt19937 rng(20261223);
    for (int round = 0; round < 60; ++round)
    {
        CAPTURE(round);
        // From no step at all to more than a whole pass, with none to a few edits between two of them.
        for (int n = static_cast<int>(rng() % 100); n > 0; --n)
        {
            (void) copy.step();
            for (auto edits = rng() % 5 == 0 ? rng() % 3 : 0; edits > 0; --edits)
                editSomething(bus, rng);
        }
        const auto taken = copy.take();
        const bool same = *taken == bus.project(); // (not in CHECK: a project is no text)
        REQUIRE(same);
        if (round % 7 == 0)
            copy.release(); // while it is lent: nothing happens to it
        for (int i = 0; i < 3; ++i)
            editSomething(bus, rng);
    }
}

TEST_CASE("project copy: a step is a small piece, and only changed scenes are copied again", "[services][autosave][copy]")
{
    edit::CommandBus bus;
    ProjectCopy copy(bus);
    const int whole = steps(copy);
    // A piece ends with the part that fills it: at most one pattern (the largest part) over.
    CHECK(whole >= static_cast<int>(base::kScenes * sizeof(model::Scene) /
                                    (ProjectCopy::kPieceBytes + sizeof(model::Pattern))));
    CHECK(whole <= base::kScenes * kScenePieces);
    CHECK(copy.take() != nullptr);
    CHECK(steps(copy) == 1); // nothing changed
    (void) copy.take();

    volume(bus, 5, 3, 9);
    CHECK(steps(copy) > 1);
    CHECK(copy.take()->scenes[5].tracks[3].volume == 9);
    volume(bus, 5, 3, 10);
    volume(bus, 11, 0, 11);
    const int two = steps(copy);
    CHECK(two > kScenePieces - 1);
    CHECK(two <= 2 * kScenePieces);

    // Step locks count: a pattern full of them is a piece of its own.
    auto full = std::make_unique<model::Scene>();
    for (auto& pattern : full->patterns)
        pattern.locks.resize(2 * ProjectCopy::kPieceBytes / sizeof(model::StepLock));
    (void) copy.take();
    REQUIRE(bus.execute(edit::makeExchange("SCENE", edit::sceneSlot(base::SceneIndex {2}), std::move(full))));
    CHECK(steps(copy) >= base::kPatterns);

    // So does what else a track or a pattern keeps outside itself.
    auto heavy = std::make_unique<model::Scene>();
    for (auto& track : heavy->tracks)
    {
        track.motion.resize(1);
        track.motion[0].points.resize(ProjectCopy::kPieceBytes / sizeof(track.motion[0].points[0]) + 1);
    }
    (void) copy.take();
    for (auto& pattern : heavy->patterns)
        pattern.unknown.fields.emplace_back(900, std::vector<std::byte>(ProjectCopy::kPieceBytes));
    heavy->unknown.fields.emplace_back(900, std::vector<std::byte>(ProjectCopy::kPieceBytes));
    REQUIRE(bus.execute(edit::makeExchange("SCENE", edit::sceneSlot(base::SceneIndex {2}), std::move(heavy))));
    CHECK(steps(copy) >= base::kTracks + base::kPatterns + 1);
}

TEST_CASE("project copy: one still being read is left alone", "[services][autosave][copy]")
{
    edit::CommandBus bus;
    ProjectCopy copy(bus);
    volume(bus, 0, 0, 1);
    const auto first = copy.take();
    volume(bus, 0, 0, 2);
    CHECK(copy.step()); // nothing to do for now
    const auto second = copy.take();
    CHECK(first->scenes[0].tracks[0].volume == 1);
    CHECK(second->scenes[0].tracks[0].volume == 2);
}

TEST_CASE("project copy: no recording is held between saves", "[services][autosave][copy]")
{
    const auto dir = scratch("recording");
    edit::CommandBus bus;
    const auto file = std::make_shared<const std::string>("working.wav");
    const auto freeze = [&](int scene)
    {
        auto track = std::make_unique<model::Track>();
        track->type = model::TrackType::Plugin;
        track->plugin.frozen = model::FrozenLoop {};
        track->plugin.frozen->audio.id = "a";
        track->plugin.frozen->audio.file = file;
        REQUIRE(bus.execute(edit::makeExchange("TRACK", edit::trackSlot(base::SceneIndex {scene}, base::TrackIndex {1}),
                                               std::move(track))));
    };
    freeze(0);
    freeze(9);
    const auto held = file.use_count(); // here and by the project
    ProjectCopy copy(bus);
    for (int save = 0; save < 2; ++save)
    {
        CAPTURE(save);
        if (save == 1)
            (void) steps(copy);
        const auto taken = copy.take();
        for (const std::size_t scene : {0u, 9u})
        {
            REQUIRE(taken->scenes[scene].tracks[1].plugin.frozen);
            CHECK(taken->scenes[scene].tracks[1].plugin.frozen->audio.file == file);
        }
        CHECK(file.use_count() == held + 2);
    }
    CHECK(file.use_count() == held);
    CHECK(steps(copy) > 1); // both again
    CHECK(file.use_count() == held + 2);
    copy.release(); // the save did not come to it
    CHECK(file.use_count() == held);
    CHECK(steps(copy) > 1); // from the start
    CHECK(file.use_count() == held + 2);
}

TEST_CASE("autosave: the project is copied a piece a tick, and edits made meanwhile are in the copy",
          "[services][autosave][copy]")
{
    const auto dir = scratch("autosave");
    edit::CommandBus bus;
    Autosave autosave(bus, {.folder = dir / "autosave"});
    autosave.setTarget("Song", {});
    volume(bus, 3, 1, 7);
    bus.flush();
    const auto writing = [&] { return fs::exists(autosave.file()); };
    const auto due = [&]
    {
        autosave.tick(0, true);
        autosave.tick(300'000, true); // the first piece
        REQUIRE(autosave.busy());
    };
    due();

    SECTION("written once the last piece is copied")
    {
        int ticks = 1;
        while (autosave.busy() && ticks < 10'000)
        {
            if (ticks == 20) // the scene is copied already, another one is not yet
            {
                volume(bus, 0, 2, 8);
                volume(bus, 15, 2, 9);
                bus.flush();
            }
            if (ticks <= 20)
                CHECK_FALSE(writing());
            autosave.tick(300'000 + 10 * ++ticks, true);
            if (ticks > 20) // (the file appears only when all is written)
                base::os::sleepForNs(1'000'000);
        }
        REQUIRE(autosave.writes() == 1);
        CHECK(ticks > base::kScenes * (kScenePieces - 1));
        const auto saved = openBundle(autosave.file());
        REQUIRE(saved);
        CHECK(saved->project->scenes[3].tracks[1].volume == 7);
        CHECK(saved->project->scenes[0].tracks[2].volume == 8);
        CHECK(saved->project->scenes[15].tracks[2].volume == 9);
        autosave.tick(1'000'000, true);
        CHECK_FALSE(autosave.busy()); // they are not pending any more
    }
    SECTION("POWER takes the rest at once")
    {
        REQUIRE(autosave.writeBlocking().ok());
        CHECK_FALSE(autosave.busy());
        const auto saved = openBundle(autosave.file());
        REQUIRE(saved);
        const bool same = *saved->project == bus.project();
        CHECK(same);
    }
    SECTION("undone: no copy")
    {
        REQUIRE(bus.undo());
        bus.flush();
        autosave.tick(300'010, true);
        CHECK_FALSE(autosave.busy());
        CHECK_FALSE(writing());
    }
    SECTION("turned off: no copy, the change stays pending")
    {
        autosave.setEnabled(false);
        autosave.tick(300'010, true);
        CHECK_FALSE(autosave.busy());
        autosave.setEnabled(true);
        autosave.tick(300'020, true);
        CHECK(autosave.busy());
    }
    SECTION("another save comes first")
    {
        CHECK(autosave.standAside());
        CHECK_FALSE(autosave.busy());
        REQUIRE(autosave.writeNow());
        for (int i = 0; i < 10'000 && ! autosave.standAside(); ++i) // it goes on by itself
            base::os::sleepForNs(1'000'000);
        CHECK_FALSE(autosave.busy());
        CHECK(autosave.writes() == 1);
    }
    SECTION("PLAY pressed after it began while stopped: it is finished, not left half made")
    {
        Autosave other(bus, {.folder = dir / "other"});
        volume(bus, 4, 4, 4);
        bus.flush();
        other.tick(0, false);
        other.tick(60'000, false);
        REQUIRE(other.busy());
        for (int i = 0; i < 10'000 && other.busy(); ++i)
        {
            other.tick(60'010, true);
            base::os::sleepForNs(1'000'000);
        }
        CHECK(other.writes() == 1);
    }
}
