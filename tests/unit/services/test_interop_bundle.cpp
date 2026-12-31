// A stock project imported into a native bundle: source/original.prj, the report and the import state beside the
// chunks; the re-import of an unedited project imported by an older importer, and the cases that keep the project.
#include "base/Sha256.h"
#include "base/os/File.h"
#include "params/Params.h"
#include "services/interop/sp16/EarlierRetrigs.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/PrjBundle.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/store/Cbor.h"

#include "InteropFixtures.h"
#include "OldRetrigs.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <functional>
#include <memory>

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

TEST_CASE("prj bundle: a step whose notes stayed the same in another program keeps their own values",
          "[services][interop][sp16x][chord-notes]")
{
    using model::LockSlot;
    constexpr int kChords = 6, kPads = 0;
    auto source = model::newProject();
    source->scenes[0].tracks[kChords].type = model::TrackType::Midi;
    source->scenes[0].tracks[kChords].name = "KEYS";
    source->scenes[2].tracks[kChords] = source->scenes[0].tracks[kChords];
    const std::vector<std::pair<LockSlot, double>> own{{LockSlot::NoteVel1, 0.5},      {LockSlot::NoteVel2, 0.75},
                                                       {LockSlot::NoteLen2, 1.3},      {LockSlot::NoteDelay1, 0.0125},
                                                       {LockSlot::NoteDelay2, 0.4},    {LockSlot::Note5, -12},
                                                       {LockSlot::MidiLength, 1.9375}, {LockSlot::MidiProgram, 40}};
    enum { Kept, Turned, Longer, Cleared, Louder }; // the steps, by what the other program does to them
    const auto put = [&](model::Pattern& pattern, int step) {
        const auto at = static_cast<std::uint8_t>(step);
        pattern.cells[kChords][at].trig = model::Trig::Full;
        pattern.setLock({at, kChords, LockSlot::MidiNote, 60});
        pattern.setLock({at, kChords, LockSlot::Note2, -5});
        for (const auto& [slot, value] : own)
            pattern.setLock({at, kChords, slot, value});
    };
    for (const int step : {Kept, Turned, Longer, Cleared, Louder})
        put(source->scenes[0].patterns[1], step);
    put(source->scenes[2].patterns[15], 63);
    auto stock = exportTree(*source, nullptr);
    REQUIRE(stock);
    const auto sidecar = makeProjectSidecar(*source, stock->tree);
    REQUIRE(sidecar);

    // The other program reads the stock file alone, edits it and writes it back.
    auto theirs = importTree(stock->tree);
    REQUIRE(theirs);
    auto& edited = *theirs->project;
    auto& pattern = edited.scenes[0].patterns[1];
    REQUIRE(pattern.lock(Kept, kChords, LockSlot::MidiLength) != nullptr);
    CHECK(pattern.lock(Kept, kChords, LockSlot::MidiLength)->value == 2.0); // in quarter steps
    pattern.setLock({Turned, kChords, LockSlot::Note2, -4});
    pattern.setLock({Longer, kChords, LockSlot::MidiLength, 4});
    pattern.cells[kChords][Cleared].trig = model::Trig::Off;
    pattern.setLock({Louder, kChords, LockSlot::MidiVelocity, 120});
    pattern.cells[kPads][8].trig = model::Trig::Full;
    edited.settings.tempo = 163;
    auto saved = exportTree(edited, &stock->tree);
    REQUIRE(saved);

    const auto bundle = interop_test::runDir() / "step-notes.sixteen";
    auto back = importPrjBytes(writeContainer(saved->tree), "CHORDS.prj", bundle, {}, sidecar.value());
    REQUIRE(back);
    const auto values = [&](const model::Project& p, int scene, int at, int step) {
        std::vector<std::pair<LockSlot, double>> found;
        for (const auto& [slot, value] : own)
            if (const auto* lock =
                    p.scenes[static_cast<std::size_t>(scene)].patterns[static_cast<std::size_t>(at)].lock(step, kChords,
                                                                                                          slot))
                found.emplace_back(slot, lock->value);
        return found;
    };
    const auto check = [&](const model::Project& p) {
        CHECK(values(p, 0, 1, Kept) == own);
        CHECK(values(p, 2, 15, 63) == own);
        CHECK(values(p, 0, 1, Louder) == own); // each note's share of the new velocity
        CHECK(p.scenes[0].patterns[1].lock(Louder, kChords, LockSlot::MidiVelocity)->value == 120);
        // Another chord: only what the stock file says.
        CHECK(values(p, 0, 1, Turned) == decltype(own) {{LockSlot::MidiLength, 2.0}});
        // Another LENGTH: every note takes it.
        auto shared = own;
        std::erase_if(shared, [](const auto& v) { return v.first == LockSlot::NoteLen2; });
        for (auto& [slot, value] : shared)
            if (slot == LockSlot::MidiLength)
                value = 4;
        CHECK(values(p, 0, 1, Longer) == shared);
        CHECK(p.scenes[0].patterns[1].lock(Cleared, kChords, LockSlot::NoteVel1) == nullptr);
        CHECK(p.settings.tempo == 163);
        CHECK(p.scenes[0].patterns[1].cells[kPads][8].trig == model::Trig::Full);
        CHECK(p.scenes[0].tracks[kChords].name.empty()); // the rest of the settings belong to the other state
    };
    check(*back->project);
    CHECK(back->report.toText().find("restored in 4 steps") != std::string::npos);

    // A later release's import of the archived file still has them.
    ageImport(bundle);
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    auto refreshed = refreshImport(opened.value(), bundle);
    REQUIRE(refreshed);
    CHECK(refreshed->what == Refresh::Reimported);
    check(*opened->project);

    // Without the sidecar, or with a damaged one, the copy inside the stock file has them too.
    auto carried = saved->tree;
    carried.props.emplace_back(kInlineExtras, Var::ofBinary(sidecar.value()));
    auto damaged = sidecar.value();
    damaged.resize(damaged.size() / 2);
    int copies = 0;
    for (const auto& beside : {damaged, decltype(damaged) {}})
    {
        const auto name = "step-notes-inline-" + std::to_string(++copies) + ".sixteen";
        auto inlined = importPrjBytes(writeContainer(carried), "CHORDS.prj", interop_test::runDir() / name, {}, beside);
        REQUIRE(inlined);
        check(*inlined->project);
    }

    // Without an edit everything comes back, exact lengths included.
    auto whole = importPrjBytes(writeContainer(stock->tree), "CHORDS.prj",
                                interop_test::runDir() / "step-notes-2.sixteen", {}, sidecar.value());
    REQUIRE(whole);
    for (const int step : {Kept, Turned, Longer, Cleared, Louder})
        CHECK(values(*whole->project, 0, 1, step) == own);
    CHECK(whole->project->scenes[0].tracks[kChords].name == "KEYS");
}

