// A stock project imported into a native bundle: source/original.prj, the report and the import state beside the
// chunks; the re-import of an unedited project imported by an older importer, and the cases that keep the project.
#include "base/Sha256.h"
#include "base/os/File.h"
#include "services/interop/sp16/PrjBundle.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/store/Cbor.h"

#include "InteropFixtures.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

using namespace services::interop::sp16;
namespace store = services::store;

namespace
{
std::string textOf(const fs::path& f)
{
    auto b = base::os::readFile(f.string());
    REQUIRE(b);
    return {reinterpret_cast<const char*>(b.value().data()), b.value().size()};
}

// What an older importer left: the same bundle with origin.importer 2 and its state.
void ageImport(const fs::path& bundle)
{
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    auto& p = *opened.value().project;
    p.origin.importer = kImporterVersion - 1;
    p.scenes[3].name = "OLD IMPORT"; // what the older importer got wrong
    store::SaveOptions so;
    const auto state = projectState(p);
    const auto b = std::as_bytes(std::span(state.data(), state.size()));
    so.extraFiles.emplace_back(std::string(kImportStateFile), std::vector<std::byte>(b.begin(), b.end()));
    REQUIRE(store::saveBundle(p, bundle, so));
}

PrjBundleOptions optionsFor(const interop_test::Generated& g)
{
    PrjBundleOptions o;
    o.disk.diskRoot = g.diskRoot;
    return o;
}
} // namespace

TEST_CASE("prj bundle: the import writes the original, the report and the state; it opens as imported",
          "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    const auto bundle = interop_test::runDir() / "full-import.sixteen";
    auto im = importPrjFile(g.prj, bundle, optionsFor(g));
    REQUIRE(im);
    const auto& p = *im.value().project;
    const auto bytes = interop_test::bytesOf(g.prj);
    CHECK(p.origin.format == "sp16-prj");
    CHECK(p.origin.file == g.prj.filename().string());
    CHECK(p.origin.contentId == base::Sha256::contentId(bytes));
    CHECK(p.origin.importer == kImporterVersion);
    CHECK(interop_test::bytesOf(bundle / kOriginalPrjFile) == bytes);
    const auto json = textOf(bundle / kImportReportFile);
    CHECK(json.starts_with("{\n  \"direction\": \"import\""));
    CHECK(json == im.value().report.toJson());
    CHECK(im.value().report.counts.samples > 0);
    CHECK(textOf(bundle / kImportStateFile) == projectState(p));

    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    CHECK(*opened.value().project == p);
    auto r = refreshImport(opened.value(), bundle, optionsFor(g));
    REQUIRE(r);
    CHECK(r.value().what == Refresh::Current);

    CHECK_FALSE(importPrjFile(interop_test::runDir() / "nowhere.prj", bundle));
}

TEST_CASE("prj bundle: Phrygian MIDI scale and velocity OFF survive reopening across patterns", "[services][interop]")
{
    INTEROP_FIXTURE(g, "midi-phrygian");
    const auto bundle = interop_test::runDir() / "midi-phrygian.sixteen";
    auto im = importPrjFile(g.prj, bundle, optionsFor(g));
    REQUIRE(im);
    INFO(im.value().report.toText());
    CHECK(im.value().report.counts.droppedLocks == 0);
    CHECK(im.value().report.count(Severity::Lost) == 0);
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    CHECK(*opened.value().project == *im.value().project);
    const auto& scene = opened.value().project->scenes[0];
    const auto& t = scene.tracks[0];
    CHECK(t.type == model::TrackType::Midi);
    CHECK(t.padScale.type == 0);
    CHECK(t.midiScale.type == 3);
    CHECK(t.midiScale.rootNote == 53);
    CHECK(t.midi.velocity == 100);
    for (int i = 0; i < 3; ++i)
        for (int step : {0, 16})
        {
            CAPTURE(i, step);
            const auto& pattern = scene.patterns[static_cast<std::size_t>(i)];
            const auto* note = pattern.lock(step, 0, model::LockSlot::MidiNote);
            const auto* velocity = pattern.lock(step, 0, model::LockSlot::MidiVelocity);
            REQUIRE(note);
            REQUIRE(velocity);
            CHECK(note->value == (i < 2 ? 53 + i : (step == 0 ? 89 : 101)));
            CHECK(velocity->value == (i < 2 ? 100 : 0));
        }
}

