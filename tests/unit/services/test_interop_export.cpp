// The stock exporter: an unedited import exports to the original tree exactly; edits survive export → import while
// everything else of the original (unknown properties and nodes, locks in slots freesp16 does not know, clamped
// values) stays; a project made in freesp16 exports a complete observed-schema tree that imports back the same.
// The property test of plan §11.4: import(export(import(x))) == import(x).
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/ProjectSidecar.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/universal/sp16app/TristanSidecar.h"

#include "InteropCompare.h"
#include "InteropFixtures.h"
#include "model/InputCodes.h"
#include "params/MidiFx.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/store/Bundle.h"
#include "services/store/Cbor.h"
#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <set>

using namespace services::interop::sp16;
using model::LockSlot;
using interop_test::firstDiff;
using interop_test::sameProject;

namespace
{
constexpr const char* kFixtures[] = {"basic", "full", "sparse", "observed", "legacy", "lfo", "midi"};

Node treeOf(const interop_test::Generated& g)
{
    auto t = readContainer(interop_test::bytesOf(g.prj));
    REQUIRE(t);
    return std::move(t.value());
}

std::unique_ptr<model::Project> importOf(const Node& tree)
{
    auto r = importTree(tree);
    REQUIRE(r);
    return std::move(r.value().project);
}

Exported exportOf(const model::Project& p, const Node* original)
{
    auto r = exportTree(p, original);
    INFO((r ? std::string() : r.error().message));
    REQUIRE(r);
    return std::move(r.value());
}

const Node* child(const Node& n, std::string_view type)
{
    for (const auto& c : n.children)
        if (c.type == type)
            return &c;
    return nullptr;
}
} // namespace

TEST_CASE("export: an unedited import gives back the original tree, for every fixture", "[services][interop]")
{
    for (const char* name : kFixtures)
    {
        INFO(name);
        INTEROP_FIXTURE(g, name);
        const auto tree = treeOf(g);
        const auto p = importOf(tree);
        const auto e = exportOf(*p, &tree);
        const auto diff = firstDiff(tree, e.tree);
        INFO(diff);
        CHECK(diff.empty());
        if (std::getenv("EXPORT_REPORT") != nullptr)
            std::printf("── %s\n%s", name, e.report.toText().c_str());
    }
}

TEST_CASE("export: changing LOOP preserves a velocity override on a sparse track", "[services][interop][shared]")
{
    const bool loop = GENERATE(false, true);
    CAPTURE(loop);
    const Node playback {"PlaybackData", {{"bLoop", Var::ofBool(loop)}}, {}};
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {{"SceneData0", {}, {{"TrackData0", {}, {playback}}}}}};
    auto project = importOf(stock);
    auto& track = project->scenes[0].tracks[0];
    REQUIRE(track.ampEnv.velocitySensitive == ! loop);
    CHECK(exportOf(*project, &stock).tree == stock);
    track.playback.loop = ! loop; // the user chose the old velocity value after changing LOOP
    auto exported = exportOf(*project, &stock);
    const auto restored = importOf(exported.tree);
    CHECK(restored->scenes[0].tracks[0].playback.loop == ! loop);
    CHECK(restored->scenes[0].tracks[0].ampEnv.velocitySensitive == ! loop);
}

TEST_CASE("export: native bars 5–8 are reported without extending the stock matrix", "[services][interop]")
{
    auto p = model::newProject();
    auto& pat = p->scenes[0].patterns[0];
    pat.length = 128;
    pat.cells[0][63].trig = model::Trig::Full;
    pat.cells[0][64].trig = model::Trig::Full;
    pat.cells[0][127].trig = model::Trig::Half;
    pat.setLock({127, 0, LockSlot::Volume, 77.0});

    const auto e = exportOf(*p, nullptr);
    const auto stock = importOf(e.tree);
    const auto& restored = stock->scenes[0].patterns[0];
    CHECK(restored.length == kStepCount);
    CHECK(restored.cells[0][63].trig == model::Trig::Full);
    CHECK(restored.cells[0][64].empty());
    CHECK(restored.cells[0][127].empty());
    CHECK(e.report.counts.steps == 1);
    CHECK(e.report.counts.droppedLocks == 1);
    CHECK(e.report.toText().find("stock patterns store up to 64 steps") != std::string::npos);
    CHECK(pat.length == 128);
}

TEST_CASE("export: import(export(import(x))) == import(x) (and the same bytes again)", "[services][interop]")
{
    for (const char* name : kFixtures)
    {
        INFO(name);
        INTEROP_FIXTURE(g, name);
        const auto tree = treeOf(g);
        const auto p = importOf(tree);
        const auto e = exportOf(*p, &tree);
        const auto again = importOf(e.tree);
        sameProject(*p, *again);
        const auto e2 = exportOf(*again, &e.tree);
        CHECK(writeContainer(e2.tree) == writeContainer(e.tree));
    }
}

TEST_CASE("export: edits survive; unknown properties, nodes and lock slots of the original stay", "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    const auto tree = treeOf(g);
    auto p = importOf(tree);
    auto& sc = p->scenes[0];
    p->settings.tempo = 97.5;
    p->settings.swing = 60;
    sc.name = "EDIT";
    sc.tracks[0].volume = 77;
    sc.tracks[0].chokeGroup = 0;
    sc.tracks[0].playback.loop = false;
    sc.tracks[0].insertFx[0].type = model::EffectType::MultiModeFilter;
    sc.tracks[0].insertFx[0].type1 = 2;
    sc.tracks[0].insertFx[0].params[0] = 0.75;
    sc.tracks[4].type = model::TrackType::As1; // a sample track becomes AS-1: it plays AUDIO IN
    sc.tracks[4].synthInput = model::input::kSynthInputStereo;
    sc.tracks[4].midi.notes[0] = 36;
    sc.tracks[4].midi.length = 2.5;
    auto& pat = sc.patterns[0];
    pat.cells[0][9].trig = model::Trig::Half;
    pat.setLock({9, 0, LockSlot::Pitch, -5.0, model::LockChange::Revert});
    pat.setLock({9, 0, LockSlot::Start, 3'000'000.0, model::LockChange::Revert}); // a high part
    pat.setLock({9, 0, LockSlot::Fx1P2, 1048576.0 / kValueFull, model::LockChange::Revert}); // a 22-bit step
    pat.cells[4][0].trig = model::Trig::Full;
    pat.setLock({0, 4, LockSlot::MidiVelocity, 90.0, model::LockChange::Revert});
    pat.setLock({0, 4, LockSlot::MidiNote, 40.0, model::LockChange::Revert});
    pat.clearLock(4, 0, LockSlot::Volume); // the fixture's step 5 lock

    const auto e = exportOf(*p, &tree);
    const auto q = importOf(e.tree);
    sc.tracks[4].synthInput = model::input::kSynthInputOff; // the sidecar's: no stock field
    sameProject(*p, *q);
    CHECK(q->scenes[0].tracks[4].type == model::TrackType::As1);
    const auto* velocity = q->scenes[0].patterns[0].lock(0, 4, LockSlot::MidiVelocity);
    REQUIRE(velocity != nullptr);
    CHECK(velocity->value == 90.0);
    CHECK(q->scenes[0].tracks[0].chokeGroup == 0);

    // Kept from the original: the unknown property and node, the clamped monitor volume, the unknown track mode.
    const auto* scene0 = child(e.tree, "SceneData0");
    REQUIRE(scene0 != nullptr);
    const auto* t6 = child(*scene0, "TrackData5");
    REQUIRE(t6 != nullptr);
    REQUIRE(t6->prop("futureField") != nullptr);
    CHECK(t6->prop("futureField")->i == 123456789012);
    CHECK(child(e.tree, "MysteryData") != nullptr);
    REQUIRE(e.tree.prop("monitorVolume") != nullptr);
    CHECK(e.tree.prop("monitorVolume")->i == 300);
    const auto* t2 = child(*scene0, "TrackData1");
    REQUIRE(t2 != nullptr);
    CHECK(t2->prop("trackMode")->s == "Granular");
    // The edited track 1 kept its property spelling and order; the edited value is there.
    const auto* t1 = child(*scene0, "TrackData0");
    REQUIRE(t1 != nullptr);
    CHECK(t1->prop("volume")->i == 77);
    CHECK(t1->prop("chokeGroup")->i == -1);
    // Locks in slots freesp16 does not know survive an edited pattern: the fixture's step 7 slot 16 word (a
    // high part without a low one on a sample track).
    const auto* pd = child(*scene0, "PatternData0");
    REQUIRE(pd != nullptr);
    const auto recs = decodeSteps(pd->prop("Steps")->bin);
    REQUIRE(recs);
    const auto& r7 = recs.value()[recordIndex(6, 2)];
    CHECK_FALSE(r7.slots[16].empty);
    CHECK(r7.slots[16].value22 == 3);
    // The Start lock's high part.
    const auto& r10 = recs.value()[recordIndex(9, 0)];
    CHECK(r10.slots[1].value22 == 3'000'000 % kFrameBase);
    CHECK(r10.slots[16].value22 == 3'000'000 / kFrameBase);
    CHECK(r10.typeFlags == 11);
}

TEST_CASE("export: a project made in freesp16 gives a complete observed-schema tree", "[services][interop]")
{
    auto p = model::newProject();
    p->settings.retriggerSwing = false; // This fixture exercises the stock file alone.
    auto& sc = p->scenes[2];
    sc.name = "NEW";
    sc.bpm = 133.0;
    sc.tracks[1].type = model::TrackType::Midi;
    sc.tracks[1].midi.program = 0; // a real program, not OFF (I5)
    sc.tracks[1].midi.cc2[3] = {12, 99, true, {}};
    sc.tracks[1].midiScale.degreeOffset = 4;
    sc.tracks[1].chokeGroup = 8;
    sc.tracks[1].lfo.destination = "midi.cc2.p4";
    sc.tracks[2].type = model::TrackType::Thru;
    sc.tracks[2].lfo.destination = "send.amount";
    sc.tracks[3].lfo.destination = "fx1.p2";
    sc.tracks[3].insertFx[0].type = model::EffectType::Phaser;
    sc.tracks[5].ampEnv.hold = 1.0;
    sc.tracks[5].ampEnv.release = 64.0 / 128.0;
    sc.tracks[6].insertFx[1].type = model::EffectType::Ducker;
    sc.tracks[6].insertFx[1].type1 = 4;
    sc.routing.fxMode = model::FxMode::Send;
    sc.tracks[7].output = model::OutputAssign::Out56;
    auto& pat = sc.patterns[3];
    pat.length = 32;
    pat.trackMutes[2] = true;
    pat.cells[1][0].trig = model::Trig::Full;
    pat.cells[1][0].velocity = 64; // native trigger velocity becomes a stock velocity lock
    pat.cells[1][2].trig = model::Trig::Full;
    pat.setLock({2, 1, LockSlot::MidiVelocity, 0.0, model::LockChange::Revert});
    pat.setLock({0, 1, LockSlot::Cc2P4, 101.0, model::LockChange::Revert});
    pat.setLock({0, 1, LockSlot::MidiLength, 1.5, model::LockChange::Revert});
    pat.setLock({0, 1, LockSlot::LfoSpeed, 25.0});
    pat.setLock({0, 1, LockSlot::LfoDepth, 45.0});
    pat.cells[0][4].trig = model::Trig::Param;
    pat.setLock({4, 0, LockSlot::Attack, 30.0, model::LockChange::Revert});
    pat.setLock({4, 0, LockSlot::Release, 128.0, model::LockChange::Revert});
    p->settings.patternQuantize = model::QuantizeUnit::Bar;
    p->midi.output.channels[0] = 10;
    p->ribbon.user[0][2].top = 0.5;

    const auto e = exportOf(*p, nullptr);
    INFO(e.report.toText());
    CHECK(e.report.items().empty());
    const auto q = importOf(e.tree);
    pat.cells[1][0].velocity = 127;
    pat.setLock({0, 1, LockSlot::MidiVelocity, 64.0, model::LockChange::Revert});
    sameProject(*p, *q);
    CHECK(q->scenes[2].tracks[1].midi.program == 0);

    pat.clearLock(0, 1, LockSlot::MidiVelocity);
    const auto cleared = importOf(exportOf(*p, &e.tree).tree);
    CHECK(cleared->scenes[2].patterns[3].lock(0, 1, LockSlot::MidiVelocity) == nullptr);

    // Every node and property a real file has (the generator's observed schema), on every track of every scene.
    INTEROP_FIXTURE(g, "observed");
    const auto real = treeOf(g);
    const auto* realScene = child(real, "SceneData15");
    const auto* ourScene = child(e.tree, "SceneData15");
    REQUIRE(realScene != nullptr);
    REQUIRE(ourScene != nullptr);
    std::function<void(const Node&, const Node&, const std::string&)> covers =
        [&](const Node& a, const Node& b, const std::string& w)
    {
        for (const auto& [k, v] : a.props)
        {
            INFO(w << "." << k);
            CHECK(b.prop(k) != nullptr);
        }
        for (const auto& c : a.children)
        {
            INFO(w << " › " << c.type);
            const auto* d = child(b, c.type);
            CHECK(d != nullptr);
            if (d != nullptr)
                covers(c, *d, w + " › " + c.type);
        }
    };
    covers(*realScene, *ourScene, "SceneData15");
    for (const char* node : {"ArrangementData0", "RibbonData", "MidiSettingData"})
    {
        INFO(node);
        REQUIRE(child(real, node) != nullptr);
        REQUIRE(child(e.tree, node) != nullptr);
        covers(*child(real, node), *child(e.tree, node), node);
    }
    for (const auto& [k, v] : real.props)
    {
        INFO("ProjectData." << k);
        CHECK(e.tree.prop(k) != nullptr);
    }
}

TEST_CASE("export: what the stock cannot hold is reported", "[services][interop]")
{
    auto p = model::newProject();
    auto& t = p->scenes[0].tracks[0];
    t.type = model::TrackType::Plugin;
    t.name = "LEAD";
    t.insertFx[0].type = model::EffectType::VintagePitch;
    t.insertFx[1].type = model::EffectType::Plugin;
    t.ampEnv.hold = 127.0 / 128.0;
    t.lfo.destination = "volume";
    p->scenes[0].tracks[1].playback.sample = "sha256:abc";
    p->samples.push_back({"sha256:abc", "$Lib/a.wav", "a.wav", {}});
    auto& pat = p->scenes[0].patterns[0];
    pat.cells[2][0] = {model::Trig::Full, 80, 3, 2};
    pat.setLock({0, 2, LockSlot::LfoPhase, 10.0, model::LockChange::Revert});
    pat.setLock({0, 2, LockSlot::Volume, 10.0, model::LockChange::Glide});
    p->arrangement.sections.push_back({});
    p->midiLearn.push_back({});

    const auto e = exportOf(*p, nullptr);
    const auto text = e.report.toText();
    INFO(text);
    for (const char* rule :
         {"no stock counterpart", "the stock has no track names", "effect has no stock counterpart", "a hosted CLAP effect",
          "the stock has 127 steps", "no stock destination id", "sample not on the stock disk",
          "no stock slot for this parameter", "value-change field", "per-step velocity", "these step settings have no stock counterpart",
          "MIDI learn"})
    {
        INFO(rule);
        CHECK(text.find(rule) != std::string::npos);
    }

    // The counts are what the file holds, in the importer's terms; a re-import counts the same.
    const auto& n = e.report.counts;
    CHECK(e.report.headline().starts_with("Exported 16 scenes, 256 tracks"));
    CHECK(e.report.toJson().find("\"direction\": \"export\"") != std::string::npos);
    CHECK(n.steps == 1);
    CHECK(n.locks == 2); // VOLUME, and the step's start as OFFSET
    CHECK(n.droppedLocks == 1);
    CHECK(n.samples == 1);
    CHECK(n.samplesMissing == 1);
    const auto again = importTree(e.tree).value();
    const auto& m = again.report.counts;
    CHECK(m.scenes == n.scenes);
    CHECK(m.tracks == n.tracks);
    CHECK(m.sampleTracks == n.sampleTracks + 1); // the PLUGIN track is written as a sample track
    CHECK(m.patterns == n.patterns);
    CHECK(m.steps == n.steps);
    CHECK(m.locks == n.locks);
    CHECK_FALSE(again.report.exported);
}

TEST_CASE("export: a chord's own note velocities and lengths are one reported loss", "[services][interop][chord-notes]")
{
    auto p = model::newProject();
    auto& scene = p->scenes[0];
    scene.tracks[2].type = model::TrackType::Midi;
    scene.tracks[3].type = model::TrackType::Plugin;
    for (const std::uint8_t t : {std::uint8_t {2}, std::uint8_t {3}})
    {
        scene.patterns[0].cells[t][0] = {model::Trig::Full, 80, 0, 0};
        scene.patterns[0].setLock({0, t, LockSlot::NoteVel2, 0.5});
        scene.patterns[0].setLock({0, t, LockSlot::NoteLen1, 1.0});
        scene.patterns[0].setLock({0, t, LockSlot::NoteLen8, 2.0});
    }
    const auto e = exportOf(*p, nullptr);
    const auto text = e.report.toText();
    INFO(text);
    CHECK(text.find("6 chord-note velocities, lengths and starts") != std::string::npos);
    CHECK(text.find("a stock step has one velocity and one length") != std::string::npos);
    CHECK(text.find("no stock slot for this parameter") == std::string::npos);
    CHECK(e.report.counts.locks == 0);
    CHECK(e.report.counts.droppedLocks == 6);
}

TEST_CASE("export: a native file's numbers its enums do not name export as their defaults",
          "[services][interop][enum-values]")
{
    // A project made in DriftOS whose file holds undeclared numbers (damage, a hand edit, a newer build's value),
    // opened the way a bundle opens: through the native codec, which keeps the defaults. It exports byte for byte as
    // the same project with those defaults.
    const auto made = [](bool damaged)
    {
        auto p = model::newProject();
        auto& sc = p->scenes[0];
        auto& afs = sc.afs.emplace();
        if (! damaged)
            return p;
        afs.routeMode = static_cast<model::AfsRouteMode>(7);
        sc.tracks[1].output = static_cast<model::OutputAssign>(40);
        sc.tracks[2].insertFx[0].type = static_cast<model::EffectType>(99);
        sc.tracks[3].lfo.shape = static_cast<model::LfoShape>(12);
        sc.tracks[3].ampEnv.attackCurve = static_cast<model::EnvelopeCurve>(2);
        sc.routing.assignMode = static_cast<model::AssignMode>(2);
        return p;
    };
    const auto open = [](const model::Project& p, services::store::DecodeReport& report)
    {
        auto out = std::make_unique<model::Project>(); // a whole project: too big for the stack
        services::store::fromCbor(services::store::toCbor(p), *out, report);
        return out;
    };
    services::store::DecodeReport report, clean;
    const auto opened = open(*made(true), report);
    const auto expected = open(*made(false), clean);
    CHECK(report.unknownValues == 6);
    CHECK(report.damaged == 0);
    CHECK(clean.warnings.empty());
    CHECK(writeContainer(exportOf(*opened, nullptr).tree) == writeContainer(exportOf(*expected, nullptr).tree));
}

TEST_CASE("export: SHIFT AREA is written as STEP SHIFT reads it, 0 as BAR and any other number as ALL",
          "[services][interop][enum-values]")
{
    // A native file can hold any int there, and STEP SHIFT treats every number but 0 as ALL (SequenceScreen). The stock
    // file has BAR and ALL only, as a name or as 0 and 1, whichever the original used.
    INTEROP_FIXTURE(g, "full");
    const auto areas = [](auto& self, Node& n, auto&& f) -> void
    {
        if (n.type.starts_with("SequencerData"))
            for (auto& [key, value] : n.props)
                if (key == "stepShiftArea")
                    f(value);
        for (auto& c : n.children)
            self(self, c, f);
    };
    for (const bool asName : {false, true}) // numbers first: without the rule, a name lookup reads an empty optional
    {
        INFO((asName ? "named" : "numbered") << " in the original");
        auto tree = treeOf(g);
        int found = 0;
        areas(areas, tree, [&](Var& v) { v = asName ? Var::ofString("StepShiftArea_Bar") : Var::ofInt(0), ++found; });
        REQUIRE(found > 0);
        auto p = importOf(tree);
        int changed = 0, kept = 0, n = 0;
        for (auto& sc : p->scenes)
            for (auto& track : sc.tracks)
                if (track.seq.stepShiftArea == 0) // BAR, as read
                    switch (n++ % 3)
                    {
                    case 0: track.seq.stepShiftArea = 5, ++changed; break;
                    case 1: track.seq.stepShiftArea = -3, ++changed; break;
                    default: ++kept; // unchanged: the original's own spelling is kept
                    }
        REQUIRE(changed > 0);
        REQUIRE(kept > 0);
        auto out = exportOf(*p, &tree).tree;
        int all = 0, bar = 0;
        std::set<std::string> other;
        areas(areas, out, [&](Var& v)
              {
                  if (asName ? v.t == Var::T::String && v.s == "All" : v.t == Var::T::Int && v.i == 1)
                      ++all;
                  else if (asName ? v.t == Var::T::String && v.s == "StepShiftArea_Bar" : v.t == Var::T::Int && v.i == 0)
                      ++bar;
                  else
                      other.insert(v.t == Var::T::String ? v.s : "number " + std::to_string(v.number()));
              });
        std::string unexpected;
        for (const auto& name : other)
            unexpected += " \"" + name + "\"";
        INFO("unexpected:" << unexpected);
        CHECK(all == changed);
        CHECK(bar == kept);
        CHECK(other.empty());
    }
}

TEST_CASE("export: native effects are written as Off and reported by name", "[services][interop]")
{
    auto p = model::newProject();
    const model::EffectType ours[] = {model::EffectType::RingMod,   model::EffectType::Tremolo,
                                      model::EffectType::AutoPan,   model::EffectType::AutoWah,
                                      model::EffectType::Limiter,   model::EffectType::ChannelEq,
                                      model::EffectType::Transient, model::EffectType::TapeEcho,
                                      model::EffectType::ParametricEqFour, model::EffectType::AnalogFilterControl};
    for (std::size_t i = 0; i < std::size(ours); ++i)
        p->scenes[0].tracks[i].insertFx[i % 2].type = ours[i];
    const auto e = exportOf(*p, nullptr);
    const auto text = e.report.toText();
    INFO(text);
    for (const char* name :
         {"RING MOD", "TREMOLO", "AUTO PAN", "AUTO WAH", "LIMITER", "CHANNEL EQ", "TRANSIENT", "TAPE ECHO", "PARAMETRIC EQ", "ANALOG FILTER CTRL"})
    {
        INFO(name);
        CHECK(text.find(name) != std::string::npos);
    }
    CHECK(text.find("an EMBER16 effect") != std::string::npos);
    const auto again = importTree(e.tree).value();
    for (std::size_t i = 0; i < std::size(ours); ++i)
        CHECK(again.project->scenes[0].tracks[i].insertFx[i % 2].type == model::EffectType::Off);
}

TEST_CASE("export: arranger rows round trip with scene, pattern, repeats and fixed BPM", "[services][interop][arranger-interop]")
{
    auto p = model::newProject();
    p->settings.playArrangement = true;
    p->arrangement.sections = {{7, 5, 4, 133.5}, {2, 4, 1, {}}, {15, 15, 32, 220}};
    const auto first = exportOf(*p, nullptr);
    const auto decoded = importTree(first.tree).value();
    CHECK(decoded.project->settings.playArrangement);
    CHECK(decoded.project->arrangement == p->arrangement);
    const auto again = exportOf(*decoded.project, &first.tree);
    const auto* a = child(first.tree, "ArrangementData0");
    const auto* b = child(again.tree, "ArrangementData0");
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    CHECK(*a == *b);
}

TEST_CASE("export: stock length distinguishes empty arrangements from an authored first row",
          "[services][interop][arranger-interop]")
{
    const auto p = model::newProject();
    REQUIRE(p->arrangement.sections.empty());
    const auto exported = exportOf(*p, nullptr);
    const auto* arrangement = child(exported.tree, "ArrangementData0");
    REQUIRE(arrangement != nullptr);
    REQUIRE(arrangement->prop("length") != nullptr);
    CHECK(arrangement->prop("length")->i == 0);
    REQUIRE(arrangement->prop("Sections") != nullptr);
    const auto rows = decodeSections(arrangement->prop("Sections")->bin);
    REQUIRE(rows);
    REQUIRE_FALSE(rows.value().empty());
    CHECK(rows.value().front().isDefault());
    CHECK(importOf(exported.tree)->arrangement.sections.empty());

    p->settings.playArrangement = true;
    const auto playing = exportOf(*p, nullptr);
    const auto reopened = importOf(playing.tree);
    CHECK(reopened->arrangement.sections.empty());

    p->settings.playArrangement = false;
    p->arrangement.sections.push_back({});
    const auto deck = exportOf(*p, nullptr);
    const auto* oneRow = child(deck.tree, "ArrangementData0");
    REQUIRE(oneRow != nullptr);
    REQUIRE(oneRow->prop("length") != nullptr);
    CHECK(oneRow->prop("length")->i == 1);
    const auto imported = importOf(deck.tree);
    CHECK_FALSE(imported->settings.playArrangement);
    CHECK(imported->arrangement == p->arrangement);
}

TEST_CASE("external synths export as stock MIDI and recover their preset from the sidecar", "[services][interop][sp16x]")
{
    auto source = model::newProject();
    auto& tracks = source->scenes[0].tracks;
    tracks[0].type = model::TrackType::As1;
    tracks[0].midi.synthPreset = "KORG/minilogue xd";
    tracks[0].midi.cc1[0] = {16, 40, true, {}};
    tracks[0].midi.cc3[0] = {model::MidiControlMode::Nrpn, 1024, 8, true, {}};
    tracks[0].midi.guideLabels = {{2, model::MidiControlMode::Cc7, 16, "Modulation"},
                                 {12, model::MidiControlMode::Nrpn, 1024, "Shape"}};
    tracks[0].midi.notes[1] = 7;
    tracks[1].type = model::TrackType::As1;
    tracks[1].midi.bankLsb = 5;
    tracks[2].type = model::TrackType::Midi;
    tracks[2].midi.synthPreset = "KORG/minilogue xd"; // dormant when the track type is MIDI

    const auto stock = exportOf(*source, nullptr);
    auto imported = importOf(stock.tree);
    const auto& result = imported->scenes[0].tracks;
    CHECK(result[0].type == model::TrackType::Midi);
    CHECK(result[0].midi.notes[1] == 7);
    CHECK(result[0].midi.cc1[0] == tracks[0].midi.cc1[0]);
    CHECK(result[1].usesAs1()); // no key: as stock made it
    CHECK(result[1].midi.bankLsb == 5);
    const auto extra = makeProjectSidecar(*source, stock.tree);
    REQUIRE(extra);
    REQUIRE(restoreProjectSidecar(extra.value(), stock.tree, *imported));
    CHECK(result[0].type == model::TrackType::As1);
    CHECK_FALSE(result[0].usesAs1());
    CHECK(result[0].midi.synthPreset == tracks[0].midi.synthPreset);
    CHECK(result[0].midi.cc3[0] == tracks[0].midi.cc3[0]);
    CHECK(result[0].midi.guideLabels == tracks[0].midi.guideLabels);
    CHECK(result[1].usesAs1());
    CHECK(result[2].type == model::TrackType::Midi);
    CHECK(result[2].midi.synthPreset == tracks[2].midi.synthPreset);
}

