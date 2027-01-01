// UNIVERSAL PROJECT LOADING › SP-16 APP: its TRANSIENT keeps MIX as knob 5 and CLIP (0 / 1) as knob 6; here MIX is
// knob 6 and CLIP the option (type1), and a step lock on its MIX follows MIX. What it plays differently here is in the
// stock import's report.
#include "model/FollowRule.h"
#include "model/LockEnds.h"
#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/universal/sp16app/TristanSidecar.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

using namespace services::interop::sp16;

namespace
{
Var knobs(const std::array<double, base::kKnobs>& v)
{
    std::vector<Var> pairs;
    for (const double x : v)
        pairs.push_back(Var::ofArray({Var::ofString("None"), Var::ofDouble(x)}));
    return Var::ofArray(std::move(pairs));
}

// sp16appLockModes: 4 bytes per entry, little endian, step << 12 | track << 8 | word << 2 | mode.
Var lockModes(std::initializer_list<std::array<int, 4>> entries) // {step, track, word, mode}
{
    std::vector<std::byte> bytes;
    for (const auto& [step, track, word, mode] : entries)
    {
        const auto e = static_cast<std::uint32_t>(step << 12 | track << 8 | word << 2 | mode);
        for (int i = 0; i < 4; ++i)
            bytes.push_back(static_cast<std::byte>(e >> (8 * i) & 0xffu));
    }
    return Var::ofBinary(std::move(bytes));
}

Node project(std::vector<Node> scene)
{
    return Node {"ProjectData", {{"versionNo", Var::ofInt(3)}}, {Node {"SceneData0", {}, std::move(scene)}}};
}
} // namespace

TEST_CASE("sp16app: TRANSIENT's MIX and CLIP", "[universal][sp16app]")
{
    for (const int unit : {0, 1, 2}) // FX1, FX2 and FX3 (FX3 is a stock extension slot there)
    {
        CAPTURE(unit);
        // ATTACK +50, SUSTAIN 0, SPEED 50, OUTPUT 0 dB, MIX 40 %, CLIP ON.
        const Node fx {"InsertFx" + std::to_string(unit),
                       {{"effectType", Var::ofString("Sp16Transient")}, {"params", knobs({0.75, 0.5, 0.5, 0.5, 0.4, 1.0})}},
                       {}};
        Node stock {"ProjectData",
                    {{"versionNo", Var::ofInt(3)}},
                    {Node {"SceneData0", {}, {Node {"TrackData0", {}, {fx}}}}}};
        auto imported = importTree(stock);
        REQUIRE(imported);
        auto& p = *imported.value().project;
        // A lock on its MIX (knob 5) and one on its CLIP (knob 6), as the stock steps carry them.
        p.scenes[0].patterns[0].setLock({2, 0, model::fxLockSlot(unit, 4), 0.25, {}});
        p.scenes[0].patterns[0].setLock({2, 0, model::fxLockSlot(unit, 5), 1.0, {}});
        MigrationReport report;
        REQUIRE(restoreTristanInline(stock, p, &report) >= 1);

        const auto& slot = p.scenes[0].tracks[0].insertFx[static_cast<std::size_t>(unit)];
        CHECK(slot.type == model::EffectType::Transient);
        CHECK(slot.params[0] == Catch::Approx(0.75));
        CHECK(slot.params[4] == 0.0);
        CHECK(slot.params[5] == Catch::Approx(0.4));
        CHECK(slot.type1 == 1);
        const auto& locks = p.scenes[0].patterns[0].locks;
        REQUIRE(locks.size() == 1);
        CHECK(locks[0].slot == model::fxLockSlot(unit, 5));
        CHECK(locks[0].value == Catch::Approx(0.25));
        // The CLIP lock is gone, and CLIP with MIX below 100 % clips before the MIX here: both in the report.
        CHECK(report.count(Severity::Lost) == 1);
        CHECK(report.count(Severity::Approx) == 1);
        // A second pass (the .prj.sp16x copy of the extras: here its type and SHIFT knobs, without its knobs) leaves
        // the moved lock where it is and the knobs as they are (MIX not swapped again), and makes no note twice.
        Node again = stock;
        again.children[0].children[0].children[0].props = {{"effectType", Var::ofString("Sp16Transient")},
                                                            {"sp16Params", knobs({0, 0, 0, 0, 0, 0})}};
        REQUIRE(restoreTristanInline(again, p, &report) >= 1);
        REQUIRE(p.scenes[0].patterns[0].locks.size() == 1);
        CHECK(p.scenes[0].patterns[0].locks[0].slot == model::fxLockSlot(unit, 5));
        CHECK(slot.params[5] == Catch::Approx(0.4));
        CHECK(slot.type1 == 1);
        CHECK(report.items().size() == 2);
    }
}