TEST_CASE("prj bundle: the start of a step played or moved off the grid is the stock file's OFFSET",
          "[services][interop][sp16x][chord-notes]")
{
    using model::LockSlot;
    constexpr int kChords = 6, kPads = 0;
    auto source = model::newProject();
    source->scenes[0].tracks[kChords].type = model::TrackType::Midi;
    auto& pattern = source->scenes[0].patterns[0];
    const auto put = [&pattern](int track, std::size_t step, int offset) {
        auto& cell = pattern.cells[static_cast<std::size_t>(track)][step];
        cell.trig = model::Trig::Full;
        cell.offset = static_cast<std::int8_t>(offset);
    };
    put(kChords, 4, 14); // a chord played 0.30 and 0.35 of a step late
    pattern.setLock({4, kChords, LockSlot::MidiNote, 60});
    pattern.setLock({4, kChords, LockSlot::Note2, 7});
    pattern.setLock({4, kChords, LockSlot::NoteDelay1, 0.0083});
    pattern.setLock({4, kChords, LockSlot::NoteDelay2, 0.0583});
    put(kChords, 5, 14); // an OFF SET lock counts before the step's own
    pattern.setLock({5, kChords, LockSlot::Offset, -3});
    put(kPads, 2, -9);
    pattern.cells[kPads][3].offset = 20; // nothing plays there
    auto stock = exportTree(*source, nullptr);
    REQUIRE(stock);
    const auto offsetOf = [](const model::Project& p, int track, int step) {
        const auto* lock = p.scenes[0].patterns[0].lock(step, track, LockSlot::Offset);
        return lock != nullptr ? lock->value : 0.0;
    };
    const auto check = [&](const model::Project& p) {
        CHECK(offsetOf(p, kChords, 4) == 14);
        CHECK(offsetOf(p, kChords, 5) == -3);
        CHECK(offsetOf(p, kPads, 2) == -9);
        CHECK(p.scenes[0].patterns[0].lock(3, kPads, LockSlot::Offset) == nullptr);
    };
    auto theirs = importTree(stock->tree);
    REQUIRE(theirs);
    check(*theirs->project);

    const auto sidecar = makeProjectSidecar(*source, stock->tree);
    REQUIRE(sidecar);
    auto back = importPrjBytes(writeContainer(stock->tree), "STARTS.prj", interop_test::runDir() / "starts.sixteen", {},
                               sidecar.value());
    REQUIRE(back);
    check(*back->project);
    const auto* second = back->project->scenes[0].patterns[0].lock(4, kChords, LockSlot::NoteDelay2);
    REQUIRE(second != nullptr);
    CHECK(second->value == 0.0583);
}