TEST_CASE("stock project sidecar restores extra settings without changing stock fields", "[services][interop][sp16x]")
{
    auto source = model::newProject();
    auto& track = source->scenes[0].tracks[0];
    track.pan = 12;
    track.name = "Drum Top";
    track.send.postFader = true;
    track.slices.gridStart = 120;
    source->settings.swing = 150; // beyond the unit's 100 %
    source->scenes[0].patterns[0].xfadeB[0] = true;
    track.insertFx[2].type = model::EffectType::TapeEcho;
    track.lfo.destination = "fx3.p2";
    track.lfo.destination2 = "track.pan";
    track.lfo.depth2 = -20;
    track.lfo.envelopeDestination = "fx3.p1";
    track.lfo.envelopeDepth = 31;
    track.lfo.sync = true;
    track.lfo.speed = 129;
    source->settings.masterKey = 9;
    source->settings.sendIntoMaster = true;
    source->midi.output.programPerPattern = true;
    source->scenes[0].patterns[1].midiPrograms[2] = {.bankLsb = 4, .program = 0};
    source->scenes[1].stockEnvelopeTiming = true;
    source->scenes[0].patterns[0].setLock({0, 0, model::LockSlot::Fx3P1, 0.75});
    source->scenes[0].patterns[0].cells[0][1].trig = model::Trig::Param;
    source->scenes[0].patterns[0].setLock({1, 0, model::LockSlot::LfoSpeed, 128});
    source->scenes[0].patterns[0].setLock({1, 0, model::LockSlot::LfoPhase, 40});
    source->scenes[0].patterns[0].cells[0][2].trig = model::Trig::Param;
    source->scenes[0].patterns[0].setLock({2, 0, LockSlot::LfoSpeed, 25.5});
    auto stock = exportOf(*source, nullptr);
    CHECK(stock.report.toText().find("long LFO divisions") != std::string::npos);
    CHECK(stock.report.toText().find("RETRIGGER SWING") != std::string::npos);
    auto extra = makeProjectSidecar(*source, stock.tree);
    REQUIRE(extra);
    REQUIRE_FALSE(extra.value().empty());
    auto package = packTree(stock.tree, "EXTRAS", {});
    REQUIRE(package);
    package.value().projectSidecar = std::move(extra.value());
    auto zip = writePackage(package.value());
    REQUIRE(zip);
    auto reread = readPackage(zip.value());
    REQUIRE(reread);
    CHECK(reread.value().files.empty());
    auto& archived = reread.value();
    auto project = importOf(archived.project);
    CHECK(project->scenes[0].tracks[0].insertFx[2].type == model::EffectType::Off);
    CHECK(project->scenes[0].tracks[0].lfo.speed == 0);
    CHECK(project->scenes[0].tracks[0].lfo.destination.empty());
    const auto* stockSpeed = project->scenes[0].patterns[0].lock(1, 0, LockSlot::LfoSpeed);
    REQUIRE(stockSpeed);
    CHECK(stockSpeed->value == 0);
    const auto* rounded = project->scenes[0].patterns[0].lock(2, 0, LockSlot::LfoSpeed);
    REQUIRE(rounded);
    CHECK(rounded->value == 26);
    CHECK(project->settings.swing == 100); // the file holds the unit's most
    CHECK_FALSE(project->settings.retriggerSwing);
    CHECK(project->scenes[0].tracks[0].name.empty());
    CHECK_FALSE(project->scenes[0].patterns[0].xfadeB[0]);
    CHECK_FALSE(project->midi.output.programPerPattern);
    REQUIRE(restoreProjectSidecar(archived.projectSidecar, archived.project, *project));
    CHECK(project->scenes[0].tracks[0].name == "Drum Top");
    CHECK(project->scenes[0].patterns[0].xfadeB[0]);
    CHECK(project->midi.output.programPerPattern);
    CHECK(project->scenes[0].patterns[1].midiPrograms[2] == source->scenes[0].patterns[1].midiPrograms[2]);
    CHECK(project->scenes[0].tracks[0].lfo.speed == 129);
    CHECK(project->scenes[0].tracks[0].lfo.destination == "fx3.p2");
    CHECK(project->scenes[0].tracks[0].lfo.destination2 == "track.pan");
    CHECK(project->scenes[0].tracks[0].lfo.depth2 == -20);
    const auto* speedLock = project->scenes[0].patterns[0].lock(1, 0, model::LockSlot::LfoSpeed);
    REQUIRE(speedLock != nullptr);
    CHECK(speedLock->value == 128);
    const auto* phaseLock = project->scenes[0].patterns[0].lock(1, 0, LockSlot::LfoPhase);
    REQUIRE(phaseLock);
    CHECK(phaseLock->value == 40);
    const auto* fineSpeed = project->scenes[0].patterns[0].lock(2, 0, LockSlot::LfoSpeed);
    REQUIRE(fineSpeed);
    CHECK(fineSpeed->value == 25.5);
    CHECK(project->scenes[0].tracks[0].pan == 12);
    CHECK(project->scenes[0].tracks[0].insertFx[2] == track.insertFx[2]);
    CHECK(project->scenes[0].tracks[0].lfo.envelopeDepth == 31);
    CHECK(project->settings.masterKey == 9);
    CHECK(project->settings.swing == 150); // past the unit's range: the sidecar's
    CHECK(project->settings.retriggerSwing);
    CHECK(project->settings.sendIntoMaster);
    CHECK(project->scenes[0].tracks[0].send.postFader);
    CHECK(project->scenes[0].tracks[0].slices.gridStart == 120);
    CHECK_FALSE(project->stockEnvelopeTiming(0));
    CHECK(project->stockEnvelopeTiming(1));
    REQUIRE(project->scenes[0].patterns[0].lock(0, 0, model::LockSlot::Fx3P1) != nullptr);

    track.pan = 42;
    auto changed = exportOf(*source, nullptr);
    auto other = importOf(changed.tree);
    CHECK_FALSE(restoreProjectSidecar(archived.projectSidecar, changed.tree, *other));
    CHECK(other->scenes[0].tracks[0].pan == 42);
    CHECK(other->scenes[0].tracks[0].insertFx[2].type == model::EffectType::Off);
}

TEST_CASE("stock mixer locks: a SAMPLE track's slot 13 is VOLUME, 14 PAN, 15 SEND AMOUNT",
          "[services][interop][mixer-locks]")
{
    std::vector records(kStepCount * kTrackCount, StepRecord::emptyRecord());
    const auto hit = [&records](int step, int track, std::initializer_list<std::pair<int, int>> locks) {
        auto& rec = records[recordIndex(step, track)];
        rec.trigger = track;
        rec.value2 = step;
        rec.typeFlags = 15;
        for (const auto& [slot, value] : locks)
            rec.slots[static_cast<std::size_t>(slot)] = {0, value, static_cast<std::uint8_t>(slot), false};
    };
    hit(2, 0, {{13, 0}});           // a hit locked silent on the stock unit
    hit(6, 0, {{15, 64}});          // its send at 64
    hit(10, 0, {{14, -64}});        // hard left
    hit(14, 0, {{13, 90}, {15, 30}}); // both
    hit(0, 1, {{13, 90}, {15, 30}}); // a MIDI track: the same words are CC1 P3 / P5
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {{"SceneData0", {}, {
        {"TrackData1", {{"trackMode", Var::ofString("Midi")}}, {}},
        {"PatternData0", {{"Steps", Var::ofBinary(encodeSteps(records))}}, {}},
    }}}};
    auto project = importOf(stock);
    const auto& pattern = project->scenes[0].patterns[0];
    REQUIRE(pattern.lock(2, 0, LockSlot::Volume));
    CHECK(pattern.lock(2, 0, LockSlot::Volume)->value == 0);
    CHECK_FALSE(pattern.lock(2, 0, LockSlot::SendAmount));
    REQUIRE(pattern.lock(6, 0, LockSlot::SendAmount));
    CHECK(pattern.lock(6, 0, LockSlot::SendAmount)->value == 64);
    CHECK_FALSE(pattern.lock(6, 0, LockSlot::Volume));
    REQUIRE(pattern.lock(10, 0, LockSlot::Pan));
    CHECK(pattern.lock(10, 0, LockSlot::Pan)->value == -64);
    REQUIRE(pattern.lock(14, 0, LockSlot::Volume));
    CHECK(pattern.lock(14, 0, LockSlot::Volume)->value == 90);
    REQUIRE(pattern.lock(14, 0, LockSlot::SendAmount));
    CHECK(pattern.lock(14, 0, LockSlot::SendAmount)->value == 30);
    REQUIRE(project->scenes[0].tracks[1].type == model::TrackType::Midi);
    REQUIRE(pattern.lock(0, 1, LockSlot::Cc1P3));
    CHECK(pattern.lock(0, 1, LockSlot::Cc1P3)->value == 90);
    REQUIRE(pattern.lock(0, 1, LockSlot::Cc1P5));
    CHECK(pattern.lock(0, 1, LockSlot::Cc1P5)->value == 30);
    CHECK_FALSE(pattern.lock(0, 1, LockSlot::Volume));
    CHECK_FALSE(pattern.lock(0, 1, LockSlot::SendAmount));
    CHECK(firstDiff(stock, exportOf(*project, &stock).tree).empty());

    // A project made here: its VOLUME lock goes to slot 13, its SEND AMOUNT to 15.
    auto made = model::newProject();
    auto& own = made->scenes[0].patterns[0];
    own.cells[0][0].trig = model::Trig::Full;
    own.cells[0][4].trig = model::Trig::Full;
    own.setLock({0, 0, LockSlot::Volume, 33});
    own.setLock({4, 0, LockSlot::SendAmount, 77});
    const auto written = exportOf(*made, nullptr);
    const auto* scene = child(written.tree, "SceneData0");
    REQUIRE(scene);
    const auto* patternNode = child(*scene, "PatternData0");
    REQUIRE(patternNode);
    REQUIRE(patternNode->prop("Steps"));
    const auto steps = readSteps(patternNode->prop("Steps")->bin, 3);
    REQUIRE(steps);
    CHECK(steps.value()[recordIndex(0, 0)].slots[13].value22 == 33);
    CHECK(steps.value()[recordIndex(0, 0)].slots[15].empty);
    CHECK(steps.value()[recordIndex(4, 0)].slots[15].value22 == 77);
    CHECK(steps.value()[recordIndex(4, 0)].slots[13].empty);

    // Slots 13–15 of the five hits as an export writes them: the words they came from.
    const auto sameWords = [&records](const Node& tree) {
        const auto* sceneNode = child(tree, "SceneData0");
        REQUIRE(sceneNode);
        const auto* stepsNode = child(*sceneNode, "PatternData0");
        REQUIRE(stepsNode);
        REQUIRE(stepsNode->prop("Steps"));
        const auto words = readSteps(stepsNode->prop("Steps")->bin, 3);
        REQUIRE(words);
        for (const auto& [step, track] :
             {std::pair {2, 0}, std::pair {6, 0}, std::pair {10, 0}, std::pair {14, 0}, std::pair {0, 1}})
            for (const int slot : {13, 14, 15})
            {
                INFO("step " << step << " track " << track << " slot " << slot);
                CHECK(words.value()[recordIndex(step, track)].slots[static_cast<std::size_t>(slot)] ==
                      records[recordIndex(step, track)].slots[static_cast<std::size_t>(slot)]);
            }
    };

    // A sidecar written before importer 12 (no stockMixerLockLayout) is checked against that release's reading (SEND
    // AMOUNT in slot 13, VOLUME in 15, on SAMPLE tracks only), but the project keeps the unit's and exports the words
    // it came from (an older import's bundle converts when it opens: test_bundle.cpp).
    const StockProjectLayout legacy {.mixer = StockMixerLockLayout::Legacy};
    auto previous = importTree(stock, {.layout = legacy});
    REQUIRE(previous);
    auto& old = previous.value().project->scenes[0].patterns[0];
    REQUIRE(old.lock(2, 0, LockSlot::SendAmount));
    REQUIRE(old.lock(6, 0, LockSlot::Volume));
    REQUIRE(old.lock(14, 0, LockSlot::Volume));
    CHECK(old.lock(14, 0, LockSlot::Volume)->value == 30);
    REQUIRE(old.lock(0, 1, LockSlot::Cc1P3));
    // LATCH, set in that release on what it showed as VOLUME (word 15, the unit's SEND): the sidecar keeps the mode.
    auto unit = pattern; // and where the restored project has it
    for (const int step : {6, 14})
    {
        auto latched = *old.lock(step, 0, LockSlot::Volume);
        latched.change = model::LockChange::Hold;
        old.setLock(latched);
        auto there = *unit.lock(step, 0, LockSlot::SendAmount);
        there.change = model::LockChange::Hold;
        unit.setLock(there);
    }
    previous.value().project->settings.sendIntoMaster = true; // something for the sidecar to carry
    const auto older = makeProjectSidecar(*previous.value().project, stock, -1, legacy);
    REQUIRE(older);
    auto restored = importOf(stock);
    REQUIRE_FALSE(restored->settings.sendIntoMaster);
    const auto layout = restoreProjectSidecar(older.value(), stock, *restored);
    REQUIRE(layout);
    CHECK(restored->settings.sendIntoMaster);
    CHECK(layout.value().mixer == StockMixerLockLayout::Stock); // what the project now follows (a rebase records it)
    CHECK(layout.value().lfo == StockLfoLayout::Stock);
    CHECK(layout.value().sequencer == StockSequencerLayout::Stock);
    CHECK(restored->scenes[0].patterns[0].locks == unit.locks);
    REQUIRE(restored->scenes[0].patterns[0].lock(14, 0, LockSlot::Volume));
    CHECK(restored->scenes[0].patterns[0].lock(14, 0, LockSlot::Volume)->change == model::LockChange::Revert);
    sameWords(exportOf(*restored, nullptr).tree);
    // Checked against the unit's reading instead, the same sidecar belongs to another project state.
    auto flagged = services::store::cbor::decode(older.value());
    REQUIRE(flagged);
    flagged.value().set("stockMixerLockLayout", services::store::cbor::Value(true));
    auto other = importOf(stock);
    CHECK_FALSE(restoreProjectSidecar(services::store::cbor::encode(flagged.value()), stock, *other));
    CHECK_FALSE(other->settings.sendIntoMaster);

    // One written now records the stock reading.
    project->settings.sendIntoMaster = true;
    const auto current = makeProjectSidecar(*project, stock);
    REQUIRE(current);
    REQUIRE_FALSE(current.value().empty());
    auto reread = importOf(stock);
    const auto now = restoreProjectSidecar(current.value(), stock, *reread);
    REQUIRE(now);
    CHECK(now.value().mixer == StockMixerLockLayout::Stock);
    CHECK(reread->scenes[0].patterns[0].locks == pattern.locks);

    // The exporter has one reading for every project: an older importer's number on a project does not change the
    // words it writes (its bundle's scenes convert when they open: test_bundle.cpp).
    auto imported = importOf(stock);
    imported->origin.importer = kStockMixerLockImporterVersion - 1;
    sameWords(exportOf(*imported, nullptr).tree);
    sameWords(exportOf(*imported, &stock).tree);
}

TEST_CASE("stock compressor options survive import, edits and earlier sidecars", "[interop][compressor]")
{
    const auto effect = [](std::string name, const char* knee, const char* detector) {
        return Node {std::move(name), {{"effectType", Var::ofString("FxType_Compressor")},
                                       {"bType1", Var::ofString(knee)}, {"bType2", Var::ofString(detector)}}, {}};
    };
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {{"SceneData0", {}, {
        {"TrackData0", {}, {effect("InsertFx0", "CompressorKneeSoft", "LevelDetectPeak")}},
        effect("SendFx", "CompressorKneeSoft", "LevelDetectRMS"),
        effect("MasterFx", "CompressorKneeHard", "LevelDetectRMS"),
    }}}};

    auto project = importOf(stock);
    auto& scene = project->scenes[0];
    CHECK(scene.masterFx.type1 == 0);
    CHECK(scene.masterFx.type2 == 1);
    CHECK(scene.sendFx.type1 == 1);
    CHECK(scene.sendFx.type2 == 1);
    CHECK(scene.tracks[0].insertFx[0].type1 == 1);
    CHECK(scene.tracks[0].insertFx[0].type2 == 0);
    CHECK(firstDiff(stock, exportOf(*project, &stock).tree).empty());

    // A sidecar written against importer 15 must match its reading of the stock options.
    const StockProjectLayout legacy {.legacyCompressorOptions = true};
    auto old = importTree(stock, {.layout = legacy});
    REQUIRE(old);
    old->project->origin.importer = kStockCompressorOptionsImporterVersion - 1;
    CHECK(old->project->scenes[0].masterFx.type2 == 0);
    CHECK(firstDiff(stock, exportOf(*old->project, &stock).tree).empty());
    old->project->settings.masterKey = 9;
    const auto extra = makeProjectSidecar(*old->project, stock, -1, legacy);
    REQUIRE(extra);
    const auto restored = restoreProjectSidecar(extra.value(), stock, *project);
    REQUIRE(restored);
    CHECK_FALSE(restored->legacyCompressorOptions);
    CHECK(project->settings.masterKey == 9);
    CHECK(scene.masterFx.type2 == 1);

    scene.masterFx.type1 = 1;
    scene.masterFx.type2 = 0;
    const auto edited = exportOf(*project, &stock);
    const auto* sc = child(edited.tree, "SceneData0");
    REQUIRE(sc);
    const auto* master = child(*sc, "MasterFx");
    REQUIRE(master);
    REQUIRE(master->prop("bType1"));
    REQUIRE(master->prop("bType2"));
    CHECK(master->prop("bType1")->s == "CompressorKneeSoft");
    CHECK(master->prop("bType2")->s == "LevelDetectPeak");
}

TEST_CASE("stock sample step locks use raw amp-envelope velocity", "[interop][sequence]")
{
    std::vector records(kStepCount * kTrackCount, StepRecord::emptyRecord());
    constexpr int levels[] = {0, 32, 64, 96, 127};
    for (int step = 0; step < static_cast<int>(std::size(levels)); ++step)
    {
        auto& rec = records[recordIndex(step, 0)];
        rec.trigger = 0;
        rec.value2 = step;
        rec.slots[4] = {0, levels[step], 4, false};
    }
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {{"SceneData0", {}, {
        {"TrackData0", {}, {{"AmpEnvelopeData", {{"bVelocityEffective", Var::ofBool(false)}}, {}}}},
        {"PatternData0", {{"Steps", Var::ofBinary(encodeSteps(records))}}, {}},
    }}}};

    auto imported = importTree(stock);
    REQUIRE(imported);
    CHECK(imported->report.count(Severity::Approx) == 0);
    CHECK(imported->report.count(Severity::Lost) == 0);
    auto& scene = imported->project->scenes[0];
    CHECK_FALSE(scene.tracks[0].ampEnv.velocitySensitive);
    CHECK(scene.tracks[0].ampEnv.volume == 127);
    for (int step = 0; step < static_cast<int>(std::size(levels)); ++step)
    {
        const auto* lock = scene.patterns[0].lock(step, 0, LockSlot::Velocity);
        REQUIRE(lock);
        CHECK(lock->value == levels[step]);
    }
    CHECK(firstDiff(stock, exportOf(*imported->project, &stock).tree).empty());
}

TEST_CASE("stock MIDI step locks use signed pitch bend and quarter-step note length", "[interop][sequence]")
{
    std::vector records(kStepCount * kTrackCount, StepRecord::emptyRecord());
    auto& rec = records[recordIndex(0, 0)];
    rec.trigger = 0;
    rec.value2 = 0;
    rec.slots[5] = {0, -640, 0x85, false};
    rec.slots[6] = {0, 13, 0x86, false};
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {{"SceneData0", {}, {
        {"TrackData0", {{"trackMode", Var::ofString("Midi")}}, {}},
        {"PatternData0", {{"Steps", Var::ofBinary(encodeSteps(records))}}, {}},
    }}}};

    auto imported = importTree(stock);
    REQUIRE(imported);
    CHECK(imported->report.count(Severity::Approx) == 0);
    CHECK(imported->report.count(Severity::Lost) == 0);
    const auto& pat = imported->project->scenes[0].patterns[0];
    const auto* bend = pat.lock(0, 0, LockSlot::PitchBend);
    const auto* length = pat.lock(0, 0, LockSlot::MidiLength);
    REQUIRE(bend);
    REQUIRE(length);
    CHECK(bend->value == -640);
    CHECK(length->value == 3.25);
    CHECK(firstDiff(stock, exportOf(*imported->project, &stock).tree).empty());
}

TEST_CASE("stock sequence timing preserves all packed retrigger fractions through editing", "[interop][sequence]")
{
    constexpr int packed[] = {65544, 65542, 65540, 65539, 65538, 65537, 65552, 65548, 131075};
    Node scene {"SceneData0", {}, {}};
    for (int i = 0; i < 9; ++i)
        scene.children.push_back({"TrackData" + std::to_string(i), {},
                                  {{"SequencerData", {{"retriggerSpeed", Var::ofInt(packed[i])}}, {}}}});
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {scene}};
    auto imported = importTree(stock);
    REQUIRE(imported);
    CHECK(imported->report.count(Severity::Lost) == 0);
    auto& p = *imported->project;
    constexpr int played[] = {4, 8, 5, 9, 10, 12, 2, 3, 11}; // a beat is four steps
    for (std::size_t i = 0; i < std::size(packed); ++i)
        CHECK(p.scenes[0].tracks[i].seq.retriggerSpeed == played[i]);

    // Earlier sidecars signed the six-rate reading. Restore the extras with the exact rates, in steps as they played.
    const StockProjectLayout legacy {.retrig = StockRetrigLayout::SixSteps};
    auto previous = importTree(stock, {.layout = legacy});
    REQUIRE(previous);
    previous->project->settings.masterKey = 9;
    const auto extra = makeProjectSidecar(*previous->project, stock, -1, legacy);
    REQUIRE(extra);
    const auto restored = restoreProjectSidecar(extra.value(), stock, p);
    REQUIRE(restored);
    CHECK(restored->retrig == StockRetrigLayout::Stock);
    CHECK(p.settings.masterKey == 9);

    for (std::size_t i = 0; i < std::size(packed); ++i)
    {
        auto& index = p.scenes[0].tracks[i].seq.retriggerSpeed;
        CHECK(index == static_cast<int>(i));
        index = played[(i + 1) % std::size(played)];
    }
    const auto edited = exportOf(p, &stock);
    const auto roundTrip = importOf(edited.tree);
    for (std::size_t i = 0; i < std::size(packed); ++i)
    {
        CHECK(roundTrip->scenes[0].tracks[i].seq.retriggerSpeed == played[(i + 1) % std::size(played)]);
        CHECK(child(*child(*child(edited.tree, "SceneData0"), "TrackData" + std::to_string(i)), "SequencerData")
                  ->prop("retriggerSpeed")->i == packed[(i + 1) % std::size(packed)]);
    }
}

namespace
{
// One scene: eight FULL steps on each of three sample tracks, with `speeds` on the tracks and on their first steps.
struct RetrigFile
{
    std::array<int, 3> tracks, locks; // packed beats, lock words (-1: none)
    Node tree() const
    {
        std::vector records(kStepCount * kTrackCount, StepRecord::emptyRecord());
        Node scene {"SceneData0", {{"name", Var::ofString("Rolls")}}, {}};
        for (int track = 0; track < 3; ++track)
        {
            for (int step = 0; step < 8; ++step)
            {
                auto& rec = records[recordIndex(step * 4, track)];
                rec.trigger = track;
                rec.value2 = step * 4;
                rec.typeFlags = 15;
                rec.slots[11] = {0, 3, 11, false};
                if (step == 0 && locks[static_cast<std::size_t>(track)] >= 0)
                    rec.slots[12] = {0, locks[static_cast<std::size_t>(track)], 12, false};
            }
            scene.children.push_back({"TrackData" + std::to_string(track), {},
                {{"SequencerData", {{"retriggerSpeed", Var::ofInt(tracks[static_cast<std::size_t>(track)])}}, {}}}});
        }
        scene.children.push_back({"PatternData0", {{"Steps", Var::ofBinary(encodeSteps(records))}}, {}});
        return {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {scene}};
    }
    // The words of an exported or saved tree.
    static RetrigFile of(const Node& tree)
    {
        RetrigFile out {};
        const auto& scene = *child(tree, "SceneData0");
        const auto words = readSteps(child(scene, "PatternData0")->prop("Steps")->bin, 3);
        REQUIRE(words);
        for (int track = 0; track < 3; ++track)
        {
            const auto t = static_cast<std::size_t>(track);
            const auto* seq = child(*child(scene, "TrackData" + std::to_string(track)), "SequencerData");
            out.tracks[t] = static_cast<int>(seq->prop("retriggerSpeed")->i);
            const auto& word = words.value()[recordIndex(0, track)].slots[12];
            out.locks[t] = word.empty ? -1 : word.value22;
        }
        return out;
    }
    bool operator== (const RetrigFile&) const = default;
};

using Speeds = std::array<int, 6>; // three tracks, then their first steps' locks (-1: none)
Speeds speedsOf(const model::Project& p)
{
    Speeds out {};
    for (int track = 0; track < 3; ++track)
    {
        const auto t = static_cast<std::size_t>(track);
        out[t] = p.scenes[0].tracks[t].seq.retriggerSpeed;
        const auto* lock = p.scenes[0].patterns[0].lock(0, track, LockSlot::RetriggerSpeed);
        out[t + 3] = lock ? static_cast<int>(lock->value) : -1;
    }
    return out;
}
constexpr int kBeat16 = 65552, kBeat8 = 65544, kBeat4 = 65540, kBeat2 = 65538; // packed 1/16, 1/8, 1/4 and 1/2
constexpr auto kSteps = StockRetrigLayout::Steps;
} // namespace