TEST_CASE("sp16app: a TRANSIENT's lock modes follow its MIX lock", "[universal][sp16app]")
{
    for (const int unit : {0, 1}) // the step record's words 26–31 (FX1) and 32–37 (FX2)
    {
        CAPTURE(unit);
        const int mixWord = 26 + 6 * unit + 4, clipWord = mixWord + 1;
        const Node fx {"InsertFx" + std::to_string(unit),
                       {{"effectType", Var::ofString("Sp16Transient")}, {"params", knobs({0.5, 0.5, 0.5, 0.5, 1.0, 1.0})}},
                       {}};
        const Node modes {"PatternData0",
                          {{"sp16appLockModes", lockModes({{2, 0, mixWord, model::lockend::kLatch},
                                                           {2, 0, clipWord, model::lockend::kRing}})}},
                          {}};
        const auto stock = project({Node {"TrackData0", {}, {fx}}});
        const auto withModes = project({Node {"TrackData0", {}, {fx}}, modes});
        auto imported = importTree(stock);
        REQUIRE(imported);
        auto& p = *imported.value().project;
        p.scenes[0].patterns[0].setLock({2, 0, model::fxLockSlot(unit, 4), 0.25, {}});
        p.scenes[0].patterns[0].setLock({2, 0, model::fxLockSlot(unit, 5), 1.0, {}});
        MigrationReport report;
        for (int pass = 0; pass < 2; ++pass) // inline, then the .prj.sp16x copy
        {
            CAPTURE(pass);
            REQUIRE(restoreTristanInline(withModes, p, &report) >= 1);
            const auto& locks = p.scenes[0].patterns[0].locks;
            REQUIRE(locks.size() == 1);
            CHECK(locks[0].slot == model::fxLockSlot(unit, 5));
            CHECK(locks[0].change == model::LockChange::Hold); // LATCH: the MIX lock's, never CLIP's RING
        }
        // MIX at 100 % with a lock below it: CLIP before the MIX differs on that step.
        CHECK(report.count(Severity::Approx) == 1);
    }
}

TEST_CASE("sp16app: CLIP is noted only where MIX goes below 100 %", "[universal][sp16app]")
{
    const Node fx {"InsertFx0",
                   {{"effectType", Var::ofString("Sp16Transient")}, {"params", knobs({0.5, 0.5, 0.5, 0.5, 1.0, 1.0})}},
                   {}};
    const auto stock = project({Node {"TrackData0", {}, {fx}}});
    auto imported = importTree(stock);
    REQUIRE(imported);
    MigrationReport report;
    REQUIRE(restoreTristanInline(stock, *imported.value().project, &report) >= 1);
    CHECK(report.items().empty());
}

TEST_CASE("sp16app: an insert effect on a bus is its Sp16BusFx node", "[universal][sp16app]")
{
    const auto bus = [](std::string_view node, std::string_view stockType, std::string_view ours)
    {
        return Node {std::string(node),
                     {{"effectType", Var::ofString(std::string(stockType))}},
                     {Node {"Sp16BusFx",
                            {{"effectType", Var::ofString(std::string(ours))},
                             {"bType2", Var::ofInt(1)},
                             {"params", knobs({0.25, 0.5, 0.5, 0.5, 0.5, 0.75})}},
                            {}}}};
    };
    SECTION("read while the stock node says Off; a track REVERB is the plate")
    {
        const auto stock = project({bus("MasterFx", "Off", "TapeEcho"), bus("SendFx", "Off", "Reverb")});
        auto imported = importTree(stock);
        REQUIRE(imported);
        auto& p = *imported.value().project;
        REQUIRE(restoreTristanInline(stock, p) >= 2);
        CHECK(p.scenes[0].masterFx.type == model::EffectType::TapeEcho);
        CHECK(p.scenes[0].masterFx.params[0] == Catch::Approx(0.25));
        CHECK(p.scenes[0].sendFx.type == model::EffectType::PlateReverb);
        CHECK(p.scenes[0].sendFx.params[5] == Catch::Approx(0.75));
        REQUIRE(restoreTristanInline(stock, p) >= 0); // a second pass keeps them
        CHECK(p.scenes[0].masterFx.type == model::EffectType::TapeEcho);
    }
    SECTION("Off spelled with either prefix the stock importer accepts")
    {
        const auto stock = project({bus("MasterFx", "FxType_Off", "TapeEcho"), bus("SendFx", "EffectType_Off", "Chorus")});
        auto imported = importTree(stock);
        REQUIRE(imported);
        auto& p = *imported.value().project;
        REQUIRE(p.scenes[0].masterFx.type == model::EffectType::Off);
        restoreTristanInline(stock, p);
        CHECK(p.scenes[0].masterFx.type == model::EffectType::TapeEcho);
        CHECK(p.scenes[0].sendFx.type == model::EffectType::Chorus);
    }
    SECTION("its insert names")
    {
        const auto stock = project({bus("MasterFx", "Off", "FxType_InsertDelay"), bus("SendFx", "Off", "FxType_2BandEQ")});
        auto imported = importTree(stock);
        REQUIRE(imported);
        auto& p = *imported.value().project;
        restoreTristanInline(stock, p);
        CHECK(p.scenes[0].masterFx.type == model::EffectType::InsertDelay);
        CHECK(p.scenes[0].masterFx.type2 == 0); // KILL INPUT is this app's own: bType2 is not it
        CHECK(p.scenes[0].sendFx.type == model::EffectType::ParametricEq2);
        CHECK(p.scenes[0].sendFx.type2 == 1);
    }
    SECTION("ignored while the stock node holds a bus effect of its own")
    {
        const auto stock = project({bus("MasterFx", "FxType_Compressor", "TapeEcho")});
        auto imported = importTree(stock);
        REQUIRE(imported);
        auto& p = *imported.value().project;
        const auto before = p.scenes[0].masterFx;
        restoreTristanInline(stock, p);
        CHECK(p.scenes[0].masterFx == before);
    }
}

