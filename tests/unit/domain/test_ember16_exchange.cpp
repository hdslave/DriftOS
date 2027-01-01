// One USB stick, two programs: a project that DriftOS packaged, EMBER16 edited and saved, and DriftOS opens again. What
// neither changed stays, what one changed has its newest value, and what could not be kept is said on the screen.
#include "EmberExchange.h"

#include "base/Sha256.h"
#include "base/os/File.h"
#include "base/os/Process.h"
#include "domain/Packages.h"
#include "model/InputCodes.h"
#include "model/Project.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/PrjBundle.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/universal/sp16app/TristanSidecar.h"
#include "services/store/Bundle.h"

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

namespace
{
// A project from EMBER16 with some of each kind of its settings, and two that DriftOS does not know.
Node emberProject()
{
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}, {"projectBpm", Var::ofDouble(120)},
                                {"masterKey", Var::ofString("8B")}, {"sp16appFuture", Var::ofString("keep")}}, {}};
    auto knob = [](double v) { return Var::ofArray({Var::ofString("None"), Var::ofDouble(v)}); };
    const auto knobs = [&](double v) { return Var::ofArray({knob(v), knob(0.5), knob(0.5), knob(0.5), knob(0.5), knob(1)}); };
    auto& track = at(stock, "SceneData0/TrackData0");
    set(track, "trackMode", Var::ofString("Sample"));
    at(stock, "SceneData0/TrackData0/InsertFx0") = {"InsertFx0", {{"effectType", Var::ofString("Sp16Transient")}, {"params", knobs(0.75)}}, {}};
    at(stock, "SceneData0/TrackData0/InsertFx2") = {"InsertFx2", {{"effectType", Var::ofString("FxType_LoFi")}, {"params", knobs(0.25)}}, {}};
    at(stock, "SceneData0/TrackData1/InsertFx2") = {"InsertFx2", {{"effectType", Var::ofString("FxType_LoFi")}, {"params", knobs(0.25)}}, {}};
    set(at(stock, "SceneData0/TrackData0/SendData"), "sp16SendMode", Var::ofString("POST"));
    auto& lfo = at(stock, "SceneData0/TrackData0/LfoData");
    set(lfo, "destination2", Var::ofInt(31));
    set(lfo, "depth2", Var::ofInt(40));
    auto& pattern = at(stock, "SceneData0/PatternData0");
    set(pattern, "sp16appLength", Var::ofString("5,6,0,0,0,0,0,0,0,0,0,0,0,0,0,0"));
    set(pattern, "sp16appEuclid", Var::ofString("9,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0"));
    std::vector<std::byte> motion {std::byte {'M'}, std::byte {1}};
    for (const int id : {31, 105}) // PAN, and a knob of FX1 that has no motion here: one point each
        for (const int b : {0, id, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0})
            motion.push_back(static_cast<std::byte>(b));
    set(pattern, "sp16appMotion", Var::ofBinary(std::move(motion)));
    return stock;
}

// The package's project as EMBER16 reads it: without DriftOS's own settings.
struct EmberView
{
    Node tree;
    std::unique_ptr<model::Project> project;
};
EmberView emberView(const fs::path& package)
{
    auto archive = sp::readPackage(base::os::readFile(package.string()).value());
    REQUIRE(archive);
    auto tree = std::move(archive->project);
    ember_test::remove(tree, "driftosExtrasV1");
    auto read = sp::importTree(tree);
    REQUIRE(read);
    sp::restoreTristanInline(tree, *read->project);
    return {std::move(tree), std::move(read->project)};
}
} // namespace