TEST_CASE("prj bundle: an unedited project of an older importer is imported again; its samples stay",
          "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    const auto bundle = interop_test::runDir() / "full-refresh.sixteen";
    auto first = importPrjFile(g.prj, bundle, optionsFor(g));
    REQUIRE(first);
    ageImport(bundle);

    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    CHECK(opened.value().project->scenes[3].name == "OLD IMPORT");
    // The disk is gone: the pool entries of the first import are what the samples resolve to.
    auto r = refreshImport(opened.value(), bundle, {});
    REQUIRE(r);
    CHECK(r.value().what == Refresh::Reimported);
    const auto& p = *opened.value().project;
    CHECK(p == *first.value().project);
    CHECK(r.value().report.counts.samplesMissing == first.value().report.counts.samplesMissing);
    CHECK(textOf(bundle / kImportStateFile) == projectState(p));
    CHECK(textOf(bundle / kImportReportFile) == r.value().report.toJson());

    auto again = store::openBundle(bundle);
    REQUIRE(again);
    CHECK(*again.value().project == p);
    CHECK(refreshImport(again.value(), bundle, {}).value().what == Refresh::Current);
}

TEST_CASE("prj bundle: edited, read-only, made here or without its original: not re-imported",
          "[services][interop]")
{
    INTEROP_FIXTURE(g, "midi");
    const auto bundle = interop_test::runDir() / "midi-keep.sixteen";
    REQUIRE(importPrjFile(g.prj, bundle, optionsFor(g)));
    ageImport(bundle);

    {
        auto opened = store::openBundle(bundle);
        REQUIRE(opened);
        opened.value().readOnly = true;
        CHECK(refreshImport(opened.value(), bundle).value().what == Refresh::ReadOnly);
    }
    {
        auto opened = store::openBundle(bundle);
        REQUIRE(opened);
        opened.value().project->settings.tempo += 1.0; // an edit, saved
        REQUIRE(store::saveBundle(*opened.value().project, bundle));
        auto edited = store::openBundle(bundle);
        REQUIRE(edited);
        const auto before = *edited.value().project;
        CHECK(refreshImport(edited.value(), bundle).value().what == Refresh::Edited);
        CHECK(*edited.value().project == before);
    }
    {
        ageImport(bundle);
        std::filesystem::remove(bundle / kOriginalPrjFile);
        auto opened = store::openBundle(bundle);
        REQUIRE(opened);
        CHECK(refreshImport(opened.value(), bundle).value().what == Refresh::NoOriginal);
        CHECK(opened.value().project->scenes[3].name == "OLD IMPORT");
    }
    {
        const auto made = interop_test::runDir() / "made-here.sixteen";
        REQUIRE(store::saveBundle(*model::newProject(), made));
        auto opened = store::openBundle(made);
        REQUIRE(opened);
        CHECK(refreshImport(opened.value(), made).value().what == Refresh::NotImported);
    }
}


