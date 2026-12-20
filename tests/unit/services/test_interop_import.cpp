// The stock importer against synthetic fixtures: MIDI and AS-1 rigs (every MIDI lock slot, bank/program 0, a bad
// channel entry), sample-track locks (cents, frames with a high part, envelope indices), older StepData layouts, and
// the report of everything that did not map one to one.
#include "services/interop/sp16/Importer.h"

#include "InteropFixtures.h"
#include "model/LfoLaw.h"
#include "model/SliceTable.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/StepMatrix.h"

#include <catch_amalgamated.hpp>

#include <cstdio>

using namespace services::interop::sp16;
using model::LockSlot;

namespace
{
Imported importFixture(const interop_test::Generated& g, const ImportOptions& o = {})
{
    auto r = importPrj(interop_test::bytesOf(g.prj), o);
    INFO((r ? std::string() : r.error().message));
    REQUIRE(r);
    return std::move(r.value());
}

double lockValue(const model::Pattern& p, int step, int track, LockSlot s)
{
    const auto* l = p.lock(step, track, s);
    return l != nullptr ? l->value : -99999.0;
}

bool reported(const MigrationReport& r, std::string_view pathPart, std::string_view rulePart = {})
{
    for (const auto& i : r.items())
        if (i.path.find(pathPart) != std::string::npos && i.rule.find(rulePart) != std::string::npos)
            return true;
    return false;
}
} // namespace