TEST_CASE("EMBER16 exchange: a package has what DriftOS changed in EMBER16's settings", "[ember16][shared]")
{
    const auto disk = scratch("updated");
    const auto bundle = disk / "First.sixteen";
    const auto stock = emberProject();
    auto first = sp::importPrjBytes(sp::writeContainer(stock), "Set.prj", bundle, {});
    REQUIRE(first);
    auto& project = *first->project;
    auto& scene = project.scenes[0];
    REQUIRE(scene.tracks[0].insertFx[0].type == model::EffectType::Transient);
    REQUIRE(scene.tracks[0].insertFx[2].type == model::EffectType::LoFi);
    REQUIRE(scene.tracks[0].motion.size() == 1);

    // Saved as it is, nothing of EMBER16's changes.
    const auto same = domain::packages::savePackage(project, "Same", disk, {}, bundle);
    REQUIRE(same);
    const auto kept = emberView(same->file);
    for (const auto* key : {"sp16appLength", "sp16appEuclid", "sp16appMotion"})
    {
        INFO(key);
        REQUIRE(kept.tree.children[0].type == "SceneData0");
        const auto& before = stock.children[0].children;
        const auto pattern = std::ranges::find(before, "PatternData0", &Node::type);
        auto tree = kept.tree;
        const auto* value = at(tree, "SceneData0/PatternData0").prop(key);
        REQUIRE(value != nullptr);
        CHECK(sp::encodeVar(*value) == sp::encodeVar(*pattern->prop(key)));
    }

    project.settings.masterKey = 3;
    scene.tracks[0].insertFx[0].params[0] = 0.25;          // another value of EMBER16's own effect
    scene.tracks[0].insertFx[2] = {};                       // FX3 off
    scene.tracks[1].insertFx[2].type = model::EffectType::MultiModeFilter;
    scene.tracks[1].insertFx[2].type1 = 1;
    scene.tracks[0].send.postFader = false;
    scene.tracks[0].lfo.destination2 = "track.volume";
    scene.tracks[0].lfo.depth2 = -10;
    scene.patterns[0].loops.length[1] = 9;
    REQUIRE(scene.tracks[0].motion[0].points.size() == 1);
    scene.tracks[0].motion[0].points[0].value = 12;
    const auto saved = domain::packages::savePackage(project, "Set", disk, {}, bundle);
    REQUIRE(saved);
    CHECK(saved->foreignLost == 0);
    auto after = emberView(saved->file);
    const auto& there = after.project->scenes[0];
    CHECK(after.project->settings.masterKey == 3);
    CHECK(there.tracks[0].insertFx[0].type == model::EffectType::Transient);
    CHECK(there.tracks[0].insertFx[0].params == scene.tracks[0].insertFx[0].params);
    CHECK(there.tracks[0].insertFx[2].type == model::EffectType::Off);
    CHECK(there.tracks[1].insertFx[2].type == model::EffectType::MultiModeFilter);
    CHECK(there.tracks[1].insertFx[2].type1 == 1);
    CHECK_FALSE(there.tracks[0].send.postFader);
    CHECK(there.tracks[0].lfo.destination2 == "track.volume");
    CHECK(there.tracks[0].lfo.depth2 == -10);
    CHECK(there.patterns[0].loops.length[0] == 5);
    CHECK(there.patterns[0].loops.length[1] == 9);
    REQUIRE(there.tracks[0].motion.size() == 1);
    CHECK(there.tracks[0].motion[0].points[0].value == Catch::Approx(12));
    // What DriftOS does not know stays: a property, and the motion of the FX1 knob (15 bytes at the end).
    REQUIRE(after.tree.prop("sp16appFuture"));
    CHECK(after.tree.prop("sp16appFuture")->s == "keep");
    const auto& pattern = at(after.tree, "SceneData0/PatternData0");
    REQUIRE(pattern.prop("sp16appEuclid"));
    CHECK(pattern.prop("sp16appEuclid")->s == "9,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0");
    REQUIRE(pattern.prop("sp16appMotion"));
    CHECK(pattern.prop("sp16appMotion")->bin.size() == 32);
    CHECK(pattern.prop("sp16appMotion")->bin[18] == std::byte {105});
}