TEST_CASE("prj bundle: sidecars from before LOOP set the velocity default still match sparse stock tracks",
          "[shared][sp16x][velocity]")
{
    const Node loop {"PlaybackData", {{"bLoop", Var::ofBool(true)}}, {}};
    const Node on {"AmpEnvelopeData", {{"bVelocityEffective", Var::ofBool(true)}}, {}};
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {{"SceneData0", {}, {{"TrackData0", {}, {loop}}}}}};
    auto explicitOn = stock;
    explicitOn.children.front().children.front().children.push_back(on);
    auto p = model::newProject();
    p->scenes[0].tracks[0].name = "KEEP";
    // Earlier builds hashed a missing switch exactly like an explicit ON.
    auto bytes = makeProjectSidecar(*p, explicitOn);
    REQUIRE(bytes);
    auto old = store::cbor::decode(bytes.value());
    REQUIRE(old);
    std::erase_if(old->map(), [](const auto& field) { return field.first.asText() == "loopVelocity"; });
    auto restored = importTree(stock);
    REQUIRE(restored);
    REQUIRE(restoreProjectSidecar(store::cbor::encode(old.value()), stock, *restored->project));
    CHECK(restored->project->scenes[0].tracks[0].name == "KEEP");
    CHECK_FALSE(restored->project->scenes[0].tracks[0].ampEnv.velocitySensitive);

    // Removing an explicit ON from a newly saved loop changes its playback and must invalidate its hash.
    auto changed = importTree(stock);
    REQUIRE(changed);
    CHECK_FALSE(restoreProjectSidecar(bytes.value(), stock, *changed->project));
    CHECK(changed->project->scenes[0].tracks[0].name.empty());

    // Builds after the default changed also wrote unmarked sidecars, with the switch OFF for a loop.
    auto recent = makeProjectSidecar(*p, stock);
    REQUIRE(recent);
    auto unmarked = store::cbor::decode(recent.value());
    REQUIRE(unmarked);
    std::erase_if(unmarked->map(), [](const auto& field) { return field.first.asText() == "loopVelocity"; });
    REQUIRE(restoreProjectSidecar(store::cbor::encode(unmarked.value()), stock, *changed->project));
    CHECK(changed->project->scenes[0].tracks[0].name == "KEEP");
    CHECK_FALSE(changed->project->scenes[0].tracks[0].ampEnv.velocitySensitive);
}

TEST_CASE("prj bundle: a stock swing edit invalidates modern sidecars", "[shared][sp16x]")
{
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {}};
    auto source = model::newProject();
    source->settings.masterKey = 9;
    auto bytes = makeProjectSidecar(*source, stock);
    REQUIRE(bytes);
    stock.props.emplace_back("swingRate", Var::ofDouble(63));
    auto changed = importTree(stock);
    REQUIRE(changed);
    REQUIRE(changed->project->settings.swing == 63);
    CHECK_FALSE(restoreProjectSidecar(bytes.value(), stock, *changed->project));
    CHECK(changed->project->settings.masterKey == 0);
    auto unmarked = store::cbor::decode(bytes.value());
    REQUIRE(unmarked);
    std::erase_if(unmarked->map(), [](const auto& field) { return field.first.asText() == "loopVelocity"; });
    CHECK_FALSE(restoreProjectSidecar(store::cbor::encode(unmarked.value()), stock, *changed->project));

    // The first MIDI mixer writer already used the corrected swing, before Plate Reverb and stock offsets.
    std::erase_if(unmarked->map(), [](const auto& field) {
        const auto key = field.first.asText();
        return key != "format" && key != "stock" && key != "extras" && key != "midiMixer" &&
               key != "envelopeAndPressure" && key != "stockEnvelopeTiming";
    });
    CHECK_FALSE(restoreProjectSidecar(store::cbor::encode(unmarked.value()), stock, *changed->project));

    // Sidecars predating the swing correction hashed a rate above 50 as zero. The project keeps the unit's reading of
    // the file.
    std::erase_if(unmarked->map(), [](const auto& field) { return field.first.asText() == "midiMixer"; });
    REQUIRE(restoreProjectSidecar(store::cbor::encode(unmarked.value()), stock, *changed->project));
    CHECK(changed->project->settings.masterKey == 9);
    CHECK(changed->project->settings.swing == 63);
}