TEST_CASE("import: MIDI and AS-1 tracks keep their notes, velocities and MIDI locks (I1, I3, I4, I5)", "[services][interop]")
{
    INTEROP_FIXTURE(g, "midi");
    const auto im = importFixture(g);
    const auto& p = *im.project;
    if (std::getenv("IMPORT_REPORT") != nullptr)
        std::fputs(im.report.toText().c_str(), stdout);
    const auto& sc = p.scenes[0];
    CHECK(sc.name == "RIG");
    CHECK(p.settings.tempo == 98.0);
    CHECK(p.origin.format == "sp16-prj");
    CHECK(p.origin.importer == kImporterVersion);
    CHECK(p.origin.sourceVersion == 3);

    CHECK(sc.tracks[0].type == model::TrackType::Sample);
    CHECK(sc.tracks[1].type == model::TrackType::Midi);
    CHECK(sc.tracks[2].type == model::TrackType::As1); // not MIDI + drum map (I4)
    CHECK(sc.tracks[3].type == model::TrackType::Thru);
    CHECK(sc.tracks[0].lfo.destination == "playback.pitch");
    CHECK(sc.tracks[0].lfo.speed == 127);
    CHECK(sc.tracks[0].lfo.depth == 63);
    CHECK(sc.tracks[1].lfo.destination == "midi.pitchBend");
    CHECK(sc.tracks[2].lfo.destination == "midi.cc2.p6");
    CHECK(sc.tracks[3].lfo.destination == "send.amount");
    CHECK(sc.tracks[4].lfo.destination == "playback.start");
    CHECK(sc.tracks[5].lfo.destination.empty()); // MIDI velocity does not apply to a sample track
    CHECK(sc.tracks[6].lfo.destination == "playback.length");
    CHECK(lfoId(sc.tracks[4]) == 11);
    CHECK(lfoId(sc.tracks[6]) == 13);
    CHECK_FALSE(reported(im.report, "LfoData.destination", "playback.start is unavailable"));
    CHECK_FALSE(reported(im.report, "LfoData.destination", "playback.length is unavailable"));
    CHECK(reported(im.report, "LfoData.destination", "midi.velocity is unavailable"));

    CHECK(sc.tracks[0].chokeGroup == 1);
    CHECK(sc.tracks[1].chokeGroup == 4);
    CHECK(sc.tracks[2].chokeGroup == 0);
    const auto& chromatic = sc.tracks[1].midiScale;
    const auto& ionian = sc.tracks[2].midiScale;
    namespace scales = model::scales;
    CHECK(scales::midiPadNote(0, scales::scaleMask(chromatic.type), chromatic.rootNote,
                             chromatic.position, chromatic.degreeOffset) == 67);
    CHECK(scales::midiPadNote(0, scales::scaleMask(ionian.type), ionian.rootNote,
                             ionian.position, ionian.degreeOffset) == 50);
    CHECK(scales::midiPadNote(8, scales::scaleMask(ionian.type), ionian.rootNote,
                             ionian.position, ionian.degreeOffset) == 63);

    const auto& midi = sc.tracks[1].midi;
    CHECK(midi.notes == std::array<int, base::kMidiNotesPerStep> {48, 7, -5, 0});
    CHECK(midi.velocity == 94);
    CHECK(midi.length == 2.0); // 8 quarter steps
    CHECK(midi.pitchBend == -2000);
    CHECK(midi.cc1[3].cc == 99);
    CHECK(midi.cc1[3].value == 12);
    CHECK(midi.cc1[3].active);
    CHECK(midi.bankMsb == 0); // stock 0 is a bank, sent (I5)
    CHECK(midi.program == 0);
    CHECK(sc.tracks[2].midi.bankLsb == 3);
    CHECK(sc.tracks[2].midi.program == 5);
    CHECK(sc.tracks[2].midi.velocity == 0);

    const auto& pat = sc.patterns[0];
    // MIDI track, step 1: every slot by the MIDI table; 16–18 are CC locks, not high parts.
    CHECK(pat.cells[1][0].trig == model::Trig::Full);
    CHECK(pat.cells[1][0].velocity == 127); // stock MIDI velocity belongs to the lock, not the trigger
    CHECK(lockValue(pat, 0, 1, LockSlot::MidiNote) == 64.0); // absolute, not cents (I1)
    CHECK(lockValue(pat, 0, 1, LockSlot::Note2) == 4.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::PitchBend) == -1000.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::MidiLength) == 2.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::Aftertouch) == 70.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::LfoSpeed) == 25.0);
    CHECK(lockValue(pat, 1, 1, LockSlot::LfoDepth) == 3.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::Cc1P3) == 10.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::Cc1P6) == 33.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::Cc2P1) == 44.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::Cc2P2) == 55.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::Cc2P6) == 127.0);
    CHECK(pat.lock(0, 1, LockSlot::Start) == nullptr);
    CHECK(pat.lock(0, 1, LockSlot::Pitch) == nullptr);
    CHECK(lockValue(pat, 0, 1, LockSlot::MidiVelocity) == 14.0);
    CHECK(pat.cells[1][4].trig == model::Trig::Half);
    // AS-1: a note lock and a velocity; a PARAM step (locks only).
    CHECK(lockValue(pat, 8, 2, LockSlot::MidiNote) == 60.0);
    CHECK(pat.cells[2][8].velocity == 127);
    CHECK(lockValue(pat, 8, 2, LockSlot::MidiVelocity) == 0.0);
    CHECK(lockValue(pat, 8, 2, LockSlot::LfoSpeed) == 64.0);
    CHECK(lockValue(pat, 8, 2, LockSlot::LfoDepth) == 0.0);
    CHECK(pat.cells[2][12].trig == model::Trig::Param);
    CHECK(lockValue(pat, 12, 2, LockSlot::Cc2P1) == 100.0);
    // Sample track: the sample table (cents → semitones, frames with the high part, envelope indices).
    CHECK(lockValue(pat, 0, 0, LockSlot::Pitch) == 12.0);
    CHECK(lockValue(pat, 0, 0, LockSlot::Start) == 1500000.0);
    CHECK(lockValue(pat, 0, 0, LockSlot::SendAmount) == 40.0); // stock slot 15 (13 is VOLUME)
    CHECK(lockValue(pat, 0, 0, LockSlot::Attack) == 64.0);
    CHECK(lockValue(pat, 0, 0, LockSlot::Hold) == 128.0); // INFINITY
    const auto speed = lockValue(pat, 0, 0, LockSlot::LfoSpeed);
    CHECK(speed == 127.0);
    CHECK_FALSE(model::lfo::extendedSpeed(speed));
    CHECK(model::lfo::syncQuarters(static_cast<float>(speed)) == 0.125);
    CHECK(lockValue(pat, 0, 0, LockSlot::LfoDepth) == 64.0);
    CHECK(pat.lock(0, 0, LockSlot::Loop) == nullptr);
    CHECK(pat.lock(0, 0, LockSlot::TriggerMode) == nullptr);
    CHECK(pat.cells[0][0].velocity == 127);

    // Counts and the report.
    const auto& c = im.report.counts;
    CHECK(c.midiTracks == 1);
    CHECK(c.as1Tracks == 1);
    CHECK(c.thruTracks == 1);
    CHECK(c.notes == 4); // MIDI/AS-1 triggers (the PARAM step is not a note)
    CHECK(c.droppedLocks == 0);
    CHECK(c.samples == 1);
    CHECK(c.samplesMissing == 1);
    CHECK(im.report.headline().find("(1 MIDI, 1 AS-1)") != std::string::npos);
    // One bad channel entry costs only that entry (I6).
    CHECK(p.midi.input.channels[12] == 13);
    CHECK(p.midi.input.channels[13] == 14); // the default
    CHECK(p.midi.input.channels[14] == 15);
    CHECK(reported(im.report, "Input.channelNo[14]"));
}