TEST_CASE("EMBER16 exchange: an effect that EMBER16 does not have is counted, and its old one is gone", "[ember16][shared]")
{
    const auto disk = scratch("no-place");
    const auto bundle = disk / "First.sixteen";
    auto first = sp::importPrjBytes(sp::writeContainer(emberProject()), "Set.prj", bundle, {});
    REQUIRE(first);
    first->project->scenes[0].tracks[0].insertFx[2] = {};
    first->project->scenes[0].tracks[0].insertFx[2].type = model::EffectType::StereoImager;
    const auto saved = domain::packages::savePackage(*first->project, "Set", disk, {}, bundle);
    REQUIRE(saved);
    CHECK(saved->lost >= 1);
    CHECK(saved->foreignLost == 1);
    CHECK(emberView(saved->file).project->scenes[0].tracks[0].insertFx[2].type == model::EffectType::Off);
    // DriftOS itself has it.
    const auto reopened = sp::openPackageFile(saved->file, disk, disk / "Again.sixteen");
    REQUIRE(reopened);
    CHECK(reopened->project->scenes[0].tracks[0].insertFx[2].type == model::EffectType::StereoImager);
}

TEST_CASE("EMBER16 exchange: the bars after four that DriftOS changed are in the package", "[ember16][shared]")
{
    // A pattern of 192 steps in EMBER16 with a step at 69 (track 3) and at 149 (track 1), which is past what DriftOS plays.
    const auto disk = scratch("later-bars");
    const auto bundle = disk / "First.sixteen";
    std::vector<std::byte> raw;
    for (int track = 0; track < base::kTracks; ++track)
        for (int half = 0; half < 2; ++half)
        {
            std::vector<sp::StepRecord> part(1024, sp::StepRecord::emptyRecord());
            if ((track == 2 && half == 0) || (track == 0 && half == 1))
            {
                auto& record = part[half == 0 ? 4u : 20u];
                record.trigger = track;
                record.value2 = half == 0 ? 68 : 148;
            }
            const auto bytes = sp::encodeStepsRaw(part);
            raw.insert(raw.end(), bytes.begin(), bytes.begin() + std::ptrdiff_t {64} * 152);
        }
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {}};
    auto& pattern = at(stock, "SceneData0/PatternData0");
    set(pattern, "Length", Var::ofInt(64));
    set(pattern, "Steps", Var::ofBinary(sp::emptySteps()));
    set(pattern, "sp16appPatternLength", Var::ofInt(192));
    set(pattern, "sp16appSteps", Var::ofBinary(sp::deflateZlib(raw, 6)));
    auto first = sp::importPrjBytes(sp::writeContainer(stock), "Set.prj", bundle, {});
    REQUIRE(first);
    auto& mine = first->project->scenes[0].patterns[0];
    REQUIRE(mine.length == 128);
    REQUIRE_FALSE(mine.cells[2][68].empty());

    const auto stepsIn = [&](const fs::path& file) {
        auto tree = emberView(file).tree;
        const auto& there = at(tree, "SceneData0/PatternData0");
        REQUIRE(there.prop("sp16appSteps"));
        return std::pair {there.prop("sp16appSteps")->bin,
                          there.prop("sp16appPatternLength") ? there.prop("sp16appPatternLength")->i : 0};
    };
    first->project->settings.tempo = 99;
    const auto same = domain::packages::savePackage(*first->project, "Same", disk, {}, bundle);
    REQUIRE(same);
    CHECK(stepsIn(same->file) == std::pair {sp::deflateZlib(raw, 6), decltype(Var::i) {192}}); // all three quarters of it

    mine.cells[2][68] = {};
    mine.cells[5][127].trig = model::Trig::Full;
    mine.setLock({127, 5, model::LockSlot::Pitch, -5});
    const auto saved = domain::packages::savePackage(*first->project, "Set", disk, {}, bundle);
    REQUIRE(saved);
    const auto [bytes, length] = stepsIn(saved->file);
    CHECK(length == 192);
    const auto after = sp::inflateZlib(bytes, raw.size());
    REQUIRE(after);
    REQUIRE(after->size() == raw.size());
    const auto record = [&](int track, int step) {
        const auto offset = static_cast<std::size_t>(track * 128 + step - 64) * sp::kRecordBytes;
        return sp::decodeRecord(std::span(after.value()).subspan(offset).first<sp::kRecordBytes>());
    };
    CHECK_FALSE(record(2, 68).programmed());
    CHECK(record(5, 127).trigger == 5);
    CHECK(record(5, 127).value2 == 127);
    CHECK(record(5, 127).slots[0].value22 == -500);
    CHECK(record(0, 148).trigger == 0); // DriftOS cannot show this one, and leaves it
    CHECK(emberView(saved->file).project->scenes[0].patterns[0] == mine);

    // Shortened to two bars.
    mine.length = 32;
    const auto shorter = domain::packages::savePackage(*first->project, "Short", disk, {}, bundle);
    REQUIRE(shorter);
    CHECK(stepsIn(shorter->file).second == 0);
    CHECK(emberView(shorter->file).project->scenes[0].patterns[0].length == 32);
}