TEST_CASE("sp16app: DEST 2 and the envelope reach the effects it added", "[universal][sp16app]")
{
    const auto lfo = [](int dest2, int envDest)
    {
        return Node {"LfoData",
                     {{"destination2", Var::ofInt(dest2)}, {"depth2", Var::ofInt(20)},
                      {"envDestination", Var::ofInt(envDest)}, {"envDepth", Var::ofInt(-10)}},
                     {}};
    };
    const auto fx = [](int unit, std::string_view type) // knob 6 at 0: a TRANSIENT's CLIP off (nothing to note)
    {
        return Node {"InsertFx" + std::to_string(unit),
                     {{"effectType", Var::ofString(std::string(type))}, {"params", knobs({0.5, 0.5, 0.5, 0.5, 0.5, 0.0})}},
                     {}};
    };
    // Track 1: TAPE ECHO in FX1 (162 = FX1 offset 62, its TIME), TRANSIENT in FX3 (472 + 24 + 4 = its MIX in FX3).
    // Track 2: AUTO WAH's MIX in FX2 (290 = offset 90, k 5) while FX2 is empty; TRANSIENT's CLIP (472 + 5) in FX1.
    // Track 3: offset 95 (nothing there) and a CHANNEL EQ SHIFT knob (400 + 6).
    const auto stock = project({Node {"TrackData0", {}, {fx(0, "TapeEcho"), fx(2, "Sp16Transient"), lfo(162, 500)}},
                                Node {"TrackData1", {}, {fx(0, "Sp16Transient"), lfo(290, 477)}},
                                Node {"TrackData2", {}, {lfo(195, 406)}}});
    auto imported = importTree(stock);
    REQUIRE(imported);
    auto& p = *imported.value().project;
    MigrationReport report;
    REQUIRE(restoreTristanInline(stock, p, &report) >= 1);
    const auto& t = p.scenes[0].tracks;
    CHECK(t[0].lfo.destination2 == "fx1.p1");
    CHECK(t[0].lfo.depth2 == 20);
    CHECK(t[0].lfo.envelopeDestination == "fx3.p6");
    CHECK(t[1].lfo.destination2 == "fx2.p6"); // kept as the stock import keeps DEST 1, with a note
    CHECK(t[1].lfo.envelopeDestination.empty());
    CHECK(t[2].lfo.destination2.empty());
    CHECK(t[2].lfo.envelopeDestination.empty());
    CHECK(report.count(Severity::Approx) == 1);
    CHECK(report.count(Severity::Lost) == 3);
}