TEST_CASE("import: sample velocity defaults follow LOOP only when a project omits the switch", "[interop][velocity]")
{
    const Node loop {"PlaybackData", {{"bLoop", Var::ofBool(true)}}, {}};
    const Node on {"AmpEnvelopeData", {{"bVelocityEffective", Var::ofBool(true)}}, {}};
    const Node off {"AmpEnvelopeData", {{"bVelocityEffective", Var::ofBool(false)}}, {}};
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {{"SceneData0", {}, {
        {"TrackData0", {}, {loop}},
        {"TrackData1", {}, {loop, on}},
        {"TrackData2", {}, {off}},
        {"TrackData3", {}, {{"AmpEnvelopeData", {}, {}}}},
    }}}};
    const auto imported = importTree(stock);
    REQUIRE(imported);
    const auto& tracks = imported.value().project->scenes[0].tracks;
    REQUIRE(tracks[0].playback.loop);
    CHECK_FALSE(tracks[0].ampEnv.velocitySensitive);
    CHECK(tracks[1].ampEnv.velocitySensitive);
    CHECK_FALSE(tracks[2].ampEnv.velocitySensitive);
    CHECK(tracks[3].ampEnv.velocitySensitive);
}

TEST_CASE("import: samples resolve once per URL; unknown properties are reported, not dropped", "[services][interop]")
{
    INTEROP_FIXTURE(g, "basic");
    int calls = 0;
    ImportOptions o;
    o.samples = [&](const std::string& url, MigrationReport&) -> std::optional<model::SampleRef>
    {
        ++calls;
        return model::SampleRef {"sha256:" + url, "$Lib/" + url.substr(url.rfind('/') + 1), "x", {}};
    };
    const auto im = importFixture(g, o);
    CHECK(calls == 2);
    CHECK(im.report.counts.samplesMissing == 0);
    const auto& tr = im.project->scenes[0].tracks[0];
    CHECK(tr.playback.sample == "sha256:$Ext0/%Smp/kick.wav");
    CHECK(im.project->sample(tr.playback.sample) != nullptr);
    CHECK(im.project->scenes[0].patterns[0].cells[0][0].trig == model::Trig::Full);
    CHECK(lockValue(im.project->scenes[0].patterns[0], 8, 0, LockSlot::SendAmount) == 40.0); // stock slot 15
}