TEST_CASE("stock retrigger speeds: this app's faster ones are the unit's fastest there and come back", "[interop][sp16x][retrig]")
{
    const auto stock = RetrigFile {{kBeat8, kBeat4, kBeat2}, {-1, 4, 2}}.tree();
    auto project = importOf(stock);
    REQUIRE(speedsOf(*project) == Speeds {4, 5, 10, -1, 5, 4});
    auto& scene = project->scenes[0];
    scene.tracks[0].seq.retriggerSpeed = 0;                              // 1/8 step
    scene.tracks[1].seq.retriggerSpeed = 7;                              // 1/12 step
    scene.patterns[0].setLock({0, 0, LockSlot::RetriggerSpeed, 6});      // 1/16 step
    scene.patterns[0].setLock({0, 1, LockSlot::RetriggerSpeed, 1});      // 1/6 step
    const auto exported = exportOf(*project, &stock);
    CHECK(RetrigFile::of(exported.tree) == RetrigFile {{kBeat16, kBeat16, kBeat2}, {0, 0, 2}});
    const auto report = exported.report.toText();
    INFO(report);
    CHECK(report.find("2 RETRIGGER SPEED locks") != std::string::npos);
    CHECK(report.find("the unit's fastest RETRIGGER SPEED") != std::string::npos);
    CHECK(exported.report.count(Severity::Lost) == 0);
    CHECK(speedsOf(*importOf(exported.tree)) == Speeds {2, 2, 10, 2, 2, 4}); // a quarter step without the sidecar

    const auto sidecar = makeProjectSidecar(*project, exported.tree);
    REQUIRE(sidecar);
    auto restored = importOf(exported.tree);
    const auto layout = restoreProjectSidecar(sidecar.value(), exported.tree, *restored);
    REQUIRE(layout);
    CHECK(speedsOf(*restored) == Speeds {0, 7, 10, 6, 1, 4});
    const auto again = makeProjectSidecar(*restored, exported.tree, -1, layout.value());
    REQUIRE(again);
    CHECK(again.value() == sidecar.value());

    // Speeds the unit has need no sidecar.
    const auto plain = makeProjectSidecar(*importOf(stock), stock);
    REQUIRE(plain);
    CHECK(plain.value().empty());
}

TEST_CASE("stock retrigger speeds: an import in another reading gives the played speeds too", "[interop][sp16x][retrig]")
{
    constexpr int kUnknown = (7 << 16) | 5; // 7/5 of a beat
    std::vector<RetrigFile> files {{{kBeat8, kBeat4, kBeat16}, {4, -1, 0}}, {{kUnknown, -1, 3}, {-1, 20, 8}}};
    for (int word = 0; word < 9; word += 3) // every speed the unit has
        files.push_back({{kBeat2, 5, 6}, {word, word + 1, word + 2}});
    for (std::size_t i = 0; i < files.size(); ++i)
        for (const auto retrig : {kSteps, StockRetrigLayout::SixSteps})
            for (const auto sequencer : {StockSequencerLayout::Stock, StockSequencerLayout::Legacy})
            {
                CAPTURE(i, static_cast<int>(retrig), static_cast<int>(sequencer));
                const auto stock = files[i].tree();
                const auto played = model::newProject();
                const auto read = importTree(stock, {.layout = {.sequencer = sequencer, .retrig = retrig},
                                                     .playedSpeeds = played.get()});
                const auto alone = importTree(stock, {.layout = {.sequencer = sequencer, .retrig = retrig}});
                const auto plain = importTree(stock, {.layout = {.sequencer = sequencer}});
                REQUIRE(read);
                REQUIRE(alone);
                REQUIRE(plain);
                CHECK(speedsOf(*played) == speedsOf(*plain->project));
                CHECK(*read->project == *alone->project); // and nothing else changes
                CHECK(read->report.toJson() == alone->report.toJson());
            }
}

TEST_CASE("stock retrigger speeds: a package of an earlier release keeps the speeds it played", "[interop][sp16x][retrig]")
{
    const auto stock = RetrigFile {{kBeat8, kBeat4, kBeat16}, {4, -1, 0}}.tree();
    auto read = importTree(stock, {.layout = {.retrig = kSteps}});
    REQUIRE(read);
    const Speeds played {0, 2, 6, 2, -1, 6}; // the same fractions of a step
    REQUIRE(speedsOf(*read->project) == played);
    read->project->settings.masterKey = 5;
    const auto older = makeProjectSidecar(*read->project, stock, -1, {.retrig = kSteps});
    REQUIRE(older);
    const auto decoded = services::store::cbor::decode(older.value());
    REQUIRE(decoded);
    CHECK(decoded->find("stockRetrigUnits") == nullptr);
    CHECK(decoded->find("retrigSpeeds") == nullptr);

    auto opened = importOf(stock);
    CHECK(speedsOf(*opened) == Speeds {4, 5, 2, 5, -1, 2});
    const auto layout = restoreProjectSidecar(older.value(), stock, *opened);
    REQUIRE(layout);
    CHECK(opened->settings.masterKey == 5);
    CHECK(speedsOf(*opened) == played);

    // Written again it says so itself, and the hash stays the one that release checks.
    const auto rebased = makeProjectSidecar(*opened, stock, -1, layout.value());
    REQUIRE(rebased);
    const auto now = services::store::cbor::decode(rebased.value());
    REQUIRE(now);
    CHECK(now->find("stockRetrigUnits") != nullptr);
    CHECK(now->find("stock")->asText() == decoded->find("stock")->asText());
    CHECK(now->find("stockSaved")->asText() == decoded->find("stockSaved")->asText());
    auto reopened = importOf(stock);
    REQUIRE(restoreProjectSidecar(rebased.value(), stock, *reopened));
    CHECK(speedsOf(*reopened) == played);

    // Exported, the file holds what plays here: a quarter step, or the unit's fastest.
    CHECK(RetrigFile::of(exportOf(*opened, &stock).tree) == RetrigFile {{kBeat16, kBeat16, kBeat16}, {0, -1, 0}});
}

TEST_CASE("stock retrigger speeds: an edit in stock firmware wins over the kept speed", "[interop][sp16x][retrig]")
{
    const auto stock = RetrigFile {{kBeat8, kBeat8, kBeat8}, {2, 2, 2}}.tree();
    auto project = importOf(stock);
    auto& scene = project->scenes[0];
    for (int track = 0; track < 3; ++track)
    {
        scene.tracks[static_cast<std::size_t>(track)].seq.retriggerSpeed = 0;
        scene.patterns[0].setLock({0, static_cast<std::uint8_t>(track), LockSlot::RetriggerSpeed, 7});
    }
    const auto package = exportOf(*project, &stock);
    const auto sidecar = makeProjectSidecar(*project, package.tree);
    REQUIRE(sidecar);

    auto words = RetrigFile::of(package.tree);
    REQUIRE(words == RetrigFile {{kBeat16, kBeat16, kBeat16}, {0, 0, 0}});
    auto edited = importOf(package.tree);
    edited->scenes[0].tracks[0].seq.retriggerSpeed = 10;                          // 1/2 beat
    edited->scenes[0].patterns[0].setLock({0, 1, LockSlot::RetriggerSpeed, 5});   // 1/4 beat
    edited->scenes[0].patterns[0].clearLock(0, 2, LockSlot::RetriggerSpeed);
    const auto saved = exportOf(*edited, &package.tree);
    REQUIRE(RetrigFile::of(saved.tree) == RetrigFile {{kBeat2, kBeat16, kBeat16}, {0, 4, -1}});

    const auto merged = editedSidecar(sidecar.value(), package.tree, saved.tree, {});
    REQUIRE(merged);
    auto opened = importOf(saved.tree);
    REQUIRE(restoreProjectSidecar(merged.value(), saved.tree, *opened));
    CHECK(speedsOf(*opened) == Speeds {10, 0, 0, 7, 5, -1});
}

TEST_CASE("stock retrigger speeds: a changed project of an earlier importer exports the file's own words", "[interop][retrig]")
{
    const RetrigFile file {{kBeat8, kBeat4, kBeat4}, {4, 2, -1}};
    const auto stock = file.tree();
    auto read = importTree(stock, {.layout = {.retrig = kSteps}});
    REQUIRE(read);
    auto& project = *read->project;
    project.origin.importer = kStockRetrigImporterVersion - 1;
    project.scenes[0].tracks[0].volume = 55;
    project.scenes[0].patterns[0].setLock({8, 0, LockSlot::Volume, 40});
    CHECK(RetrigFile::of(exportOf(project, &stock).tree) == file);

    // A changed speed is written as it plays here, also one that shares the unit's fastest with the old reading.
    project.scenes[0].tracks[1].seq.retriggerSpeed = 0;
    project.scenes[0].tracks[2].seq.retriggerSpeed = 4;
    project.scenes[0].patterns[0].setLock({0, 1, LockSlot::RetriggerSpeed, 5});
    CHECK(RetrigFile::of(exportOf(project, &stock).tree) == RetrigFile {{kBeat8, kBeat16, kBeat8}, {4, 4, -1}});
}

TEST_CASE("stock retrigger speeds: a corrected project of an earlier importer exports the file's own words", "[interop][retrig]")
{
    const RetrigFile file {{kBeat8, kBeat4, kBeat4}, {4, 2, -1}};
    const auto stock = file.tree();
    auto project = importOf(stock); // the speeds as this importer reads them
    project->origin.importer = kStockRetrigImporterVersion - 1;
    project->origin.stockRetrigs = kAllStockRetrigs;
    project->scenes[0].tracks[0].volume = 55;
    CHECK(RetrigFile::of(exportOf(*project, &stock).tree) == file);
    project->scenes[0].tracks[1].seq.retriggerSpeed = 2; // what the earlier importer had read
    CHECK(RetrigFile::of(exportOf(*project, &stock).tree) == RetrigFile {{kBeat8, kBeat16, kBeat4}, {4, 2, -1}});
}

TEST_CASE("stock sequence timing converts on sample, MIDI and AS-1 tracks", "[services][interop][sequence]")
{
    std::vector records(kStepCount * kTrackCount, StepRecord::emptyRecord());
    for (int track = 0; track < 3; ++track)
        for (int rate = 0; rate < 9; ++rate)
        {
            auto& rec = records[recordIndex(rate, track)];
            rec.trigger = track;
            rec.value2 = rate;
            rec.typeFlags = 15;
            rec.slots[10] = {0, track == 0 ? -13 : 13, 10, false};
            rec.slots[11] = {0, 4, 11, false};
            rec.slots[12] = {0, rate, 12, false};
        }
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {{"SceneData0", {}, {
        {"TrackData0", {}, {{"SequencerData", {{"offset", Var::ofInt(-15)}}, {}}}},
        {"TrackData1", {{"trackMode", Var::ofString("Midi")}}, {}},
        {"TrackData2", {{"trackMode", Var::ofString("Midi")}},
         {{"MidiTrackData", {}, {{"MidiModeData", {{"midimode", Var::ofInt(1)}}, {}}}}}},
        {"PatternData0", {{"Steps", Var::ofBinary(encodeSteps(records))}}, {}},
    }}}};
    auto project = importOf(stock);
    auto& scene = project->scenes[0];
    auto& pattern = scene.patterns[0];
    CHECK(scene.tracks[0].seq.offset == -15); // OFF SET as the unit counts it, 1/48 step
    REQUIRE(scene.tracks[1].type == model::TrackType::Midi);
    REQUIRE(scene.tracks[2].type == model::TrackType::As1);

    constexpr int nativeRates[] = {2, 3, 4, 8, 5, 9, 10, 11, 12}; // 1/16 beat is a quarter step
    for (int track = 0; track < 3; ++track)
        for (int step = 0; step < 9; ++step)
        {
            const auto* offset = pattern.lock(step, track, LockSlot::Offset);
            const auto* count = pattern.lock(step, track, LockSlot::RetriggerCount);
            const auto* speed = pattern.lock(step, track, LockSlot::RetriggerSpeed);
            REQUIRE(offset);
            REQUIRE(count);
            REQUIRE(speed);
            CHECK(offset->value == (track == 0 ? -13 : 13));
            CHECK(count->value == 4);
            CHECK(speed->value == nativeRates[step]);
        }

    auto unchanged = exportOf(*project, &stock);
    CHECK(firstDiff(stock, unchanged.tree).empty());
    scene.tracks[0].seq.offset = -5;
    pattern.setLock({0, 1, LockSlot::Offset, 7});
    pattern.setLock({0, 1, LockSlot::RetriggerSpeed, 5});
    const auto edited = exportOf(*project, &stock);
    const auto* sceneNode = child(edited.tree, "SceneData0");
    REQUIRE(sceneNode);
    const auto* trackNode = child(*sceneNode, "TrackData0");
    REQUIRE(trackNode);
    const auto* seq = child(*trackNode, "SequencerData");
    REQUIRE(seq);
    REQUIRE(seq->prop("offset"));
    CHECK(seq->prop("offset")->i == -5);
    const auto* patternNode = child(*sceneNode, "PatternData0");
    REQUIRE(patternNode);
    REQUIRE(patternNode->prop("Steps"));
    const auto out = readSteps(patternNode->prop("Steps")->bin, 3);
    REQUIRE(out);
    const auto& midi = out.value()[recordIndex(0, 1)];
    CHECK(midi.slots[10].value22 == 7);
    CHECK(midi.slots[12].value22 == 4); // one step, a quarter beat
    const auto& untouched = out.value()[recordIndex(7, 2)];
    CHECK(untouched.slots[10].value22 == 13);
    CHECK(untouched.slots[12].value22 == 7);
    sameProject(*project, *importOf(edited.tree));

    const StockProjectLayout legacy {.sequencer = StockSequencerLayout::Legacy};
    auto previous = importTree(stock, {.layout = legacy});
    REQUIRE(previous);
    const auto sidecar = makeProjectSidecar(*previous.value().project, stock, -1, legacy);
    REQUIRE(sidecar);
    auto restored = importOf(stock);
    const auto layout = restoreProjectSidecar(sidecar.value(), stock, *restored);
    REQUIRE(layout);
    CHECK(layout.value().lfo == StockLfoLayout::Stock);
    CHECK(layout.value().sequencer == StockSequencerLayout::Legacy);
    CHECK(layout.value().offsets == StockOffsetLayout::Stock);
    CHECK(restored->scenes[0].tracks[0].seq.offset == -30); // the older export's 1/24-step −15, doubled
    CHECK(restored->scenes[0].patterns[0].locks == previous.value().project->scenes[0].patterns[0].locks);
    CHECK_FALSE(restored->scenes[0].patterns[0].lock(0, 1, LockSlot::Offset));

    // An edited bundle from importer v10 cannot be automatically refreshed. These MIDI words were
    // opaque to that importer, so exporting an unrelated edit must not clear them from its original.
    previous.value().project->origin.importer = 10;
    auto& olderPattern = previous.value().project->scenes[0].patterns[0];
    olderPattern.setLock({0, 1, LockSlot::MidiNote, 64});
    const auto olderExport = exportOf(*previous.value().project, &stock);
    auto opened = importOf(olderExport.tree);
    const auto& preserved = opened->scenes[0].patterns[0];
    REQUIRE(preserved.lock(0, 1, LockSlot::MidiNote));
    CHECK(preserved.lock(0, 1, LockSlot::MidiNote)->value == 64);
    REQUIRE(preserved.lock(0, 1, LockSlot::Offset));
    CHECK(preserved.lock(0, 1, LockSlot::Offset)->value == 13);
    REQUIRE(preserved.lock(0, 2, LockSlot::RetriggerCount));
    CHECK(preserved.lock(0, 2, LockSlot::RetriggerCount)->value == 4);
    REQUIRE(preserved.lock(7, 2, LockSlot::RetriggerSpeed));
    CHECK(preserved.lock(7, 2, LockSlot::RetriggerSpeed)->value == 11);

    // This importer reads the unit's own values: an even one over an odd word is an edit, written as it is.
    REQUIRE(project->origin.importer >= kStockOffsetImporterVersion);
    scene.tracks[0].seq.offset = -14;
    pattern.setLock({1, 0, LockSlot::Offset, -12});
    {
        const auto even = exportOf(*project, &stock);
        const auto* evenScene = child(even.tree, "SceneData0");
        REQUIRE(evenScene);
        const auto* evenTrack = child(*evenScene, "TrackData0");
        const auto* evenSeq = evenTrack ? child(*evenTrack, "SequencerData") : nullptr;
        REQUIRE((evenSeq && evenSeq->prop("offset")));
        CHECK(evenSeq->prop("offset")->i == -14);
        const auto* evenPattern = child(*evenScene, "PatternData0");
        REQUIRE((evenPattern && evenPattern->prop("Steps")));
        const auto evenWords = readSteps(evenPattern->prop("Steps")->bin, 3);
        REQUIRE(evenWords);
        CHECK(evenWords.value()[recordIndex(1, 0)].slots[10].value22 == -12);
    }

    // A deletion in a project imported with the corrected readings must clear its stock word.
    pattern.clearLock(0, 1, LockSlot::Offset);
    const auto removed = exportOf(*project, &stock);
    CHECK_FALSE(importOf(removed.tree)->scenes[0].patterns[0].lock(0, 1, LockSlot::Offset));

    // Sidecars written before importer 13 say nothing of OFF SET's unit: they are checked against that importer's
    // halved reading (1/24 step), and the restored project keeps 1/48 step, as a new import reads it.
    for (const auto sequencer : {StockSequencerLayout::Stock, StockSequencerLayout::Legacy})
    {
        const bool older = sequencer == StockSequencerLayout::Legacy; // an earlier release's export: 1/24 step in it
        CAPTURE(older);
        const StockProjectLayout before13 {.sequencer = sequencer, .offsets = StockOffsetLayout::Halved};
        auto halved = importTree(stock, {.layout = before13});
        REQUIRE(halved);
        CHECK(halved.value().project->scenes[0].tracks[0].seq.offset == (older ? -15 : -7));
        const auto sidecarBefore13 = makeProjectSidecar(*halved.value().project, stock, -1, before13);
        REQUIRE(sidecarBefore13);
        auto into = importOf(stock);
        const auto got = restoreProjectSidecar(sidecarBefore13.value(), stock, *into);
        REQUIRE(got);
        CHECK(got.value().offsets == StockOffsetLayout::Stock);
        CHECK(into->scenes[0].tracks[0].seq.offset == (older ? -30 : -15));
        const auto* lock = into->scenes[0].patterns[0].lock(1, 0, LockSlot::Offset);
        REQUIRE(lock);
        CHECK(lock->value == (older ? -26 : -13));
        // The rebased sidecar says Stock and is checked against the 1/48-step reading (all Stock: none is needed).
        const auto rebased = makeProjectSidecar(*into, stock, -1, got.value());
        REQUIRE(rebased);
        CHECK(rebased.value().empty() == ! older);
        if (older)
        {
            auto again = importOf(stock);
            REQUIRE(restoreProjectSidecar(rebased.value(), stock, *again));
            CHECK(again->scenes[0].tracks[0].seq.offset == -30);
        }
    }

    // A project an importer before 13 read holds its locks' halved OFF SET, doubled when it opened
    // (store::convertOffsetsFrom24ths): a lock that still holds that reading keeps the original's odd word, and one
    // changed since is written as it is.
    auto halved = importTree(stock, {.layout = {.offsets = StockOffsetLayout::Halved}});
    REQUIRE(halved);
    auto& before = *halved.value().project;
    before.origin.importer = kStockOffsetImporterVersion - 1;
    for (auto& s : before.scenes)
        services::store::convertOffsetsFrom24ths(s);
    REQUIRE(before.scenes[0].patterns[0].lock(1, 0, LockSlot::Offset)->value == -12);
    REQUIRE(before.scenes[0].tracks[0].seq.offset == -14); // the track's −15, halved and doubled
    before.scenes[0].patterns[0].setLock({2, 0, LockSlot::Offset, -14});
    const auto keptWords = exportOf(before, &stock);
    const auto* keptScene = child(keptWords.tree, "SceneData0");
    REQUIRE(keptScene);
    const auto trackOffset = [](const Node& written) {
        const auto* track = child(written, "TrackData0");
        const auto* sequencer = track ? child(*track, "SequencerData") : nullptr;
        return sequencer && sequencer->prop("offset") ? sequencer->prop("offset")->i : std::int64_t {999};
    };
    CHECK(trackOffset(*keptScene) == -15);
    before.scenes[0].tracks[0].seq.offset = -16; // an edit is written as it is
    const auto editedTrack = exportOf(before, &stock);
    const auto* editedScene = child(editedTrack.tree, "SceneData0");
    REQUIRE(editedScene);
    CHECK(trackOffset(*editedScene) == -16);
    const auto* keptPattern = child(*keptScene, "PatternData0");
    REQUIRE((keptPattern && keptPattern->prop("Steps")));
    const auto words = readSteps(keptPattern->prop("Steps")->bin, 3);
    REQUIRE(words);
    for (int track = 0; track < 3; ++track)
        for (int step = 0; step < 9; ++step)
        {
            CAPTURE(track, step);
            const int want = track == 0 && step == 2 ? -14 : track == 0 ? -13 : 13;
            CHECK(words.value()[recordIndex(step, track)].slots[10].value22 == want);
        }
}

TEST_CASE("stock project sidecar preserves Reverse Reverb", "[services][interop][sp16x][reversereverb]")
{
    auto source = model::newProject();
    auto& slot = source->scenes[0].tracks[0].insertFx[1];
    slot.type = model::EffectType::ReverseReverb;
    slot.params[0] = 0.375;
    slot.params[5] = 0.8;
    const auto stock = exportOf(*source, nullptr);
    CHECK(stock.report.toText().find("REVERSE REVERB") != std::string::npos);
    auto imported = importOf(stock.tree);
    CHECK(imported->scenes[0].tracks[0].insertFx[1].type == model::EffectType::Off);

    const auto sidecar = makeProjectSidecar(*source, stock.tree);
    REQUIRE(sidecar);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock.tree, *imported));
    const auto& restored = imported->scenes[0].tracks[0].insertFx[1];
    CHECK(restored.type == slot.type);
    CHECK(restored.params == slot.params);
}

TEST_CASE("stock project sidecar preserves standalone Ping Pong Delay", "[services][interop][sp16x][pingpong]")
{
    using model::EffectType;
    auto source = model::newProject();
    auto& scene = source->scenes[0];
    auto& slot = scene.tracks[0].insertFx[2];
    slot.type = EffectType::PingPong;
    slot.sync = true;
    slot.type1 = 1;
    slot.params[4] = 0.6;
    scene.sendFx = slot;
    scene.masterFx = slot;
    const auto stock = exportOf(*source, nullptr);
    CHECK(stock.report.toText().find("PING PONG DELAY") != std::string::npos);
    auto imported = importOf(stock.tree);
    CHECK(imported->scenes[0].sendFx.type == EffectType::Off);
    CHECK(imported->scenes[0].masterFx.type == EffectType::Off);
    const auto sidecar = makeProjectSidecar(*source, stock.tree);
    REQUIRE(sidecar);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock.tree, *imported));
    const auto& restored = imported->scenes[0];
    const model::EffectSlot* slots[] = {&restored.tracks[0].insertFx[2], &restored.sendFx, &restored.masterFx};
    for (const auto* effect : slots)
    {
        CHECK(effect->type == EffectType::PingPong);
        CHECK(effect->sync);
        CHECK(effect->type1 == 1);
        CHECK(effect->params[4] == Catch::Approx(0.6));
    }
}

TEST_CASE("stock project sidecar recognizes the legacy LFO layout", "[services][interop][sp16x]")
{
    std::vector records(kStepCount * kTrackCount, StepRecord::emptyRecord());
    auto& step = records[recordIndex(0, 0)];
    step.trigger = 0;
    step.value2 = 0;
    step.slots[8] = {0, kValueFull, 8, false};
    step.slots[9] = {0, 1, 9, false};
    step.slots[19] = {0, 48, 19, false};
    step.slots[20] = {0, 27, 20, false};
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}},
                      {{"SceneData0", {}, {{"PatternData0", {{"Steps", Var::ofBinary(encodeSteps(records))}}, {}}}}}};
    auto legacy = importTree(stock, {.layout = {.lfo = StockLfoLayout::Legacy}});
    REQUIRE(legacy);
    legacy.value().project->scenes[0].tracks[0].name = "Legacy track";
    const auto sidecar = makeProjectSidecar(*legacy.value().project, stock, -1, {.lfo = StockLfoLayout::Legacy});
    REQUIRE(sidecar);
    REQUIRE_FALSE(sidecar.value().empty());

    auto current = importOf(stock);
    const auto& pattern = current->scenes[0].patterns[0];
    REQUIRE(pattern.lock(0, 0, LockSlot::LfoSpeed));
    CHECK(pattern.lock(0, 0, LockSlot::LfoSpeed)->value == 127.0);
    CHECK_FALSE(pattern.lock(0, 0, LockSlot::LfoPhase));
    const auto restored = restoreProjectSidecar(sidecar.value(), stock, *current);
    REQUIRE(restored);
    CHECK(restored.value().lfo == StockLfoLayout::Legacy);
    CHECK(current->scenes[0].tracks[0].name == "Legacy track");
    const auto& original = legacy.value().project->scenes[0].patterns[0];
    CHECK(pattern.locks == original.locks);
    CHECK_FALSE(pattern.lock(0, 0, LockSlot::LfoSpeed));
    REQUIRE(pattern.lock(0, 0, LockSlot::LfoPhase));
    CHECK(pattern.lock(0, 0, LockSlot::LfoPhase)->value == 27.0);
}

TEST_CASE("stock project sidecar: a TIME STRETCH GRAIN track exports as OFF and comes back GRAIN",
          "[services][interop][sp16x][grain]")
{
    auto source = model::newProject();
    auto& track = source->scenes[0].tracks[3];
    track.playback.stretch = model::StretchMode::Grain;
    track.playback.grain = {5, -20, 90, 12, 70, 33};
    track.lfo.destination = "playback.grain.density";
    source->scenes[0].patterns[0].setLock({2, 3, model::LockSlot::GrainSize, 100});   // slot 63
    source->scenes[0].patterns[0].setLock({2, 3, model::LockSlot::GrainSpray, 7});    // slot 65
    auto stock = exportOf(*source, nullptr);
    CHECK(stock.report.toText().find("TIME STRETCH GRAIN") != std::string::npos);
    auto extra = makeProjectSidecar(*source, stock.tree);
    REQUIRE(extra);
    auto package = packTree(stock.tree, "GRAIN", {});
    REQUIRE(package);
    package.value().projectSidecar = std::move(extra.value());
    auto zip = writePackage(package.value());
    REQUIRE(zip);
    auto reread = readPackage(zip.value());
    REQUIRE(reread);
    auto& archived = reread.value();
    auto project = importOf(archived.project);
    // The stock file alone: OFF, the knobs at their defaults, no GRAIN lock.
    CHECK(project->scenes[0].tracks[3].playback.stretch == model::StretchMode::Off);
    CHECK(project->scenes[0].tracks[3].playback.grain == model::Track {}.playback.grain);
    CHECK(project->scenes[0].patterns[0].lock(2, 3, model::LockSlot::GrainSize) == nullptr);
    REQUIRE(restoreProjectSidecar(archived.projectSidecar, archived.project, *project));
    CHECK(project->scenes[0].tracks[3].playback.stretch == model::StretchMode::Grain);
    CHECK(project->scenes[0].tracks[3].playback.grain == track.playback.grain);
    CHECK(project->scenes[0].tracks[3].lfo.destination == "playback.grain.density");
    const auto* size = project->scenes[0].patterns[0].lock(2, 3, model::LockSlot::GrainSize);
    REQUIRE(size != nullptr);
    CHECK(size->value == 100);
    REQUIRE(project->scenes[0].patterns[0].lock(2, 3, model::LockSlot::GrainSpray) != nullptr);
    // Other tracks keep OFF.
    CHECK(project->scenes[0].tracks[2].playback.stretch == model::StretchMode::Off);
}