TEST_CASE("prj bundle: a sidecar's chord values outside what a step holds come back at its limits",
          "[services][interop][sp16x][chord-notes]")
{
    using model::LockSlot;
    auto source = model::newProject();
    source->scenes[0].tracks[6].type = model::TrackType::Midi;
    auto& pattern = source->scenes[0].patterns[0];
    pattern.cells[6][4].trig = model::Trig::Full;
    const std::array bad {std::pair {LockSlot::NoteDelay1, 99.0}, std::pair {LockSlot::NoteDelay2, -3.0},
                          std::pair {LockSlot::NoteVel1, 7.0}, std::pair {LockSlot::NoteLen2, 1000.3},
                          std::pair {LockSlot::MidiProgram, 400.0}, std::pair {LockSlot::MidiLength, 700.1}};
    pattern.setLock({4, 6, LockSlot::MidiNote, 60});
    pattern.setLock({4, 6, LockSlot::Note2, 4});
    for (const auto& [slot, value] : bad)
        pattern.setLock({4, 6, slot, value});
    auto stock = exportTree(*source, nullptr);
    REQUIRE(stock);
    const auto sidecar = makeProjectSidecar(*source, stock->tree);
    REQUIRE(sidecar);
    auto back = importPrjBytes(writeContainer(stock->tree), "LIMITS.prj", interop_test::runDir() / "limits.sixteen", {},
                               sidecar.value());
    REQUIRE(back);
    for (const auto& [slot, value] : bad)
    {
        CAPTURE(static_cast<int>(slot));
        const auto* lock = back->project->scenes[0].patterns[0].lock(4, 6, slot);
        REQUIRE(lock != nullptr);
        CHECK(lock->value == params::clampLock(slot, value));
        CHECK(lock->value != value);
    }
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

TEST_CASE("prj bundle: RETRIGGER SPEEDs that an older importer read too fast are corrected, whatever else was changed",
          "[services][interop][retrig]")
{
    const int importer = GENERATE(17, 14, 10); // nine rates, six, six with the step locks' words as they are
    CAPTURE(importer);
    const auto stock = interop_test::retrigStock();
    const auto bundle = interop_test::runDir() / "retrigs.sixteen";
    auto edited = interop_test::importedBy(importer, stock, bundle);
    // Not on the stack: a project has 4 MB.
    const auto readThen = std::make_unique<const model::Project>(*edited);
    const auto readNow = interop_test::readBy(kImporterVersion, stock);
    const auto &was = *readThen, &is = *readNow;
    constexpr auto kSpeed = model::LockSlot::RetriggerSpeed;
    const auto speed = [](const model::Project& p, std::size_t track) { return p.scenes[0].tracks[track].seq.retriggerSpeed; };
    const auto lock = [](const model::Project& p, int track) {
        const auto* there = p.scenes[0].patterns[0].lock(0, track, model::LockSlot::RetriggerSpeed);
        REQUIRE(there);
        return static_cast<int>(there->value);
    };
    // 1/4, 1/8, 1/16 and 1/2 beat, and 1/4 and 1/16 beat on the steps.
    CHECK(std::array {speed(is, 0), speed(is, 1), speed(is, 2), speed(is, 3), speed(is, 4), lock(is, 0), lock(is, 2)} ==
          std::array {5, 4, 2, 5, 10, 5, 2});
    for (std::size_t t : {0u, 1u, 3u, 4u})
        REQUIRE(speed(was, t) != speed(is, t));
    for (int t : {0, 1, 4, 5})
        REQUIRE(lock(was, t) != lock(is, t));

    // What a player does in between. The speeds stay as they were read, but for those set by hand.
    edited->settings.tempo = 133;
    auto& scene = edited->scenes[0];
    scene.tracks[0].volume = 55;
    scene.tracks[4].seq.retriggerSpeed = 8;                    // set by hand
    scene.tracks[5].seq.retriggerCount = 4;                    // made here, on a track that has no retriggers in the file
    scene.patterns[0].setLock({0, 4, kSpeed, 9});              // set by hand
    scene.patterns[0].setLock({8, 0, kSpeed, 3});
    model::StepLock roll {0, 1, kSpeed, static_cast<double>(lock(was, 1))};
    roll.rollShape = 1;
    scene.patterns[0].setLock(roll);                           // printed by GENERATE
    scene.patterns[0].setLock({24, 5, kSpeed, 2});             // made here
    scene.patterns[3] = scene.patterns[0];                     // a copied pattern
    scene.patterns[3].cells[0][4].trig = model::Trig::Full;    // changed since
    edited->scenes[2] = scene;                                 // a copied scene
    edited->scenes[2].tracks[1].playback.sample.clear();       // with another sample on one track
    edited->scenes[5].tracks[0] = scene.tracks[0];             // made here in an empty scene, with a sample of the file
    edited->scenes[5].tracks[0].seq.retriggerCount = 2;
    edited->scenes[5].tracks[1].seq.retriggerCount = 3;
    REQUIRE(store::saveBundle(*edited, bundle));

    const auto wanted = std::make_unique<model::Project>(*edited);
    auto& expected = *wanted;
    expected.origin.stockRetrigs = kAllStockRetrigs;
    for (std::size_t s : {0u, 2u})
    {
        auto& corrected = expected.scenes[s];
        for (std::size_t t : {0u, 1u, 2u, 3u})
            corrected.tracks[t].seq.retriggerSpeed = speed(is, t);
        for (std::size_t p : {0u, 3u})
            for (int t : {0, 2})
                corrected.patterns[p].setLock({0, static_cast<std::uint8_t>(t), kSpeed, static_cast<double>(lock(is, t))});
        for (int t : {0, 1, 2, 4})
            corrected.patterns[1].setLock({0, static_cast<std::uint8_t>(t), kSpeed,
                                           is.scenes[0].patterns[1].lock(0, t, kSpeed)->value});
    }
    for (auto& track : expected.scenes[1].tracks) // it retriggers nothing: for an export
        track.seq.retriggerSpeed = is.scenes[1].tracks[static_cast<std::size_t>(&track - expected.scenes[1].tracks.data())].seq.retriggerSpeed;
    for (std::size_t s : {7u, 8u, 9u, 10u}) // as they were
        expected.scenes[s] = is.scenes[s];
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    REQUIRE(*opened->project == *edited);
    CHECK(correctRetrigSpeeds(opened.value(), bundle) > 0);
    for (std::size_t s = 0; s < expected.scenes.size(); ++s)
        for (std::size_t i = 0; i < 16; ++i)
        {
            CAPTURE(s, i);
            CHECK(opened->project->scenes[s].tracks[i].seq.retriggerSpeed == expected.scenes[s].tracks[i].seq.retriggerSpeed);
            CHECK(opened->project->scenes[s].patterns[i] == expected.scenes[s].patterns[i]);
        }
    CHECK(*opened->project == expected);
    CHECK(opened->migrated.project);
    CHECK(opened->migrated.scenes.to_ulong() == 0b111'1000'0111);

    // Once: a speed set by hand afterwards stays, also one that the file was once read as.
    REQUIRE(store::saveBundle(*opened->project, bundle));
    opened = store::openBundle(bundle);
    REQUIRE(opened);
    CHECK(correctRetrigSpeeds(opened.value(), bundle) == 0);
    CHECK(*opened->project == expected);
    CHECK((! opened->migrated.project && opened->migrated.scenes.none()));
    opened->project->scenes[0].tracks[0].seq.retriggerSpeed = speed(was, 0);
    REQUIRE(store::saveBundle(*opened->project, bundle));
    opened = store::openBundle(bundle);
    REQUIRE(opened);
    CHECK(correctRetrigSpeeds(opened.value(), bundle) == 0);
    CHECK(speed(*opened->project, 0) == speed(was, 0));
}

TEST_CASE("prj bundle: RETRIGGER SPEEDs stay as they are where the file cannot say, or DriftOS made the project",
          "[services][interop][retrig]")
{
    const auto stock = interop_test::retrigStock();
    const auto bundle = interop_test::runDir() / "retrigs-kept.sixteen";
    const auto kept = [&] {
        auto opened = store::openBundle(bundle);
        REQUIRE(opened);
        const auto before = std::make_unique<const model::Project>(*opened->project);
        CHECK(correctRetrigSpeeds(opened.value(), bundle) == 0);
        CHECK(*opened->project == *before);
        CHECK((! opened->migrated.project && opened->migrated.scenes.none()));
    };
    SECTION("imported by this version")
    {
        REQUIRE(importPrjBytes(writeContainer(stock), "Rolls.prj", bundle, {}));
        kept();
    }
    SECTION("the original is gone")
    {
        interop_test::importedBy(17, stock, bundle);
        fs::remove(bundle / kOriginalPrjFile);
        kept();
    }
    SECTION("the original is another file")
    {
        interop_test::importedBy(17, stock, bundle);
        auto other = stock;
        other.props.emplace_back("projectBpm", Var::ofInt(135));
        REQUIRE(base::os::writeFileSynced((bundle / kOriginalPrjFile).string(), writeContainer(other)));
        kept();
    }
    SECTION("a package with DriftOS settings beside the project, or inside it")
    {
        const bool inside = GENERATE(false, true);
        CAPTURE(inside);
        auto made = interop_test::readBy(17, stock);
        made->settings.masterKey = 5;
        const auto settings = makeProjectSidecar(*made, stock, -1, {.retrig = StockRetrigLayout::Steps});
        REQUIRE(settings);
        auto file = stock;
        if (inside)
            file.props.emplace_back(std::string(kInlineExtras), Var::ofBinary(settings.value()));
        interop_test::importedBy(17, file, bundle, inside ? std::vector<std::byte> {} : settings.value());
        if (inside) // also when they could not be matched with the project
            REQUIRE(base::os::writeFileSynced((bundle / kOriginalSidecarFile).string(), {}));
        auto opened = store::openBundle(bundle);
        REQUIRE(opened);
        const auto before = std::make_unique<const model::Project>(*opened->project);
        CHECK(correctRetrigSpeeds(opened.value(), bundle) == 0);
        CHECK(opened->project->scenes == before->scenes);
        CHECK(opened->migrated.scenes.none());
    }
    SECTION("a DriftOS project that EMBER16 saved")
    {
        const auto settings = GENERATE(as<Var> {}, Var::ofBinary({std::byte {1}}), Var::ofString(std::string(kInlineExtras)));
        const std::string name = settings.t == Var::T::String ? "name" : std::string(kInlineExtras);
        interop_test::importedBy(17, stock, bundle,
                                 writeContainer({"Sp16xSidecar", {{"v", Var::ofInt(42)}}, {{"Item", {{name, settings}}, {}}}}));
        kept();
    }
}

TEST_CASE("prj bundle: RETRIGGER SPEEDs are right before anything retriggers", "[services][interop][retrig]")
{
    // The player turns RETRIGGER CNT up later, and the speed that is heard then stays.
    auto stock = interop_test::retrigStock();
    stock.children = {stock.children[1]};
    const auto bundle = interop_test::runDir() / "retrigs-later.sixteen";
    interop_test::importedBy(17, stock, bundle);
    const auto right = interop_test::readBy(kImporterVersion, stock);
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    auto& track = opened->project->scenes[1].tracks[0].seq;
    const int speed = right->scenes[1].tracks[0].seq.retriggerSpeed;
    REQUIRE(track.retriggerSpeed != speed);
    CHECK(correctRetrigSpeeds(opened.value(), bundle) > 0);
    CHECK(opened->project->scenes == right->scenes);
    track.retriggerCount = 4;
    REQUIRE(store::saveBundle(*opened->project, bundle));
    opened = store::openBundle(bundle);
    REQUIRE(opened);
    CHECK(correctRetrigSpeeds(opened.value(), bundle) == 0);
    CHECK(opened->project->scenes[1].tracks[0].seq.retriggerSpeed == speed);
}

TEST_CASE("prj bundle: RETRIGGER SPEEDs beside another app's settings, a newer chunk and an unread scene",
          "[services][interop][retrig]")
{
    const auto stock = interop_test::retrigStock();
    const auto bundle = interop_test::runDir() / "retrigs-beside.sixteen";
    const auto foreign = writeContainer({"Sp16xSidecar", {{"v", Var::ofInt(42)}}, {}});
    interop_test::importedBy(17, stock, bundle, foreign);
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    SECTION("corrected for this session, though it cannot be saved")
    {
        opened->readOnly = true;
        CHECK(correctRetrigSpeeds(opened.value(), bundle) > 0);
        CHECK(opened->project->scenes[0].tracks[0].seq.retriggerSpeed == 5);
    }
    SECTION("a scene that was not read in full: the next open corrects it")
    {
        const auto scene = opened->project->scenes[0];
        opened->unreadScenes.set(0);
        CHECK(correctRetrigSpeeds(opened.value(), bundle) > 0);
        CHECK(opened->project->scenes[0] == scene);
        CHECK(opened->project->scenes[7].tracks[0].seq.retriggerSpeed == 4);
        CHECK(opened->project->origin.stockRetrigs == kAllStockRetrigs - 1);
        CHECK((opened->migrated.project && opened->migrated.scenes.to_ulong() == 0b111'1000'0010));
        opened->project->scenes[7].tracks[0].seq.retriggerSpeed = 0; // set by hand
        REQUIRE(store::saveBundle(*opened->project, bundle));
        opened = store::openBundle(bundle);
        REQUIRE(opened);
        CHECK(correctRetrigSpeeds(opened.value(), bundle) > 0);
        CHECK(opened->migrated.scenes.to_ulong() == 1);
        CHECK(opened->project->scenes[0].tracks[0].seq.retriggerSpeed == 5);
        CHECK(opened->project->scenes[7].tracks[0].seq.retriggerSpeed == 0);
        CHECK(opened->project->origin.stockRetrigs == kAllStockRetrigs);
    }
}

TEST_CASE("prj bundle: RETRIGGER SPEEDs of a project with EMBER16's settings are corrected", "[services][interop][retrig]")
{
    auto stock = interop_test::retrigStock();
    if (GENERATE(false, true))
        stock.props.emplace_back("masterKey", Var::ofString("8B"));
    else
        stock.children[0].children[0].children.push_back({"InsertFx0", {{"effectType", Var::ofString("TapeEcho")}}, {}});
    const auto bundle = interop_test::runDir() / "retrigs-ember.sixteen";
    interop_test::importedBy(17, stock, bundle);
    REQUIRE(fs::file_size(bundle / kOriginalSidecarFile) > 0); // this app's copy of them
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    CHECK(correctRetrigSpeeds(opened.value(), bundle) > 0);
    CHECK(opened->project->scenes[0].tracks[0].seq.retriggerSpeed == 5);
}

TEST_CASE("prj bundle: RETRIGGER SPEEDs of a file with another version number are corrected", "[services][interop][retrig]")
{
    auto stock = interop_test::retrigStock();
    if (GENERATE(false, true))
        stock.props[0].second = Var::ofInt(9); // no version the firmware reads: the import takes it for the current one
    else
        stock.props.clear();
    const auto bundle = interop_test::runDir() / "retrigs-version.sixteen";
    interop_test::importedBy(17, stock, bundle);
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    CHECK(correctRetrigSpeeds(opened.value(), bundle) > 0);
    CHECK(opened->project->scenes == interop_test::readBy(kImporterVersion, stock)->scenes);
}

TEST_CASE("prj bundle: RETRIGGER SPEEDs are corrected where scenes, patterns and tracks went", "[services][interop][retrig]")
{
    using Project = model::Project;
    const auto moveTrack = [](model::Scene& from, std::size_t t, model::Scene& to, std::size_t u) {
        std::swap(from.tracks[t], to.tracks[u]);
        for (std::size_t p = 0; p < from.patterns.size(); ++p)
        {
            auto &a = from.patterns[p], &b = to.patterns[p];
            std::swap(a.cells[t], b.cells[u]);
            const auto take = [](model::Pattern& pattern, std::size_t track) {
                std::vector<model::StepLock> out;
                for (const auto& lock : pattern.locks)
                    if (lock.track == track)
                        out.push_back(lock);
                std::erase_if(pattern.locks, [track](const auto& lock) { return lock.track == track; });
                return out;
            };
            const auto there = take(a, t), here = take(b, u);
            for (auto lock : there)
            {
                lock.track = static_cast<std::uint8_t>(u);
                b.setLock(lock);
            }
            for (auto lock : here)
            {
                lock.track = static_cast<std::uint8_t>(t);
                a.setLock(lock);
            }
        }
    };
    const auto fill = [](model::Scene& scene) {
        for (std::size_t p : {8u, 9u})
            for (auto& cells : scene.patterns[p].cells)
                for (std::size_t step = 0; step < 64; step += 4)
                    cells[step].trig = model::Trig::Full;
    };
    const auto byHand = [](model::Scene& scene) {
        for (auto& track : scene.tracks)
            track.seq.retriggerSpeed = 1; // the file has it nowhere
    };
    const auto noLocks = [](model::Scene& scene) {
        for (auto& pattern : scene.patterns)
            std::erase_if(pattern.locks, [](const auto& lock) { return lock.slot == model::LockSlot::RetriggerSpeed; });
    };
    struct Move
    {
        const char* what;
        std::function<void(Project&)> make;
    };
    const auto move = GENERATE_COPY(values<Move>({
        {"a pattern pasted over another", [](Project& p) { p.scenes[0].patterns[1] = p.scenes[0].patterns[0]; }},
        {"two patterns swapped", [](Project& p) { std::swap(p.scenes[0].patterns[0], p.scenes[0].patterns[1]); }},
        {"a pattern given the steps of another", [](Project& p) { p.scenes[0].patterns[1].cells = p.scenes[1].patterns[0].cells; }},
        {"a scene given the steps of another on the same samples",
         [](Project& p) {
             for (std::size_t i : {0u, 1u})
                 p.scenes[0].patterns[i].cells = p.scenes[9].patterns[i].cells;
         }},
        {"a scene given the patterns of another on the same samples",
         [](Project& p) {
             for (std::size_t i : {0u, 1u})
                 p.scenes[0].patterns[i] = p.scenes[9].patterns[i];
         }},
        {"a copied scene with more patterns, and with another sample on one track",
         [&](Project& p) {
             p.scenes[4] = p.scenes[0];
             p.scenes[4].patterns[7] = p.scenes[0].patterns[1];
             p.scenes[4].tracks[1].playback.sample.clear();
             fill(p.scenes[4]);
         }},
        {"a pattern pasted over one with the same steps", [](Project& p) { p.scenes[8].patterns[1] = p.scenes[8].patterns[0]; }},
        {"a pattern in an empty place, with more steps on tracks that it did not use",
         [](Project& p) {
             auto& pattern = p.scenes[0].patterns[5] = p.scenes[0].patterns[0];
             for (std::size_t t : {6u, 7u})
                 for (std::size_t step = 0; step < 64; step += 2)
                     pattern.cells[t][step].trig = model::Trig::Full;
         }},
        {"a scene pasted over one with the same steps and samples", [](Project& p) { p.scenes[7] = p.scenes[0]; }},
        {"the same, with every track at a speed set by hand",
         [&](Project& p) {
             p.scenes[7] = p.scenes[0];
             byHand(p.scenes[7]);
         }},
        {"the same, with no speeds on the steps, and no sample on one track",
         [&](Project& p) {
             p.scenes[7] = p.scenes[0];
             p.scenes[7].tracks[0].playback.sample.clear();
             noLocks(p.scenes[7]);
         }},
        {"two scenes with the same steps and samples swapped", [](Project& p) { std::swap(p.scenes[7], p.scenes[0]); }},
        {"two tracks with the same steps and samples swapped", [&](Project& p) { moveTrack(p.scenes[0], 0, p.scenes[7], 0); }},
        {"the same, with a speed set by hand on both",
         [&](Project& p) {
             moveTrack(p.scenes[0], 0, p.scenes[7], 0);
             p.scenes[0].tracks[0].seq.retriggerSpeed = p.scenes[7].tracks[0].seq.retriggerSpeed = 1;
         }},
        {"the same, with no speeds on the steps",
         [&](Project& p) {
             moveTrack(p.scenes[0], 0, p.scenes[7], 0);
             noLocks(p.scenes[0]);
             noLocks(p.scenes[7]);
         }},
        {"two scenes swapped", [](Project& p) { std::swap(p.scenes[0], p.scenes[1]); }},
        {"a scene pasted over one that does not retrigger", [](Project& p) { p.scenes[1] = p.scenes[0]; }},
        {"two tracks swapped", [&](Project& p) { moveTrack(p.scenes[0], 0, p.scenes[0], 1); }},
        {"two tracks of different scenes swapped, and more patterns",
         [&](Project& p) {
             moveTrack(p.scenes[0], 0, p.scenes[1], 1);
             fill(p.scenes[1]);
         }},
    }));
    const int importer = GENERATE(17, 14, 10);
    CAPTURE(move.what, importer);
    const auto stock = interop_test::retrigStock();
    const auto bundle = interop_test::runDir() / "retrigs-moved.sixteen";
    auto edited = interop_test::importedBy(importer, stock, bundle);
    auto expected = interop_test::readBy(kImporterVersion, stock);
    move.make(*edited);
    move.make(*expected);
    REQUIRE(store::saveBundle(*edited, bundle));
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    CHECK(correctRetrigSpeeds(opened.value(), bundle) > 0);
    CHECK(opened->project->origin.stockRetrigs == kAllStockRetrigs);
    const auto retriggers = [](const model::Scene& scene, std::size_t track) {
        return scene.tracks[track].seq.retriggerCount > 1 || std::ranges::any_of(scene.patterns, [&](const auto& pattern) {
                   return std::ranges::any_of(pattern.locks, [&](const auto& lock) {
                       return lock.track == track && lock.slot == model::LockSlot::RetriggerCount && lock.value > 1;
                   });
               });
    };
    for (std::size_t s = 0; s < expected->scenes.size(); ++s)
        for (std::size_t i = 0; i < 16; ++i)
        {
            CAPTURE(s, i);
            if (retriggers(opened->project->scenes[s], i))
                CHECK(opened->project->scenes[s].tracks[i].seq.retriggerSpeed == expected->scenes[s].tracks[i].seq.retriggerSpeed);
            CHECK(opened->project->scenes[s].patterns[i].locks == expected->scenes[s].patterns[i].locks);
        }
}

TEST_CASE("prj bundle: a RETRIGGER SPEED made here stays, also where one in the file is alike", "[services][interop][retrig]")
{
    const auto stock = interop_test::retrigStock();
    const auto bundle = interop_test::runDir() / "retrigs-made.sixteen";
    auto edited = interop_test::importedBy(17, stock, bundle);
    constexpr auto kSpeed = model::LockSlot::RetriggerSpeed;
    auto& scene = edited->scenes[0];
    const auto was = scene.patterns[0].lock(0, 0, kSpeed)->value;
    // A new pattern: the first step of a track that retriggers, at the speed the file's first step was read as.
    scene.patterns[5].cells[0][0].trig = model::Trig::Full;
    scene.patterns[5].setLock({0, 0, kSpeed, was});
    // And one that has every step of the file's patterns, among many.
    for (auto& cells : scene.patterns[6].cells)
        for (std::size_t step = 0; step < 64; ++step)
            cells[step].trig = model::Trig::Full;
    scene.patterns[6].setLock({0, 0, kSpeed, scene.patterns[1].lock(0, 0, kSpeed)->value});
    // A new track in a new scene, with a sample of the file and the speed that its track was read as.
    auto& track = edited->scenes[6].tracks[0];
    track.playback.sample = scene.tracks[0].playback.sample;
    track.seq = scene.tracks[0].seq;
    edited->scenes[6].patterns[0].cells[0][4].trig = model::Trig::Full;
    // New scenes with the beat of one in the file, at the speeds that its tracks were read as: on other samples, on none,
    // and like the file's scene without samples.
    for (std::size_t s : {12u, 13u, 14u})
    {
        const auto& like = edited->scenes[s == 14 ? 10 : 0];
        for (std::size_t t = 0; t < 6; ++t)
        {
            auto& made = edited->scenes[s].tracks[t];
            made.seq = like.tracks[t].seq;
            made.playback.sample = s == 12 ? "Samples/mine" + std::to_string(t) + ".wav" : "";
            for (std::size_t p : {0u, 1u})
                edited->scenes[s].patterns[p].cells[t] = like.patterns[p].cells[t];
        }
    }
    // And one with a sample that the file does not retrigger.
    edited->scenes[15].tracks[0].seq = scene.tracks[0].seq;
    edited->scenes[15].tracks[0].playback.sample = scene.tracks[3].playback.sample;
    for (std::size_t p : {0u, 1u})
        edited->scenes[15].patterns[p].cells[0] = scene.patterns[p].cells[3];
    REQUIRE(store::saveBundle(*edited, bundle));
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    CHECK(correctRetrigSpeeds(opened.value(), bundle) > 0);
    CHECK(opened->project->scenes[0].tracks[0].seq.retriggerSpeed == 5);
    CHECK(opened->project->scenes[0].patterns[5] == scene.patterns[5]);
    CHECK(opened->project->scenes[0].patterns[6] == scene.patterns[6]);
    for (std::size_t s : {6u, 12u, 13u, 14u, 15u})
    {
        CAPTURE(s);
        CHECK(opened->project->scenes[s] == edited->scenes[s]);
    }
}

TEST_CASE("prj bundle: RETRIGGER SPEEDs are corrected in a scene whose busiest track got another sample, not those put right",
          "[services][interop][retrig]")
{
    // Scenes 1 and 2: the same beat and samples, and the third track retriggers at 1/8 and at 1/2 beat. Scenes 3
    // and 4: one step.
    constexpr int kBeat = 65536;
    constexpr auto kSpeed = model::LockSlot::RetriggerSpeed;
    const std::vector<std::vector<int>> beat {{0, 8, 16, 24, 32, 40, 48, 56}};
    const auto scene = [&](int index, int speed, int onStep) { // of a step it is a place in the list of rates
        return interop_test::retrigScene(
            index, "kit", {{1, 0, -1, -1, -1, 4}, {1, 0, -1, -1, -1, 2}, {3, kBeat + speed, 3, onStep, -1, 8}}, beat);
    };
    const Node stock {
        "ProjectData", {{"versionNo", Var::ofInt(3)}},
        {scene(0, 8, 2), scene(1, 2, 6), interop_test::retrigScene(2, "one", {{3, kBeat + 4, 3, 4, -1}}, {{0}}),
         interop_test::retrigScene(3, "other", {{3, kBeat + 4, 5, 8, -1}}, {{0}})}};
    const auto bundle = interop_test::runDir() / "retrigs-uneven.sixteen";
    auto edited = interop_test::importedBy(17, stock, bundle);
    const auto right = interop_test::readBy(kImporterVersion, stock);
    const auto speedOf = [](const model::Scene& s, std::size_t track) { return s.tracks[track].seq.retriggerSpeed; };
    const auto lockOf = [](const model::Scene& s, std::size_t pattern, int track) {
        return static_cast<int>(s.patterns[pattern].lock(0, track, kSpeed)->value);
    };
    // What one is put right to, the other was read as.
    REQUIRE(speedOf(right->scenes[0], 2) == speedOf(edited->scenes[1], 2));
    REQUIRE(lockOf(right->scenes[0], 0, 2) == lockOf(edited->scenes[1], 0, 2));
    REQUIRE(lockOf(right->scenes[2], 0, 0) == lockOf(edited->scenes[3], 0, 0));

    // Copies of the second: whole, in a scene and as a pattern, and with another sample on the third track, which has more
    // steps than the others have together.
    edited->scenes[4] = edited->scenes[5] = edited->scenes[1];
    edited->scenes[5].tracks[2].playback.sample.clear();
    edited->scenes[7].patterns[3] = edited->scenes[1].patterns[0];
    // A new scene with this beat that has only the first track's sample.
    edited->scenes[6] = edited->scenes[1];
    for (std::size_t t : {1u, 2u})
        edited->scenes[6].tracks[t].playback.sample.clear();
    edited->scenes[6].patterns[0].locks.clear();
    edited->scenes[6].tracks[2].seq.retriggerCount = 3;
    // The first scene, put right by hand.
    edited->scenes[0].tracks[2].seq.retriggerSpeed = speedOf(right->scenes[0], 2);
    edited->scenes[0].patterns[0].setLock({0, 2, kSpeed, static_cast<double>(lockOf(right->scenes[0], 0, 2))});
    // The pattern of one step in an empty place, with more steps on other tracks, and new ones that have this step and that
    // speed too, but no RETRIGGER CNT of that step or another.
    for (std::size_t p : {3u, 4u, 5u})
    {
        edited->scenes[2].patterns[p] = edited->scenes[2].patterns[0];
        for (std::size_t t : {4u, 5u})
            edited->scenes[2].patterns[p].cells[t][8].trig = model::Trig::Full;
    }
    std::erase_if(edited->scenes[2].patterns[4].locks, [](const auto& lock) { return lock.slot != kSpeed; });
    edited->scenes[2].patterns[5].setLock({0, 0, model::LockSlot::RetriggerCount, 2});
    // That pattern alone, at another RETRIGGER CNT. The original, put right by hand, with more steps and the CNT of the
    // fourth scene's.
    edited->scenes[2].patterns[6] = edited->scenes[2].patterns[0];
    edited->scenes[2].patterns[6].setLock({0, 0, model::LockSlot::RetriggerCount, 2});
    edited->scenes[2].patterns[0].cells = edited->scenes[2].patterns[3].cells;
    edited->scenes[2].patterns[0].setLock({0, 0, model::LockSlot::RetriggerCount, 5});
    edited->scenes[2].patterns[0].setLock({0, 0, kSpeed, static_cast<double>(lockOf(right->scenes[2], 0, 0))});
    REQUIRE(store::saveBundle(*edited, bundle));
    auto opened = store::openBundle(bundle);
    REQUIRE(opened);
    CHECK(correctRetrigSpeeds(opened.value(), bundle) > 0);
    const auto& scenes = opened->project->scenes;
    CHECK(speedOf(scenes[0], 2) == speedOf(right->scenes[0], 2));
    CHECK(lockOf(scenes[0], 0, 2) == lockOf(right->scenes[0], 0, 2));
    for (std::size_t s : {4u, 5u})
    {
        CAPTURE(s);
        CHECK(speedOf(scenes[s], 2) == speedOf(right->scenes[1], 2));
        CHECK(lockOf(scenes[s], 0, 2) == lockOf(right->scenes[1], 0, 2));
    }
    CHECK(lockOf(scenes[7], 3, 2) == lockOf(right->scenes[1], 0, 2));
    CHECK(speedOf(scenes[6], 2) == speedOf(edited->scenes[6], 2));
    CHECK(speedOf(scenes[1], 2) == speedOf(right->scenes[1], 2));
    CHECK(lockOf(scenes[1], 0, 2) == lockOf(right->scenes[1], 0, 2));
    for (std::size_t p : {0u, 3u, 6u})
    {
        CAPTURE(p);
        CHECK(lockOf(scenes[2], p, 0) == lockOf(right->scenes[2], 0, 0));
    }
    for (std::size_t p : {4u, 5u})
    {
        CAPTURE(p);
        CHECK(scenes[2].patterns[p] == edited->scenes[2].patterns[p]);
    }
}