TEST_CASE("import: the unit's SWING and QUANTIZE units", "[services][interop][transport]")
{
    // Stock 1.60, observed: SWING is saved as shown, 0–100 %, and every second step is late by swing / 300 of a step,
    // as this app counts it; QUANTIZE and PATTERN QUANTIZE are packed hi/lo ratios of a beat, the values its saves held
    // for each choice.
    using Q = model::QuantizeUnit;
    const auto ratio = [](int hi, int lo) { return Var::ofInt((hi << 16) | lo); };
    const auto read = [&](Var swing, Var pad, Var pattern, StockProjectLayout layout = {})
    {
        const Node stock {"ProjectData",
                          {{"versionNo", Var::ofInt(3)},
                           {"swingRate", std::move(swing)},
                           {"padQuantizeUnit", std::move(pad)},
                           {"patternQuantizeUnit", std::move(pattern)}},
                          {}};
        auto im = importTree(stock, {.layout = layout});
        REQUIRE(im);
        return std::move(im.value());
    };
    const auto settings = [](const Imported& im) { return im.project->settings; };
    const auto number = [](const Node& n, std::string_view name)
    {
        const auto* v = n.prop(name);
        REQUIRE(v != nullptr);
        return v->t == Var::T::Double ? v->d : static_cast<double>(v->i);
    };

    SECTION("SWING: the unit's number")
    {
        const auto exact = read(Var::ofInt(52), ratio(1, 4), ratio(16, 1));
        CHECK(settings(exact).swing == 52);
        CHECK_FALSE(reported(exact.report, "swingRate"));
        CHECK(settings(read(Var::ofInt(100), ratio(1, 4), ratio(16, 1))).swing == 100);
        CHECK(settings(read(Var::ofDouble(0.0), ratio(1, 4), ratio(16, 1))).swing == 0);
        const auto fraction = read(Var::ofDouble(51.6), ratio(1, 4), ratio(16, 1));
        CHECK(settings(fraction).swing == 52);
        CHECK(reported(fraction.report, "swingRate", "rounded"));
        const auto over = read(Var::ofInt(101), ratio(1, 4), ratio(16, 1));
        CHECK(settings(over).swing == 0);
        CHECK(reported(over.report, "swingRate", "0–100"));
    }
    SECTION("QUANTIZE: OFF, 1/32, 1/16T, 1/16, 1/8T, 1/8")
    {
        const std::pair<std::pair<int, int>, Q> cases[] = {{{1, 192}, Q::Off},          {{1, 8}, Q::ThirtySecond},
                                                           {{1, 6}, Q::SixteenthTriplet}, {{1, 4}, Q::Step},
                                                           {{1, 3}, Q::EighthTriplet},    {{1, 2}, Q::Eighth}};
        for (const auto& [r, unit] : cases)
        {
            INFO(r.first << "/" << r.second);
            const auto im = read(Var::ofInt(0), ratio(r.first, r.second), ratio(16, 1));
            CHECK(settings(im).padQuantize == unit);
            CHECK_FALSE(reported(im.report, "padQuantizeUnit"));
        }
        const auto unknown = read(Var::ofInt(0), ratio(1, 16), ratio(16, 1)); // the unit shows OFF
        CHECK(settings(unknown).padQuantize == Q::Off);
        CHECK(reported(unknown.report, "padQuantizeUnit", "shows OFF"));
    }
    SECTION("PATTERN QUANTIZE: STEP, BAR, PATTERN")
    {
        CHECK(settings(read(Var::ofInt(0), ratio(1, 4), ratio(1, 4))).patternQuantize == Q::Step);
        CHECK(settings(read(Var::ofInt(0), ratio(1, 4), ratio(4, 1))).patternQuantize == Q::Bar);
        CHECK(settings(read(Var::ofInt(0), ratio(1, 4), ratio(16, 1))).patternQuantize == Q::Pattern);
        const auto unknown = read(Var::ofInt(0), ratio(1, 4), ratio(1, 1)); // the unit shows PATTERN
        CHECK(settings(unknown).patternQuantize == Q::Pattern);
        CHECK(reported(unknown.report, "patternQuantizeUnit", "shows PATTERN"));
    }
    SECTION("importers before 14 (an earlier release's export): this app's SWING, whole-note ratios")
    {
        StockProjectLayout legacy;
        legacy.transport = StockTransportLayout::Legacy;
        const auto im = read(Var::ofInt(52), ratio(1, 16), ratio(1, 1), legacy);
        CHECK(settings(im).swing == 52);
        CHECK(settings(im).padQuantize == Q::Step);
        CHECK(settings(im).patternQuantize == Q::Bar);
        const auto over = read(Var::ofInt(80), ratio(1, 16), ratio(1, 1), legacy); // past that importer's 0–75
        CHECK(settings(over).swing == 0);
        CHECK(reported(over.report, "swingRate", "outside 0–75"));
    }
    SECTION("an export writes the unit's units, and reads back the same")
    {
        for (const auto unit : {Q::Off, Q::ThirtySecond, Q::SixteenthTriplet, Q::Step, Q::EighthTriplet, Q::Eighth})
        {
            auto p = model::newProject();
            p->settings.swing = 52;
            p->settings.padQuantize = unit;
            p->settings.patternQuantize = Q::Bar;
            auto e = exportTree(*p, nullptr);
            REQUIRE(e);
            CHECK(number(e.value().tree, "swingRate") == 52.0);
            CHECK(number(e.value().tree, "patternQuantizeUnit") == ((4 << 16) | 1));
            auto back = importTree(e.value().tree);
            REQUIRE(back);
            CHECK(back.value().project->settings.swing == 52);
            CHECK(back.value().project->settings.padQuantize == unit);
            CHECK(back.value().project->settings.patternQuantize == Q::Bar);
        }
        auto p = model::newProject();
        p->settings.swing = 150; // beyond the unit's 100 %, a third of a step
        p->settings.padQuantize = Q::Beat;
        p->settings.patternQuantize = Q::Off;
        auto e = exportTree(*p, nullptr);
        REQUIRE(e);
        CHECK(number(e.value().tree, "swingRate") == 100.0);
        CHECK(number(e.value().tree, "padQuantizeUnit") == ((1 << 16) | 2));
        CHECK(number(e.value().tree, "patternQuantizeUnit") == ((1 << 16) | 4));
        CHECK(reported(e.value().report, "swingRate", "reaches 100 %"));
        CHECK(reported(e.value().report, "padQuantizeUnit", "nearest"));
        CHECK(reported(e.value().report, "patternQuantizeUnit", "nearest"));
    }
    SECTION("an older import's untouched SWING and QUANTIZE go back as the original's")
    {
        // Importer 13 read the unit's 52 % as 52, its 1/16 (1/4 of a beat) as BEAT and its BAR (4/1) as PATTERN.
        const Node original {"ProjectData",
                             {{"versionNo", Var::ofInt(3)},
                              {"swingRate", Var::ofInt(52)},
                              {"padQuantizeUnit", ratio(1, 4)},
                              {"patternQuantizeUnit", ratio(4, 1)}},
                             {}};
        for (const int importer : {13, kImporterVersion})
        {
            INFO("importer " << importer);
            StockProjectLayout layout;
            if (importer < kStockTransportImporterVersion)
                layout.transport = StockTransportLayout::Legacy;
            auto im = importTree(original, {.layout = layout});
            REQUIRE(im);
            auto& p = *im.value().project;
            p.origin.importer = importer;
            auto e = exportTree(p, &original);
            REQUIRE(e);
            CHECK(number(e.value().tree, "swingRate") == 52.0);
            CHECK(number(e.value().tree, "padQuantizeUnit") == ((1 << 16) | 4));
            CHECK(number(e.value().tree, "patternQuantizeUnit") == ((4 << 16) | 1));
            p.settings.swing = 20; // changed here
            e = exportTree(p, &original);
            REQUIRE(e);
            CHECK(number(e.value().tree, "swingRate") == 20.0);
        }
    }
}

