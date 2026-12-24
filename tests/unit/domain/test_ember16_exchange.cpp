// One USB stick, two programs: a project that DriftOS packaged, EMBER16 edited and saved, and DriftOS opens again. What
// neither changed stays, what one changed has its newest value, and what could not be kept is said on the screen.
#include "EmberExchange.h"

#include "base/os/File.h"
#include "base/os/Process.h"
#include "domain/Packages.h"
#include "model/Project.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/store/Cbor.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <memory>

namespace fs = std::filesystem;
namespace sp = services::interop::sp16;
using ember_test::at;
using ember_test::set;
using sp::Node;
using sp::Var;

namespace
{
fs::path scratch(const char* name)
{
    const auto d = fs::temp_directory_path() / ("driftos-ember16-" + std::to_string(base::os::processId())) / name;
    fs::remove_all(d);
    fs::create_directories(d);
    return d;
}

// A small set with settings that a stock file cannot hold.
std::unique_ptr<model::Project> driftProject()
{
    auto project = model::newProject();
    project->settings.tempo = 131;
    project->settings.masterKey = 3;
    auto& scene = project->scenes[0];
    scene.tracks[0].name = "Drift";
    scene.tracks[0].insertFx[0].type = model::EffectType::StereoImager;
    scene.tracks[0].insertFx[0].params[0] = 0.75;
    scene.tracks[1].volume = 90;
    scene.tracks[1].send.postFader = true;
    scene.tracks[2].lfo.destination2 = "track.pan";
    scene.tracks[2].lfo.depth2 = 20;
    auto& pattern = scene.patterns[0];
    pattern.length = 128;
    pattern.cells[0][0].trig = model::Trig::Full;
    pattern.cells[1][5].trig = model::Trig::Full;
    pattern.cells[0][100].trig = model::Trig::Full;
    pattern.setLock({100, 0, model::LockSlot::Pitch, 3});
    pattern.loops.length[2] = 12;
    project->scenes[1].tracks[4].name = "Second";
    project->scenes[1].patterns[1].cells[4][8].trig = model::Trig::Full;
    return project;
}

struct Packaged
{
    fs::path disk;
    fs::path file;
    Node tree;
};

Packaged packaged(const char* name, const model::Project& project)
{
    const auto disk = scratch(name);
    fs::create_directories(disk / "Projects");
    const auto saved = domain::packages::savePackage(project, "Set", disk / "Projects", {});
    REQUIRE(saved);
    const auto bytes = base::os::readFile(saved->file.string());
    REQUIRE(bytes);
    auto archive = sp::readPackage(bytes.value());
    REQUIRE(archive);
    return {disk, saved->file, std::move(archive->project)};
}

// EMBER16 saved `tree` as Projects/Set.prj, beside the package it opened.
sp::PrjBundleImport openSaved(const Packaged& from, const Node& tree, const std::vector<std::byte>& sidecar)
{
    const auto prj = from.disk / "Projects" / "Set.prj";
    REQUIRE(base::os::writeFileSynced(prj.string(), sp::writeContainer(tree)));
    if (! sidecar.empty())
        REQUIRE(base::os::writeFileSynced(prj.string() + ".sp16x", sidecar));
    auto opened = sp::importPrjFile(prj, from.disk / "Opened.sixteen");
    INFO((opened ? std::string() : opened.error().message));
    REQUIRE(opened);
    INFO(opened->report.toText());
    return std::move(opened.value());
}
} // namespace

TEST_CASE("EMBER16 exchange: an edit of a stock setting leaves DriftOS's own settings alone", "[ember16][shared]")
{
    const auto project = driftProject();
    const auto from = packaged("stock-edit", *project);
    auto tree = from.tree;
    set(tree, "projectBpm", Var::ofDouble(98));
    set(at(tree, "SceneData0/TrackData1"), "volume", Var::ofInt(55));
    const auto opened = openSaved(from, tree, ember_test::sidecar(tree));
    const auto& after = *opened.project;
    const auto& scene = after.scenes[0];
    CHECK(after.settings.tempo == 98);
    CHECK(scene.tracks[1].volume == 55);
    CHECK(after.settings.masterKey == 3);
    CHECK(scene.tracks[0].name == "Drift");
    CHECK(scene.tracks[0].insertFx[0].type == model::EffectType::StereoImager);
    CHECK(scene.tracks[0].insertFx[0].params[0] == Catch::Approx(0.75));
    CHECK(scene.tracks[1].send.postFader);
    CHECK(scene.tracks[2].lfo.destination2 == "track.pan");
    CHECK(scene.patterns[0] == project->scenes[0].patterns[0]);
    CHECK(after.scenes[1].tracks[4].name == "Second");
}