TEST_CASE("prj bundle: a sidecar from before 14 still verifies; SWING and QUANTIZE read as the unit plays them",
          "[shared][sp16x][transport]")
{
    // An earlier release hashed its sidecar with that importer's reading of SWING and QUANTIZE (80 % lost: outside its
    // 0–75; 1/16 = STEP, 4/1 = PATTERN) and wrote no stockTransportUnits mark: a stock 80 % its export wrote back as it
    // was. The sidecar still verifies and restores its settings; the project keeps the unit's reading of the file (80 %,
    // a ratio the unit shows as OFF, BAR), since a sidecar without the mark cannot say whose units the file holds.
    using Q = model::QuantizeUnit;
    const auto ratio = [](int hi, int lo) { return Var::ofInt((hi << 16) | lo); };
    Node stock {"ProjectData",
                {{"versionNo", Var::ofInt(3)},
                 {"swingRate", Var::ofInt(80)},
                 {"padQuantizeUnit", ratio(1, 16)},
                 {"patternQuantizeUnit", ratio(4, 1)}},
                {}};
    auto source = model::newProject();
    source->settings.masterKey = 9;
    StockProjectLayout earlier;
    earlier.transport = StockTransportLayout::Legacy;
    auto old = makeProjectSidecar(*source, stock, -1, earlier);
    REQUIRE(old);
    auto decoded = store::cbor::decode(old.value());
    REQUIRE(decoded);
    CHECK(decoded->find("stockTransportUnits") == nullptr);
    auto im = importTree(stock);
    REQUIRE(im);
    CHECK(im->project->settings.swing == 80);
    CHECK(im->project->settings.padQuantize == Q::Off);
    CHECK(im->project->settings.patternQuantize == Q::Bar);
    const auto layout = restoreProjectSidecar(old.value(), stock, *im->project);
    REQUIRE(layout);
    CHECK(layout->transport == StockTransportLayout::Stock); // a rebased sidecar is hashed with the unit's reading
    CHECK(im->project->settings.masterKey == 9);
    CHECK(im->project->settings.swing == 80);
    CHECK(im->project->settings.padQuantize == Q::Off);
    CHECK(im->project->settings.patternQuantize == Q::Bar);
    auto rebased = makeProjectSidecar(*im->project, stock, -1, layout.value());
    REQUIRE(rebased);
    auto again = importTree(stock);
    REQUIRE(again);
    REQUIRE(restoreProjectSidecar(rebased.value(), stock, *again->project));
    CHECK(again->project->settings.masterKey == 9);

    // This release's sidecar says the file holds the unit's units: the import's reading stands.
    auto current = makeProjectSidecar(*source, stock);
    REQUIRE(current);
    auto fresh = importTree(stock);
    REQUIRE(fresh);
    REQUIRE(restoreProjectSidecar(current.value(), stock, *fresh->project));
    CHECK(fresh->project->settings.masterKey == 9);
    CHECK(fresh->project->settings.swing == 80);
    CHECK(fresh->project->settings.padQuantize == Q::Off);
    CHECK(fresh->project->settings.patternQuantize == Q::Bar);
}

TEST_CASE("prj bundle: refresh keeps the native save when its archived inputs cannot be trusted", "[shared][sp16x]")
{
    const auto bundle = interop_test::runDir() / "refresh-source.sixteen";
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}, {"masterKey", Var::ofString("8B")}}, {}};
    REQUIRE(importPrjBytes(writeContainer(stock), "Original.prj", bundle, {}));
    ageImport(bundle);
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    const auto before = projectState(*opened->project);
    SECTION("a different valid stock project")
    {
        const Node other {"ProjectData", {{"versionNo", Var::ofInt(3)}, {"projectBpm", Var::ofDouble(169)}}, {}};
        REQUIRE(base::os::writeFileSynced((bundle / kOriginalPrjFile).string(), writeContainer(other)));
        REQUIRE(base::os::writeFileSynced((bundle / "source/original.prj.sp16x").string(), {}));
    }
    SECTION("a sidecar too large to read")
    {
        fs::resize_file(bundle / "source/original.prj.sp16x", kMaxProjectSidecarBytes + 1);
    }
    auto refreshed = refreshImport(opened.value(), bundle);
    REQUIRE(refreshed);
    CHECK(refreshed->what == Refresh::NoOriginal);
    CHECK(projectState(*opened->project) == before);
    const auto disk = store::openBundle(bundle);
    REQUIRE(disk);
    CHECK(projectState(*disk->project) == before);
}

