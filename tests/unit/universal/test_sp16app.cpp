// UNIVERSAL PROJECT LOADING › SP-16 APP: its TRANSIENT keeps MIX as knob 5 and CLIP (0 / 1) as knob 6; here MIX is
// knob 6 and CLIP the option (type1), and a step lock on its MIX follows MIX. What it plays differently here is in the
// stock import's report.
#include "model/LockEnds.h"
#include "services/interop/sp16/Importer.h"
#include "services/universal/sp16app/TristanSidecar.h"

#include <catch_amalgamated.hpp>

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

TEST_CASE("EMBER16: unsupported fields are reported once per feature", "[universal][sp16app][shared]")
{
    const Node pattern {"PatternData0", {{"sp16appPatternLength", Var::ofInt(160)},
                                         {"sp16appSteps", Var::ofBinary({})},
                                         {"sp16appMutes", Var::ofInt(1)},
                                         {"sp16appSolos", Var::ofInt(2)},
                                         {"sp16appEuclid", Var::ofInt(3)}}, {}};
    const Node stock {"ProjectData", {{"sp16xPluginFx0", Var::ofString("Other")},
                                       {"sp16xPluginFx1", Var::ofString("Another")}},
                      {{"SceneData0", {}, {pattern}}, {"sp16xBanks", {}, {}}}};
    auto project = model::newProject();
    MigrationReport report;
    for (int pass = 0; pass < 2; ++pass)
        restoreTristanInline(stock, *project, &report);
    CHECK(report.count(Severity::Lost) == 7);
    for (const auto* key : {"sp16appPatternLength", "sp16appSteps", "sp16appMutes", "sp16appSolos", "sp16appEuclid",
                            "sp16xPluginFx", "sp16xBanks"})
        CHECK(report.toText().find(key) != std::string::npos);
    CHECK(report.toText().find("step word 25") == std::string::npos);
}