TEST_CASE("stock project sidecar: TWO BAND falls back to MASTER TEMPO and restores its mode and lock",
          "[services][interop][sp16x][stretch]")
{
    auto source = model::newProject();
    source->scenes[0].tracks[6].playback.stretch = model::StretchMode::TwoBand;
    source->scenes[0].tracks[6].playback.sourceBpm = 96.5;
    source->scenes[0].patterns[0].setLock({4, 6, model::LockSlot::Stretch, 5});
    auto stock = exportOf(*source, nullptr);
    CHECK(stock.report.toText().find("TWO BAND") != std::string::npos);
    auto extra = makeProjectSidecar(*source, stock.tree);
    REQUIRE(extra);
    auto project = importOf(stock.tree);
    CHECK(project->scenes[0].tracks[6].playback.stretch == model::StretchMode::MasterTempo);
    CHECK(project->scenes[0].tracks[6].playback.sourceBpm == 0.0);
    REQUIRE(restoreProjectSidecar(extra.value(), stock.tree, *project));
    CHECK(project->scenes[0].tracks[6].playback.stretch == model::StretchMode::TwoBand);
    CHECK(project->scenes[0].tracks[6].playback.sourceBpm == 96.5);
    const auto* lock = project->scenes[0].patterns[0].lock(4, 6, model::LockSlot::Stretch);
    REQUIRE(lock);
    CHECK(lock->value == 5);
}

TEST_CASE("stock project sidecar: a TIME STRETCH WAVE track exports as OFF and comes back WAVE",
          "[services][interop][sp16x][wave]")
{
    auto source = model::newProject();
    auto& track = source->scenes[0].tracks[6];
    track.playback.stretch = model::StretchMode::Wave;
    track.playback.wave = {40, 10, 2, 64, 30, 90};
    track.lfo.destination = "playback.wave.morph";
    source->scenes[0].patterns[0].setLock({4, 6, model::LockSlot::WavePosition, 99});
    source->scenes[0].patterns[0].setLock({4, 6, model::LockSlot::WaveDetune, 5});
    auto stock = exportOf(*source, nullptr);
    CHECK(stock.report.toText().find("TIME STRETCH WAVE") != std::string::npos);
    auto extra = makeProjectSidecar(*source, stock.tree);
    REQUIRE(extra);
    auto package = packTree(stock.tree, "WAVE", {});
    REQUIRE(package);
    package.value().projectSidecar = std::move(extra.value());
    auto zip = writePackage(package.value());
    REQUIRE(zip);
    auto reread = readPackage(zip.value());
    REQUIRE(reread);
    auto& archived = reread.value();
    auto project = importOf(archived.project);
    // The stock file alone: OFF, the knobs at their defaults, no WAVE lock.
    CHECK(project->scenes[0].tracks[6].playback.stretch == model::StretchMode::Off);
    CHECK(project->scenes[0].tracks[6].playback.wave == model::Track {}.playback.wave);
    CHECK(project->scenes[0].patterns[0].lock(4, 6, model::LockSlot::WavePosition) == nullptr);
    REQUIRE(restoreProjectSidecar(archived.projectSidecar, archived.project, *project));
    CHECK(project->scenes[0].tracks[6].playback.stretch == model::StretchMode::Wave);
    CHECK(project->scenes[0].tracks[6].playback.wave == track.playback.wave);
    CHECK(project->scenes[0].tracks[6].lfo.destination == "playback.wave.morph");
    const auto* position = project->scenes[0].patterns[0].lock(4, 6, model::LockSlot::WavePosition);
    REQUIRE(position != nullptr);
    CHECK(position->value == 99);
    REQUIRE(project->scenes[0].patterns[0].lock(4, 6, model::LockSlot::WaveDetune) != nullptr);
    CHECK(project->scenes[0].tracks[5].playback.stretch == model::StretchMode::Off);
}

TEST_CASE("stock project sidecar keeps the chord notes' own velocities, lengths and starts",
          "[services][interop][sp16x][chord-notes][roll]")
{
    auto source = model::newProject();
    source->scenes[0].tracks[6].type = model::TrackType::Midi;
    auto& pattern = source->scenes[0].patterns[0];
    pattern.cells[6][4].trig = model::Trig::Full;
    pattern.setLock({4, 6, model::LockSlot::MidiNote, 60});
    pattern.setLock({4, 6, model::LockSlot::Note2, 4});
    const std::array own {std::pair {model::LockSlot::NoteVel1, 0.5}, std::pair {model::LockSlot::NoteLen2, 1.25},
                          std::pair {model::LockSlot::NoteDelay2, 0.375}, std::pair {model::LockSlot::NoteDelay8, 4.5}};
    for (const auto& [slot, value] : own)
        pattern.setLock({4, 6, slot, value});
    const auto stock = exportOf(*source, nullptr);
    const auto extra = makeProjectSidecar(*source, stock.tree);
    REQUIRE(extra);
    auto project = importOf(stock.tree);
    REQUIRE(restoreProjectSidecar(extra.value(), stock.tree, *project));
    for (const auto& [slot, value] : own)
    {
        CAPTURE(static_cast<int>(slot));
        const auto* back = project->scenes[0].patterns[0].lock(4, 6, slot);
        REQUIRE(back != nullptr);
        CHECK(back->value == value);
    }
}

TEST_CASE("stock project sidecar keeps the track direction, track PROBABILITY and its step locks",
          "[services][interop][sp16x][chance][direction]")
{
    auto source = model::newProject();
    source->scenes[0].tracks[3].seq.condition = 2;
    source->scenes[0].patterns[1].loops.conditionLength[3] = 8;
    source->scenes[0].patterns[1].loops.direction[3] = model::TrackDirection::Pendulum;
    source->scenes[0].patterns[1].printedGenerator[3] = true;
    source->scenes[0].patterns[1].printedStepLfo[3] = true;
    source->scenes[0].tracks[3].lfo.destination = "track.mute";
    source->scenes[0].tracks[3].lfo.destination2 = "seq.probability";
    source->scenes[0].patterns[1].midiFxOff[3] = true;
    source->scenes[0].tracks[3].lfo.envelopeAttack = 43;
    source->scenes[0].tracks[3].lfo.envelopeHold = 28;
    source->scenes[0].patterns[1].setLock({5, 3, model::LockSlot::Condition, 11});
    source->scenes[0].tracks[3].seq.probability = 40;
    source->scenes[2].tracks[0].seq.probability = 0;
    source->scenes[0].patterns[1].setLock({.step = 5, .track = 3, .slot = model::LockSlot::Probability, .value = 75});
    auto stock = exportOf(*source, nullptr);
    auto project = importOf(stock.tree);
    CHECK(project->scenes[0].tracks[3].seq.probability == 100); // the stock file has no chance
    CHECK(project->scenes[0].patterns[1].lock(5, 3, model::LockSlot::Probability) == nullptr);
    const auto sidecar = makeProjectSidecar(*source, stock.tree);
    REQUIRE(sidecar);
    REQUIRE_FALSE(sidecar.value().empty());
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock.tree, *project));
    CHECK(project->scenes[0].tracks[3].seq.condition == 2);
    CHECK(project->scenes[0].patterns[1].loops.conditionLength[3] == 8);
    CHECK(project->scenes[0].patterns[1].loops.direction[3] == model::TrackDirection::Pendulum);
    CHECK(project->scenes[0].patterns[1].generatorFrozen(3));
    CHECK(project->scenes[0].patterns[1].printedStepLfo[3]);
    CHECK(project->scenes[0].tracks[3].lfo.destination == "track.mute");
    CHECK(project->scenes[0].tracks[3].lfo.destination2 == "seq.probability");
    CHECK(project->scenes[0].tracks[3].lfo.envelopeAttack == 43);
    CHECK(project->scenes[0].tracks[3].lfo.envelopeHold == 28);
    const auto* condition = project->scenes[0].patterns[1].lock(5, 3, model::LockSlot::Condition);
    REQUIRE(condition != nullptr);
    CHECK(condition->value == 11);
    CHECK(project->scenes[0].tracks[3].seq.probability == 40);
    CHECK(project->scenes[2].tracks[0].seq.probability == 0);
    CHECK(project->scenes[0].tracks[0].seq.probability == 100);
    const auto* lock = project->scenes[0].patterns[1].lock(5, 3, model::LockSlot::Probability);
    REQUIRE(lock != nullptr);
    CHECK(lock->value == 75);
}

TEST_CASE("export: third inserts and incompatible bus effects are reported", "[services][interop][fx3]")
{
    auto p = model::newProject();
    auto& scene = p->scenes[0];
    scene.tracks[0].insertFx[0].type = model::EffectType::Chorus;
    scene.tracks[0].insertFx[2].type = model::EffectType::TapeEcho;
    scene.sendFx.type = model::EffectType::InsertDelay;
    scene.masterFx.type = model::EffectType::Ducker;
    const auto e = exportOf(*p, nullptr);
    const auto report = e.report.toText();
    CHECK(report.find("FX3") != std::string::npos);
    CHECK(report.find("DELAY") != std::string::npos);
    CHECK(report.find("DUCKER") != std::string::npos);
    const auto decoded = importTree(e.tree).value();
    CHECK(decoded.project->scenes[0].tracks[0].insertFx[0].type == model::EffectType::Chorus);
    CHECK(decoded.project->scenes[0].tracks[0].insertFx[2].type == model::EffectType::Off);
    CHECK(decoded.project->scenes[0].sendFx.type == model::EffectType::Off);
    CHECK(decoded.project->scenes[0].masterFx.type == model::EffectType::Off);
}

TEST_CASE("export: early empty ribbon slots are padding, populated extra slots still warn", "[services][interop]")
{
    Node bank {"UserSetting0", {}, {}};
    for (int i = 0; i < 32; ++i)
        bank.children.push_back({"Item" + std::to_string(i), {}, {}});
    Node tree {"ProjectData", {{"versionNo", Var::ofInt(1)}}, {{"RibbonData", {}, {bank}}}};
    auto im = importTree(tree);
    REQUIRE(im);
    CHECK(im.value().report.count(Severity::Lost) == 0);
    const auto e = exportOf(*im.value().project, &tree);
    tree.props.front().second = Var::ofInt(3);
    CHECK(firstDiff(tree, e.tree).empty());

    tree.children.front().children.front().children.back().props.emplace_back("target", Var::ofInt(7));
    im = importTree(tree);
    REQUIRE(im);
    CHECK(im.value().report.count(Severity::Lost) == 1);
    CHECK(firstDiff(tree, exportOf(*im.value().project, &tree).tree).empty());
}

TEST_CASE("export: a version 1 original is written as version 3 (reported), its content the same", "[services][interop]")
{
    INTEROP_FIXTURE(g, "midi");
    auto tree = treeOf(g);
    interop_test::toVersion1(tree);
    const auto p = importOf(tree);
    const auto e = exportOf(*p, &tree);
    INFO(e.report.toText());
    CHECK(e.report.count(Severity::Approx) == 1);
    REQUIRE(e.tree.prop("versionNo") != nullptr);
    CHECK(e.tree.prop("versionNo")->i == 3);
    const auto q = importOf(e.tree);
    sameProject(*p, *q);
    CHECK(q->origin.sourceVersion == 3);
}

TEST_CASE("export: every envelope time and envelope lock comes back exactly (but HOLD / RELEASE 127)",
          "[services][interop]")
{
    auto p = model::newProject();
    p->settings.retriggerSwing = false; // This fixture exercises the stock file alone.
    // 128 values, one per track over 8 scenes; the locks on steps 1–64 of two patterns of scene 1.
    for (int k = 0; k <= 128; ++k)
    {
        auto& t = p->scenes[static_cast<std::size_t>(k / base::kTracks % base::kScenes)]
                      .tracks[static_cast<std::size_t>(k % base::kTracks)];
        t.ampEnv.attack = std::min(k, 127) / 127.0;
        t.ampEnv.hold = k == 127 ? 0.5 : k / 128.0;
        t.ampEnv.release = k == 127 ? 0.25 : k / 128.0;
        auto& pat = p->scenes[0].patterns[static_cast<std::size_t>(k / kStepCount)];
        const auto step = static_cast<std::uint8_t>(k % kStepCount);
        pat.cells[0][step].trig = model::Trig::Full;
        pat.setLock({step, 0, LockSlot::Attack, static_cast<double>(std::min(k, 127)), model::LockChange::Revert});
        if (k != 127)
        {
            pat.setLock({step, 0, LockSlot::Hold, static_cast<double>(k), model::LockChange::Revert});
            pat.setLock({step, 0, LockSlot::Release, static_cast<double>(k), model::LockChange::Revert});
        }
    }
    const auto e = exportOf(*p, nullptr);
    INFO(e.report.toText());
    CHECK(e.report.count(Severity::Approx) == 0);
    const auto q = importOf(e.tree);
    sameProject(*p, *q);

    auto r = model::newProject();
    r->scenes[0].tracks[0].ampEnv.hold = 127.0 / 128.0;
    r->scenes[0].tracks[0].ampEnv.release = 127.0 / 128.0;
    r->scenes[0].patterns[0].cells[0][0].trig = model::Trig::Full;
    r->scenes[0].patterns[0].setLock({0, 0, LockSlot::Hold, 127.0, model::LockChange::Revert});
    const auto e2 = exportOf(*r, nullptr);
    INFO(e2.report.toText());
    CHECK(e2.report.count(Severity::Approx) == 3);
    const auto q2 = importOf(e2.tree);
    CHECK(q2->scenes[0].tracks[0].ampEnv.hold == 126.0 / 128.0);
    CHECK(q2->scenes[0].patterns[0].lock(0, 0, LockSlot::Hold)->value == 126.0);
}

TEST_CASE("export: a deleted step whose record named another position is written empty", "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    const auto tree = treeOf(g);
    auto p = importOf(tree);
    // full.json: scene 1 pattern 1, step 8 of track 4 holds a record naming track 9, step 40.
    auto& cell = p->scenes[0].patterns[0].cells[3][7];
    REQUIRE(cell.trig == model::Trig::Full);
    cell.trig = model::Trig::Off;
    const auto e = exportOf(*p, &tree);
    const auto* scene = child(e.tree, "SceneData0");
    REQUIRE(scene != nullptr);
    const auto* pattern = child(*scene, "PatternData0");
    REQUIRE(pattern != nullptr);
    const auto recs = decodeSteps(pattern->prop("Steps")->bin);
    REQUIRE(recs);
    const auto& rec = recs.value()[recordIndex(7, 3)];
    CHECK_FALSE(rec.programmed());
    CHECK_FALSE(rec.hasLocks());
    CHECK(rec.trigger == StepRecord::emptyRecord().trigger);
    CHECK(rec.value2 == StepRecord::emptyRecord().value2);
    CHECK(importOf(e.tree)->scenes[0].patterns[0].cells[3][7].trig == model::Trig::Off);
}


TEST_CASE("Tristan sidecar restores matching units after a stock edit", "[tristan-sidecar]")
{
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}, {"sceneIndex", Var::ofInt(5)}},
        {Node {"SceneData0", {}, {} }}};
    for (int i = 0; i < 2; ++i)
    {
        const auto id = std::to_string(i);
        Node playback {"PlaybackData", {{"audioSourceUrl", Var::ofString("$Int0/%Smp/voice" + id + ".wav")}}, {}};
        stock.children[0].children.push_back({"TrackData" + id, {{"pan", Var::ofInt(10 + i)}}, {std::move(playback)}});
    }
    const auto unit = [](std::string_view name, std::string_view hash) {
        return Node {"U", {{"n", Var::ofString(std::string(name))}, {"h", Var::ofString(std::string(hash))}}, {}};
    };
    const auto fx = [](std::string track) {
        return Node {"N", {{"p", Var::ofString("SceneData0/" + track)}, {"at", Var::ofInt(1)}},
                      {Node {"InsertFx2", {{"effectType", Var::ofString("TapeEcho")}}, {}}}};
    };
    // Canonical version 1 wire fingerprints for the four unmodified units.
    Node sc {"Sp16xSidecar", {{"v", Var::ofInt(1)}},
             {{"Fp", {}, {unit("", "2628cbc2939935d1"), unit("SceneData0", "adbf74e0d69623c9"),
                           unit("SceneData0/TrackData0", "2c8a5bc3b19acbd6"), unit("SceneData0/TrackData1", "2241e6b6e10466d9")}},
              {"Ex", {}, {fx("TrackData0"), fx("TrackData1"),
                            {"P", {{"p", Var::ofString("")}, {"k", Var::ofString("masterKey")},
                                   {"v", Var::ofString("8B")}}, {}}}}}};
    const auto bytes = writeContainer(sc);
    auto project = importOf(stock);
    REQUIRE(restoreProjectSidecar(bytes, stock, *project));
    CHECK(project->scenes[0].tracks[0].insertFx[2].type == model::EffectType::TapeEcho);
    CHECK(project->scenes[0].tracks[1].insertFx[2].type == model::EffectType::TapeEcho);

    CHECK(project->settings.masterKey == 16);
    const auto bundle = interop_test::runDir() / "ember.sixteen";
    auto imported = importPrjBytes(writeContainer(stock), "Ember.prj", bundle, {}, bytes);
    REQUIRE(imported);
    CHECK(imported->project->settings.masterKey == 16);
    const auto source = readExportSource(*imported->project, bundle);
    REQUIRE(source);
    CHECK(source->foreignSidecar == bytes);
    stock.children[0].children[0].props[0].second = Var::ofInt(43);
    stock.props.emplace_back("projectBpm", Var::ofInt(135));
    auto edited = importOf(stock);
    REQUIRE(restoreProjectSidecar(bytes, stock, *edited));
    CHECK(edited->scenes[0].tracks[0].insertFx[2].type == model::EffectType::Off);
    CHECK(edited->scenes[0].tracks[1].insertFx[2].type == model::EffectType::TapeEcho);
    CHECK(edited->scenes[0].tracks[0].pan == 43);
    CHECK(edited->settings.tempo == 135);
    CHECK(edited->settings.masterKey == 16);

    stock.children[0].children[1].props[0].second = Var::ofInt(42);
    auto unrelated = importOf(stock);
    CHECK_FALSE(restoreProjectSidecar(bytes, stock, *unrelated));
    CHECK(unrelated->scenes[0].tracks[1].insertFx[2].type == model::EffectType::Off);
}

TEST_CASE("Tristan mixer and supported recorded motion import together", "[tristan-sidecar]")
{
    // One disabled volume lane on track 1, with a value of 100 at step position 2.
    const unsigned char wire[] = {'M', 1, 0x80, 30, 0, 0, 0, 1, 0, 16, 0, 1, 0, 0, 0, 0xc8, 0x42};
    const auto bytes = std::as_bytes(std::span(wire));
    Node stock {"ProjectData", {{"sp16BusFx", Var::ofString("BOTH")}}, {
        {"SceneData0", {}, {
            {"TrackData0", {}, {{"SendData", {{"sp16SendMode", Var::ofString("POST")}}, {}}}},
            {"PatternData0", {{"sp16appMotion", Var::ofBinary({bytes.begin(), bytes.end()})}}, {}}
        }}
    }};
    auto p = importOf(stock);
    p->scenes[0].routing.fxMode = model::FxMode::Master;
    CHECK(restoreTristanInline(stock, *p) == 3);
    CHECK(p->settings.sendIntoMaster);
    CHECK(p->scenes[0].routing.fxMode == model::FxMode::Both);
    const auto& tr = p->scenes[0].tracks[0];
    CHECK(tr.send.postFader);
    REQUIRE(tr.motion.size() == 1);
    CHECK(tr.motion.front().param == "track.volume");
    CHECK_FALSE(tr.motion.front().enabled);
    REQUIRE(tr.motion.front().points.size() == 1);
    CHECK(tr.motion.front().points.front().position == 2.0);
    CHECK(tr.motion.front().points.front().value == 100.0);

    auto malformed = stock;
    auto& bin = malformed.children.front().children.back().props.front().second.bin;
    bin.pop_back();
    auto other = importOf(stock);
    CHECK(restoreTristanInline(malformed, *other) == 2);
    CHECK(other->scenes[0].tracks[0].motion.empty());
}

TEST_CASE("Tristan inline envelope and pressure ranges import and round-trip", "[tristan-sidecar]")
{
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}},
        {{"RibbonData", {{"modAtDest7", Var::ofInt(31)}, {"modAtBottom7", Var::ofInt(63)},
                         {"modAtTop7", Var::ofInt(-64)}}, {}},
         {"SceneData0", {}, {{"TrackData0", {}, {{"LfoData", {{"ampDecay", Var::ofInt(50)},
                    {"ampSustain", Var::ofInt(70)}, {"atDestination", Var::ofInt(1)}}, {}}}}}}}};
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) == 3);
    CHECK(project->scenes[0].tracks[0].ampEnv.decay == 50);
    CHECK(project->scenes[0].tracks[0].ampEnv.sustain == 70);
    CHECK(project->scenes[0].tracks[0].lfo.useAftertouchMappings);
    CHECK(project->ribbon.aftertouch[7].target == "track.pan");
    CHECK(project->ribbon.aftertouch[7].bottom == 1.0);
    CHECK(project->ribbon.aftertouch[7].top == 0.0);

    auto& pattern = project->scenes[0].patterns[0];
    pattern.setLock({.step = 0, .track = 0, .slot = model::LockSlot::AmpDecay, .value = 88});
    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    REQUIRE_FALSE(sidecar.value().empty());
    auto restored = importOf(stock);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *restored));
    CHECK(restored->scenes[0].tracks[0].ampEnv == project->scenes[0].tracks[0].ampEnv);
    CHECK(restored->scenes[0].tracks[0].lfo.useAftertouchMappings);
    CHECK(restored->ribbon.aftertouch == project->ribbon.aftertouch);
    CHECK(restored->scenes[0].patterns[0].locks == pattern.locks);
}

TEST_CASE("Tristan inline GRAIN: the flag and the six knobs import; an LFO aimed at a GRAIN knob keeps it",
          "[tristan-sidecar][grain]")
{
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}},
        {{"SceneData0", {}, {
            {"TrackData0", {}, {{"LfoData", {{"grainOn", Var::ofInt(3)}, {"grainScatter", Var::ofInt(12)},
                                             {"grainScan", Var::ofInt(-90)}, {"grainSize", Var::ofInt(100)},
                                             {"grainDensity", Var::ofInt(64)}, {"grainSpray", Var::ofInt(300)},
                                             {"destination2", Var::ofInt(39)}}, {}}}},
            {"TrackData1", {}, {{"LfoData", {{"grainOn", Var::ofInt(2)}, {"grainSize", Var::ofInt(7)}}, {}}}}}}}};
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) == 3);
    const auto& t0 = project->scenes[0].tracks[0];
    CHECK(t0.playback.stretch == model::StretchMode::Grain);
    CHECK(t0.playback.grain == std::array<int, model::kGrainKnobs> {12, -64, 100, 64, 127, 0}); // clamped; SPREAD default
    CHECK(t0.lfo.destination2 == "playback.grain.size");
    // Bit 0 clear: the knobs import, the track keeps its stock TIME STRETCH.
    const auto& t1 = project->scenes[0].tracks[1];
    CHECK(t1.playback.stretch == model::StretchMode::Off);
    CHECK(t1.playback.grain[2] == 7);
}

TEST_CASE("Tristan inline WAVE: the flag and the six knobs import; an LFO aimed at a WAVE knob keeps it",
          "[tristan-sidecar][wave]")
{
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}},
        {{"SceneData0", {}, {
            {"TrackData0", {}, {{"LfoData", {{"waveOn", Var::ofInt(3)}, {"wavePosition", Var::ofInt(70)},
                                             {"waveScan", Var::ofInt(-90)}, {"waveFrameSize", Var::ofInt(9)},
                                             {"waveDetune", Var::ofInt(20)}, {"waveTone", Var::ofInt(300)},
                                             {"destination2", Var::ofInt(46)}}, {}}}},
            {"TrackData1", {}, {{"LfoData", {{"waveOn", Var::ofInt(2)}, {"waveMorph", Var::ofInt(7)},
                                             {"destination2", Var::ofInt(45)}}, {}}}}}}}};
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) >= 2);
    const auto& t0 = project->scenes[0].tracks[0];
    CHECK(t0.playback.stretch == model::StretchMode::Wave);
    CHECK(t0.playback.wave == std::array<int, model::kWaveKnobs> {70, -64, 5, 127, 20, 127}); // clamped; MORPH default
    CHECK(t0.lfo.destination2 == "playback.wave.morph");
    // Bit 0 clear: the knobs import, the track keeps its stock TIME STRETCH; FRAME SIZE (45) is no LFO target.
    const auto& t1 = project->scenes[0].tracks[1];
    CHECK(t1.playback.stretch == model::StretchMode::Off);
    CHECK(t1.playback.wave[3] == 7);
    CHECK(t1.lfo.destination2.find("playback.wave.") == std::string::npos);
}

TEST_CASE("Tristan inline AT RELEASE imports to the nearest choice and round-trips", "[tristan-sidecar][aftertouch]")
{
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}},
        {{"RibbonData", {{"modAtDest2", Var::ofInt(31)}, {"modAtRelease", Var::ofInt(240)},
                         {"modAtRelease2", Var::ofInt(1400)}, {"modAtRelease5", Var::ofInt(0)}}, {}}}};
    auto project = importOf(stock);
    CHECK(project->ribbon.aftertouchRelease == 0); // a stock project alone: AUTO
    REQUIRE(restoreTristanInline(stock, *project) == 3);
    CHECK(project->ribbon.aftertouchRelease == 6);    // 240 ms → 200 ms
    CHECK(project->ribbon.aftertouch[2].release == 11); // 1400 ms → 1.5 s
    CHECK(project->ribbon.aftertouch[5].release == 0);  // 0 = the project's
    CHECK(project->ribbon.aftertouch[2].target == "track.pan");

    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    auto restored = importOf(stock);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *restored));
    CHECK(restored->ribbon.aftertouchRelease == 6);
    CHECK(restored->ribbon.aftertouch == project->ribbon.aftertouch);
}

TEST_CASE("Tristan MIDI mixer preserves unset values, signed pan and disabled CCs", "[tristan-sidecar][midi-mix]")
{
    Node stock {"ProjectData", {}, {{"SceneData0", {}, {
        {"TrackData0", {}, {{"Sp16MidiMix", {{"pan", Var::ofInt(-21)}, {"vol", Var::ofInt(0)},
                                           {"ccPan", Var::ofInt(-1)}, {"ccVol", Var::ofInt(11)}}, {}}}},
        {"TrackData1", {}, {}}
    }}}};
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) == 4);
    const auto& tracks = project->scenes[0].tracks;
    CHECK(tracks[0].midi.mixValue == std::array<int, 3>{0, 43, -1});
    CHECK(tracks[0].midi.mixCc == std::array<int, 3>{11, -1, 91});
    CHECK(tracks[1].midi.mixValue == std::array<int, 3>{-1, -1, -1});
    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    auto restored = importOf(stock);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *restored));
    CHECK(restored->scenes[0].tracks[0].midi.mixValue == tracks[0].midi.mixValue);
    CHECK(restored->scenes[0].tracks[0].midi.mixCc == tracks[0].midi.mixCc);
}