TEST_CASE("EMBER16 exchange: an edit of EMBER16's own settings arrives", "[ember16][shared]")
{
    const auto project = driftProject();
    const auto from = packaged("own-edit", *project);
    auto tree = from.tree;
    set(tree, "masterKey", Var::ofString("8B"));
    set(at(tree, "SceneData0/PatternData0"), "sp16appLength", Var::ofString("0,0,0,7,0,0,0,0,0,0,0,0,0,0,0,0"));
    at(tree, "SceneData0/TrackData3/InsertFx2") = {"InsertFx2", {{"effectType", Var::ofString("LoFi")}}, {}};
    set(at(tree, "SceneData0/TrackData5/SendData"), "sp16SendMode", Var::ofString("POST"));
    const auto opened = openSaved(from, tree, ember_test::sidecar(tree));
    const auto& after = *opened.project;
    const auto& scene = after.scenes[0];
    CHECK(after.settings.masterKey == 16);
    CHECK(scene.patterns[0].loops.length[3] == 7);
    CHECK(scene.tracks[3].insertFx[2].type == model::EffectType::LoFi);
    CHECK(scene.tracks[5].send.postFader);
    CHECK(scene.patterns[0].loops.length[2] == 12); // DriftOS's own loop in the same pattern
    CHECK(scene.patterns[0].length == 128);
    CHECK(scene.tracks[0].name == "Drift");
    CHECK(scene.tracks[1].send.postFader);
}

TEST_CASE("EMBER16 exchange: a setting switched off in EMBER16 is off in DriftOS", "[ember16][shared]")
{
    // The project started in EMBER16, so its package has EMBER16's settings as well as DriftOS's.
    const auto disk = scratch("switched-off");
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}, {"masterKey", Var::ofString("8B")}}, {}};
    set(at(stock, "SceneData0/TrackData0/SendData"), "sp16SendMode", Var::ofString("POST"));
    set(at(stock, "SceneData0/TrackData1/SendData"), "sp16SendMode", Var::ofString("POST"));
    set(at(stock, "SceneData0/PatternData0"), "sp16appLength", Var::ofString("5,6,0,0,0,0,0,0,0,0,0,0,0,0,0,0"));
    auto first = sp::importPrjBytes(sp::writeContainer(stock), "Set.prj", disk / "First.sixteen", {});
    REQUIRE(first);
    first->project->scenes[0].tracks[0].name = "Drift";
    const auto saved = domain::packages::savePackage(*first->project, "Set", disk, {}, disk / "First.sixteen");
    REQUIRE(saved);
    auto archive = sp::readPackage(base::os::readFile(saved->file.string()).value());
    REQUIRE(archive);
    auto tree = archive->project;
    ember_test::remove(tree, "masterKey");
    ember_test::remove(at(tree, "SceneData0/TrackData0/SendData"), "sp16SendMode");
    ember_test::remove(at(tree, "SceneData0/PatternData0"), "sp16appLength");
    set(at(tree, "SceneData0/PatternData0"), "sp16appLength", Var::ofString("0,6,0,0,0,0,0,0,0,0,0,0,0,0,0,0"));
    const auto opened = sp::importPrjBytes(sp::writeContainer(tree), "Set.prj", disk / "Second.sixteen", {},
                                           ember_test::sidecar(tree));
    REQUIRE(opened);
    const auto& after = *opened->project;
    CHECK(after.settings.masterKey == 0);
    CHECK_FALSE(after.scenes[0].tracks[0].send.postFader);
    CHECK(after.scenes[0].tracks[1].send.postFader);
    CHECK(after.scenes[0].patterns[0].loops.length[0] == 0);
    CHECK(after.scenes[0].patterns[0].loops.length[1] == 6);
    CHECK(after.scenes[0].tracks[0].name == "Drift");
}