TEST_CASE("sp16app: the .prj.sp16x pass writes to the report, once", "[universal][sp16app]")
{
    Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}, {"sceneIndex", Var::ofInt(5)}}, {Node {"SceneData0", {}, {}}}};
    for (int i = 0; i < 2; ++i)
    {
        const auto id = std::to_string(i);
        Node playback {"PlaybackData", {{"audioSourceUrl", Var::ofString("$Int0/%Smp/voice" + id + ".wav")}}, {}};
        stock.children[0].children.push_back({"TrackData" + id, {{"pan", Var::ofInt(10 + i)}}, {std::move(playback)}});
    }
    const auto unit = [](std::string_view name, std::string_view hash)
    { return Node {"U", {{"n", Var::ofString(std::string(name))}, {"h", Var::ofString(std::string(hash))}}, {}}; };
    // A TRANSIENT with CLIP on and MIX at 40 % in FX3 of track 1, only in the sidecar (the fingerprints of the
    // unmodified units, as the stock sidecar test has them).
    const Node extra {"N",
                      {{"p", Var::ofString("SceneData0/TrackData0")}, {"at", Var::ofInt(1)}},
                      {Node {"InsertFx2",
                             {{"effectType", Var::ofString("Sp16Transient")},
                              {"params", knobs({0.5, 0.5, 0.5, 0.5, 0.4, 1.0})}},
                             {}}}};
    const Node sc {"Sp16xSidecar",
                   {{"v", Var::ofInt(1)}},
                   {{"Fp", {}, {unit("", "2628cbc2939935d1"), unit("SceneData0", "adbf74e0d69623c9"),
                                unit("SceneData0/TrackData0", "2c8a5bc3b19acbd6"),
                                unit("SceneData0/TrackData1", "2241e6b6e10466d9")}},
                    {"Ex", {}, {extra}}}};
    const auto bytes = writeContainer(sc);
    auto imported = importTree(stock);
    REQUIRE(imported);
    auto& p = *imported.value().project;
    MigrationReport report;
    REQUIRE(restoreProjectSidecar(bytes, stock, p, &report));
    CHECK(p.scenes[0].tracks[0].insertFx[2].type == model::EffectType::Transient);
    CHECK(report.count(Severity::Approx) == 1);
    // Read again (its extras already restored): still restored, and the note is not made twice.
    REQUIRE(restoreProjectSidecar(bytes, stock, p, &report));
    CHECK(report.items().size() == 1);
}

TEST_CASE("sp16app: a drum map's machine names are noted", "[universal][sp16app]")
{
    const Node scale {"ScaleSettingMidi",
                      {{"sp16DrumOn", Var::ofInt(1)},
                       {"sp16DrumMap", Var::ofString("36 38 -1 42 0 0 0 0 0 0 0 0 0 0 0 0")},
                       {"sp16DrumGuide", Var::ofString("Roland/TR-8.triggers.csv")}},
                      {}};
    Node stock {"ProjectData",
                {{"versionNo", Var::ofInt(3)}},
                {Node {"SceneData0", {}, {Node {"TrackData0", {}, {scale}}}}}};
    auto imported = importTree(stock);
    REQUIRE(imported);
    auto& p = *imported.value().project;
    MigrationReport report;
    REQUIRE(restoreTristanInline(stock, p, &report) >= 1);
    CHECK(p.scenes[0].tracks[0].midiScale.drumNotes[1] == 38);
    CHECK(report.count(Severity::Approx) == 1);
    REQUIRE_FALSE(report.items().empty());
    CHECK(report.items()[0].path == "Scene 1 › Track 1 › ScaleSettingMidi.sp16DrumGuide");

    // Without the drum map on, the guide is not noted.
    Node off = stock;
    off.children[0].children[0].children[0].props[0].second = Var::ofInt(0);
    auto plain = importTree(off);
    REQUIRE(plain);
    MigrationReport quiet;
    restoreTristanInline(off, *plain.value().project, &quiet);
    CHECK(quiet.items().empty());
}

namespace
{
bool reported(const MigrationReport& report, Severity severity, std::string_view key)
{
    return std::ranges::any_of(report.items(), [&](const auto& item) { return item.severity == severity && item.stockValue == key; });
}

// sp16appSteps: `steps` steps after 64 for each of the 16 tracks, all empty but those `fill` sets.
template <typename Fill>
Var laterSteps(int steps, Fill&& fill)
{
    std::vector<std::byte> raw;
    for (int track = 0; track < base::kTracks; ++track)
        for (int first = 0; first < steps; first += 64)
        {
            auto part = std::vector<StepRecord>(1024, StepRecord::emptyRecord());
            for (int step = 0; step < 64; ++step)
                fill(part[static_cast<std::size_t>(step)], track, first + step);
            const auto bytes = encodeStepsRaw(part);
            const auto count = static_cast<std::size_t>(std::min(64, steps - first)) * 152;
            raw.insert(raw.end(), bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(count));
        }
    return Var::ofBinary(deflateZlib(raw, 6));
}
} // namespace