TEST_CASE("stock sidecars preserve retired rack and send data separately from the active buses", "[services][sp16x][device-rack]")
{
    auto source = model::newProject();
    auto& scene = source->scenes[0];
    scene.rackFx[2].type = model::EffectType::Distortion;
    scene.rackFx[2].params[3] = 0.625;
    scene.sendFxExtra[0].type = model::EffectType::Chorus;
    scene.sendBFx[2].type = model::EffectType::Compressor;
    scene.tracks[1].sendB = 91;
    scene.masterFxExtra[4].type = model::EffectType::Flanger;
    auto stock = exportOf(*source, nullptr);
    auto sidecar = makeProjectSidecar(*source, stock.tree);
    REQUIRE(sidecar);
    auto project = importOf(stock.tree);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock.tree, *project));
    const auto& restored = project->scenes[0];
    CHECK(restored.rackFx == scene.rackFx);
    CHECK(restored.sendFxExtra == scene.sendFxExtra);
    CHECK(restored.sendBFx == scene.sendBFx);
    CHECK(restored.tracks[1].sendB == 91);
    CHECK(restored.masterFxExtra == scene.masterFxExtra);
}

TEST_CASE("stock sidecars keep SEND's and MASTER's device order, and the report names it",
          "[services][sp16x][device-rack][bus-order]")
{
    auto source = model::newProject();
    source->scenes[0].sendOrder = {1, 0, 2, 3};
    source->scenes[3].masterOrder = {1, 2, 0, 3, 4, 5};
    auto stock = exportOf(*source, nullptr);
    const auto report = stock.report.toText();
    const auto lines = [&](std::string_view text) {
        int n = 0;
        for (auto at = report.find(text); at != std::string::npos; at = report.find(text, at + 1))
            ++n;
        return n;
    };
    CHECK(lines("SEND device order") == 1);
    CHECK(lines("MASTER device order") == 1);
    auto sidecar = makeProjectSidecar(*source, stock.tree);
    REQUIRE(sidecar);
    auto project = importOf(stock.tree);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock.tree, *project));
    CHECK(project->scenes[0].sendOrder == source->scenes[0].sendOrder);
    CHECK(project->scenes[0].masterOrder == base::kDefaultMasterOrder);
    CHECK(project->scenes[3].masterOrder == source->scenes[3].masterOrder);
}

TEST_CASE("stock sidecars keep an EXTERNAL MIDI track's AUDIO IN", "[services][sp16x][synthInput]")
{
    auto source = model::newProject();
    auto& scene = source->scenes[0];
    scene.tracks[3].type = model::TrackType::As1;
    scene.tracks[3].synthInput = model::input::kSynthInputIn2;
    scene.tracks[4].type = model::TrackType::As1; // OFF: nothing to report
    auto stock = exportOf(*source, nullptr);
    const auto report = stock.report.toText();
    CHECK(report.find("EXTERNAL MIDI AUDIO IN uses the native sidecar") != std::string::npos);
    CHECK(report.find("tracks[4].synthInput") == std::string::npos);
    auto sidecar = makeProjectSidecar(*source, stock.tree);
    REQUIRE(sidecar);
    auto project = importOf(stock.tree);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock.tree, *project));
    CHECK(project->scenes[0].tracks[3].synthInput == model::input::kSynthInputIn2);
    CHECK(project->scenes[0].tracks[4].synthInput == model::input::kSynthInputOff);
}

namespace
{
// What stock and EMBER16 read as the TRACK TYPE: trackMode "Midi" with midimode 0 is MIDI, with 1 TORAIZ AS-1. -1 = other.
std::int64_t midimodeOf(const Node& project, int track)
{
    const auto* scene = child(project, "SceneData0");
    REQUIRE(scene != nullptr);
    const auto* data = child(*scene, "TrackData" + std::to_string(track));
    REQUIRE(data != nullptr);
    const auto* kind = data->prop("trackMode");
    if (kind == nullptr || kind->s.find("Midi") == std::string::npos)
        return -1;
    const auto* midi = child(*data, "MidiTrackData");
    REQUIRE(midi != nullptr);
    const auto* mode = child(*midi, "MidiModeData");
    REQUIRE(mode != nullptr);
    REQUIRE(mode->prop("midimode") != nullptr);
    return mode->prop("midimode")->i;
}

// Track 1 as stock made it: TORAIZ AS-1. Track 2: MIDI.
Node stockMidiTracks()
{
    const auto track = [](int mode) {
        return Node {"MidiTrackData", {}, {{"MidiModeData", {{"midimode", Var::ofInt(mode)}}, {}}}};
    };
    return {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {{"SceneData0", {}, {
        {"TrackData0", {{"trackMode", Var::ofString("Midi")}}, {track(1)}},
        {"TrackData1", {{"trackMode", Var::ofString("Midi")}}, {track(0)}},
    }}}};
}
} // namespace

TEST_CASE("export: only the AS-1 preset with AUDIO IN on is AS-1 on stock, every other EXTERNAL MIDI track is MIDI",
          "[services][interop][sp16x][external-midi]")
{
    using enum model::TrackType;
    namespace in = model::input;
    struct Case
    {
        model::TrackType type;
        std::string_view preset;
        int audio;
        std::int64_t midimode;
    };
    constexpr std::string_view kSynth = "KORG/minilogue xd";
    constexpr Case cases[] = {
        {Midi, "", in::kSynthInputOff, 0},
        {Midi, kSynth, in::kSynthInputIn1, 0}, // neither plays on this type
        {As1, model::kGenericSynthPreset, in::kSynthInputOff, 0},
        {As1, model::kGenericSynthPreset, in::kSynthInputStereo, 0}, // an AS-1 track on stock would play one note
        {As1, kSynth, in::kSynthInputOff, 0},
        {As1, kSynth, in::kSynthInputIn2, 0},
        {As1, model::kAs1SynthPreset, in::kSynthInputOff, 0},
        {As1, model::kAs1SynthPreset, in::kSynthInputIn1, 1},
        {As1, "", in::kSynthInputOff, 1}, // stock's own AS-1
        {As1, "", in::kSynthInputStereo, 1},
        {Sample, "", in::kSynthInputStereo, -1},
        {Thru, "", in::kSynthInputStereo, -1},
        {Plugin, "", in::kSynthInputStereo, -1},
    };
    auto source = model::newProject();
    auto& scene = source->scenes[0];
    for (std::size_t t = 0; t < std::size(cases); ++t)
    {
        scene.tracks[t].type = cases[t].type;
        scene.tracks[t].midi.synthPreset = cases[t].preset;
        scene.tracks[t].midi.notes = {60, 4, 7};
        scene.tracks[t].synthInput = cases[t].audio;
        scene.patterns[0].cells[t][0].trig = model::Trig::Full;
        scene.patterns[0].setLock({0, static_cast<std::uint8_t>(t), LockSlot::MidiNote, 50.0});
    }
    const auto stock = exportOf(*source, nullptr);
    auto project = importOf(stock.tree);
    const auto sidecar = makeProjectSidecar(*source, stock.tree);
    REQUIRE(sidecar);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock.tree, *project));
    int as1 = 0;
    for (std::size_t t = 0; t < std::size(cases); ++t)
    {
        INFO("track " << t + 1);
        const auto& c = cases[t];
        CHECK(midimodeOf(stock.tree, static_cast<int>(t)) == c.midimode);
        as1 += c.midimode == 1 ? 1 : 0;
        if (! model::isExternalMidi(c.type))
            continue;
        // DriftOS gets its own track back, whichever of the two stock was given.
        const auto& back = project->scenes[0].tracks[t];
        const auto& was = scene.tracks[t];
        CHECK(back.type == was.type);
        CHECK(back.usesAs1() == was.usesAs1());
        if (! was.usesAs1())
            CHECK(back.midi.synthPreset == was.midi.synthPreset);
        CHECK(back.synthInput == was.synthInput);
        CHECK(back.midi.notes == was.midi.notes);
        const auto* note = project->scenes[0].patterns[0].lock(0, static_cast<int>(t), LockSlot::MidiNote);
        REQUIRE(note != nullptr);
        CHECK(note->value == 50.0);
    }
    // The report counts what stock reads.
    const auto read = importTree(stock.tree);
    REQUIRE(read);
    CHECK(stock.report.counts.as1Tracks == as1);
    CHECK(stock.report.counts.as1Tracks == read->report.counts.as1Tracks);
    CHECK(stock.report.counts.midiTracks == read->report.counts.midiTracks);
    CHECK(stock.report.counts.notes == read->report.counts.notes);
    // Without the sidecar, as stock reads it: a MIDI track with its whole chord.
    for (std::size_t t = 0; t < std::size(cases); ++t)
        if (cases[t].midimode == 0)
        {
            INFO("track " << t + 1);
            CHECK(read->project->scenes[0].tracks[t].type == Midi);
            CHECK(read->project->scenes[0].tracks[t].midi.notes == scene.tracks[t].midi.notes);
        }
    const auto report = stock.report.toText();
    CHECK(report.find("AUDIO IN is off: a MIDI track on stock") != std::string::npos);
}

TEST_CASE("export: stock's own AS-1 track stays AS-1 until its synth preset or type changes",
          "[services][interop][sp16x][external-midi]")
{
    using enum model::TrackType;
    namespace in = model::input;
    const auto stock = stockMidiTracks();
    auto project = importOf(stock);
    auto& tracks = project->scenes[0].tracks;
    REQUIRE(tracks[0].usesAs1());
    REQUIRE(tracks[1].type == Midi);
    CHECK(firstDiff(stock, exportOf(*project, &stock).tree).empty());
    const auto modes = [&](const Node* original) {
        const auto e = exportOf(*project, original);
        return std::pair(midimodeOf(e.tree, 0), midimodeOf(e.tree, 1));
    };
    tracks[0].volume = 90; // another edit
    CHECK(modes(&stock) == std::pair<std::int64_t, std::int64_t>(1, 0));
    CHECK(modes(nullptr) == std::pair<std::int64_t, std::int64_t>(1, 0)); // EXPORT SCENE has no original
    {
        // It goes where the track goes: a copy, and an exchange of two tracks.
        auto moved = std::make_unique<model::Project>(*project);
        auto& to = moved->scenes[0].tracks;
        to[4] = to[0];
        std::swap(to[0], to[1]);
        const auto e = exportOf(*moved, &stock);
        CHECK(midimodeOf(e.tree, 0) == 0);
        CHECK(midimodeOf(e.tree, 1) == 1);
        CHECK(midimodeOf(e.tree, 4) == 1);
        const auto none = makeProjectSidecar(*moved, e.tree);
        REQUIRE(none);
        CHECK(none.value().empty()); // the stock file holds all of it
        // With a setting that needs the sidecar the track still has no key, so it is stock's own the next time too.
        to[4].synthInput = in::kSynthInputStereo;
        const auto withAudio = exportOf(*moved, &stock);
        const auto extra = makeProjectSidecar(*moved, withAudio.tree);
        REQUIRE(extra);
        REQUIRE_FALSE(extra.value().empty());
        auto again = importOf(withAudio.tree);
        REQUIRE(restoreProjectSidecar(extra.value(), withAudio.tree, *again));
        auto& copy = again->scenes[0].tracks[4];
        CHECK(copy.usesAs1());
        CHECK(copy.midi.synthPreset.empty());
        CHECK(copy.synthInput == in::kSynthInputStereo);
        copy.synthInput = in::kSynthInputOff;
        CHECK(midimodeOf(exportOf(*again, &withAudio.tree).tree, 4) == 1);
    }
    tracks[0].synthInput = in::kSynthInputStereo; // AUDIO on, and off again
    CHECK(modes(&stock).first == 1);
    tracks[0].synthInput = in::kSynthInputOff;
    CHECK(modes(&stock).first == 1);
    tracks[0].midi.synthPreset = "KORG/minilogue xd"; // another synth, AUDIO off
    CHECK(modes(&stock).first == 0);
    tracks[0].synthInput = in::kSynthInputIn1; // and on: it plays chords
    CHECK(modes(&stock).first == 0);
    tracks[0].midi.synthPreset = model::kGenericSynthPreset;
    CHECK(modes(&stock).first == 0);
    tracks[0].midi.synthPreset = model::kAs1SynthPreset;
    CHECK(modes(&stock).first == 1);

    // Stock's MIDI track on the AS-1 preset with AUDIO on, saved as a package. That package is the original the next
    // time, and says AS-1 because of AUDIO: turning AUDIO off makes the track MIDI again.
    tracks[1].type = As1;
    tracks[1].midi.synthPreset = model::kAs1SynthPreset;
    tracks[1].synthInput = in::kSynthInputStereo;
    const auto package = exportOf(*project, &stock);
    CHECK(midimodeOf(package.tree, 1) == 1);
    const auto sidecar = makeProjectSidecar(*project, package.tree);
    REQUIRE(sidecar);
    project = importOf(package.tree);
    REQUIRE(restoreProjectSidecar(sidecar.value(), package.tree, *project));
    auto& reopened = project->scenes[0].tracks[1];
    REQUIRE(reopened.synthInput == in::kSynthInputStereo);
    REQUIRE(reopened.usesAs1());
    reopened.synthInput = in::kSynthInputOff;
    CHECK(midimodeOf(exportOf(*project, &package.tree).tree, 1) == 0);
}

TEST_CASE("an EXTERNAL MIDI track keeps its synth preset and AUDIO IN when the project is edited on stock",
          "[services][interop][sp16x][external-midi]")
{
    using enum model::TrackType;
    namespace in = model::input;
    auto source = model::newProject();
    auto& tracks = source->scenes[0].tracks;
    tracks[0].type = tracks[1].type = tracks[2].type = tracks[3].type = As1;
    tracks[0].midi.synthPreset = model::kGenericSynthPreset; // AUDIO on: stock's MIDI, with its chord
    tracks[0].midi.notes = {48, 3, 7};
    tracks[0].synthInput = in::kSynthInputStereo;
    tracks[1].midi.synthPreset = "KORG/minilogue xd"; // AUDIO off: stock's MIDI
    tracks[2].midi.synthPreset = model::kAs1SynthPreset; // the AS-1 with AUDIO off: stock's MIDI
    tracks[3].midi.synthPreset = model::kAs1SynthPreset; // the AS-1 with AUDIO on: stock's AS-1
    tracks[3].synthInput = in::kSynthInputIn1;
    for (int t = 0; t < 6; ++t) // enough in common to know the project again
        tracks[static_cast<std::size_t>(t)].pan = 10 + t;
    const auto package = exportOf(*source, nullptr);
    const auto sidecar = makeProjectSidecar(*source, package.tree);
    REQUIRE(sidecar);

    auto onStock = importOf(package.tree); // stock knows nothing of the sidecar
    for (std::size_t t = 0; t < 4; ++t)
        onStock->scenes[0].tracks[t].volume = 70;
    const auto saved = exportOf(*onStock, &package.tree);
    for (int t = 0; t < 4; ++t)
        CHECK(midimodeOf(saved.tree, t) == midimodeOf(package.tree, t));
    const auto merged = editedSidecar(sidecar.value(), package.tree, saved.tree, {});
    REQUIRE(merged);
    auto back = importOf(saved.tree);
    REQUIRE(restoreProjectSidecar(merged.value(), saved.tree, *back));
    const auto& result = back->scenes[0].tracks;
    for (std::size_t t = 0; t < 4; ++t)
    {
        INFO("track " << t + 1);
        CHECK(result[t].volume == 70);
        CHECK(result[t].type == As1);
        CHECK(result[t].synthInput == tracks[t].synthInput);
    }
    CHECK(result[0].midi.synthPreset == model::kGenericSynthPreset);
    CHECK(result[1].midi.synthPreset == tracks[1].midi.synthPreset);
    CHECK(result[0].midi.notes == tracks[0].midi.notes);
    CHECK(result[2].usesAs1());
    CHECK(result[3].usesAs1());
    CHECK(midimodeOf(package.tree, 0) == 0);
    CHECK(midimodeOf(package.tree, 2) == 0);
    CHECK(midimodeOf(package.tree, 3) == 1);
}

TEST_CASE("stock project sidecar restores a moved slice 1 start", "[services][interop][sp16x]")
{
    auto source = model::newProject();
    auto& slices = source->scenes[0].tracks[0].slices;
    slices.gridCount = 4;
    slices.grids = {0, 1234}; // slice 1 starts 1234 frames in
    auto stock = exportOf(*source, nullptr);
    CHECK(stock.report.toText().find("custom slice grid") != std::string::npos);
    auto extra = makeProjectSidecar(*source, stock.tree);
    REQUIRE(extra);
    auto project = importOf(stock.tree);
    CHECK(project->scenes[0].tracks[0].slices.grids.empty());
    REQUIRE(restoreProjectSidecar(extra.value(), stock.tree, *project));
    CHECK(project->scenes[0].tracks[0].slices == slices);
}

TEST_CASE("stock project sidecar restores slice colours and sounds without replacing the stock grid", "[services][interop][slice][colour]")
{
    auto source = model::newProject();
    auto& slices = source->scenes[0].tracks[0].slices;
    slices.gridCount = 32;
    slices.padOffset = 3;
    slices.colours = {-1, 9, 12};
    slices.sounds = {{}, {.reverse = true, .levelTenths = -30}};
    source->scenes[0].tracks[1].slices.colours = {4}; // colours alone are no loss of sound
    auto stock = exportOf(*source, nullptr);
    const auto report = stock.report.toText();
    const auto lost = report.find("slice sounds use the native sidecar");
    CHECK(lost != std::string::npos);
    CHECK(report.find("slice sounds use the native sidecar", lost + 1) == std::string::npos);
    auto extra = makeProjectSidecar(*source, stock.tree);
    REQUIRE(extra);
    auto project = importOf(stock.tree);
    const auto before = project->scenes[0].tracks[0].slices;
    REQUIRE(restoreProjectSidecar(extra.value(), stock.tree, *project));
    auto expected = before;
    expected.colours = slices.colours;
    expected.sounds = slices.sounds;
    CHECK(project->scenes[0].tracks[0].slices == expected);
}

TEST_CASE("POLYMETER: Tristan track loops import; the stock sidecar carries them", "[tristan-sidecar][polymeter]")
{
    Node stock {"ProjectData", {}, {{"SceneData0", {}, {
        {"PatternData2", {{"sp16appLength", Var::ofString("12,0,4")}, {"sp16appStart", Var::ofString("0,0,8")},
                          {"sp16appRate", Var::ofString("2,4,1,2,2,2,2,2,2,2,2,2,2,2,2,5")},
                          {"sp16appReset", Var::ofInt(3)}}, {}}
    }}}};
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) == 1);
    const auto& loops = project->scenes[0].patterns[2].loops;
    CHECK(loops.length[0] == 12);
    CHECK(loops.length[1] == 0);
    CHECK(loops.length[2] == 4);
    CHECK(loops.start[2] == 8);
    CHECK(loops.rate[1] == model::TrackRate::Eighth);
    CHECK(loops.rate[2] == model::TrackRate::SixteenthTriplet);
    CHECK(loops.rate[15] == model::TrackRate::Quarter);
    CHECK(loops.reset == model::PhaseReset::Bars2);
    CHECK(project->scenes[0].patterns[0].loops == model::TrackLoops {}); // untouched patterns keep the defaults

    // The stock export drops them; the sidecar brings them back.
    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    REQUIRE_FALSE(sidecar.value().empty());
    auto restored = importOf(stock);
    CHECK(restored->scenes[0].patterns[2].loops == model::TrackLoops {});
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *restored));
    CHECK(restored->scenes[0].patterns[2].loops == loops);
}

TEST_CASE("stock project sidecar: a value this build does not name keeps its default; the rest is restored",
          "[services][interop][sp16x][enum-values]")
{
    // A newer build's sidecar: an unknown number is not damage, so it does not cost the rest; damage still does.
    Node stock {"ProjectData", {}, {{"SceneData0", {}, {{"PatternData2", {}, {}}}}}};
    auto project = importOf(stock);
    auto& loops = project->scenes[0].patterns[2].loops;
    loops.length[0] = 12;
    loops.rate[1] = model::TrackRate::Eighth;
    loops.reset = static_cast<model::PhaseReset>(9); // FREE … 16 BARS are 0–6
    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    REQUIRE_FALSE(sidecar.value().empty());

    auto restored = importOf(stock);
    MigrationReport lost;
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *restored, &lost));
    const auto& back = restored->scenes[0].patterns[2].loops;
    CHECK(back.length[0] == 12);
    CHECK(back.rate[1] == model::TrackRate::Eighth);
    CHECK(back.reset == model::PhaseReset::Free);
    REQUIRE(lost.items().size() == 1);
    const auto& item = lost.items()[0];
    CHECK(item.severity == Severity::Lost);
    CHECK(item.path == "Project sidecar › scenes[0].patterns[2].loops.reset");
    CHECK(item.stockValue == "unknown value: 9");
    CHECK(item.mappedValue == "the default");

    // The same sidecar with its settings damaged (not a map) is refused whole.
    auto decoded = services::store::cbor::decode(sidecar.value());
    REQUIRE(decoded);
    auto root = std::move(decoded.value());
    bool damaged = false;
    for (auto& [key, value] : root.map())
        if (key.isText() && key.asText() == "extras")
            value.set(1, "not settings"), damaged = true; // Project field 1: settings
    REQUIRE(damaged);
    const auto bytes = services::store::cbor::encode(root);
    auto untouched = importOf(stock);
    const auto refused = restoreProjectSidecar(bytes, stock, *untouched);
    REQUIRE_FALSE(refused);
    CHECK(refused.error().message == "The stock project sidecar has invalid settings");
    CHECK(untouched->scenes[0].patterns[2].loops == model::TrackLoops {});
}

TEST_CASE("FOLLOW ACTIONS: Tristan rules import; the stock sidecar carries them", "[tristan-sidecar][follow]")
{
    const auto packed = [](const model::FollowRule& r) { return Var::ofInt(model::packFollow(r)); };
    model::FollowRule sceneRule {model::FollowAction::Next, 8, 100, 0, true};
    model::FollowRule patternRule {model::FollowAction::Goto, 2, 75, 5, false};
    model::FollowRule bank {model::FollowAction::Goto, 1, 100, 20, false}; // GOTO pattern B5: not here
    std::vector<std::byte> tracks(64);
    const auto putRule = [&tracks](int t, const model::FollowRule& r) {
        const auto u = static_cast<std::uint32_t>(model::packFollow(r));
        for (int b = 0; b < 4; ++b)
            tracks[static_cast<std::size_t>(t * 4 + b)] = static_cast<std::byte>((u >> (8 * b)) & 0xFFu);
    };
    putRule(3, {model::FollowAction::Random, 4, 50, 0, false});
    putRule(4, {model::FollowAction::Stop, 1, 100, 0, false}); // a track has no STOP
    Node stock {"ProjectData", {}, {{"SceneData1", {{"sp16xFollow", packed(sceneRule)}}, {
        {"PatternData2", {{"sp16xFollow", packed(patternRule)}, {"sp16xFollowTracks", Var::ofBinary(tracks)}}, {}},
        {"PatternData3", {{"sp16xFollow", packed(bank)}}, {}}
    }}}};
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) == 4);
    const auto& scene = project->scenes[1];
    CHECK(scene.follow == sceneRule);
    CHECK(scene.patterns[2].follow == patternRule);
    CHECK(scene.patterns[2].trackFollow[3] == model::FollowRule {model::FollowAction::Random, 4, 50, 0, false});
    CHECK_FALSE(scene.patterns[2].trackFollow[4].on());
    CHECK_FALSE(scene.patterns[3].follow.on());
    CHECK_FALSE(project->scenes[0].follow.on());

    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    auto restored = importOf(stock);
    CHECK_FALSE(restored->scenes[1].patterns[2].follow.on()); // the stock export drops them
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *restored));
    CHECK(restored->scenes[1].follow == sceneRule);
    CHECK(restored->scenes[1].patterns[2].follow == patternRule);
    CHECK(restored->scenes[1].patterns[2].trackFollow == scene.patterns[2].trackFollow);
}

TEST_CASE("Tristan MIDI FX and pattern MIDI FX OFF import, and the project sidecar keeps them", "[tristan-sidecar][midi-fx]")
{
    namespace fxp = params::midifx;
    Node stock {"ProjectData", {}, {{"SceneData0", {}, {
        {"TrackData0", {}, {{"Sp16MidiFx", {}, {
            {"Slot", {{"index", Var::ofInt(1)}, {"type", Var::ofString("NoteEcho")}, {"p0", Var::ofInt(99)},
                      {"p3", Var::ofInt(-5)}}, {}},
            {"Slot", {{"index", Var::ofInt(0)}, {"type", Var::ofString("Arp")}, {"bBypass", Var::ofInt(1)}}, {}},
            {"Slot", {{"index", Var::ofInt(2)}, {"type", Var::ofString("NoSuchEffect")}}, {}},
            {"Slot", {{"index", Var::ofInt(3)}, {"type", Var::ofString("Gate")}}, {}}}}}},
        {"PatternData0", {{"sp16appMfxOff", Var::ofInt(0x8001)}}, {}}}}}};
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) == 3);
    const auto& fx = project->scenes[0].tracks[0].midiFx;
    CHECK(fx[0].type == static_cast<int>(fxp::Type::Arp));
    CHECK(fx[0].bypass);
    CHECK(fx[0].values == fxp::defaults(fxp::Type::Arp));
    CHECK(fx[1].type == static_cast<int>(fxp::Type::Echo));
    CHECK_FALSE(fx[1].bypass);
    CHECK(fx[1].values[fxp::echo::Repeats] == 16); // clamped to its range
    CHECK(fx[1].values[fxp::echo::Pitch] == -5);
    CHECK(fx[1].values[fxp::echo::Time] == fxp::defaults(fxp::Type::Echo)[fxp::echo::Time]);
    CHECK(fx[2].type == 0); // an unknown effect stays an empty slot
    const auto& off = project->scenes[0].patterns[0].midiFxOff;
    CHECK(off[0]);
    CHECK(off[base::kTracks - 1]);
    CHECK(std::count(off.begin(), off.end(), true) == 2);

    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    auto plain = importOf(stock);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *plain));
    CHECK(plain->scenes[0].tracks[0].midiFx == fx);
    CHECK(plain->scenes[0].patterns[0].midiFxOff == off);
}

TEST_CASE("stock project sidecar: one written before MIDI FX and GRAIN/WAVE leaves SP-16 APP's fields as read",
          "[tristan-sidecar][midi-fx][grain]")
{
    const bool older = GENERATE(false, true);
    CAPTURE(older);
    Node stock {"ProjectData", {}, {{"SceneData0", {}, {
        {"TrackData0", {}, {{"Sp16MidiFx", {}, {
            {"Slot", {{"index", Var::ofInt(0)}, {"type", Var::ofString("Arp")}}, {}}}}}},
        {"PatternData0", {{"sp16appMfxOff", Var::ofInt(0x0001)}}, {}}}}}};
    auto exported = importOf(stock); // the sidecar's project: no MIDI FX, GRAIN knobs at their defaults
    exported->scenes[0].tracks[1].seq.probability = 50; // something for the sidecar to carry
    auto sidecar = makeProjectSidecar(*exported, stock);
    REQUIRE(sidecar);
    REQUIRE_FALSE(sidecar.value().empty());
    if (older)
    {
        auto decoded = services::store::cbor::decode(sidecar.value());
        REQUIRE(decoded);
        decoded.value().set("midiFx", services::store::cbor::Value(false)); // as before the parts existed
        decoded.value().set("grainWave", services::store::cbor::Value(false));
        sidecar = services::store::cbor::encode(decoded.value());
    }
    auto project = importOf(stock);
    REQUIRE(restoreTristanInline(stock, *project) == 2);
    project->scenes[0].tracks[0].playback.grain[0] = exported->scenes[0].tracks[0].playback.grain[0] + 7;
    const auto read = *project;
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *project));
    CHECK(project->scenes[0].tracks[1].seq.probability == 50);
    const auto& t = project->scenes[0].tracks[0];
    CHECK((t.midiFx == read.scenes[0].tracks[0].midiFx) == older);
    CHECK((project->scenes[0].patterns[0].midiFxOff == read.scenes[0].patterns[0].midiFxOff) == older);
    CHECK((t.playback.grain == read.scenes[0].tracks[0].playback.grain) == older);
}