TEST_CASE("import: invalid arranger tempos keep the preceding tempo", "[services][interop][arranger-interop]")
{
    const std::array sections {SectionRecord::row(1, 0, 1, 5.0f), SectionRecord::row(2, 0, 1, 500.0f),
                               SectionRecord::row(3, 0, 1, 96.0f)};
    const Node arrangement {"ArrangementData0",
                            {{"length", Var::ofInt(static_cast<std::int32_t>(sections.size()))},
                             {"Sections", Var::ofBinary(encodeSections(sections))}},
                            {}};
    const Node project {"ProjectData", {}, {arrangement}};
    const auto im = importTree(project);
    REQUIRE(im);
    const auto& rows = im.value().project->arrangement.sections;
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].scene == 1);
    CHECK_FALSE(rows[0].bpm);
    CHECK_FALSE(rows[1].bpm);
    CHECK(rows[2].bpm == 96.0);
    CHECK(reported(im.value().report, "Arrangement.Sections.bpm", "outside the playback range"));
}

TEST_CASE("import: stock slice boundaries, pad offset and frame locks", "[services][interop][slice]")
{
    INTEROP_FIXTURE(g, "slices");
    const auto im = importFixture(g);
    const auto& scene = im.project->scenes[0];
    CHECK(scene.tracks[0].slices.gridCount == 4);
    CHECK(scene.tracks[0].slices.grids == std::vector<std::int64_t> {2, 2300000, 3, 4799872});
    CHECK(scene.tracks[1].slices.gridCount == 16);
    CHECK(scene.tracks[1].slices.grids == std::vector<std::int64_t> {model::slice::kAddedTag, 200});
    CHECK(scene.tracks[1].slices.padOffset == 1);
    CHECK(scene.tracks[2].slices.grids.empty());
    CHECK(scene.tracks[3].slices.gridCount == 32);
    CHECK(scene.tracks[3].slices.grids.empty());
    CHECK(scene.tracks[3].slices.padOffset == 3);
    // A table whose first boundary is after frame 0: slice 1 starts there (a moved start, kept in the grid).
    CHECK(scene.tracks[4].slices.gridCount == 3);
    CHECK(scene.tracks[4].slices.grids == std::vector<std::int64_t> {0, 1000, 1, 5000, 2, 9000});
    CHECK_FALSE(reported(im.report, "Track 5 › SliceData.grids"));
    CHECK_FALSE(reported(im.report, "Track 1 › SliceData.grids"));
    CHECK(reported(im.report, "SliceData.grids", "invalid slice boundary table"));

    CHECK(lockValue(scene.patterns[0], 0, 0, LockSlot::Start) == 4799872.0);
    CHECK(lockValue(scene.patterns[0], 0, 0, LockSlot::LoopStart) == 4799872.0);
    CHECK(lockValue(scene.patterns[0], 0, 0, LockSlot::Length) == 128.0);

    const auto original = readContainer(interop_test::bytesOf(g.prj));
    REQUIRE(original);
    const auto exported = exportTree(*im.project, &original.value());
    REQUIRE(exported);
    CHECK_FALSE(reported(exported.value().report, "SliceData.grids"));
    const auto again = importTree(exported.value().tree);
    REQUIRE(again);
    CHECK(again.value().project->scenes[0].tracks[0].slices == scene.tracks[0].slices);
    CHECK(again.value().project->scenes[0].tracks[1].slices == scene.tracks[1].slices);
    CHECK(again.value().project->scenes[0].tracks[4].slices == scene.tracks[4].slices);
}