TEST_CASE("EMBER16: every setting that is not used is reported once, and named for the screen", "[universal][sp16app][shared]")
{
    const Node pattern {"PatternData0", {{"sp16appMutes", Var::ofInt(0x10001)},
                                         {"sp16appSolos", Var::ofInt(0x10002)},
                                         {"sp16appEuclid", Var::ofInt(3)},
                                         {"sp16appGen", Var::ofString("1")},
                                         {"sp16appSeed", Var::ofString("2")},
                                         {"sp16appRhythm", Var::ofString("0:x")},
                                         {"sp16appMixLocks", Var::ofBinary({std::byte {1}})}}, {}};
    const Node lfo {"LfoData", {{"sp16appMod", Var::ofString("1")}}, {}};
    const Node pads {"ScaleSetting", {{"sp16appPadChords", Var::ofString("1")}, {"sp16appChords", Var::ofString("1")}}, {}};
    const Node control {"MidiCc1Data", {{"sp16Param1Guide", Var::ofString("Synth")}, {"sp16Param1Bind", Var::ofString("3,1,2,0,16383,0,0")}}, {}};
    const Node track {"TrackData0", {{"sp16xPluginFx", Var::ofString("org.test.fx")}, {"sp16Guide", Var::ofString("Guide")}},
                      {lfo, pads, {"MidiTrackData", {}, {control}}}};
    const Node played {"Sp16xPatternData16", {}, {{"PlaybackData", {{"audioSourceUrl", Var::ofString("$Int0/%Smp/a.wav")}}, {}}}};
    const Node opened {"Sp16xPatternData17", {{"Steps", Var::ofBinary(emptySteps())}}, {}}; // empty: nothing to miss
    const Node further {"Sp16xSceneData16", {}, {{"TrackData0", {}, {{"PlaybackData", {{"audioSourceUrl", Var::ofString("x.wav")}}, {}}}}}};
    const Node ribbon {"RibbonData", {}, {{"Item", {{"sp16Target", Var::ofInt(3)}}, {}}}};
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}, {"sp16appXyRoute", Var::ofString("1")},
                                      {"sp16xBanks", Var::ofBinary({std::byte {1}})}, {"sp16xSceneIndex", Var::ofInt(17)},
                                      {"sp16appNewThing", Var::ofInt(1)}},
                      {{"SceneData0", {{"sp16xImportFollow", Var::ofString("1")}}, {pattern, track, played, opened}}, further, ribbon}};
    auto project = model::newProject();
    MigrationReport report;
    for (int pass = 0; pass < 2; ++pass)
        restoreTristanInline(stock, *project, &report);
    CHECK(project->scenes[0].patterns[0].trackMutes[0]);
    CHECK(project->scenes[0].patterns[0].trackSolos[1]);
    CHECK_FALSE(reported(report, Severity::Lost, "sp16appMutes"));
    for (const auto* key : {"sp16appEuclid", "sp16appGen", "sp16appSeed", "sp16appRhythm",
                            "sp16appMixLocks", "sp16appMod", "sp16appChords", "sp16appPadChords", "sp16appXyRoute", "sp16Target",
                            "sp16xBanks", "Sp16xSceneData", "Sp16xPatternData", "sp16xPluginFx", "sp16ParamBind",
                            "sp16appNewThing"})
    {
        INFO(key);
        CHECK(reported(report, Severity::Lost, key));
        CHECK(std::ranges::count(report.items(), std::string(key), &MigrationItem::stockValue) == 1);
    }
    for (const auto* key : {"sp16Guide", "sp16ParamGuide", "sp16xSceneIndex", "sp16xImportFollow"}) // labels and places in the app
        CHECK(reported(report, Severity::Info, key));
    CHECK(report.toText().find("step word 25") == std::string::npos);
    const auto notices = report.notices();
    REQUIRE(notices.size() == 1);
    CHECK(notices[0].starts_with("EMBER16 settings that DriftOS does not use: "));
    CHECK(notices[0].find(" more.") != std::string::npos);
    CHECK(notices[0].size() < 180);

    // A project without any of them says nothing.
    MigrationReport quiet;
    restoreTristanInline({"ProjectData", {{"versionNo", Var::ofInt(3)}}, {{"SceneData0", {}, {}}}}, *project, &quiet);
    CHECK(quiet.items().empty());
    CHECK(quiet.notices().empty());
}