TEST_CASE("prj bundle: a sidecar's values this build does not name are lost items; such a MIDI control is off",
          "[sp16x][enum-values]")
{
    INTEROP_FIXTURE(g, "midi");
    const auto bundle = interop_test::runDir() / "sidecar-unknown.sixteen";
    const auto bytes = interop_test::bytesOf(g.prj);
    auto tree = readContainer(bytes);
    REQUIRE(tree);
    auto source = model::newProject(); // what a newer build's sidecar holds
    auto& midi = source->scenes[0].tracks[0].midi;
    midi.cc4[0] = {static_cast<model::MidiControlMode>(3), 300, 5000, true};
    midi.cc4[1] = {model::MidiControlMode::Nrpn, 1030, 613, true};
    const auto sidecar = makeProjectSidecar(*source, tree.value());
    REQUIRE(sidecar);
    const auto lostPaths = [](const MigrationReport& report)
    {
        std::vector<std::string> out;
        for (const auto& item : report.items())
            if (item.severity == Severity::Lost && item.path.starts_with("Project sidecar › "))
                out.push_back(item.path + " = " + item.stockValue);
        std::sort(out.begin(), out.end());
        return out;
    };
    const std::vector<std::string> want {
        "Project sidecar › scenes[0].tracks[0].midi.cc4[0] = reset (it holds an unknown value)",
        "Project sidecar › scenes[0].tracks[0].midi.cc4[0].mode = unknown value: 3",
    };

    auto imported = importPrjBytes(bytes, "midi.prj", bundle, optionsFor(g), sidecar.value());
    REQUIRE(imported);
    CHECK(imported.value().project->scenes[0].tracks[0].midi.cc4[0] == model::MidiControl {});
    CHECK(imported.value().project->scenes[0].tracks[0].midi.cc4[1] == midi.cc4[1]);
    CHECK(lostPaths(imported.value().report) == want);

    // A refresh reads the archived sidecar (an older build archived one like this as it was).
    REQUIRE(base::os::writeFileSynced((bundle / "source/original.prj.sp16x").string(), sidecar.value()));
    ageImport(bundle);
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    auto refreshed = refreshImport(opened.value(), bundle, optionsFor(g));
    REQUIRE(refreshed);
    CHECK(refreshed.value().what == Refresh::Reimported);
    CHECK(lostPaths(refreshed.value().report) == want);
    CHECK(opened.value().project->scenes[0].tracks[0].midi.cc4[0] == model::MidiControl {});
    CHECK(opened.value().project->scenes[0].tracks[0].midi.cc4[1] == midi.cc4[1]);
}

TEST_CASE("prj bundle: an unknown inline enum leaves later bars and the foreign sidecar intact",
          "[sp16x][enum-values][shared]")
{
    const auto bundle = interop_test::runDir() / "mixed.sixteen";
    Node tree {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {}};
    auto newer = model::newProject();
    auto& scene = newer->scenes[0];
    scene.patterns[0].loops.reset = static_cast<model::PhaseReset>(201);
    scene.patterns[0].loops.rate[0] = model::TrackRate::Eighth;
    scene.patterns[0].length = 112;
    scene.patterns[0].cells[1][96].trig = model::Trig::Full;
    scene.patterns[0].setLock({96, 1, model::LockSlot::Pitch, -3.0});
    scene.patterns[0].setLock({97, 1, static_cast<model::LockSlot>(200), 0.5});
    const auto extras = makeProjectSidecar(*newer, tree);
    REQUIRE(extras);
    tree.props.emplace_back(kInlineExtras, Var::ofBinary(extras.value()));
    const auto foreign = writeContainer({"Sp16xSidecar", {{"v", Var::ofInt(42)}}, {}});
    auto imported = importPrjBytes(writeContainer(tree), "Mixed.prj", bundle, {}, foreign);
    REQUIRE(imported);
    const auto& actual = imported->project->scenes[0];
    CHECK(actual.patterns[0].loops.reset == model::PhaseReset::Free);
    CHECK(actual.patterns[0].loops.rate[0] == model::TrackRate::Eighth);
    CHECK(actual.patterns[0].length == 112);
    CHECK(actual.patterns[0].cells[1][96].trig == model::Trig::Full);
    REQUIRE(actual.patterns[0].locks.size() == 1);
    CHECK(actual.patterns[0].locks[0].slot == model::LockSlot::Pitch);
    CHECK(imported->report.toJson().find("unknown value: 201") != std::string::npos);
    CHECK(imported->report.toJson().find("unknown value: 200") != std::string::npos);
    CHECK(imported->report.toJson().find("DriftOS inline settings › scenes[0].patterns[0].loops.reset") != std::string::npos);
    const auto archived = readExportSource(*imported->project, bundle);
    REQUIRE(archived);
    CHECK(archived->foreignSidecar == foreign);
}