TEST_CASE("lock ends: the stock file reverts LATCH and RING; the project sidecar keeps them on the stock's locks",
          "[services][interop][sp16x][lockend]")
{
    auto source = model::newProject();
    auto& pattern = source->scenes[0].patterns[2];
    pattern.cells[1][0].trig = model::Trig::Full;
    pattern.cells[1][4].trig = model::Trig::Full;
    pattern.setLock({.step = 0, .track = 1, .slot = LockSlot::Volume, .value = 60, .change = model::LockChange::Hold});
    pattern.setLock({.step = 4, .track = 1, .slot = LockSlot::Fx1P2, .value = 0.5, .change = model::LockChange::Ring});
    pattern.setLock({.step = 4, .track = 1, .slot = LockSlot::Fx2P1, .value = 0.25, .change = model::LockChange::Hold});
    pattern.setLock({.step = 0, .track = 1, .slot = LockSlot::Pan, .value = 10});
    auto stock = exportOf(*source, nullptr);
    CHECK(stock.report.toText().find("3 LATCH / RING / GLIDE") != std::string::npos);
    auto project = importOf(stock.tree);
    auto& imported = project->scenes[0].patterns[2];
    for (const auto& lock : imported.locks)
        CHECK(lock.change == model::LockChange::Revert); // the stock file has no lock end mode
    REQUIRE(imported.lock(4, 1, LockSlot::Fx2P1) != nullptr);
    imported.clearLock(4, 1, LockSlot::Fx2P1); // a lock the stock file lost stays lost
    const auto sidecar = makeProjectSidecar(*source, stock.tree);
    REQUIRE(sidecar);
    REQUIRE_FALSE(sidecar.value().empty());
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock.tree, *project));
    const auto* volume = imported.lock(0, 1, LockSlot::Volume);
    const auto* ring = imported.lock(4, 1, LockSlot::Fx1P2);
    REQUIRE(volume != nullptr);
    REQUIRE(ring != nullptr);
    CHECK(volume->change == model::LockChange::Hold);
    CHECK(volume->value == 60);
    CHECK(ring->change == model::LockChange::Ring);
    CHECK(imported.lock(0, 1, LockSlot::Pan)->change == model::LockChange::Revert);
    CHECK(imported.lock(4, 1, LockSlot::Fx2P1) == nullptr);
}

TEST_CASE("lock ends: SP-16 APP's sp16appLockModes land on the locks read from their words", "[tristan-sidecar][lockend]")
{
    auto source = model::newProject();
    auto& pattern = source->scenes[0].patterns[0];
    pattern.cells[1][2].trig = model::Trig::Full;
    pattern.cells[1][4].trig = model::Trig::Full;
    pattern.setLock({.step = 2, .track = 1, .slot = LockSlot::SendAmount, .value = 90});
    pattern.setLock({.step = 2, .track = 1, .slot = LockSlot::Pitch, .value = 3});
    pattern.setLock({.step = 4, .track = 1, .slot = LockSlot::Fx1P3, .value = 0.5});
    pattern.setLock({.step = 4, .track = 1, .slot = LockSlot::Fx2P1, .value = 0.75});
    auto stock = exportOf(*source, nullptr).tree;
    const auto wordOf = [](LockSlot slot) {
        for (const auto& rule : sampleLockRules())
            if (rule.target == slot)
                return rule.slot + 3; // the record's words 0–2 are the step's own
        return -1;
    };
    REQUIRE(wordOf(LockSlot::SendAmount) > 0);
    REQUIRE(wordOf(LockSlot::Pitch) > 0);
    const auto entry = [](int step, int track, int word, int mode) {
        return static_cast<std::uint32_t>(step << 12 | track << 8 | word << 2 | mode);
    };
    const std::uint32_t entries[] = {
        entry(2, 1, wordOf(LockSlot::SendAmount), 1), // LATCH
        entry(4, 1, 28, 2),                            // FX1 knob 3: RING
        entry(4, 1, 32, 1),                            // FX2 knob 1: LATCH
        entry(2, 1, wordOf(LockSlot::Pitch), 1),       // PITCH has no modes here
        entry(6, 1, 28, 1),                            // no lock on step 7
        entry(2, 1, wordOf(LockSlot::SendAmount), 3),  // not a mode
    };
    std::vector<std::byte> bytes;
    for (const auto e : entries)
        for (int i = 0; i < 4; ++i)
            bytes.push_back(static_cast<std::byte>(e >> (8 * i) & 0xffu));
    auto with = stock;
    Node* scene = nullptr;
    for (auto& c : with.children)
        if (c.type == "SceneData0")
            scene = &c;
    REQUIRE(scene != nullptr);
    Node* target = nullptr;
    for (auto& c : scene->children)
        if (c.type == "PatternData0")
            target = &c;
    REQUIRE(target != nullptr);
    target->props.emplace_back("sp16appLockModes", Var::ofBinary(bytes));

    auto plain = importOf(stock);
    auto project = importOf(with);
    const int base = restoreTristanInline(stock, *plain);
    CHECK(restoreTristanInline(with, *project) == base + 3);
    const auto& p = project->scenes[0].patterns[0];
    CHECK(p.lock(2, 1, LockSlot::SendAmount)->change == model::LockChange::Hold);
    CHECK(p.lock(4, 1, LockSlot::Fx1P3)->change == model::LockChange::Ring);
    CHECK(p.lock(4, 1, LockSlot::Fx2P1)->change == model::LockChange::Hold);
    CHECK(p.lock(2, 1, LockSlot::Pitch)->change == model::LockChange::Revert);
    CHECK(p.lock(6, 1, LockSlot::Fx1P3) == nullptr);

    auto odd = with; // a length that is not whole entries: ignored
    for (auto& c : odd.children)
        if (c.type == "SceneData0")
            for (auto& q : c.children)
                if (q.type == "PatternData0")
                    q.props.back().second.bin.pop_back();
    auto other = importOf(odd);
    CHECK(restoreTristanInline(odd, *other) == base);
}

TEST_CASE("stock project sidecar keeps bars 5–8 including steps beyond LENGTH", "[services][interop][sp16x][shared]")
{
    auto source = model::newProject();
    auto& pattern = source->scenes[0].patterns[0];
    pattern.length = 80;
    pattern.cells[0][0].trig = model::Trig::Full;
    pattern.cells[2][64] = {model::Trig::Half, 87, -7, 3};
    pattern.cells[15][127] = {model::Trig::Param, 99, 13, 1};
    pattern.setLock({64, 2, LockSlot::Pan, 23});
    pattern.setLock({127, 15, LockSlot::Offset, -17, model::LockChange::Hold});
    auto& shortPattern = source->scenes[0].patterns[1];
    shortPattern.length = 24;
    shortPattern.cells[0][95].trig = model::Trig::Full;
    const auto stock = exportOf(*source, nullptr);
    auto sidecar = makeProjectSidecar(*source, stock.tree);
    REQUIRE(sidecar);
    auto restored = importOf(stock.tree);
    const auto& result = restored->scenes[0].patterns[0];
    CHECK(result.length == kStepCount);
    CHECK_FALSE(result.hasSequenceAfter(kStepCount));
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock.tree, *restored));
    CHECK(result.length == pattern.length);
    CHECK(result.cells == pattern.cells);
    CHECK(result.locks == pattern.locks);
    CHECK(restored->scenes[0].patterns[1] == shortPattern);
}

TEST_CASE("export: editing a trigger keeps another word's exact raw value", "[services][interop][shared]")
{
    std::vector records(kStepCount * kTrackCount, StepRecord::emptyRecord());
    auto& record = records[recordIndex(0, 0)];
    record.trigger = 0;
    record.value2 = 0;
    record.slots[22] = {1, 9999, 22, false};
    record.slots[5] = {2, 70001, 5, false};
    const Node pattern {"PatternData0", {{"Steps", Var::ofBinary(encodeSteps(records))},
                                         {"sp16appEuclid", Var::ofInt(1)}}, {}};
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {{"SceneData0", {}, {pattern}}}};
    auto project = importOf(stock);
    MigrationReport report;
    restoreTristanInline(stock, *project, &report);
    CHECK(report.toText().find("step word 25") != std::string::npos);
    auto& pat = project->scenes[0].patterns[0];
    pat.cells[0][0].trig = model::Trig::Half;
    pat.setLock({0, 0, LockSlot::Volume, 60});
    const auto exported = exportOf(*project, &stock);
    const auto* steps = exported.tree.children.at(0).children.at(0).prop("Steps");
    REQUIRE(steps);
    const auto edited = decodeSteps(steps->bin);
    REQUIRE(edited);
    const auto& hit = edited->at(recordIndex(0, 0));
    CHECK(hit.typeFlags == 11);
    CHECK(hit.slots[13].value22 == 60);
    CHECK(hit.slots[22] == record.slots[22]);
    CHECK(hit.slots[5] == record.slots[5]);
}

TEST_CASE("Touch strip: project sidecar restores native banks without leaking FX addresses", "[ribbon][sp16x]")
{
    auto source = model::newProject();
    source->ribbon.arp[0] = model::touch::preset(2);
    source->ribbon.arpRoot = {3, 12};
    source->ribbon.arpLinkPads[1] = true;
    auto& row = source->ribbon.user[0][0];
    row.target = "strip.mfx.0.5.1";
    row.bottom = .5;
    row.curve = 1;
    row.smoothMs = 70;
    auto& muted = source->ribbon.user[1][0];
    muted.target = "playback.pitch";
    muted.disabled = true;
    const auto stock = exportOf(*source, nullptr);
    auto imported = importOf(stock.tree);
    CHECK(imported->ribbon.user[0][0].target.empty());
    CHECK(imported->ribbon.user[1][0].target.empty());
    CHECK(imported->ribbon.arp[0] == model::touch::defaults);
    const auto extra = makeProjectSidecar(*source, stock.tree);
    REQUIRE(extra);
    REQUIRE(restoreProjectSidecar(extra.value(), stock.tree, *imported));
    CHECK(imported->ribbon.user == source->ribbon.user);
    CHECK(imported->ribbon.arp == source->ribbon.arp);
    CHECK(imported->ribbon.arpRoot == source->ribbon.arpRoot);
    CHECK(imported->ribbon.arpLinkPads == source->ribbon.arpLinkPads);
}

TEST_CASE("export: editing a locally numbered pattern in a mixed scene updates its original node",
          "[services][interop][project-io]")
{
    const Node original {"ProjectData", {{"versionNo", Var::ofInt(3)}},
                         {{"SceneData1", {}, {{"PatternData", {{"Length", Var::ofInt(8)}}, {}},
                                              {"PatternData17", {{"Length", Var::ofInt(16)}}, {}},
                                              {"PatternData3", {{"Length", Var::ofInt(12)}}, {}}}}}};
    const auto bytes = writeContainer(original);
    auto opened = importPrj(bytes);
    REQUIRE(opened);
    auto& patterns = opened->project->scenes[1].patterns;
    REQUIRE(patterns[0].length == 8);
    REQUIRE(patterns[1].length == 16);
    REQUIRE(patterns[3].length == 12);
    patterns[0].length = 7;
    patterns[1].length = 24;
    patterns[2].length = 13; // absent from the sparse original
    patterns[3].length = 32;
    const auto saved = exportPrj(*opened->project, bytes);
    REQUIRE(saved);
    const auto tree = readContainer(saved.value());
    REQUIRE(tree);
    const auto* scene = child(tree.value(), "SceneData1");
    REQUIRE(scene);
    CHECK(child(*scene, "PatternData"));
    CHECK_FALSE(child(*scene, "PatternData16"));
    CHECK(child(*scene, "PatternData17"));
    CHECK(child(*scene, "PatternData18")); // newly created
    CHECK(child(*scene, "PatternData3"));
    CHECK_FALSE(child(*scene, "PatternData19"));
    const auto again = importPrj(saved.value());
    REQUIRE(again);
    CHECK(again->project->scenes[1].patterns[0].length == 7);
    CHECK(again->project->scenes[1].patterns[1].length == 24);
    CHECK(again->project->scenes[1].patterns[2].length == 13);
    CHECK(again->project->scenes[1].patterns[3].length == 32);
}

TEST_CASE("export: a step lock outside the scene is omitted and reported", "[services][interop][project-io]")
{
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {{"SceneData0", {}, {}}}};
    auto project = importOf(stock);
    auto& pattern = project->scenes[0].patterns[0];
    pattern.setLock({0, 15, LockSlot::Volume, 77.0});
    pattern.setLock({0, 16, LockSlot::Volume, 42.0});
    auto saved = exportOf(*project, &stock);
    CHECK(saved.report.toText().find("invalid track") != std::string::npos);
    CHECK(saved.report.counts.locks == 1);
    CHECK(saved.report.counts.droppedLocks == 1);
    auto again = importOf(saved.tree);
    const auto& locks = again->scenes[0].patterns[0].locks;
    REQUIRE(locks.size() == 1);
    CHECK(locks.front().track == 15);
}

TEST_CASE("stock export keeps the project master level and the sidecar keeps scene levels", "[scene-master-level]")
{
    auto source = model::newProject();
    source->settings.masterVolume = 82;
    source->settings.masterVolumePerScene = true;
    source->scenes[2].masterVolume = 0;
    source->scenes[5].masterVolume = 55;
    const auto stock = exportOf(*source, nullptr);
    CHECK(stock.report.toText().find("MasterVolumePerScene") != std::string::npos);

    auto imported = importOf(stock.tree);
    CHECK(imported->settings.masterVolume == 82);
    CHECK_FALSE(imported->settings.masterVolumePerScene);
    const auto sidecar = makeProjectSidecar(*source, stock.tree);
    REQUIRE(sidecar);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock.tree, *imported));
    CHECK(imported->settings.masterVolume == 82);
    CHECK(imported->settings.masterVolumePerScene);
    CHECK(imported->scenes[2].masterVolume == 0);
    CHECK(imported->scenes[5].masterVolume == 55);
    CHECK(imported->scenes[6].masterVolume == -1);
}

TEST_CASE("stock export reports TRANCE GATE and the sidecar restores its pattern", "[services][interop][trancegate]")
{
    auto source = model::newProject();
    auto& slot = source->scenes[0].tracks[0].insertFx[1];
    slot.type = model::EffectType::TranceGate;
    slot.params = {0.25, 1, 0.5, 0.2, 0.4, 0.75};
    slot.type1 = 4;
    slot.type2 = 3;
    slot.shiftParams = std::array<double, base::kKnobs>{1, 0, 0.2, 0.6, 0.4, 0};
    const auto stock = exportOf(*source, nullptr);
    CHECK(stock.report.toText().find("TRANCE GATE") != std::string::npos);
    auto imported = importOf(stock.tree);
    const auto& restored = imported->scenes[0].tracks[0].insertFx[1];
    CHECK(restored.type == model::EffectType::Off);
    const auto sidecar = makeProjectSidecar(*source, stock.tree);
    REQUIRE(sidecar);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock.tree, *imported));
    CHECK(restored.type == slot.type);
    CHECK(restored.params == slot.params);
    CHECK(restored.shiftParams == slot.shiftParams);
    CHECK(restored.type1 == slot.type1);
    CHECK(restored.type2 == slot.type2);
}

TEST_CASE("stock delays: a second option in the file never turns KILL INPUT on, and KILL INPUT never reaches the file",
          "[interop][delay]")
{
    const int second = GENERATE(0, 1);
    CAPTURE(second);
    const auto effect = [second](std::string name, const char* type) {
        return Node {std::move(name),
                     {{"effectType", Var::ofString(type)}, {"type1", Var::ofInt(1)}, {"type2", Var::ofInt(second)}},
                     {}};
    };
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {{"SceneData0", {}, {
        {"TrackData0", {}, {effect("InsertFx0", "FxType_InsertDelay"), effect("InsertFx1", "FxType_LoFi")}},
        effect("SendFx", "FxType_SendDelay"),
    }}}};
    auto project = importOf(stock);
    auto& scene = project->scenes[0];
    auto& insert = scene.tracks[0].insertFx[0];
    REQUIRE(insert.type == model::EffectType::InsertDelay);
    REQUIRE(scene.sendFx.type == model::EffectType::SendDelay);
    CHECK(insert.type1 == 1);
    CHECK(insert.type2 == 0);
    CHECK(scene.sendFx.type2 == 0);
    CHECK(scene.tracks[0].insertFx[1].type2 == second); // LO-FI's own second option
    CHECK(firstDiff(stock, exportOf(*project, &stock).tree).empty());

    insert.type2 = 1;
    const auto latched = exportOf(*project, &stock);
    CHECK(firstDiff(stock, latched.tree).empty());
    CHECK(latched.report.toText().find("KILL INPUT") != std::string::npos);

    // The settings file keeps the latch, on the send bus too, and says so when it is off.
    scene.sendFx.type2 = second;
    const auto sidecar = makeProjectSidecar(*project, latched.tree);
    REQUIRE(sidecar);
    auto back = importOf(latched.tree);
    REQUIRE(restoreProjectSidecar(sidecar.value(), latched.tree, *back));
    CHECK(back->scenes[0].tracks[0].insertFx[0].type2 == 1);
    CHECK(back->scenes[0].tracks[0].insertFx[1].type2 == second);
    CHECK(back->scenes[0].sendFx.type2 == second);
}

namespace
{
// A stock project whose first track has NOTE 64 and NOTE2 +3.
Node editedNotes(int note = 64)
{
    const Node notes {"MidiNoteData", {{"note1", Var::ofInt(note)}, {"note2", Var::ofInt(3)}}, {}};
    return {"ProjectData", {{"versionNo", Var::ofInt(3)}},
            {{"SceneData0", {}, {{"TrackData0", {}, {{"MidiTrackData", {}, {notes}}}}}}}};
}

std::vector<std::byte> fromHex(std::string_view hex)
{
    std::vector<std::byte> out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
        out.push_back(static_cast<std::byte>(std::stoi(std::string(hex.substr(i, 2)), nullptr, 16)));
    return out;
}
} // namespace

TEST_CASE("stock project sidecar: one written by a four-note build restores beside edited track notes",
          "[services][interop][sp16x][chord-notes]")
{
    // Written by v0.0.6-alpha for editedNotes() with the track named FOUR.
    const auto sidecar = fromHex(
        "b06573746f636b78477368613235363a3564313138303865333139653930323531626338646232373335666537306332376630653639"
        "633565366534396138356632386235336365616339623934653766657874726173a103a100a104a100a10b64464f555266666f6c6c6f"
        "77f566666f726d6174781d6864736c6176654f532d535031362f73746f636b2d6578747261732f31666d6964694678f569677261696e"
        "57617665f5696d6964694d69786572f569706f6c796d65746572f56b706c617465526576657262f56c6c6f6f7056656c6f63697479f5"
        "6e73746f636b4c666f4c61796f7574f57073746f636b4f6666736574556e697473f573656e76656c6f7065416e645072657373757265"
        "f57373746f636b456e76656c6f706554696d696e67f57473746f636b4d697865724c6f636b4c61796f7574f57473746f636b53657175"
        "656e6365724c61796f7574f5");
    const auto stock = editedNotes();
    auto project = importOf(stock);
    REQUIRE(restoreProjectSidecar(sidecar, stock, *project));
    const auto& track = project->scenes[0].tracks[0];
    CHECK(track.name == "FOUR");
    CHECK(track.midi.notes == std::array<int, base::kMidiNotesPerStep> {64, 3});

    // Another project's notes still refuse it.
    const auto other = editedNotes(65);
    auto untouched = importOf(other);
    CHECK_FALSE(restoreProjectSidecar(sidecar, other, *untouched));
    CHECK(untouched->scenes[0].tracks[0].name.empty());
}

TEST_CASE("stock project sidecar: the project hash stays the one v0.0.7 wrote", "[services][interop][sp16x][chord-notes]")
{
    // A released build refuses a sidecar with another hash, and this one must keep reading its files. When a model
    // change moves this value, matchesStock has to accept the old one too (as it does for four-note tracks).
    const auto stock = editedNotes();
    auto project = importOf(stock);
    project->scenes[0].tracks[0].name = "EIGHT";
    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    const auto decoded = services::store::cbor::decode(sidecar.value());
    REQUIRE(decoded);
    REQUIRE(decoded.value().find("stock") != nullptr);
    CHECK(decoded.value().find("stock")->asText() ==
          "sha256:a4d3c296c9c43049bb2eafb8539e395f39d835b09359717c6b8ef12da2a1d486");
}

TEST_CASE("stock project sidecar keeps chords: upper notes, STRUM and SAMPLE CHORD on every kind of track",
          "[services][interop][sp16x][chord-notes]")
{
    using enum model::TrackType;
    auto source = model::newProject();
    auto& scene = source->scenes[0];
    constexpr std::array kinds {Midi, As1, Sample, Plugin};
    constexpr std::array<int, base::kMidiNotesPerStep> defaults {60, 4, 7, 11, 14, 17, 21, 24};
    for (std::size_t t = 0; t < kinds.size(); ++t)
    {
        auto& track = scene.tracks[t];
        track.type = kinds[t];
        track.midi.notes = defaults;
        track.midi.strum = -6;
        track.midi.sampleChord = kinds[t] == Sample;
        for (const int step : {0, 63, 64}) // both ends of the stock matrix and the first step past it
        {
            scene.patterns[0].cells[t][static_cast<std::size_t>(step)].trig = model::Trig::Full;
            for (std::size_t n = 0; n < model::kNoteSlots.size(); ++n)
                scene.patterns[0].setLock({static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(t),
                                           model::kNoteSlots[n], n == 0 ? 48.0 : static_cast<double>(n)});
            scene.patterns[0].setLock({static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(t), LockSlot::Strum, 9});
        }
    }
    scene.patterns[0].length = 128;
    const auto stock = exportOf(*source, nullptr);
    const auto report = stock.report.toText();
    CHECK(report.find("NOTE5–NOTE8") != std::string::npos);
    CHECK(report.find("SAMPLE CHORD uses the native sidecar") != std::string::npos);
    CHECK(report.find("STRUM uses the native sidecar") != std::string::npos);
    CHECK(report.find("16 chord notes") != std::string::npos);                     // 2 tracks × 2 steps × NOTE5–NOTE8
    CHECK(report.find("32 notes on sample or plug-in tracks") != std::string::npos); // 2 tracks × 2 steps × 8
    CHECK(stock.report.counts.locks == 16);        // NOTE–NOTE4 on 2 tracks × 2 steps
    CHECK(stock.report.counts.droppedLocks == 92); // the other 56 on those steps, and all 36 on step 65

    const auto sidecar = makeProjectSidecar(*source, stock.tree);
    REQUIRE(sidecar);
    auto project = importOf(stock.tree);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock.tree, *project));
    const auto& back = project->scenes[0];
    for (std::size_t t = 0; t < kinds.size(); ++t)
    {
        INFO("track " << t);
        CHECK(back.tracks[t].midi.notes == defaults);
        CHECK(back.tracks[t].midi.strum == -6);
        CHECK(back.tracks[t].midi.sampleChord == (kinds[t] == Sample));
        for (const int step : {0, 63, 64})
        {
            INFO("step " << step);
            for (std::size_t n = 0; n < model::kNoteSlots.size(); ++n)
            {
                const auto* lock = back.patterns[0].lock(step, static_cast<int>(t), model::kNoteSlots[n]);
                REQUIRE(lock != nullptr);
                CHECK(lock->value == (n == 0 ? 48.0 : static_cast<double>(n)));
            }
            const auto* strum = back.patterns[0].lock(step, static_cast<int>(t), LockSlot::Strum);
            REQUIRE(strum != nullptr);
            CHECK(strum->value == 9);
        }
    }
}

TEST_CASE("export: a chord of four notes or fewer loses nothing", "[services][interop][chord-notes]")
{
    auto source = model::newProject();
    auto& scene = source->scenes[0];
    scene.tracks[0].type = model::TrackType::Midi;
    scene.patterns[0].cells[0][0].trig = model::Trig::Full;
    for (std::size_t n = 0; n < model::kNoteSlots.size(); ++n) // a chord pad writes its unused notes and STRUM as 0
        scene.patterns[0].setLock({0, 0, model::kNoteSlots[n], n == 0 ? 60.0 : n < 4 ? 3.0 * static_cast<double>(n) : 0.0});
    scene.patterns[0].setLock({0, 0, LockSlot::Strum, 0});
    const auto report = exportOf(*source, nullptr).report.toText();
    INFO(report);
    CHECK(report.find("chord note") == std::string::npos);
    CHECK(report.find("STRUM") == std::string::npos);
    CHECK(report.find("no stock slot") == std::string::npos);
}