TEST_CASE("EMBER16: the steps after 64 are read, up to step 128", "[universal][sp16app]")
{
    const auto fill = [](StepRecord& r, int track, int step) {
        if (track == 2 && (step == 0 || step == 40 || step == 70))
        {
            r.trigger = track;
            r.value2 = 64 + step;
            if (step == 40)
                r.slots[0].value22 = 700, r.slots[0].empty = false; // pitch, in cents
        }
    };
    const auto pattern = [&](int length, int steps) {
        return Node {"PatternData0", {{"Length", Var::ofInt(64)}, {"sp16appPatternLength", Var::ofInt(length)},
                                      {"sp16appSteps", laterSteps(steps, fill)}, {"Steps", Var::ofBinary(emptySteps())}}, {}};
    };
    auto stock = project({pattern(128, 64), {"TrackData2", {{"trackMode", Var::ofString("Sample")}}, {}}});
    auto imported = importTree(stock);
    REQUIRE(imported);
    CHECK(imported->project->scenes[0].patterns[0].length == 64); // what stock firmware plays
    MigrationReport report;
    REQUIRE(restoreTristanInline(stock, *imported->project, &report) >= 2);
    const auto& read = imported->project->scenes[0].patterns[0];
    CHECK(read.length == 128);
    CHECK_FALSE(read.cells[2][64].empty());
    CHECK_FALSE(read.cells[2][104].empty());
    CHECK(read.cells[2][65].empty());
    CHECK(read.cells[1][64].empty());
    REQUIRE(read.lock(104, 2, model::LockSlot::Pitch) != nullptr);
    CHECK(read.lock(104, 2, model::LockSlot::Pitch)->value == Catch::Approx(7.0));
    CHECK(report.notices().empty());
    const auto once = read;
    restoreTristanInline(stock, *imported->project, &report);
    CHECK(read == once);

    // 256 steps: a pattern ends at 128 here, and the screen says so.
    stock = project({pattern(256, 192)});
    imported = importTree(stock);
    REQUIRE(imported);
    MigrationReport cut;
    restoreTristanInline(stock, *imported->project, &cut);
    CHECK(imported->project->scenes[0].patterns[0].length == 128);
    REQUIRE(cut.notices().size() == 1);
    CHECK(cut.notices()[0].find("pattern bars 9–16") != std::string::npos);
}

TEST_CASE("EMBER16: an effect of FX3 keeps its options, and an unknown one is reported", "[universal][sp16app]")
{
    const Node filter {"InsertFx2", {{"effectType", Var::ofString("FxType_MultiModeFilter")}, {"bType1", Var::ofString("FilterTypeHighPass")},
                                     {"bType2", Var::ofString("FilterOrder4")}, {"params", knobs({0.5, 0.5, 0.5, 0.5, 0.5, 1.0})}}, {}};
    const Node duck {"InsertFx2", {{"effectType", Var::ofString("FxType_Ducker")}, {"bType1", Var::ofString("SourceTrack5")}}, {}};
    const Node future {"InsertFx2", {{"effectType", Var::ofString("Sp16Future")}}, {}};
    const auto stock = project({{"TrackData0", {}, {filter}}, {"TrackData1", {}, {duck}}, {"TrackData2", {}, {future}}});
    auto imported = importTree(stock);
    REQUIRE(imported);
    MigrationReport report;
    restoreTristanInline(stock, *imported->project, &report);
    const auto& tracks = imported->project->scenes[0].tracks;
    CHECK(tracks[0].insertFx[2].type == model::EffectType::MultiModeFilter);
    CHECK(tracks[0].insertFx[2].type1 == 1);
    CHECK(tracks[0].insertFx[2].type2 == 1);
    CHECK(tracks[1].insertFx[2].type1 == 4);
    CHECK(tracks[2].insertFx[2].type == model::EffectType::Off);
    CHECK(reported(report, Severity::Lost, "Sp16Future"));
    CHECK(report.notices().size() == 1);
}

TEST_CASE("EMBER16: motion and follow actions without a place here are reported", "[universal][sp16app]")
{
    // Two lanes of one point: PITCH, and a knob of FX1.
    std::vector<std::byte> motion {std::byte {'M'}, std::byte {1}};
    for (const int id : {10, 105})
        for (const int b : {0, id, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0})
            motion.push_back(static_cast<std::byte>(b));
    model::FollowRule rule;
    rule.action = model::FollowAction::Goto;
    const auto packed = static_cast<std::uint32_t>(model::packFollow(rule)) | 20u << 24;
    const auto stock = project({{"PatternData0", {{"sp16appMotion", Var::ofBinary(motion)},
                                                 {"sp16xFollow", Var::ofInt(static_cast<int>(packed))}}, {}}});
    auto imported = importTree(stock);
    REQUIRE(imported);
    MigrationReport report;
    restoreTristanInline(stock, *imported->project, &report);
    CHECK(imported->project->scenes[0].tracks[0].motion.size() == 1);
    CHECK(reported(report, Severity::Lost, "sp16appMotion"));
    CHECK(reported(report, Severity::Lost, "sp16xFollow"));
    REQUIRE(report.notices().size() == 1);
    CHECK(report.notices()[0].find("some recorded motion") != std::string::npos);
    CHECK(report.notices()[0].find("follow actions to banks B–D") != std::string::npos);
}