TEST_CASE("EMBER16 exchange: DriftOS's settings come back from EMBER16's sidecar", "[ember16][shared]")
{
    // EMBER16 saved the project, then stock firmware did: the project has lost every extra, the sidecar has them.
    const auto project = driftProject();
    const auto from = packaged("in-sidecar", *project);
    const auto sidecar = ember_test::sidecar(from.tree);
    auto tree = from.tree;
    ember_test::stripForStock(tree);
    fs::remove(from.file); // only the sidecar can give them back
    const auto opened = openSaved(from, tree, sidecar);
    CHECK(opened.project->settings.masterKey == 3);
    CHECK(opened.project->scenes[0].tracks[0].name == "Drift");
    CHECK(opened.project->scenes[0].tracks[1].send.postFader);
    CHECK(opened.project->scenes[0].patterns[0] == project->scenes[0].patterns[0]);
    CHECK(opened.report.notices().empty());

    // With an edit in between, the edit counts and the rest still comes back.
    set(tree, "projectBpm", Var::ofDouble(98));
    set(at(tree, "SceneData0/TrackData1"), "volume", Var::ofInt(55));
    fs::remove_all(from.disk / "Opened.sixteen");
    const auto edited = openSaved(from, tree, sidecar);
    CHECK(edited.project->settings.tempo == 98);
    CHECK(edited.project->scenes[0].tracks[1].volume == 55);
    CHECK(edited.project->scenes[0].tracks[0].name == "Drift");
    CHECK(edited.project->scenes[0].patterns[0] == project->scenes[0].patterns[0]);
}