TEST_CASE("prj bundle replaces archived sidecars when reusing the bundle path", "[sp16x]")
{
    INTEROP_FIXTURE(g, "midi");
    const auto bundle = interop_test::runDir() / "sidecar-reuse.sixteen";
    const auto bytes = interop_test::bytesOf(g.prj);
    auto tree = readContainer(bytes);
    REQUIRE(tree);
    auto source = model::newProject();
    auto& midi = source->scenes[0].tracks[0].midi;
    midi.cc4[0] = {model::MidiControlMode::Nrpn, 1030, 613, true};
    const auto sidecar = makeProjectSidecar(*source, tree.value());
    REQUIRE(sidecar);
    REQUIRE_FALSE(sidecar.value().empty());
    auto imported = importPrjBytes(bytes, "midi.prj", bundle, optionsFor(g), sidecar.value());
    REQUIRE(imported);
    CHECK(imported.value().project->scenes[0].tracks[0].midi.cc4 == midi.cc4);
    ageImport(bundle);
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    auto refreshed = refreshImport(opened.value(), bundle, optionsFor(g));
    REQUIRE(refreshed);
    CHECK(refreshed.value().what == Refresh::Reimported);
    CHECK(opened.value().project->scenes[0].tracks[0].midi.cc4 == midi.cc4);

    REQUIRE(importPrjBytes(bytes, "midi.prj", bundle, optionsFor(g)));
    ageImport(bundle);
    opened = store::openBundle(bundle);
    REQUIRE(opened);
    refreshed = refreshImport(opened.value(), bundle, optionsFor(g));
    REQUIRE(refreshed);
    CHECK(refreshed.value().what == Refresh::Reimported);
    CHECK_FALSE(opened.value().project->scenes[0].tracks[0].midi.cc4[0].active);
}

TEST_CASE("prj bundle keeps an opaque sidecar apart from the settings used for refresh", "[interop][sp16x][shared]")
{
    const auto bundle = interop_test::runDir() / "opaque.sixteen";
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}, {"masterKey", Var::ofString("8B")}}, {}};
    const auto bytes = writeContainer(stock);
    const auto foreign = writeContainer({"Sp16xSidecar", {{"v", Var::ofInt(42)}}, {}});
    auto im = importPrjBytes(bytes, "Original.prj", bundle, {}, foreign);
    REQUIRE(im);
    CHECK(im->project->settings.masterKey == 16);
    const auto archive = bundle / "source/foreign.prj.sp16x";
    REQUIRE(fs::is_regular_file(archive));
    CHECK(interop_test::bytesOf(archive) == foreign);
    ageImport(bundle);
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    auto refreshed = refreshImport(opened.value(), bundle);
    REQUIRE(refreshed);
    CHECK(refreshed->what == Refresh::Reimported);
    CHECK(opened->project->settings.masterKey == 16);
    CHECK(interop_test::bytesOf(archive) == foreign);
    REQUIRE(importPrjBytes(bytes, "Other.prj", bundle, {}));
    CHECK(fs::file_size(archive) == 0);
}