TEST_CASE("EMBER16: v2 EQ motion does not hide the volume fade in the same pattern", "[universal][sp16app]")
{
    std::vector<std::byte> data {std::byte{'M'}, std::byte{2}};
    for (int id : {111, 30})
        for (int b : {0, id, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 128, 63, 0, 0, 0, 0})
            data.push_back(static_cast<std::byte>(b));
    const auto tree = project({{"PatternData0", {{"sp16appMotion", Var::ofBinary(data)}}, {}}});
    auto imported = importTree(tree);
    REQUIRE(imported);
    MigrationReport report;
    restoreTristanInline(tree, *imported->project, &report);
    const auto& lanes = imported->project->scenes[0].tracks[0].motion;
    REQUIRE(lanes.size() == 1);
    CHECK(lanes[0].points.size() == 2);
    CHECK(reported(report, Severity::Lost, "sp16appMotion"));
}

TEST_CASE("EMBER16 edits survive a package round trip", "[universal][sp16app]")
{
    Node slot {"Slot", {{"index", Var::ofInt(0)}, {"type", Var::ofString("Harmonize")}, {"p0", Var::ofInt(-3)}}, {}};
    Node track {"TrackData0", {{"sp16xPluginThru", Var::ofString("T5")}}, {{"Sp16MidiFx", {}, {slot}}}};
    std::vector<std::byte> motion {std::byte{'M'}, std::byte{2}};
    for (int id : {111, 30})
        for (int b : {0, id, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 128, 63})
            motion.push_back(static_cast<std::byte>(b));
    Node pattern {"PatternData0", {{"sp16appMutes", Var::ofInt(0x18000)}, {"sp16appSolos", Var::ofInt(0x10000)},
                                    {"sp16appMotion", Var::ofBinary(motion)}}, {}};
    auto tree = project({track, pattern});
    tree.props.emplace_back("sp16appXyOut", Var::ofString("on=1;ch=2;x=70;y=71;t=72"));
    auto imported = importTree(tree);
    REQUIRE(imported);
    auto& p = *imported->project;
    restoreTristanInline(tree, p);
    auto& output = p.midi.output;
    REQUIRE(output.xyChannel == 3);
    CHECK(output.xyX == 70);
    CHECK(output.xyTouch == 72);
    CHECK(p.scenes[0].tracks[0].midi.pluginThru == 5);
    auto& first = p.scenes[0].tracks[0];
    CHECK(first.midiFx[0].type == 9);
    CHECK(first.midiFx[0].values[0] == -3);
    REQUIRE(p.scenes[0].patterns[0].trackMutes[15]);
    p.scenes[0].patterns[0].trackMutes[15] = false;
    p.scenes[0].patterns[0].trackSolos[2] = true;
    output.xyChannel = 16;
    first.midi.pluginThru = 18;
    REQUIRE(first.motion.size() == 1);
    first.motion[0].points[0].value = 70;
    MigrationReport report;
    REQUIRE(updateTristanExtras(tree, p, report));
    const auto* prop = tree.children[0].children[1].prop("sp16appMotion");
    REQUIRE(prop);
    REQUIRE(prop->bin.size() == motion.size());
    CHECK(prop->bin[1] == std::byte{2});
    CHECK(std::search(prop->bin.begin(), prop->bin.end(), motion.begin() + 2, motion.begin() + 17) != prop->bin.end());
    auto reloaded = model::newProject();
    restoreTristanInline(tree, *reloaded);
    CHECK(reloaded->midi.output.xyChannel == 16);
    CHECK(reloaded->scenes[0].tracks[0].midi.pluginThru == 18);
    CHECK_FALSE(reloaded->scenes[0].patterns[0].trackMutes[15]);
    CHECK(reloaded->scenes[0].patterns[0].trackSolos[2]);
    REQUIRE(reloaded->scenes[0].tracks[0].motion.size() == 1);
    CHECK(reloaded->scenes[0].tracks[0].motion[0].points[0].value == 70);
}