TEST_CASE("EMBER16 exchange: an EXTERNAL MIDI track is AS-1 there only on the AS-1 preset with AUDIO IN on", "[ember16][external-midi]")
{
    using enum model::TrackType;
    namespace in = model::input;
    const struct
    {
        model::TrackType type;
        std::string_view preset;
        int audio;
        int midimode; // what EMBER16 reads: 0 MIDI, 1 TORAIZ AS-1
    } cases[] {
        {Midi, "", in::kSynthInputOff, 0},
        {As1, "Maker/Device", in::kSynthInputOff, 0},
        {As1, "Maker/Device", in::kSynthInputIn2, 0},
        {As1, model::kGenericSynthPreset, in::kSynthInputStereo, 0}, // plays chords there too
        {As1, model::kAs1SynthPreset, in::kSynthInputOff, 0},
        {As1, "", in::kSynthInputOff, 1}, // the TORAIZ AS-1 as stock made it
        {As1, model::kAs1SynthPreset, in::kSynthInputIn1, 1},
    };
    constexpr std::size_t kFirst = 8;
    const auto project = driftProject();
    auto& tracks = project->scenes[0].tracks;
    for (std::size_t i = 0; i < std::size(cases); ++i)
    {
        auto& t = tracks[kFirst + i];
        t.type = cases[i].type;
        t.midi.synthPreset = cases[i].preset;
        t.synthInput = cases[i].audio;
        t.midi.notes = {50, 4, 7};
        project->scenes[0].patterns[0].cells[kFirst + i][3].trig = model::Trig::Full;
    }
    const auto from = packaged("external-midi", *project);
    auto tree = from.tree;
    const auto mode = [&](std::size_t track) -> Node& {
        return at(tree, "SceneData0/TrackData" + std::to_string(track) + "/MidiTrackData/MidiModeData");
    };
    for (std::size_t i = 0; i < std::size(cases); ++i)
    {
        INFO("track " << kFirst + i + 1);
        const auto* read = mode(kFirst + i).prop("midimode");
        REQUIRE(read != nullptr);
        CHECK(read->i == cases[i].midimode);
    }
    const auto same = [&](const model::Project& after, std::size_t i) {
        INFO("track " << kFirst + i + 1);
        const auto &back = after.scenes[0].tracks[kFirst + i], &was = tracks[kFirst + i];
        CHECK(back.type == was.type);
        CHECK(back.usesAs1() == was.usesAs1());
        if (! was.usesAs1())
            CHECK(back.midi.synthPreset == was.midi.synthPreset);
        CHECK(back.synthInput == was.synthInput);
        CHECK(back.midi.notes == was.midi.notes);
        CHECK(after.scenes[0].patterns[0].cells[kFirst + i] == project->scenes[0].patterns[0].cells[kFirst + i]);
    };

    // An edit of something else leaves the tracks as DriftOS had them, also when only the sidecar kept its settings.
    set(tree, "projectBpm", Var::ofDouble(98));
    set(at(tree, "SceneData0/TrackData9"), "volume", Var::ofInt(55));
    {
        const auto opened = openSaved(from, tree, ember_test::sidecar(tree));
        CHECK(opened.project->settings.tempo == 98);
        CHECK(opened.project->scenes[0].tracks[9].volume == 55);
        for (std::size_t i = 0; i < std::size(cases); ++i)
            same(*opened.project, i);
    }
    {
        auto bare = tree;
        ember_test::stripForStock(bare);
        fs::remove_all(from.disk / "Opened.sixteen");
        const auto opened = openSaved(from, bare, ember_test::sidecar(tree));
        for (std::size_t i = 0; i < std::size(cases); ++i)
            same(*opened.project, i);
    }

    // Another type picked in EMBER16 is an edit: it counts, and the preset and AUDIO IN of the old one go.
    set(mode(kFirst + 1), "midimode", Var::ofInt(1));
    set(mode(kFirst + 6), "midimode", Var::ofInt(0));
    fs::remove_all(from.disk / "Opened.sixteen");
    const auto opened = openSaved(from, tree, ember_test::sidecar(tree));
    const auto& now = opened.project->scenes[0].tracks;
    CHECK(now[kFirst + 1].usesAs1());
    CHECK(now[kFirst + 1].synthInput == in::kSynthInputOff);
    CHECK(now[kFirst + 6].type == Midi);
    CHECK(now[kFirst + 6].synthInput == in::kSynthInputOff);
    for (const std::size_t i : {0u, 2u, 3u, 4u, 5u})
        same(*opened.project, i);
}

TEST_CASE("EMBER16 exchange: a package of an earlier release is matched with the project beside it", "[ember16][shared]")
{
    const auto project = driftProject();
    const auto from = packaged("earlier", *project);
    auto archive = sp::readPackage(base::os::readFile(from.file.string()).value());
    REQUIRE(archive);
    const auto blob = sp::makeProjectSidecar(*project, archive->project); // without a copy of the stock project
    REQUIRE(blob);
    REQUIRE_FALSE(sp::hasPackagedTree(blob.value()));
    set(archive->project, "driftosExtrasV1", Var::ofBinary(blob.value()));
    archive->projectSidecar = blob.value();
    REQUIRE(base::os::writeFileSynced(from.file.string(), sp::writePackage(archive.value()).value()));
    auto tree = archive->project;
    set(tree, "projectBpm", Var::ofDouble(98));
    const auto opened = openSaved(from, tree, ember_test::sidecar(tree));
    CHECK(opened.project->settings.tempo == 98);
    CHECK(opened.project->scenes[0].tracks[0].name == "Drift");
    CHECK(opened.project->scenes[0].patterns[0] == project->scenes[0].patterns[0]);
    CHECK(opened.report.notices().empty());
}