namespace
{
// What stock firmware 1.60 writes when it opens this project as the first one after power-on and saves it without an
// edit. Seen by saving projects from this exporter with it and comparing every setting.
void saveAsStock(Node& node, int currentScene)
{
    std::erase_if(node.props, [](const auto& prop) { return prop.first == kInlineExtras; });
    const auto set = [&node](std::string_view name, const auto& change) {
        for (auto& [key, value] : node.props)
            if (key == name)
                change(value);
    };
    const auto off = [](Var& v) { v = Var::ofBool(false); };
    const auto [base, suffix] = splitSuffix(node.type);
    if (base == "LfoData")
    {
        set("triggerOn", [](Var& v) { v.s = v.s == "FullAndHalf" ? v.s : "Full"; });
        set("triggerMode", [](Var& v) { v.s = v.s == "Free" ? v.s : "Trigger"; });
        set("type", [](Var& v) { v.s = v.s == "SawUp" || v.s == "SawDown" ? "Sine" : v.s; }); // it knows "Saw"
        set("depth", [](Var& v) { v = v.number() > 64 ? Var::ofInt(63) : v; });
        set("phaseOffset", [](Var& v) { v = v.number() > 100 ? Var::ofInt(0) : v; });
    }
    if (base == "PatternData")
    {
        const auto anySet = [&node](std::string_view name) {
            const auto* flags = node.prop(name);
            return flags != nullptr && std::any_of(flags->a.begin(), flags->a.end(), [](const Var& v) { return v.t == Var::T::True; });
        };
        if (node.prop("Length")->number() == 16 && ! anySet("TrackMutes") && ! anySet("TrackSolos"))
            set("Steps", [](Var& v) {
                const auto records = readSteps(v.bin, 3);
                REQUIRE(records);
                bool used = false;
                for (int step = 0; step < 16; ++step)
                    for (int track = 0; track < base::kTracks; ++track)
                        used = used || records.value()[recordIndex(step, track)].programmed();
                if (! used)
                    v.bin = encodeSteps(std::vector<StepRecord>(records->size(), StepRecord::emptyRecord()));
            });
        set("Length", [](Var& v) { v = v.number() < 4 ? Var::ofInt(4) : v; });
    }
    set("MidiBypassFlg", off);
    set("bLookAhead", off);
    if (node.prop("effectType") != nullptr)
        set("params", [](Var& v) {
            for (auto& knob : v.a) // {name, value}
                knob.a.at(1) = Var::ofDouble(static_cast<double>(static_cast<float>(knob.a.at(1).number())));
        });
    set("audioSourceUrl", [](Var& v) {
        if (! v.s.empty())
            v.s = "$Ext0/%Smp/[Imported]/Song/" + v.s.substr(v.s.find_last_of('/') + 1);
    });
    int scene = 0;
    for (auto& child : node.children)
    {
        const bool current = splitSuffix(child.type).first == "SceneData" && scene++ == currentScene;
        saveAsStock(child, currentScene);
        if (current)
            for (auto& part : child.children)
                for (auto& [key, value] : part.props)
                    if (key == "daveSmithRouteMode" && value.s == "DaveSmithRouteMode_Off")
                        value.s = "DaveSmithRouteMode_Master";
    }
}

// Every setting stock replaces, on tracks that hold DriftOS settings too.
std::unique_ptr<model::Project> projectStockRewrites()
{
    using namespace model;
    auto project = newProject();
    auto& scene = project->scenes[0];
    scene.afs.emplace();
    for (std::size_t t = 0; t < scene.tracks.size(); ++t)
    {
        auto& track = scene.tracks[t];
        track.type = t % 2 != 0 ? TrackType::Midi : TrackType::Sample;
        track.name = "T" + std::to_string(t);
        track.lfo.shape = static_cast<LfoShape>(t % 8);
        track.lfo.triggerOn = static_cast<LfoTriggerOn>(t % 3);
        track.lfo.triggerMode = static_cast<LfoTriggerMode>(t % 3);
        track.lfo.depth = std::array {0, 63, 64, 65, 127}[t % 5];
        track.lfo.phaseOffset = std::array {0, 100, 101, 127}[t % 4];
        track.midi.noteBypass = t % 4 == 1;
        track.insertFx[0].type = EffectType::Chorus;
        track.insertFx[0].params = {0.1, 0.2, 1.0 / 3.0, 0.7, 5.0 / 127.0, 1.0};
        track.insertFx[1].type = EffectType::Compressor;
        track.insertFx[1].lookAhead = t % 2 == 0;
    }
    scene.sendFx.type = scene.masterFx.type = EffectType::Compressor;
    scene.sendFx.params[0] = scene.masterFx.params[1] = 0.3;
    scene.masterFx.lookAhead = true;
    for (int i = 0; i < 6; ++i)
        scene.patterns[static_cast<std::size_t>(i)].length = i + 1;
    scene.patterns[6].length = 128;
    for (std::size_t n = 0; n < base::kMidiNotesPerStep; ++n)
        scene.patterns[0].setLock({0, 1, kNoteSlots[n], 48.0 + static_cast<double>(n)});
    scene.patterns[0].cells[1][0].trig = Trig::Full;
    for (const std::size_t p : {7, 8}) // steps after LENGTH only; the mute makes stock keep the second pattern's
    {
        scene.patterns[p].cells[2][20].trig = Trig::Half;
        scene.patterns[p].setLock({20, 2, LockSlot::Volume, 55});
        scene.patterns[p].setLock({100, 2, LockSlot::Volume, 56});
    }
    scene.patterns[8].trackMutes[3] = true;
    project->samples.push_back({"kick", "$Lib/kick.wav", "kick.wav"});
    scene.tracks[0].playback.sample = "kick";
    return project;
}

// As a package holds it: the samples are in the unit's temporary folder.
Node packaged(const model::Project& project)
{
    ExportOptions options;
    options.sampleUrl = [](const model::SampleRef& ref) -> std::optional<std::string> { return "$Int0/%Tmp/" + ref.name; };
    auto exported = exportTree(project, nullptr, options);
    REQUIRE(exported);
    return std::move(exported->tree);
}
} // namespace

TEST_CASE("stock export: the analog filter is on MASTER until a track is chosen", "[services][interop][stock-save]")
{
    const auto project = model::newProject();
    project->scenes[2].afs = {.enabled = true, .sendTrack = 3}; // a track, but no route
    project->scenes[4].afs = {.enabled = true, .routeMode = model::AfsRouteMode::Pre, .sendTrack = 5};
    const auto tree = packaged(*project);
    REQUIRE(tree.prop("daveSmithRouteMode") != nullptr);
    CHECK(tree.prop("daveSmithRouteMode")->s == "DaveSmithRouteMode_Master");
    for (int scene = 0; scene < base::kScenes; ++scene)
    {
        INFO("scene " << scene + 1);
        const auto* data = child(tree, "SceneData" + std::to_string(scene));
        REQUIRE(data != nullptr);
        const auto* routing = child(*data, "RoutingData");
        REQUIRE(routing != nullptr);
        REQUIRE(routing->prop("daveSmithRouteMode") != nullptr);
        CHECK(routing->prop("daveSmithRouteMode")->s == (scene == 4 ? "DaveSmithRouteMode_Pre" : "DaveSmithRouteMode_Master"));
    }
}

TEST_CASE("stock project sidecar: a project stock firmware saved unedited gets every setting back",
          "[services][interop][sp16x][stock-save]")
{
    const auto project = projectStockRewrites();
    const auto exported = packaged(*project);
    const auto sidecar = makeProjectSidecar(*project, exported);
    REQUIRE(sidecar);
    auto fresh = importOf(exported);
    REQUIRE(restoreProjectSidecar(sidecar.value(), exported, *fresh));

    auto stock = exported;
    saveAsStock(stock, 0);
    CHECK_FALSE(stockSaveId(sidecar.value()).empty());
    CHECK(stockSaveId(exported).value() == stockSaveId(sidecar.value()));
    CHECK(stockSaveId(stock).value() == stockSaveId(sidecar.value()));
    auto back = importOf(stock);
    CHECK(back->scenes[0].tracks[0].lfo.triggerOn == model::LfoTriggerOn::Step);
    CHECK(back->scenes[0].tracks[2].lfo.shape == model::LfoShape::Sine);
    CHECK(back->scenes[0].tracks[3].lfo.shape == model::LfoShape::SawDown); // stock plays it as a saw too
    CHECK(back->scenes[0].patterns[0].length == 4);
    CHECK(back->scenes[0].patterns[7].cells[2][20].empty());
    CHECK_FALSE(back->scenes[0].patterns[8].cells[2][20].empty());
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *back));

    const auto& ours = project->scenes[0];
    const auto& theirs = back->scenes[0];
    for (std::size_t t = 0; t < ours.tracks.size(); ++t)
    {
        INFO("track " << t + 1);
        CHECK(theirs.tracks[t].name == ours.tracks[t].name);
        CHECK(theirs.tracks[t].lfo == ours.tracks[t].lfo);
        CHECK(theirs.tracks[t].midi.noteBypass == ours.tracks[t].midi.noteBypass);
        CHECK(theirs.tracks[t].insertFx[1].lookAhead == ours.tracks[t].insertFx[1].lookAhead);
    }
    CHECK(theirs.masterFx.lookAhead);
    CHECK_FALSE(theirs.sendFx.lookAhead);
    for (std::size_t p = 0; p < ours.patterns.size(); ++p)
        CHECK(theirs.patterns[p].length == ours.patterns[p].length);
    CHECK(theirs.patterns[0].lock(0, 1, model::kNoteSlots.back()) != nullptr);
    CHECK(theirs.patterns[7] == ours.patterns[7]);
    REQUIRE(theirs.afs);
    CHECK(theirs.afs->routeMode == model::AfsRouteMode::Master);

    REQUIRE(back->samples.size() == 1);
    CHECK(back->samples[0].path == "$Ext0/%Smp/[Imported]/Song/kick.wav"); // where stock put it
    CHECK(theirs.tracks[0].playback.sample == back->samples[0].id);

    // Apart from the sample's place and the knobs' precision, both files now give the same project.
    back->samples = fresh->samples;
    back->scenes[0].tracks[0].playback.sample = fresh->scenes[0].tracks[0].playback.sample;
    for (std::size_t t = 0; t < ours.tracks.size(); ++t)
        for (std::size_t i = 0; i < 2; ++i)
            back->scenes[0].tracks[t].insertFx[i].params = fresh->scenes[0].tracks[t].insertFx[i].params;
    back->scenes[0].sendFx.params = fresh->scenes[0].sendFx.params;
    back->scenes[0].masterFx.params = fresh->scenes[0].masterFx.params;
    sameProject(*back, *fresh);

    // The settings kept for the next import still match, and still hold this app's values.
    const auto rebased = makeProjectSidecar(*back, stock);
    REQUIRE(rebased);
    auto again = importOf(stock);
    REQUIRE(restoreProjectSidecar(rebased.value(), stock, *again));
    CHECK(again->scenes[0].tracks[3].lfo == ours.tracks[3].lfo);
}

namespace
{
// Changes the type of every LFO that has the name `from`. Returns how many.
int renameShape(Node& node, std::string_view from, std::string_view to)
{
    int n = 0;
    if (node.type == "LfoData")
        for (auto& [name, value] : node.props)
            if (name == "type" && value.s == from)
            {
                value.s = to;
                ++n;
            }
    for (auto& child : node.children)
        n += renameShape(child, from, to);
    return n;
}
} // namespace

TEST_CASE("stock project sidecar: a package from an earlier release works after a stock save too",
          "[services][interop][sp16x][stock-save]")
{
    // As 0.0.7 wrote them: no values of its own for what stock replaces, and a falling saw stock does not know.
    const auto project = projectStockRewrites();
    auto package = packaged(*project);
    REQUIRE(renameShape(package, "Saw", "SawDown") == 2);
    const auto current = makeProjectSidecar(*project, package);
    REQUIRE(current);
    auto decoded = services::store::cbor::decode(current.value());
    REQUIRE(decoded);
    REQUIRE(std::erase_if(decoded->map(), [](const auto& entry) {
        return entry.first.asText() == "stockSaved" || entry.first.asText() == "own";
    }) == 2);
    const auto older = services::store::cbor::encode(decoded.value());

    auto stock = package;
    saveAsStock(stock, 0);
    auto back = importOf(stock);
    CHECK(back->scenes[0].tracks[3].lfo.shape == model::LfoShape::Sine);
    CHECK_FALSE(restoreProjectSidecar(older, stock, *back));

    const auto settings = packageSidecar(older, package);
    REQUIRE(settings);
    REQUIRE(restoreProjectSidecar(settings.value(), stock, *back));
    const auto& ours = project->scenes[0];
    for (std::size_t t = 0; t < ours.tracks.size(); ++t)
    {
        INFO("track " << t + 1);
        CHECK(back->scenes[0].tracks[t].name == ours.tracks[t].name);
        CHECK(back->scenes[0].tracks[t].lfo == ours.tracks[t].lfo);
    }
    for (std::size_t p = 0; p < ours.patterns.size(); ++p)
        CHECK(back->scenes[0].patterns[p].length == ours.patterns[p].length);
    CHECK(back->scenes[0].patterns[7] == ours.patterns[7]);

    // An edit in stock still wins, and settings that are not the package's own are not used.
    REQUIRE(renameShape(stock, "Triangle", "Square") == 2);
    CHECK_FALSE(restoreProjectSidecar(settings.value(), stock, *importOf(stock)));
    CHECK_FALSE(packageSidecar(older, stock));
    // Settings of this version come back as they are.
    const auto same = packageSidecar(current.value(), package);
    REQUIRE(same);
    CHECK(same.value() == current.value());

    // Saving such a project as a package again gives stock the name it knows, on tracks nobody changed as well.
    const auto repacked = exportTree(*importOf(package), &package);
    REQUIRE(repacked);
    auto tree = repacked->tree;
    CHECK(renameShape(tree, "SawDown", "?") == 0);
    CHECK(renameShape(tree, "Saw", "?") == 2);
}

TEST_CASE("stock project sidecar: an edit made in stock firmware still refuses it", "[services][interop][sp16x][stock-save]")
{
    const auto project = projectStockRewrites();
    auto stock = packaged(*project);
    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    saveAsStock(stock, 0);

    const auto target = importOf(stock);
    const auto before = services::store::toCbor(*target);
    // One changed value in the file stock wrote. The value is put back afterwards.
    const auto refused = [&](std::initializer_list<std::string_view> path, std::string_view name, const auto& change) {
        auto* node = &stock;
        for (const auto type : path)
        {
            INFO(type);
            const auto at = std::ranges::find(node->children, type, &Node::type);
            REQUIRE(at != node->children.end());
            node = &*at;
        }
        INFO(name);
        const auto prop = std::ranges::find_if(node->props, [name](const auto& p) { return p.first == name; });
        REQUIRE(prop != node->props.end());
        const auto kept = prop->second;
        change(prop->second);
        REQUIRE(prop->second != kept);
        const auto restored = restoreProjectSidecar(sidecar.value(), stock, *target);
        prop->second = kept;
        return ! restored && restored.error().message == "The sidecar belongs to a different stock project state";
    };
    const auto to = [](Var value) { return [with = std::move(value)](Var& v) { v = with; }; };
    const auto addTrig = [](int step, int track) {
        return [step, track](Var& v) {
            auto records = readSteps(v.bin, 3);
            REQUIRE(records);
            auto& record = records.value()[recordIndex(step, track)];
            record = StepRecord::emptyRecord();
            record.trigger = track;
            record.value2 = step;
            v.bin = encodeSteps(records.value());
        };
    };
    CHECK(refused({"SceneData0", "TrackData0"}, "volume", to(Var::ofInt(77))));
    CHECK(refused({"SceneData0", "TrackData1", "LfoData"}, "depth", to(Var::ofInt(12))));
    CHECK(refused({"SceneData0", "TrackData3", "LfoData"}, "type", to(Var::ofString("Sine"))));
    CHECK(refused({"SceneData0", "TrackData2", "LfoData"}, "triggerOn", to(Var::ofString("Full"))));
    CHECK(refused({"SceneData0", "TrackData0", "InsertFx0"}, "params", [](Var& v) { v.a.at(0).a.at(1) = Var::ofDouble(static_cast<double>(0.11F)); }));
    CHECK(refused({"SceneData0", "PatternData0"}, "Length", to(Var::ofInt(5))));
    CHECK(refused({"SceneData0", "PatternData7"}, "Steps", addTrig(3, 2)));
    CHECK(refused({"SceneData0", "PatternData0"}, "Steps", addTrig(0, 0)));
    CHECK(refused({"SceneData0", "PatternData8"}, "Steps", addTrig(30, 2))); // past LENGTH, but a muted pattern keeps it
    CHECK(refused({"SceneData0", "RoutingData"}, "daveSmithRouteMode", to(Var::ofString("DaveSmithRouteMode_Pre"))));
    CHECK(refused({"SceneData0", "TrackData0", "PlaybackData"}, "audioSourceUrl", to(Var::ofString("$Ext0/%Smp/snare.wav"))));
    CHECK(refused({"SceneData0", "TrackData0", "PlaybackData"}, "audioSourceUrl", to(Var::ofString("$Ext0/%Smp/Mine/kick.wav"))));
    CHECK(services::store::toCbor(*target) == before); // a refused file changes nothing

    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *target)); // the same file without an edit is accepted
    CHECK(services::store::toCbor(*target) != before);
}

TEST_CASE("stock project sidecar: another scene or pattern selected in stock firmware is no edit",
          "[services][interop][sp16x][stock-save]")
{
    const auto project = projectStockRewrites();
    auto stock = packaged(*project);
    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    saveAsStock(stock, 0);
    for (const std::string_view name : {"patternIndex", "sceneIndex"})
    {
        INFO(name);
        const auto prop = std::ranges::find_if(stock.props, [name](const auto& p) { return p.first == name; });
        REQUIRE(prop != stock.props.end());
        REQUIRE(prop->second != Var::ofInt(3));
        prop->second = Var::ofInt(3);
        auto back = importOf(stock);
        REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *back));
        CHECK(back->scenes[0].tracks[4].name == "T4");
        CHECK((name == "patternIndex" ? back->settings.currentPattern : back->settings.currentScene) == 3); // stock's choice
    }
}

TEST_CASE("stock project sidecar: values stock replaces are kept for the next import on their own",
          "[services][interop][sp16x][stock-save]")
{
    auto plain = packaged(*std::make_unique<model::Project>());
    saveAsStock(plain, 0);
    auto project = importOf(plain); // nothing in it is replaced
    SECTION("a pattern length") { project->scenes[2].patterns[4].length = 3; }
    SECTION("an LFO trigger") { project->scenes[2].tracks[5].lfo.triggerOn = model::LfoTriggerOn::Pad; }
    SECTION("steps after LENGTH") { project->scenes[2].patterns[4].cells[1][20].trig = model::Trig::Full; }
    project->origin.format = "sp16-prj"; // with the timing of a stock project, no other setting is kept
    project->origin.sourceVersion = 3;
    auto stock = packaged(*project);
    const auto sidecar = makeProjectSidecar(*project, stock, -1, {}, true); // as a package holds it
    REQUIRE(sidecar);
    saveAsStock(stock, 2);
    auto back = importOf(stock);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock, *back));
    const auto kept = makeProjectSidecar(*back, stock);
    REQUIRE(kept);
    REQUIRE_FALSE(kept->empty());
    auto again = importOf(stock);
    REQUIRE(restoreProjectSidecar(kept.value(), stock, *again));
    sameProject(*again, *back);
    CHECK(again->scenes[2].patterns[4] == project->scenes[2].patterns[4]);
    CHECK(again->scenes[2].tracks[5].lfo == project->scenes[2].tracks[5].lfo);
}

TEST_CASE("stock project sidecar: a delay's numeric second option is hashed as 0.0.7 did, or as 0",
          "[services][interop][sp16x][stock-save][delay]")
{
    auto project = std::make_unique<model::Project>();
    project->scenes[0].tracks[0].name = "KICK LAYER";
    project->scenes[0].tracks[0].insertFx[0].type = model::EffectType::InsertDelay;
    auto stock = packaged(*project);
    // As other apps write it: numbers in place of the named options.
    const auto number = [](auto&& self, Node& node, int value) -> int {
        int n = 0;
        if (const auto* effect = node.prop("effectType"); effect != nullptr && effect->s.ends_with("InsertDelay"))
        {
            std::erase_if(node.props, [](const auto& p) { return p.first.starts_with("bType") || p.first.starts_with("type"); });
            node.props.emplace_back("type1", Var::ofInt(1));
            node.props.emplace_back("type2", Var::ofInt(value));
            ++n;
        }
        for (auto& child : node.children)
            n += self(self, child, value);
        return n;
    };
    REQUIRE(number(number, stock, 1) == 1);
    const auto current = makeProjectSidecar(*project, stock);
    REQUIRE(current);
    auto plain = packaged(*project); // its hash has 0 for the option
    REQUIRE(number(number, plain, 0) == 1);
    const auto zero = makeProjectSidecar(*project, plain);
    REQUIRE(zero);
    const auto oldSidecar = [](std::span<const std::byte> bytes) { // without the second hash
        auto value = services::store::cbor::decode(bytes);
        REQUIRE(value);
        REQUIRE(std::erase_if(value->map(), [](const auto& e) {
            return e.first.asText() == "stockSaved" || e.first.asText() == "own";
        }) == 2);
        return value.value();
    };
    const auto older = oldSidecar(current.value()), between = oldSidecar(zero.value());
    REQUIRE(older.find("stock")->asText() != between.find("stock")->asText());
    for (const auto* sidecar : {&older, &between})
    {
        auto back = importOf(stock);
        REQUIRE(restoreProjectSidecar(services::store::cbor::encode(*sidecar), stock, *back));
        CHECK(back->scenes[0].tracks[0].name == "KICK LAYER");
        CHECK(back->scenes[0].tracks[0].insertFx[0].type2 == 0); // it is not KILL INPUT
    }
}

namespace
{
// Earlier exports say OFF where the analog filter is on MASTER, and stock leaves that in the scenes it does not show.
void sayRouteOff(Node& node, int shownScene = -1)
{
    int scene = 0;
    for (auto& [key, value] : node.props)
        if (key == "daveSmithRouteMode" && value.s == "DaveSmithRouteMode_Master")
            value.s = "DaveSmithRouteMode_Off";
    for (auto& child : node.children)
        if (splitSuffix(child.type).first != "SceneData" || scene++ != shownScene)
            sayRouteOff(child, shownScene);
}

// `project` as a package with its settings, opened in stock firmware. Several edits can start from it.
struct StockCopy
{
    explicit StockCopy(const model::Project& project, bool earlier = false) : package(packaged(project)), earlierExport(earlier)
    {
        if (earlierExport)
            sayRouteOff(package);
        auto made = makeProjectSidecar(project, package, -1, {}, true);
        REQUIRE(made);
        settings = std::move(made.value());
        auto stock = package;
        saveAsStock(stock, 0);
        opened = importOf(stock);
    }
    Node package;
    std::vector<std::byte> settings;
    std::unique_ptr<const model::Project> opened;
    bool earlierExport;
};

// `copy` changed with `edit` in stock firmware, saved, and opened here with the package's settings. What stock shows must
// be what stock saved.
std::unique_ptr<model::Project> editedInStock(const StockCopy& copy, const std::function<void(model::Project&)>& edit,
                                              bool shownInStock = true)
{
    const auto changed = std::make_unique<model::Project>(*copy.opened);
    edit(*changed);
    ExportOptions options;
    options.sampleUrl = [](const model::SampleRef& ref) -> std::optional<std::string> { return ref.path; };
    auto saved = exportTree(*changed, nullptr, options);
    REQUIRE(saved);
    if (copy.earlierExport)
        sayRouteOff(saved->tree, 0);
    const auto merged = editedSidecar(copy.settings, copy.package, saved->tree, {16, 0.5});
    REQUIRE(merged);
    auto back = importOf(saved->tree);
    REQUIRE(restoreProjectSidecar(merged.value(), saved->tree, *back));

    const auto shown = [&](const model::Project& p) {
        const auto again = exportTree(p, nullptr, options);
        REQUIRE(again);
        auto read = importOf(again->tree);
        asStockSaves(*read);
        return read;
    };
    if (shownInStock)
        sameProject(*shown(*back), *shown(*importOf(saved->tree)));
    return back;
}
std::unique_ptr<model::Project> editedInStock(const model::Project& project, const std::function<void(model::Project&)>& edit)
{
    return editedInStock(StockCopy(project), edit);
}

// Settings of DriftOS in the places that edits touch.
std::unique_ptr<model::Project> projectToEdit()
{
    using namespace model;
    auto project = projectStockRewrites();
    auto& scene = project->scenes[0];
    for (std::size_t t = 0; t < scene.tracks.size(); ++t)
        project->scenes[5].tracks[t].type = scene.tracks[t].type;
    scene.tracks[0].slices.gridCount = 32;
    scene.tracks[0].slices.sounds = {{true, 100, -30, {}}};
    scene.tracks[0].playback.sourceBpm = 93;
    scene.tracks[1].midi.notes = {48, 3, 7, 10, 14, 17, 21, 24};
    scene.sendFx.shiftParams.emplace()[0] = 0.4;
    scene.tracks[6].insertFx[0].type = EffectType::VintagePitch; // OFF in stock
    auto& pattern = scene.patterns[0];
    pattern.length = 128;
    pattern.cells[6][90].trig = Trig::Full; // nothing of this track is in the stock file
    pattern.loops.length[1] = 7;
    pattern.loops.length[3] = 9;
    for (const int step : {0, 4, 70})
        for (const std::size_t track : {1, 3})
        {
            pattern.cells[track][static_cast<std::size_t>(step)].trig = Trig::Full;
            for (std::size_t n = 0; n < base::kMidiNotesPerStep; ++n)
                pattern.setLock({static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), kNoteSlots[n],
                                 n == 0 ? 48.0 : 2.0 * static_cast<double>(n)});
        }
    pattern.cells[3][8].trig = pattern.cells[3][12].trig = Trig::Full;
    pattern.setLock({8, 3, LockSlot::Fx3P1, 0.5});
    pattern.setLock({10, 3, LockSlot::Fx3P1, 0.5});
    pattern.setLock({12, 3, LockSlot::Fx3P1, 0.5});
    pattern.follow = {.action = FollowAction::Next, .count = 3};
    scene.tracks[3].motion = {{.param = "volume", .pattern = 0, .points = {{.position = 1.0, .value = 5.0}}},
                              {.param = "pan", .pattern = 0, .points = {{.position = 2.0, .value = 6.0}}}};
    scene.tracks[4].motion = {{.param = "volume", .pattern = 2, .points = {{.position = 3.0, .value = 7.0}}}};
    return project;
}

// projectToEdit() edited in stock firmware. An export and an import take seconds with the sanitizers, and every SECTION
// starts from the top of its test case: what no edit changes is therefore made once a process.
struct StockEdits
{
    static const model::Project& project()
    {
        static const std::unique_ptr<const model::Project> made = projectToEdit();
        return *made;
    }
    static const StockCopy& copy()
    {
        static const StockCopy made(project());
        return made;
    }
    static std::unique_ptr<model::Project> open(const std::function<void(model::Project&)>& edit)
    {
        return editedInStock(copy(), edit);
    }
    static const model::Project& unedited()
    {
        static const std::unique_ptr<const model::Project> made = open([](model::Project&) {});
        return *made;
    }
    static bool fifth(const model::Project& p, int step, int track)
    {
        return p.scenes[0].patterns[0].lock(step, track, LockSlot::Note5) != nullptr;
    }
    void sameElsewhere(const model::Project& p, std::size_t track) const // settings of the other tracks
    {
        for (std::size_t t = 0; t < ours.tracks.size(); ++t)
            if (t != track)
            {
                INFO("track " << t + 1);
                CHECK(p.scenes[0].tracks[t] == none->scenes[0].tracks[t]);
            }
    }
    const model::Scene& ours = project().scenes[0];
    const model::Project* none = &unedited();
};
} // namespace