TEST_CASE("EMBER16 routes are independent per scene and new, changed and cleared routes survive saves", "[universal][sp16app]")
{
    auto tree = project({{"TrackData0", {{"sp16xPluginThru", Var::ofString("M16")}}, {}},
                         {"TrackData1", {{"sp16xNoteRoute", Var::ofString("T1C16")}}, {}}});
    tree.children.push_back({"SceneData1", {}, {{"TrackData0", {{"sp16xPluginThru", Var::ofString("T6")}}, {}},
                                                 {"TrackData1", {}, {}}}});
    auto loaded = importTree(tree);
    REQUIRE(loaded);
    auto& p = *loaded->project;
    MigrationReport report;
    restoreTristanInline(tree, p, &report);
    CHECK_FALSE(reported(report, Severity::Lost, "sp16xPluginThru"));
    CHECK(p.scenes[0].tracks[0].midi.pluginThru == 32);
    CHECK(p.scenes[0].tracks[1].midi.notesTo == 16);
    CHECK(p.scenes[1].tracks[0].midi.pluginThru == 6);
    CHECK(p.scenes[1].tracks[1].midi.notesTo == 0);
    p.scenes[0].tracks[1].midi.notesTo = 0;
    p.scenes[1].tracks[1].midi.notesTo = 256;
    p.scenes[1].tracks[0].midi.pluginThru = 0;
    REQUIRE(updateTristanExtras(tree, p, report));
    auto back = model::newProject();
    restoreTristanInline(tree, *back);
    CHECK(back->scenes[0].tracks[0].midi.pluginThru == 32);
    CHECK(back->scenes[0].tracks[1].midi.notesTo == 0);
    CHECK(back->scenes[1].tracks[0].midi.pluginThru == 0);
    CHECK(back->scenes[1].tracks[1].midi.notesTo == 256);
}

TEST_CASE("Stock sidecars restore MIDI extensions without replacing stock channel mappings", "[universal][sp16app]")
{
    auto tree = project({{"TrackData0", {}, {}}});
    auto source = importTree(tree);
    REQUIRE(source);
    auto& p = *source->project;
    p.midi.output.padX[0] = 73;
    p.midi.output.xyChannel = 4;
    p.midi.output.xyInvert = 3;
    p.midi.output.pluginCapture[3] = 12;
    p.scenes[0].tracks[0].midi.notesTo = 256;
    p.scenes[1].tracks[0].midi.pluginThru = 4;
    p.scenes[1].tracks[0].midi.captureTo = 18;
    auto saved = makeProjectSidecar(p, tree);
    REQUIRE(saved);
    auto copy = importTree(tree);
    REQUIRE(copy);
    auto& q = *copy->project;
    REQUIRE(restoreProjectSidecar(saved.value(), tree, q));
    CHECK(q.midi.output == p.midi.output);
    CHECK(q.scenes[0].tracks[0].midi.notesTo == 256);
    CHECK(q.scenes[1].tracks[0].midi.pluginThru == 4);
    CHECK(q.scenes[1].tracks[0].midi.captureTo == 18);
    auto scene = makeProjectSidecar(p, tree, 1);
    REQUIRE(scene);
    auto single = importTree(tree);
    REQUIRE(single);
    REQUIRE(restoreProjectSidecar(scene.value(), tree, *single->project));
    CHECK(single->project->scenes[0].tracks[0].midi.captureTo == 18);
    CHECK(single->project->midi.output.xyChannel == 0);
    CHECK(single->project->scenes[0].tracks[3].midi.captureTo == 12);
}

TEST_CASE("A new package includes the part and instrument without needing an original EMBER16 tree",
          "[universal][sp16app][parts]")
{
    auto p = model::newProject();
    auto& t = p->scenes[0].tracks;
    t[0].type = model::TrackType::Midi;
    t[0].midi.notesTo = 35; // track 3, channel 3
    t[2].type = model::TrackType::Plugin;
    t[2].midi.pluginThru = 20; // external channel 4
    t[2].plugin.id = "org.test.keys";
    t[2].plugin.name = "Keys";
    t[2].plugin.bypass = true;
    auto saved = exportTree(*p, nullptr);
    REQUIRE(saved);
    REQUIRE(writeTristanRoutes(saved->tree, *p));
    MigrationReport report;
    updateTristanPlugins(saved->tree, *p, {}, report);
    auto copy = importTree(saved->tree);
    REQUIRE(copy);
    auto& q = *copy->project;
    restoreTristanInline(saved->tree, q, &report);
    CHECK(restoreTristanPlugins(saved->tree, q, &report) == 1);
    CHECK(q.scenes[0].tracks[0].midi.notesTo == 35);
    CHECK(q.scenes[0].tracks[2].midi.pluginThru == 20);
    CHECK(q.scenes[0].tracks[2].plugin.id == t[2].plugin.id);
    CHECK(q.scenes[0].tracks[2].plugin.bypass);
    CHECK(q.scenes[0].tracks[2].type == model::TrackType::Plugin);
}