namespace
{
// JUCE's text of a memory block, for the three bytes 1, 2, 3.
constexpr auto kSmallState = "3.AHv.";
std::string blockText(std::initializer_list<int> bytes)
{
    constexpr std::string_view digits = ".ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+";
    std::vector<bool> bits;
    for (const int b : bytes)
        for (int i = 0; i < 8; ++i)
            bits.push_back((b >> i & 1) != 0);
    auto out = std::to_string(bytes.size()) + ".";
    for (std::size_t i = 0; i < bits.size(); i += 6)
    {
        std::size_t digit = 0;
        for (std::size_t k = 0; k < 6 && i + k < bits.size(); ++k)
            digit |= static_cast<std::size_t>(bits[i + k]) << k;
        out += digits[digit];
    }
    return out;
}

Node pluginProject(const std::string& state)
{
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}, {"projectBpm", Var::ofDouble(120)}}, {}};
    auto& track = at(stock, "SceneData0/TrackData2");
    set(track, "trackMode", Var::ofString("Sample"));
    set(track, "sp16xPlugin", Var::ofString("org.test.synth"));
    set(track, "sp16xPluginFile", Var::ofString("Synth.clap"));
    set(track, "sp16xPluginName", Var::ofString("Synth"));
    set(track, "sp16xPluginState", Var::ofString(state));
    auto notes = model::newProject();
    notes->scenes[0].patterns[0].cells[2][4].trig = model::Trig::Full;
    notes->scenes[0].patterns[0].setLock({4, 2, model::LockSlot::Pitch, 7});
    auto exported = sp::exportTree(*notes, nullptr);
    REQUIRE(exported);
    at(stock, "SceneData0/PatternData0") = at(exported->tree, "SceneData0/PatternData0");
    return stock;
}

std::vector<std::byte> stateFile(const fs::path& bundle, const model::PluginInstrument& plugin)
{
    REQUIRE(plugin.state.starts_with("sha256:"));
    auto bytes = base::os::readFile((bundle / "plugins" / (plugin.state.substr(7) + ".clapstate")).string());
    REQUIRE(bytes);
    return std::move(bytes.value());
}
} // namespace