TEST_CASE("import: a version 1 project's steps (112-byte records) import like version 3", "[services][interop]")
{
    INTEROP_FIXTURE(g, "midi");
    auto tree = readContainer(interop_test::bytesOf(g.prj));
    REQUIRE(tree);
    auto& root = tree.value();
    interop_test::toVersion1(root);
    auto im = importTree(root);
    REQUIRE(im);
    const auto& pat = im.value().project->scenes[0].patterns[0];
    CHECK(im.value().project->origin.sourceVersion == 1);
    CHECK(lockValue(pat, 0, 1, LockSlot::MidiNote) == 64.0);  // slots 0–12 are there
    CHECK(lockValue(pat, 0, 1, LockSlot::MidiVelocity) == 14.0);
    CHECK(pat.lock(0, 1, LockSlot::Cc1P6) == nullptr);       // slot 16: version 1 has no such word
    CHECK(lockValue(pat, 0, 0, LockSlot::Start) == 88800.0); // the high part (slot 16) is not in version 1
    CHECK(lockValue(pat, 8, 2, LockSlot::MidiNote) == 60.0);
    CHECK(pat.cells[2][12].trig == model::Trig::Off); // its only lock was in slot 17
}

TEST_CASE("import: what is not a project is refused", "[services][interop]")
{
    CHECK_FALSE(importPrj(asBytes("vltrgzip-but-not-zlib")));
    CHECK_FALSE(importPrj(asBytes("RIFF")));
    Node n;
    n.type = "SceneData";
    CHECK_FALSE(importTree(n));
    CHECK(lfoTarget(100)->key == "fx1.p1");
    CHECK(lfoTarget(212)->key == "fx2.p1");
    CHECK(lfoTarget(155)->key == "fx1.p6");
    CHECK_FALSE(lfoTarget(154));
    CHECK_FALSE(lfoTarget(7));
}