TEST_CASE_METHOD(StockEdits, "stock project edits: what stock firmware did not touch keeps its DriftOS settings",
                 "[services][interop][sp16x][stock-save][stock-edits]")
{
    using namespace model;
    SECTION("nothing")
    {
        CHECK(none->scenes[0].tracks[4].name == "T4");
        CHECK(none->scenes[0].tracks[0].slices.sounds == ours.tracks[0].slices.sounds);
        CHECK(none->scenes[0].patterns[0] == ours.patterns[0]);
    }
    SECTION("a knob")
    {
        const auto p = open([](Project& q) { q.scenes[0].tracks[4].volume = 7; });
        CHECK(p->scenes[0].tracks[4].volume == 7);
        CHECK(p->scenes[0].tracks[4].name == "T4");
        CHECK(p->scenes[0].tracks[4].lfo == ours.tracks[4].lfo);
        CHECK(p->scenes[0].patterns == none->scenes[0].patterns);
        sameElsewhere(*p, 4);
    }
    SECTION("a setting that stock had replaced")
    {
        REQUIRE(ours.tracks[4].lfo.depth == 127);
        const auto p = open([](Project& q) { q.scenes[0].tracks[4].lfo.depth = 12; });
        CHECK(p->scenes[0].tracks[4].lfo.depth == 12);
        CHECK(p->scenes[0].tracks[4].lfo.triggerOn == ours.tracks[4].lfo.triggerOn);
        CHECK(p->scenes[0].tracks[9].lfo == ours.tracks[9].lfo);
    }
    SECTION("another kind of track")
    {
        const auto p = open([](Project& q) { q.scenes[0].tracks[1].type = TrackType::Sample; });
        CHECK(p->scenes[0].tracks[1].type == TrackType::Sample);
        CHECK(p->scenes[0].tracks[1].name.empty());
        CHECK(p->scenes[0].patterns[0].cells[1][70].empty());
        CHECK_FALSE(p->scenes[0].patterns[0].cells[3][70].empty());
        sameElsewhere(*p, 1);
    }
    SECTION("another effect")
    {
        REQUIRE(none->scenes[0].sendFx.shiftParams);
        const auto knob = open([](Project& q) { q.scenes[0].sendFx.params[1] = 0.6; });
        CHECK(knob->scenes[0].sendFx.shiftParams == ours.sendFx.shiftParams);
        const auto p = open([](Project& q) { q.scenes[0].sendFx.type = EffectType::Flanger; });
        CHECK(p->scenes[0].sendFx.type == EffectType::Flanger);
        CHECK_FALSE(p->scenes[0].sendFx.shiftParams);
        CHECK(p->scenes[0].masterFx.lookAhead);
        const auto hidden = editedInStock(copy(), [](Project& q) { q.scenes[0].tracks[6].insertFx[0].params[1] = 0.9; }, false);
        CHECK(hidden->scenes[0].tracks[6].insertFx[0] == ours.tracks[6].insertFx[0]);
        const auto copied = open([](Project& q) { q.scenes[0].tracks[6].insertFx[0].params = {0.1, 0.2, 0.3}; }); // a track copied over it
        CHECK(copied->scenes[0].tracks[6].insertFx[0].type == EffectType::Off);
        const auto replaced = open([](Project& q) { q.scenes[0].tracks[6].insertFx[0].type = EffectType::Flanger; });
        CHECK(replaced->scenes[0].tracks[6].insertFx[0].type == EffectType::Flanger);
    }
    SECTION("slices and another sample")
    {
        const auto scrolled = open([](Project& q) { q.scenes[0].tracks[0].slices.padOffset = 2; });
        CHECK(scrolled->scenes[0].tracks[0].slices.padOffset == 2);
        CHECK(scrolled->scenes[0].tracks[0].slices.sounds == ours.tracks[0].slices.sounds);
        const auto cut = open([](Project& q) { q.scenes[0].tracks[0].slices.gridCount = 16; });
        CHECK(cut->scenes[0].tracks[0].slices.sounds.empty());
        CHECK(cut->scenes[0].tracks[0].playback.sourceBpm == 93);
        const auto other = open([](Project& q) {
            q.samples.push_back({"other", "$Ext0/%Smp/snare.wav", "snare.wav"});
            q.scenes[0].tracks[0].playback.sample = "other";
        });
        CHECK(other->scenes[0].tracks[0].slices.sounds.empty());
        CHECK(other->scenes[0].tracks[0].playback.sourceBpm == 0);
        CHECK(other->scenes[0].tracks[0].name == "T0");
    }
}

TEST_CASE_METHOD(StockEdits, "stock project edits: the analog filter's route comes back",
                 "[services][interop][sp16x][stock-save][stock-edits]")
{
    using namespace model;
    SECTION("the analog filter")
    {
        for (const bool earlier : {false, true})
        {
            INFO(earlier);
            const StockCopy saved(project(), earlier);
            const auto opened = [&](const auto& edit) { return editedInStock(saved, edit); };
            const auto on = opened([](Project& q) {
                q.scenes[0].afs->enabled = true;
                q.scenes[0].afs->routeMode = AfsRouteMode::Pre;
            });
            CHECK(on->scenes[0].afs->enabled);
            CHECK(on->scenes[0].afs->routeMode == AfsRouteMode::Pre);
            const auto master = opened([](Project& q) { q.scenes[0].afs->enabled = true; });
            CHECK(master->scenes[0].afs->enabled);
            const auto untouched = opened([](Project&) {});
            CHECK(untouched->scenes[0].tracks[4].name == "T4");
            for (const auto* p : {master.get(), untouched.get()})
                for (const auto& each : p->scenes)
                    CHECK(each.afs->route() == AfsRouteMode::Master);
            CHECK(on->scenes[1].afs->route() == AfsRouteMode::Master);
        }
    }
    SECTION("the project's analog filter, in scenes without settings of their own")
    {
        const auto filtered = projectToEdit();
        filtered->scenes[0].afs.reset();
        filtered->settings.afs = {.enabled = true, .routeMode = AfsRouteMode::Off, .sendMode = 1, .sendTrack = 3};
        SECTION("never set") {}
        SECTION("PRE") { filtered->settings.afs.routeMode = AfsRouteMode::Pre; }
        auto expected = filtered->settings.afs;
        expected.routeMode = expected.route();
        const StockCopy inStock(*filtered);
        const auto unchanged = editedInStock(inStock, [](Project&) {});
        const auto edited = editedInStock(inStock, [](Project& q) { q.scenes[0].tracks[4].volume = 7; });
        const auto package = packaged(*filtered);
        const auto settings = makeProjectSidecar(*filtered, package, -1, {}, true);
        REQUIRE(settings);
        const auto opened = importOf(package);
        REQUIRE(restoreProjectSidecar(settings.value(), package, *opened));
        for (const auto* p : {unchanged.get(), edited.get(), opened.get()})
            for (const auto& each : p->scenes)
                CHECK(each.afs == expected);
        const auto scene = makeProjectSidecar(*filtered, package, 0);
        REQUIRE(scene);
        const auto alone = importOf(package);
        REQUIRE(restoreProjectSidecar(scene.value(), package, *alone));
        CHECK(alone->scenes[0].afs == expected);
    }
}

TEST_CASE_METHOD(StockEdits, "stock project edits: steps and chords",
                 "[services][interop][sp16x][stock-save][stock-edits]")
{
    using namespace model;
    SECTION("a step")
    {
        const auto more = open([](Project& q) { q.scenes[0].patterns[0].cells[1][9].trig = Trig::Half; });
        CHECK(more->scenes[0].patterns[0].cells[1][9].trig == Trig::Half);
        CHECK(fifth(*more, 0, 1));
        CHECK(fifth(*more, 70, 1));
        const auto less = open([](Project& q) {
            q.scenes[0].patterns[0].cells[1][4] = {};
            std::erase_if(q.scenes[0].patterns[0].locks, [](const auto& l) { return l.step == 4 && l.track == 1; });
        });
        CHECK_FALSE(fifth(*less, 4, 1)); // or the notes would come back with a new trig there
        CHECK(fifth(*less, 0, 1));
        CHECK(fifth(*less, 70, 1));
        CHECK(fifth(*less, 4, 3));
        const auto both = open([](Project& q) {
            q.scenes[0].patterns[0].cells[3][8] = {};
            q.scenes[0].patterns[0].cells[3][10].trig = Trig::Full;
        });
        const auto locked = [](const Project& p, int step) {
            return p.scenes[0].patterns[0].lock(step, 3, LockSlot::Fx3P1) != nullptr;
        };
        CHECK(locked(*none, 8));
        CHECK(locked(*none, 10));
        CHECK_FALSE(locked(*both, 8));
        CHECK_FALSE(locked(*both, 10));
        CHECK(locked(*both, 12));
        const auto hidden = projectToEdit(); // the steps after LENGTH: stock keeps them once a track is muted
        hidden->scenes[0].patterns[7].setLock({20, 2, LockSlot::Fx3P1, 0.5});
        const StockCopy hiddenInStock(*hidden);
        const auto muted = editedInStock(hiddenInStock, [&](Project& q) {
            q.scenes[0].patterns[7].cells = hidden->scenes[0].patterns[7].cells;
            q.scenes[0].patterns[7].setLock({20, 2, LockSlot::Volume, 55});
            q.scenes[0].patterns[7].trackMutes[5] = true;
        });
        CHECK(muted->scenes[0].patterns[7].lock(20, 2, LockSlot::Fx3P1) != nullptr);
        const auto elsewhere = editedInStock(hiddenInStock, [](Project& q) { q.scenes[0].tracks[4].volume = 7; });
        CHECK(elsewhere->scenes[0].patterns[7] == hidden->scenes[0].patterns[7]);
    }
    SECTION("a chord")
    {
        const auto moved = open([](Project& q) { q.scenes[0].patterns[0].setLock({4, 1, LockSlot::MidiNote, 50}); });
        CHECK(moved->scenes[0].patterns[0].lock(4, 1, LockSlot::MidiNote)->value == 50);
        CHECK(fifth(*moved, 4, 1)); // the others are counted from NOTE
        const auto other = open([](Project& q) { q.scenes[0].patterns[0].setLock({4, 1, LockSlot::Note3, 5}); });
        CHECK_FALSE(fifth(*other, 4, 1));
        CHECK(fifth(*other, 0, 1));
        const auto track = open([](Project& q) { q.scenes[0].tracks[1].midi.notes[2] = 8; });
        CHECK(track->scenes[0].tracks[1].midi.notes == std::array {48, 3, 8, 10, 0, 0, 0, 0});
        CHECK(track->scenes[0].tracks[1].name == "T1");
        const auto root = open([](Project& q) { q.scenes[0].tracks[1].midi.notes[0] = 50; });
        CHECK(root->scenes[0].tracks[1].midi.notes == std::array {50, 3, 7, 10, 14, 17, 21, 24});
    }
    SECTION("a chord whose notes have their own values")
    {
        const std::vector<std::pair<LockSlot, double>> values {
            {LockSlot::NoteVel2, 0.5}, {LockSlot::NoteLen2, 0.3},     {LockSlot::NoteDelay2, 0.5},
            {LockSlot::NoteLen6, 0.2}, {LockSlot::MidiProgram, 40.0}, {LockSlot::MidiLength, 0.4}}; // 0.5 in stock
        const auto chord = projectToEdit();
        for (const auto& [slot, value] : values)
            chord->scenes[0].patterns[0].setLock({4, 1, slot, value});
        const StockCopy chordInStock(*chord);
        const auto openChord = [&](const auto& edit) { return editedInStock(chordInStock, edit); };
        const auto kept = [&](const Project& p) {
            std::vector<LockSlot> slots;
            for (const auto& [slot, value] : values)
                if (const auto* lock = p.scenes[0].patterns[0].lock(4, 1, slot);
                    lock != nullptr && lock->value == value)
                    slots.push_back(slot);
            return slots;
        };
        const std::vector withoutLengths {LockSlot::NoteVel2, LockSlot::NoteDelay2, LockSlot::MidiProgram};
        CHECK(kept(*openChord([](Project&) {})).size() == values.size());
        const auto longer = openChord([](Project& q) {
            REQUIRE(q.scenes[0].patterns[0].lock(4, 1, LockSlot::MidiLength)->value == 0.5);
            q.scenes[0].patterns[0].setLock({4, 1, LockSlot::MidiLength, 2});
        });
        CHECK(longer->scenes[0].patterns[0].lock(4, 1, LockSlot::MidiLength)->value == 2);
        CHECK(kept(*longer) == withoutLengths);
        CHECK(longer->scenes[0].patterns[0].lock(4, 1, LockSlot::NoteLen2) == nullptr);
        CHECK(fifth(*longer, 4, 1));
        const auto unlocked = openChord([](Project& q) { q.scenes[0].patterns[0].clearLock(4, 1, LockSlot::MidiLength); });
        CHECK(unlocked->scenes[0].patterns[0].lock(4, 1, LockSlot::MidiLength) == nullptr);
        CHECK(kept(*unlocked) == withoutLengths);
        const auto louder =
            openChord([](Project& q) { q.scenes[0].patterns[0].setLock({4, 1, LockSlot::MidiVelocity, 33}); });
        CHECK(louder->scenes[0].patterns[0].lock(4, 1, LockSlot::MidiVelocity)->value == 33);
        CHECK(kept(*louder).size() == values.size());
        const auto moved = openChord([](Project& q) { q.scenes[0].patterns[0].setLock({4, 1, LockSlot::MidiNote, 50}); });
        CHECK(kept(*moved).size() == values.size());
        const auto other = openChord([](Project& q) { q.scenes[0].patterns[0].setLock({4, 1, LockSlot::Note3, 5}); });
        CHECK(kept(*other) == std::vector {LockSlot::MidiProgram, LockSlot::MidiLength}); // the step's, not a note's
        const auto cleared = openChord([](Project& q) {
            q.scenes[0].patterns[0].cells[1][4] = {};
            std::erase_if(q.scenes[0].patterns[0].locks, [](const auto& l) { return l.step == 4 && l.track == 1; });
        });
        CHECK(kept(*cleared).empty());
    }
    SECTION("a cleared track")
    {
        const auto p = open([](Project& q) {
            q.scenes[0].patterns[0].cells[1] = {};
            std::erase_if(q.scenes[0].patterns[0].locks, [](const auto& l) { return l.track == 1; });
        });
        const auto& pattern = p->scenes[0].patterns[0];
        CHECK(pattern.cells[1][70].empty());
        CHECK(std::ranges::none_of(pattern.locks, [](const auto& l) { return l.track == 1; }));
        CHECK(pattern.loops.length[1] == Pattern {}.loops.length[1]);
        CHECK(pattern.loops.length[3] == 9);
        CHECK_FALSE(pattern.cells[3][70].empty());
        CHECK(fifth(*p, 70, 3));
    }
}

TEST_CASE_METHOD(StockEdits, "stock project edits: copied and moved patterns and scenes",
                 "[services][interop][sp16x][stock-save][stock-edits]")
{
    using namespace model;
    SECTION("copied and moved patterns")
    {
        const auto copied = open([](Project& q) {
            q.scenes[0].patterns[12] = q.scenes[0].patterns[0];
            q.scenes[5].patterns[3] = q.scenes[0].patterns[0];
        });
        CHECK(copied->scenes[0].patterns[0] == ours.patterns[0]);
        CHECK(copied->scenes[0].patterns[12] == ours.patterns[0]);
        CHECK(copied->scenes[5].patterns[3] == ours.patterns[0]);
        const auto moved = open([](Project& q) { std::swap(q.scenes[0].patterns[12], q.scenes[0].patterns[0]); });
        CHECK(moved->scenes[0].patterns[12] == ours.patterns[0]);
        CHECK(moved->scenes[0].patterns[0] == none->scenes[0].patterns[12]);
        const auto varied = open([](Project& q) { // stock copies a pattern without its mutes
            auto& pattern = q.scenes[0].patterns[12];
            pattern = q.scenes[0].patterns[0];
            pattern.trackMutes[2] = true;
            pattern.cells[1][9].trig = Trig::Full;
        });
        CHECK(varied->scenes[0].patterns[0] == ours.patterns[0]);
        CHECK(varied->scenes[0].patterns[12].trackMutes[2]);
        CHECK_FALSE(varied->scenes[0].patterns[12].cells[1][9].empty());
        CHECK_FALSE(varied->scenes[0].patterns[12].cells[1][70].empty());
        CHECK(varied->scenes[0].patterns[12].loops.length[3] == 9);
        const auto own = open([](Project& q) { // one step in common is no copy
            for (const std::size_t step : {0, 9, 11, 13, 15})
                q.scenes[0].patterns[12].cells[1][step].trig = Trig::Full;
        });
        CHECK(own->scenes[0].patterns[12].cells[1][70].empty());
        const auto deleted = open([](Project& q) { q.scenes[0].patterns[0] = {}; });
        CHECK(deleted->scenes[0].patterns[0] == Pattern {});
        CHECK(deleted->scenes[0].tracks[3].motion.empty());
        CHECK(deleted->scenes[0].tracks[4].motion == ours.tracks[4].motion);
    }
    SECTION("recorded motion")
    {
        CHECK(none->scenes[0].tracks[3].motion == ours.tracks[3].motion);
        const auto lanes = [](const Project& p, std::size_t scene, std::size_t track) {
            std::vector<int> all;
            for (const auto& lane : p.scenes[scene].tracks[track].motion)
                all.push_back(lane.pattern);
            return all;
        };
        const auto moved = open([](Project& q) { std::swap(q.scenes[0].patterns[12], q.scenes[0].patterns[0]); });
        CHECK(lanes(*moved, 0, 3) == std::vector {12, 12});
        CHECK(lanes(*moved, 0, 4) == std::vector {2});
        const auto copied = open([](Project& q) { q.scenes[5].patterns[3] = q.scenes[0].patterns[0]; });
        CHECK(lanes(*copied, 0, 3) == std::vector {0, 0});
        CHECK(lanes(*copied, 5, 3) == std::vector {3, 3});
        const auto cleared = open([](Project& q) { q.scenes[0].patterns[0].cells[3] = {}; });
        CHECK(lanes(*cleared, 0, 3).empty());
        const auto type = open([](Project& q) { q.scenes[0].tracks[3].type = TrackType::Sample; });
        CHECK(lanes(*type, 0, 3).empty());
        CHECK(lanes(*type, 0, 4) == std::vector {2});
    }
    SECTION("patterns that are nearly alike")
    {
        const auto variants = projectToEdit();
        auto& patterns = variants->scenes[0].patterns;
        for (const std::size_t p : {10, 11})
        {
            patterns[p] = patterns[0];
            patterns[p].cells[3][20 + p].trig = Trig::Full;
            patterns[p].loops.length[3] = static_cast<int>(p);
        }
        const StockCopy variantsInStock(*variants);
        const auto p = editedInStock(variantsInStock, [](Project& q) {
            auto& all = q.scenes[0].patterns;
            all[14] = all[10];
            for (const std::size_t each : {0, 10, 11, 14})
                all[each].cells[1][9].trig = Trig::Full;
        });
        const auto loop = [&p](std::size_t at) { return p->scenes[0].patterns[at].loops.length[3]; };
        CHECK(loop(0) == 9);
        CHECK(loop(10) == 10);
        CHECK(loop(11) == 11);
        CHECK(loop(14) == 10);
        const auto same = editedInStock(variantsInStock, [](Project& q) { // edited until it is the same as another
            q.scenes[0].patterns[0].cells[3][30].trig = Trig::Full;
        });
        CHECK(same->scenes[0].patterns[0].loops.length[3] == 9);
    }
    SECTION("copied, moved and cleared scenes")
    {
        const auto moved = open([](Project& q) {
            std::swap(q.scenes[6], q.scenes[0]);
            q.scenes[6].tracks[4].volume = 7;
        });
        CHECK(moved->scenes[6].tracks[4].volume == 7);
        CHECK(moved->scenes[6].tracks[4].name == "T4");
        CHECK(moved->scenes[6].patterns[0] == ours.patterns[0]);
        CHECK(moved->scenes[0].tracks[4].name.empty());
        CHECK(moved->scenes[0].patterns[0].cells[1][70].empty());
        const auto cleared = open([](Project& q) {
            q.scenes[6] = q.scenes[0];
            q.scenes[0] = {};
        });
        CHECK(cleared->scenes[6].tracks[4].name == "T4");
        CHECK(cleared->scenes[0].tracks[4].name.empty());
        CHECK(cleared->scenes[0].patterns[0].cells[1][70].empty());
        const auto sparse = projectToEdit(); // a blank scene has nothing in common with any other
        sparse->scenes[3].tracks[2].type = TrackType::Midi;
        sparse->scenes[3].tracks[2].name = "LEAD";
        for (const std::size_t step : {0, 3, 6, 9, 12})
            sparse->scenes[3].patterns[0].cells[2][step].trig = Trig::Full;
        const auto fewer = editedInStock(*sparse, [](Project& q) {
            for (const std::size_t step : {3, 6, 9, 12})
                q.scenes[3].patterns[0].cells[2][step] = {};
        });
        CHECK(fewer->scenes[3].tracks[2].name == "LEAD");
        const auto named = projectToEdit(); // stock sees nothing in this scene
        named->scenes[3].tracks[2].name = "LEAD";
        const auto started = editedInStock(*named, [](Project& q) { q.scenes[3].patterns[0].cells[2][0].trig = Trig::Full; });
        CHECK(started->scenes[3].tracks[2].name == "LEAD");
    }
}

TEST_CASE("stock project edits: another project does not get the settings", "[services][interop][sp16x][stock-save][stock-edits]")
{
    ExportOptions options;
    options.sampleUrl = [](const model::SampleRef& ref) -> std::optional<std::string> { return ref.path; };
    const auto stock = [&](const model::Project& project) {
        auto saved = exportTree(project, nullptr, options);
        REQUIRE(saved);
        return std::move(saved->tree);
    };
    const auto merge = [&](const model::Project& project, const model::Project& saved, const InCommon& least, InCommon& found) {
        const auto package = packaged(project);
        const auto settings = makeProjectSidecar(project, package, -1, {}, true);
        REQUIRE(settings);
        return editedSidecar(settings.value(), package, stock(saved), least, &found);
    };
    const auto project = projectToEdit();
    InCommon found;
    SECTION("one with other tracks and steps")
    {
        const auto other = model::newProject();
        for (std::size_t t = 0; t < other->scenes[0].tracks.size(); ++t)
        {
            other->scenes[0].tracks[t].type = t % 3 == 0 ? model::TrackType::Midi : model::TrackType::Sample;
            other->scenes[0].tracks[t].volume = 3;
            other->scenes[0].patterns[1].cells[t][3].trig = model::Trig::Full;
        }
        const auto merged = merge(*project, *other, {16, 0.5}, found);
        REQUIRE_FALSE(merged);
        CHECK(merged.error().message == "The project has too little in common with its package");
        CHECK(found.share < 0.5);
        CHECK_FALSE(merge(*other, *project, {16, 0.5}, found));
    }
    SECTION("two that hold next to nothing")
    {
        const auto small = model::newProject(), blank = model::newProject();
        small->scenes[0].tracks[0].name = "KICK";
        small->scenes[0].tracks[0].volume = 90;
        CHECK_FALSE(merge(*small, *blank, {1, 0.5}, found));
        CHECK_FALSE(merge(*blank, *project, {1, 0.5}, found));
        CHECK_FALSE(merge(*project, *blank, {1, 0.5}, found));
        CHECK(found.values == 0);
        CHECK(found.share == 0);
        CHECK(merge(*small, *small, {1, 0.5}, found));
        CHECK(found.values == 1);
        CHECK(found.share == 1);
        CHECK_FALSE(merge(*small, *small, {16, 0.5}, found));
        CHECK(contentOf(*importOf(stock(*blank))) == 0);
        CHECK(contentOf(*importOf(stock(*small))) == 1);
        blank->samples.push_back({"kick", "$Int0/%Smp/kick.wav", "kick.wav"});
        blank->scenes[0].tracks[0].playback.sample = "kick";
        CHECK(contentOf(*importOf(stock(*blank))) == 0); // many projects use the same sounds
    }
    SECTION("but much deleted, or much added, is still the same project")
    {
        const auto part = importOf(packaged(*project));
        for (std::size_t t = 4; t < 16; ++t)
            part->scenes[0].tracks[t] = {};
        for (std::size_t s = 1; s < part->scenes.size(); ++s)
            part->scenes[s] = {};
        CHECK(merge(*project, *part, {16, 0.75}, found));
        CHECK(merge(*part, *project, {16, 0.75}, found));
        CHECK(merge(*project, *importOf(packaged(*project)), {16, 0.95}, found));
    }
}

TEST_CASE("stock project sidecar: an early export's insert REVERB is not taken for the plate after a save in stock",
          "[services][interop][sp16x][stock-save]")
{
    const auto project = projectStockRewrites();
    auto package = packaged(*project);
    project->scenes[0].tracks[3].insertFx[1] = {.type = model::EffectType::Reverb, .params = {0.5}};
    int track = 0;
    const std::function<void(Node&)> name = [&](Node& node) { // as releases before the plate wrote it
        const auto [base, suffix] = splitSuffix(node.type);
        if (base == "InsertFx" && suffix == 1 && track++ == 3)
            for (auto& [key, value] : node.props)
                if (key == "effectType")
                    value.s = "Reverb";
        for (auto& child : node.children)
            name(child);
    };
    name(package);
    REQUIRE(importOf(package)->scenes[0].tracks[3].insertFx[1].type == model::EffectType::PlateReverb);
    const auto settings = makeProjectSidecar(*project, package, -1, {}, true);
    REQUIRE(settings);
    auto saved = package;
    saveAsStock(saved, 0);
    auto back = importOf(saved);
    REQUIRE(restoreProjectSidecar(settings.value(), saved, *back));
    CHECK(back->scenes[0].tracks[3].insertFx[1].type == model::EffectType::Reverb);
}

TEST_CASE("stock project sidecar: a plain stock project still needs none", "[services][interop][sp16x][stock-save]")
{
    auto exported = exportTree(*std::make_unique<model::Project>(), nullptr);
    REQUIRE(exported);
    auto stock = exported->tree;
    saveAsStock(stock, 0);
    const auto project = importOf(stock);
    const auto sidecar = makeProjectSidecar(*project, stock);
    REQUIRE(sidecar);
    CHECK(sidecar->empty());
}

TEST_CASE("stock project sidecar: every step lock is in the stock file or comes back from the sidecar",
          "[services][interop][sp16x][chord-notes]")
{
    using enum model::TrackType;
    constexpr std::array kinds {Sample, Thru, Midi, As1, Plugin};
    auto source = model::newProject();
    auto& scene = source->scenes[0];
    for (std::size_t t = 0; t < kinds.size(); ++t)
    {
        scene.tracks[t].type = kinds[t];
        for (int slot = 0; slot < model::kLockSlotCount; ++slot) // spread over steps 1 and 2
        {
            const auto step = static_cast<std::uint8_t>(slot % 2);
            scene.patterns[0].cells[t][step].trig = model::Trig::Full;
            scene.patterns[0].setLock({step, static_cast<std::uint8_t>(t), static_cast<LockSlot>(slot), 1.0});
        }
    }
    const auto stock = exportOf(*source, nullptr);
    const auto sidecar = makeProjectSidecar(*source, stock.tree);
    REQUIRE(sidecar);
    auto project = importOf(stock.tree);
    REQUIRE(restoreProjectSidecar(sidecar.value(), stock.tree, *project));
    for (std::size_t t = 0; t < kinds.size(); ++t)
        for (int slot = 0; slot < model::kLockSlotCount; ++slot)
        {
            INFO("track type " << static_cast<int>(kinds[t]) << ", lock slot " << slot);
            CHECK(project->scenes[0].patterns[0].lock(slot % 2, static_cast<int>(t), static_cast<LockSlot>(slot)) != nullptr);
        }
}