TEST_CASE("EMBER16 exchange: a PLUGIN track keeps its plug-in, sound and notes both ways", "[ember16][shared]")
{
    REQUIRE(blockText({1, 2, 3}) == kSmallState);
    const auto disk = scratch("plugin");
    const auto bundle = disk / "First.sixteen";
    const auto stock = pluginProject(blockText({1, 2, 3, 250, 0, 9}));
    auto first = sp::importPrjBytes(sp::writeContainer(stock), "Set.prj", bundle, {});
    REQUIRE(first);
    auto& project = *first->project;
    auto& track = project.scenes[0].tracks[2];
    REQUIRE(track.type == model::TrackType::Plugin);
    CHECK(track.plugin.id == "org.test.synth");
    CHECK(track.plugin.name == "Synth");
    CHECK(track.midi.notes[0] == 60);
    REQUIRE(project.scenes[0].patterns[0].lock(4, 2, model::LockSlot::Pitch) != nullptr);
    CHECK(project.scenes[0].patterns[0].lock(4, 2, model::LockSlot::Pitch)->value == Catch::Approx(7));
    const auto bytesOf = [](std::initializer_list<int> values) {
        std::vector<std::byte> out;
        for (const int v : values)
            out.push_back(static_cast<std::byte>(v));
        return out;
    };
    CHECK(stateFile(bundle, track.plugin) == bytesOf({1, 2, 3, 250, 0, 9}));
    CHECK(first->report.notices().empty());

    // Unchanged, the package has all of it.
    project.scenes[0].tracks[0].name = "Drift";
    auto saved = domain::packages::savePackage(project, "Set", disk, {}, bundle);
    REQUIRE(saved);
    CHECK(saved->foreignLost == 0);
    auto there = emberView(saved->file).tree;
    const auto* node = &at(there, "SceneData0/TrackData2");
    REQUIRE(node->prop("sp16xPluginState"));
    CHECK(node->prop("sp16xPluginState")->s == blockText({1, 2, 3, 250, 0, 9}));
    CHECK(node->prop("trackMode")->s == "Sample");
    const auto second = disk / "Second.sixteen";
    const auto reopened = sp::openPackageFile(saved->file, disk, second);
    REQUIRE(reopened);
    CHECK(reopened->project->scenes[0].tracks[2].plugin == track.plugin);
    CHECK(reopened->project->scenes[0].tracks[0].name == "Drift");
    CHECK(stateFile(second, reopened->project->scenes[0].tracks[2].plugin) == bytesOf({1, 2, 3, 250, 0, 9}));

    // EMBER16 changes a note and the sound of the package.
    auto edited = sp::readPackage(base::os::readFile(saved->file.string()).value()).value().project;
    set(at(edited, "SceneData0/TrackData2"), "sp16xPluginState", Var::ofString(blockText({4, 5})));
    set(at(edited, "SceneData0/TrackData1"), "volume", Var::ofInt(55));
    const auto third = sp::importPrjBytes(sp::writeContainer(edited), "Set.prj", disk / "Third.sixteen", {}, ember_test::sidecar(edited));
    REQUIRE(third);
    CHECK(stateFile(disk / "Third.sixteen", third->project->scenes[0].tracks[2].plugin) == bytesOf({4, 5}));
    CHECK(third->project->scenes[0].tracks[1].volume == 55);
    CHECK(third->project->scenes[0].tracks[0].name == "Drift");

    // DriftOS has another sound: the package gets it.
    const auto fresh = bytesOf({7, 7, 7, 7});
    track.plugin.state = base::Sha256::contentId(fresh);
    REQUIRE(base::os::writeFileSynced((bundle / "plugins" / (track.plugin.state.substr(7) + ".clapstate")).string(), fresh));
    saved = domain::packages::savePackage(project, "Set", disk, {}, bundle);
    REQUIRE(saved);
    there = emberView(saved->file).tree;
    CHECK(at(there, "SceneData0/TrackData2").prop("sp16xPluginState")->s == blockText({7, 7, 7, 7}));

    // Another plug-in: EMBER16 must not play the old one.
    track.plugin = {};
    track.plugin.id = "org.test.other";
    track.plugin.name = "Other";
    saved = domain::packages::savePackage(project, "Set", disk, {}, bundle);
    REQUIRE(saved);
    CHECK(saved->foreignLost == 0);
    there = emberView(saved->file).tree;
    CHECK(at(there, "SceneData0/TrackData2").prop("sp16xPlugin")->s == "org.test.other");
    CHECK(at(there, "SceneData0/TrackData2").prop("sp16xPluginFile") == nullptr);
    CHECK(at(there, "SceneData0/TrackData2").prop("sp16xPluginState") == nullptr);
    track.type = model::TrackType::Sample;
    saved = domain::packages::savePackage(project, "Set", disk, {}, bundle);
    REQUIRE(saved);
    there = emberView(saved->file).tree;
    CHECK(at(there, "SceneData0/TrackData2").prop("sp16xPlugin") == nullptr);
}

TEST_CASE("EMBER16 exchange: a plug-in's state that cannot be read is said, and the project opens", "[ember16][shared]")
{
    const auto disk = scratch("plugin-damaged");
    for (const std::string state : {"99999999999.A", "3.AH", "no", "3.A!v."})
    {
        INFO(state);
        const auto opened = sp::importPrjBytes(sp::writeContainer(pluginProject(state)), "Set.prj", disk / "Set.sixteen", {});
        REQUIRE(opened);
        CHECK(opened->project->scenes[0].tracks[2].type == model::TrackType::Plugin);
        CHECK(opened->project->scenes[0].tracks[2].plugin.state.empty());
        CHECK(opened->report.notices().size() == 1);
    }
}