TEST_CASE("import: every synthetic fixture imports; observed-schema files leave nothing unmapped", "[services][interop]")
{
    for (const char* name : {"basic", "full", "sparse", "observed", "legacy", "lfo", "midi"})
    {
        INFO(name);
        INTEROP_FIXTURE(g, name);
        const auto im = importFixture(g);
        if (std::getenv("IMPORT_REPORT") != nullptr)
            std::printf("── %s\n%s", name, im.report.toText().c_str());
        CHECK(im.report.counts.scenes > 0);
    }
}

// Every row of every StockIR table is read by at least one fixture: a row no file exercises is a spelling nobody has
// checked (plan §11.4). The fixtures together must also reach every table.
TEST_CASE("import: the fixtures cover every StockIR descriptor row", "[services][interop]")
{
    std::vector<ir::TableCoverage> cov;
    for (const char* name : {"basic", "full", "sparse", "observed", "legacy", "lfo", "midi"})
    {
        INTEROP_FIXTURE(g, name);
        auto root = readContainer(interop_test::bytesOf(g.prj));
        REQUIRE(root);
        MigrationReport report;
        REQUIRE(ir::read(root.value(), report, &cov));
    }
    std::string missing;
    for (const auto& t : cov)
        for (std::size_t k = 0; k < t.rows.size(); ++k)
            if (t.hits[k] == 0)
                missing += std::string(t.table) + "." + std::string(t.rows[k]) + "\n";
    std::string tables;
    for (const auto& t : cov)
        tables += std::string(t.table) + " ";
    INFO("tables read: " << tables);
    INFO("rows no fixture reads:\n" << missing);
    CHECK(missing.empty());
    CHECK(cov.size() == ir::kTableCount);
}

TEST_CASE("import: ribbon items, look-ahead and the routing table's output (full fixture)", "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    const auto im = importFixture(g);
    const auto& p = *im.project;
    CHECK(p.ribbon.user[1][3].top == 0.75);
    CHECK(p.ribbon.user[1][3].bottom == 0.25);
    CHECK(p.ribbon.user[0][0].top == 1.0); // void in the file: the default
    CHECK(p.scenes[0].tracks[0].insertFx[0].lookAhead);
    CHECK(p.scenes[0].tracks[2].output == model::OutputAssign::Master); // RoutingData wins over TrackData
    CHECK(reported(im.report, "TrackRoutingData2.assignableOutCh", "routing table"));
}