TEST_CASE("EMBER16 exchange: a project imported by an earlier version is read again", "[ember16][shared]")
{
    const auto disk = scratch("refreshed");
    const auto bundle = disk / "Set.sixteen";
    REQUIRE(sp::importPrjBytes(sp::writeContainer(pluginProject(blockText({1, 2}))), "Set.prj", bundle, {}));
    // As the version before left it: a silent SAMPLE track.
    auto opened = services::store::openBundle(bundle);
    REQUIRE(opened);
    auto& old = *opened->project;
    old.origin.importer = sp::kEmberSequenceImporterVersion - 1;
    old.scenes[0].tracks[2].type = model::TrackType::Sample;
    old.scenes[0].tracks[2].plugin = {};
    const auto state = sp::projectState(old);
    services::store::SaveOptions options;
    options.extraFiles.emplace_back(std::string(sp::kImportStateFile), [&] {
        std::vector<std::byte> out;
        for (const char c : state)
            out.push_back(static_cast<std::byte>(c));
        return out;
    }());
    fs::remove_all(bundle / "plugins");
    REQUIRE(services::store::saveBundle(old, bundle, options));
    opened = services::store::openBundle(bundle);
    REQUIRE(opened);
    const auto refreshed = sp::refreshImport(opened.value(), bundle, {});
    REQUIRE(refreshed);
    CHECK(refreshed->what == sp::Refresh::Reimported);
    CHECK(opened->project->scenes[0].tracks[2].type == model::TrackType::Plugin);
    CHECK(stateFile(bundle, opened->project->scenes[0].tracks[2].plugin).size() == 2);
}

TEST_CASE("EMBER16 exchange: settings that cannot be matched are said on the screen", "[ember16][shared]")
{
    // A package from a release that did not keep a copy of the stock project, edited, and no package beside it.
    const auto project = driftProject();
    const auto from = packaged("unmatched", *project);
    auto tree = from.tree;
    const auto blob = sp::makeProjectSidecar(*project, tree);
    REQUIRE(blob);
    set(tree, "driftosExtrasV1", Var::ofBinary(blob.value()));
    set(tree, "projectBpm", Var::ofDouble(98));
    fs::remove(from.file);
    const auto opened = openSaved(from, tree, {});
    CHECK(opened.project->settings.tempo == 98);
    CHECK(opened.report.count(sp::Severity::Lost) >= 1);
    CHECK_FALSE(opened.report.notices().empty());
}

TEST_CASE("EMBER16 exchange: a renamed plug-in keeps its state on export", "[ember16][plugin-ids]")
{
    const auto disk = scratch("renamed");
    const auto bundle = disk / "First.sixteen";
    const auto state = blockText({11, 0, 42});
    auto stock = pluginProject(state);
    auto& original = at(stock, "SceneData0/TrackData2");
    set(original, "sp16xPlugin", Var::ofString("com.hdslave.riptide"));
    set(original, "sp16xPluginName", Var::ofString("Riptide"));
    set(original, "sp16xPluginFile", Var::ofString("Riptide.clap"));
    auto first = sp::importPrjBytes(sp::writeContainer(stock), "Set.prj", bundle, {});
    REQUIRE(first);
    CHECK(first->project->scenes[0].tracks[2].plugin.id == "com.hdslave.mist");
    auto saved = domain::packages::savePackage(*first->project, "Set", disk, {}, bundle);
    REQUIRE(saved);
    CHECK(saved->foreignLost == 0);
    auto there = emberView(saved->file).tree;
    const auto& track = at(there, "SceneData0/TrackData2");
    REQUIRE(track.prop("sp16xPluginState"));
    CHECK(track.prop("sp16xPluginState")->s == state);
    CHECK(track.prop("sp16xPlugin")->s == "com.hdslave.mist");
    CHECK(track.prop("sp16xPluginName")->s == "Mist");
    CHECK(track.prop("sp16xPluginFile")->s == "Mist.clap");
}
