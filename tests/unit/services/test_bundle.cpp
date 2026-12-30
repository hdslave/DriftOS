// The native bundle: manifest + project + 16 scene chunks, dirty-only saves, damage contained to one chunk, newer
// schemas read-only, foreign files carried over, interrupted saves finished at open.
#include "services/store/Bundle.h"

#include "base/os/File.h"
#include "model/DrumPads.h"
#include "services/store/AtomicWriter.h"
#include "services/store/FreezeFiles.h"

#include <catch_amalgamated.hpp>

#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <sstream>
#include <thread>

using namespace services::store;
namespace fs = std::filesystem;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "services" / ("bundle-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

std::string readText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

std::unique_ptr<model::Project> sampleProject()
{
    auto p = model::newProject();
    p->settings.tempo = 97.5;
    p->scenes[2].name = "Verse";
    p->scenes[2].bpm = 140.0;
    auto& t = p->scenes[2].tracks[4];
    t.type = model::TrackType::As1;
    t.midi.notes = {48, 7, 0, -12};
    t.midi.bankLsb = 3;
    t.midi.synthPreset = "KORG/minilogue xd";
    t.midi.cc1[0] = {16, 40, true, {}};
    t.midi.guideLabels = {{2, model::MidiControlMode::Cc7, 16, "Modulation"}};
    auto& slices = p->scenes[2].tracks[3].slices;
    slices.gridCount = 32;
    slices.padOffset = 5;
    slices.gridStart = 120;
    slices.colours = {-1, 7};
    slices.sounds = {{.reverse = true, .pitchCents = -700, .levelTenths = -60}, {}, {.levelTenths = 25}};
    t.motion.push_back({"track.volume", 0, {{0.0, 10.0, {}}, {7.5, 120.0, {}}}, {}});
    t.motion.push_back({"plugin:1:test.pad.fx:2", 0, {{0.0, 1.0, {}}, {7.5, 9.0, {}}}, {}, true, "Pad FX", "Y", 0.0, 10.0});
    auto& pat = p->scenes[2].patterns[1];
    pat.length = 32;
    pat.cells[4][0] = {model::Trig::Full, 90, 0, 0};
    pat.cells[4][31] = {model::Trig::Half, 127, -3, 2};
    pat.setLock({31, 4, model::LockSlot::MidiNote, 72.0, model::LockChange::Hold});
    pat.setLock({0, 4, model::LockSlot::Cc2P4, 64.0, {}});
    p->scenes[15].tracks[15].insertFx[1].type = model::EffectType::Reverb;
    p->scenes[15].tracks[15].insertFx[1].params = {0.1, 0.2, 0.3, 0.4, 0.5, 0.6};
    p->midiLearn.push_back({10, 74, "fx1.p1", 3, {}});
    p->midiLearn.push_back({2, 41, "fx2.plugin", 7, "usb-b", 2, "test.effect", "cutoff"});
    p->samples.push_back({"sha256:00ff", "$Lib/Kicks/k1.wav", "k1", {}});
    return p;
}

void corrupt(const fs::path& file)
{
    std::fstream f(file, std::ios::in | std::ios::out | std::ios::binary);
    f.seekp(0);
    f.put('\xff');
}

// Simulate an older project.cbor by removing a setting and updating the manifest checksum.
void withoutProjectSetting(const fs::path& bundle, int tag)
{
    const auto chunk = bundle / "project.cbor";
    auto project = cbor::decode(base::os::readFile(chunk.string()).value()).value();
    for (auto& [key, settings] : project.map())
        if (key.asInt() == 1 && settings.isMap())
            std::erase_if(settings.map(), [tag](const auto& field) { return field.first.asInt() == tag; });
    const auto out = cbor::encode(project);
    REQUIRE(base::os::writeFileSynced(chunk.string(), out).ok());
    auto manifest = cbor::decode(base::os::readFile((bundle / "manifest.cbor").string()).value()).value();
    for (auto& [k, val] : manifest.map())
        if (k.asInt() == 4)
            for (auto& c : val.array())
                if (c.find(1)->asText() == "project.cbor")
                {
                    c.set(3, static_cast<unsigned long long>(out.size()));
                    c.set(4, static_cast<unsigned long long>(crc32c(out)));
                }
    REQUIRE(base::os::writeFileSynced((bundle / "manifest.cbor").string(), cbor::encode(manifest)).ok());
}

bool savedStockSwing(const fs::path& bundle)
{
    const auto project = cbor::decode(base::os::readFile((bundle / "project.cbor").string()).value()).value();
    const auto* settings = project.find(1);
    const auto* mark = settings != nullptr ? settings->find(18) : nullptr;
    return mark != nullptr && mark->asBool();
}
} // namespace

TEST_CASE("bundle: a project saves into 18 files and opens as saved", "[services][bundle]")
{
    const auto dir = scratch("roundtrip");
    const auto bundle = dir / "Song.sixteen";
    const auto p = sampleProject();
    p->midi.output.programPerPattern = true;
    p->settings.masterVolumePerScene = true;
    p->scenes[2].masterVolume = 0;
    p->scenes[14].masterVolume = 74;
    p->scenes[0].patterns[0].midiPrograms[0] = {.bankMsb = 127, .program = 0};
    p->scenes[14].patterns[15].midiPrograms[15] = {.bankLsb = 127, .program = 127};
    REQUIRE(saveBundle(*p, bundle).ok());
    CHECK(fs::is_regular_file(bundle / "manifest.cbor"));
    CHECK(fs::is_regular_file(bundle / "project.cbor"));
    CHECK(fs::is_regular_file(bundle / "scene-01.cbor"));
    CHECK(fs::is_regular_file(bundle / "scene-16.cbor"));
    CHECK(std::distance(fs::directory_iterator(bundle), fs::directory_iterator()) == 18);
    CHECK(fs::file_size(bundle / "scene-16.cbor") < 160); // an untouched scene holds only its palette colours

    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().report.warnings.empty());
    CHECK_FALSE(opened.value().readOnly);
    CHECK(*opened.value().project == *p);
    // Saving what was opened gives the same bytes (deterministic).
    const auto before = readText(bundle / "scene-03.cbor");
    REQUIRE(saveBundle(*opened.value().project, bundle).ok());
    CHECK(readText(bundle / "scene-03.cbor") == before);
}

TEST_CASE("bundle: eight-bar patterns reopen with their last trigger, lock and loop", "[services][bundle]")
{
    const auto bundle = scratch("eight-bars") / "Long.sixteen";
    auto p = sampleProject();
    auto& pattern = p->scenes[2].patterns[1];
    pattern.length = 128;
    pattern.cells[4][127] = {model::Trig::Half, 61, -7, 2};
    pattern.setLock({127, 4, model::LockSlot::Volume, 77.0, model::LockChange::Hold});
    pattern.loops.start[4] = 64;
    pattern.loops.length[4] = 64;
    REQUIRE(saveBundle(*p, bundle));

    auto opened = openBundle(bundle);
    REQUIRE(opened);
    CHECK(opened.value().report.warnings.empty());
    CHECK(*opened.value().project == *p);
}

TEST_CASE("bundle: the delays' MODE (the slot's type1) saves and opens in every slot and in a slot's memory",
          "[services][bundle]")
{
    const auto dir = scratch("delay-mode");
    const auto bundle = dir / "Delay.sixteen";
    auto p = model::newProject();
    auto& sc = p->scenes[2];
    auto& ins = sc.tracks[4].insertFx;
    ins[0].type = ins[1].type = model::EffectType::InsertDelay;
    ins[1].type1 = 1; // TAPE on FX2, DIGITAL on FX1
    sc.sendFx.type = sc.masterFx.type = model::EffectType::SendDelay;
    sc.sendFx.type1 = sc.masterFx.type1 = 1;
    // a delay set to TAPE, then replaced by REVERB in the same slot: its settings wait in the slot's memory (FX-007)
    auto& other = sc.tracks[5].insertFx[0];
    other.type = model::EffectType::Reverb;
    model::EffectSettings kept;
    kept.type = model::EffectType::InsertDelay;
    kept.type1 = 1;
    other.memory.push_back(kept);
    REQUIRE(saveBundle(*p, bundle).ok());
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    const auto& back = opened.value().project->scenes[2];
    CHECK(back.tracks[4].insertFx[0].type1 == 0);
    CHECK(back.tracks[4].insertFx[1].type1 == 1);
    CHECK(back.sendFx.type1 == 1);
    CHECK(back.masterFx.type1 == 1);
    REQUIRE(back.tracks[5].insertFx[0].memory.size() == 1);
    CHECK(back.tracks[5].insertFx[0].memory[0].type == model::EffectType::InsertDelay);
    CHECK(back.tracks[5].insertFx[0].memory[0].type1 == 1);
    CHECK(*opened.value().project == *p);
}

TEST_CASE("bundle: a save rewrites only the dirty chunks", "[services][bundle]")
{
    const auto dir = scratch("dirty");
    const auto bundle = dir / "Song.sixteen";
    auto p = sampleProject();
    REQUIRE(saveBundle(*p, bundle).ok());
    const auto scene1 = fs::last_write_time(bundle / "scene-01.cbor");
    const auto project = fs::last_write_time(bundle / "project.cbor");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    p->scenes[3].tracks[0].volume = 64;
    Dirty dirty = Dirty::none();
    dirty.scenes.set(3);
    REQUIRE(saveBundle(*p, bundle, {dirty, "2"}).ok());
    CHECK(fs::last_write_time(bundle / "scene-01.cbor") == scene1);  // carried over (a hard link)
    CHECK(fs::last_write_time(bundle / "project.cbor") == project);
    CHECK(fs::last_write_time(bundle / "scene-04.cbor") != scene1);
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().report.warnings.empty());
    CHECK(*opened.value().project == *p);

    // A project-only save keeps the same CBOR layout, including unrecognised future fields.
    const auto scene4 = fs::last_write_time(bundle / "scene-04.cbor");
    p->settings.tempo = 115;
    p->unknown.fields.emplace_back(100, cbor::encode(cbor::Value("kept")));
    auto expected = toCbor(*p);
    std::erase_if(expected.map(), [](const auto& field) { return field.first.asInt() == 3; }); // scenes have their own chunks
    dirty = Dirty::none();
    dirty.project = true;
    REQUIRE(saveBundle(*p, bundle, {.dirty = dirty}));
    const auto bytes = base::os::readFile((bundle / "project.cbor").string());
    REQUIRE(bytes);
    CHECK(bytes.value() == cbor::encode(expected));
    CHECK(fs::last_write_time(bundle / "scene-04.cbor") == scene4);
    opened = openBundle(bundle);
    REQUIRE(opened);
    CHECK(*opened.value().project == *p);
}

TEST_CASE("bundle: a damaged scene costs that scene, not the project", "[services][bundle]")
{
    const auto dir = scratch("damage");
    const auto bundle = dir / "Song.sixteen";
    const auto p = sampleProject();
    REQUIRE(saveBundle(*p, bundle).ok());
    corrupt(bundle / "scene-03.cbor");
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    const auto& o = opened.value();
    REQUIRE(o.report.warnings.size() >= 1);
    CHECK(o.report.warnings[0].find("scene-03.cbor does not match its checksum") != std::string::npos);
    CHECK(o.project->scenes[15].tracks[15].insertFx[1].type == model::EffectType::Reverb); // the rest is there
    CHECK(o.project->settings.tempo == 97.5);
    CHECK(o.project->scenes[2].tracks[4].type == model::TrackType::Sample); // scene 3 fell back to defaults

    fs::remove(bundle / "scene-07.cbor");
    auto missing = openBundle(bundle);
    REQUIRE(missing.ok());
    bool reported = false;
    for (const auto& w : missing.value().report.warnings)
        reported = reported || w.find("scene-07.cbor cannot be read") != std::string::npos;
    CHECK(reported);
}

TEST_CASE("bundle: a chunk from a newer build opens read-only", "[services][bundle]")
{
    const auto dir = scratch("newer");
    const auto bundle = dir / "Song.sixteen";
    REQUIRE(saveBundle(*sampleProject(), bundle).ok());
    // Rewrite the manifest with scene 5 at schema 9.
    auto bytes = base::os::readFile((bundle / "manifest.cbor").string());
    REQUIRE(bytes.ok());
    auto v = cbor::decode(bytes.value()).value();
    for (auto& [k, val] : v.map())
        if (k.asInt() == 4)
            for (auto& c : val.array())
                if (c.find(1)->asText() == "scene-05.cbor")
                    c.set(2, 9);
    v.set(3, "2.9");
    const auto out = cbor::encode(v);
    REQUIRE(base::os::writeFileSynced((bundle / "manifest.cbor").string(), out).ok());
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().readOnly);
    CHECK(opened.value().readOnlyReason.find("2.9") != std::string::npos);
    CHECK(opened.value().readOnlyReason.find("scene-05.cbor schema 9") != std::string::npos);
}

TEST_CASE("bundle: values this build does not name are counted by chunk, and the project opens editable",
          "[services][bundle][enum-values]")
{
    // A newer build's values (written here as the numbers they are) keep their defaults: a save that rewrites their
    // chunk replaces them, one that carries the chunk over keeps them.
    const auto dir = scratch("unknown-values");
    const auto bundle = dir / "Song.sixteen";
    auto project = sampleProject();
    project->scenes[4].tracks[2].insertFx[0].type = static_cast<model::EffectType>(99);
    project->settings.patternQuantize = static_cast<model::QuantizeUnit>(77);
    REQUIRE(saveBundle(*project, bundle).ok());
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK_FALSE(opened.value().readOnly);
    CHECK(opened.value().readOnlyReason.empty());
    CHECK(opened.value().report.unknownValues == 2);
    CHECK(opened.value().report.damaged == 0);
    std::array<int, 1 + base::kScenes> expected {};
    expected[0] = 1; // project.cbor: PATTERN QUANTIZE
    expected[5] = 1; // scene-05.cbor: the effect
    CHECK(opened.value().unknownValues == expected);

    SaveOptions projectOnly;
    projectOnly.dirty = Dirty::none();
    projectOnly.dirty.project = true;
    REQUIRE(saveBundle(*opened.value().project, bundle, projectOnly).ok());
    auto again = openBundle(bundle);
    REQUIRE(again.ok());
    expected[0] = 0;
    CHECK(again.value().unknownValues == expected);
    CHECK(again.value().report.unknownValues == 1);
}

TEST_CASE("bundle: a project.cbor of schema 1 opens with its SWING 50–75 read as 0–50 % of a step",
          "[services][bundle][project-io]")
{
    const auto dir = scratch("swing1");
    const auto bundle = dir / "Song.sixteen";
    // ... then, saved without the unit's SWING mark, as the unit's % (three times the number).
    for (const auto& [stored, opens] : {std::pair {60, 60}, std::pair {75, 150}, std::pair {0, 0}, std::pair {50, 0},
                                        std::pair {-1, 0}, std::pair {49, 0}, std::pair {76, 150},
                                        std::pair {std::numeric_limits<int>::min(), 0},
                                        std::pair {std::numeric_limits<int>::max(), 150}})
    {
        auto p = sampleProject();
        p->settings.swing = stored; // as 0.2.1 wrote it (0 = never written: 0.2.1's default 50)
        REQUIRE(saveBundle(*p, bundle).ok());
        withoutProjectSetting(bundle, 18); // stockSwing
        auto bytes = base::os::readFile((bundle / "manifest.cbor").string());
        REQUIRE(bytes.ok());
        auto v = cbor::decode(bytes.value()).value();
        for (auto& [k, val] : v.map())
            if (k.asInt() == 4)
                for (auto& c : val.array())
                    if (c.find(1)->asText() == "project.cbor")
                        c.set(2, 1);
        REQUIRE(base::os::writeFileSynced((bundle / "manifest.cbor").string(), cbor::encode(v)).ok());
        auto opened = openBundle(bundle);
        REQUIRE(opened.ok());
        CHECK(opened.value().project->settings.swing == opens);
        CHECK(opened->report.damaged == (stored != 0 && (stored < 50 || stored > 75) ? 1 : 0));
        CHECK_FALSE(opened.value().readOnly);
    }
}

namespace
{
// A scene chunk as saved (its Scene::stockMixerLocks says whether it holds the unit's reading).
model::Scene savedScene(const fs::path& bundle, int scene)
{
    auto bytes = base::os::readFile((bundle / sceneChunkName(scene)).string());
    REQUIRE(bytes.ok());
    model::Scene out;
    DecodeReport report;
    fromCbor(cbor::decode(bytes.value()).value(), out, report, "");
    REQUIRE(report.warnings.empty());
    return out;
}

// The bundle as a build before importer 12 wrote it: no scene says it holds the unit's reading (or OFF SET in 1/48
// step).
void asOlderBuild(const fs::path& bundle)
{
    auto bytes = base::os::readFile((bundle / "manifest.cbor").string());
    REQUIRE(bytes.ok());
    auto v = cbor::decode(bytes.value()).value();
    for (auto& [k, val] : v.map())
        if (k.asInt() == 4)
            for (auto& c : val.array())
                for (int s = 0; s < base::kScenes; ++s)
                    if (c.find(1)->asText() == sceneChunkName(s))
                    {
                        auto scene = savedScene(bundle, s);
                        scene.stockMixerLocks = false;
                        scene.stockOffsets = false;
                        const auto out = cbor::encode(toCbor(scene));
                        REQUIRE(base::os::writeFileSynced((bundle / sceneChunkName(s)).string(), out).ok());
                        c.set(3, static_cast<unsigned long long>(out.size()));
                        c.set(4, static_cast<unsigned long long>(crc32c(out)));
                    }
    REQUIRE(base::os::writeFileSynced((bundle / "manifest.cbor").string(), cbor::encode(v)).ok());
}
} // namespace

TEST_CASE("bundle: an older stock import's scenes open with VOLUME and SEND AMOUNT as the unit reads them",
          "[services][bundle]")
{
    using model::LockSlot;
    using model::TrackType;
    const auto dir = scratch("mixer-locks");
    const auto bundle = dir / "Song.sixteen";
    // As importers before 12 left a stock file: what the unit plays as VOLUME held as SEND AMOUNT, and the other way
    // round, in scenes 1 and 2, on SAMPLE, THRU, MIDI, AS-1 and PLUGIN tracks (MIDI and AS-1 have no such words);
    // scene 3 holds only a note, scene 4 only a MIDI track's VOLUME lock.
    const auto older = [](std::string format, int importer) {
        auto p = model::newProject();
        p->origin.format = std::move(format);
        p->origin.importer = importer;
        for (const int s : {0, 1})
        {
            auto& scene = p->scenes[static_cast<std::size_t>(s)];
            scene.tracks[1].type = TrackType::Thru;
            scene.tracks[2].type = TrackType::Midi;
            scene.tracks[3].type = TrackType::As1;
            scene.tracks[4].type = TrackType::Plugin;
            auto& pattern = scene.patterns[3];
            for (std::uint8_t t = 0; t < 5; ++t)
            {
                pattern.setLock({2, t, LockSlot::SendAmount, 10.0 + t});
                pattern.setLock({2, t, LockSlot::Pan, -5.0});
                pattern.setLock({6, t, LockSlot::Volume, 60.0 + t, model::LockChange::Hold});
            }
        }
        p->scenes[2].patterns[0].cells[0][0].trig = model::Trig::Full;
        p->scenes[3].tracks[2].type = TrackType::Midi;
        p->scenes[3].patterns[0].setLock({0, 2, LockSlot::Volume, 70.0});
        return p;
    };
    const auto imported = [&] { return older("sp16-prj", kStockMixerLockImporter - 1); };
    auto expected = imported();
    for (const int s : {0, 1})
        for (const std::uint8_t t : {0, 1, 4})
        {
            auto& pattern = expected->scenes[static_cast<std::size_t>(s)].patterns[3];
            REQUIRE(pattern.clearLock(2, t, LockSlot::SendAmount));
            REQUIRE(pattern.clearLock(6, t, LockSlot::Volume));
            pattern.setLock({2, t, LockSlot::Volume, 10.0 + t});
            pattern.setLock({6, t, LockSlot::SendAmount, 60.0 + t, model::LockChange::Hold});
        }

    REQUIRE(saveBundle(*imported(), bundle).ok());
    asOlderBuild(bundle);
    REQUIRE_FALSE(savedScene(bundle, 0).stockMixerLocks);
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().report.warnings.empty());
    CHECK_FALSE(opened.value().readOnly);
    for (const auto& pattern : opened.value().project->scenes[0].patterns)
        CHECK(std::is_sorted(pattern.locks.begin(), pattern.locks.end(), model::StepLock::before));
    CHECK(*opened.value().project == *expected);

    // A scene saved since says so: it does not convert again, a scene not saved does (at every open until saved), and
    // neither does one added since (IMPORT SCENE reads the unit's words).
    opened.value().project->scenes[5].patterns[0].setLock({0, 0, LockSlot::Volume, 40.0});
    expected->scenes[5].patterns[0].setLock({0, 0, LockSlot::Volume, 40.0});
    Dirty dirty = Dirty::none();
    dirty.scenes.set(0);
    dirty.scenes.set(5);
    REQUIRE(saveBundle(*opened.value().project, bundle, {.dirty = dirty}).ok());
    CHECK(savedScene(bundle, 0).stockMixerLocks);
    CHECK_FALSE(savedScene(bundle, 1).stockMixerLocks);
    CHECK(savedScene(bundle, 5).stockMixerLocks);
    auto again = openBundle(bundle);
    REQUIRE(again.ok());
    CHECK(*again.value().project == *expected);
    REQUIRE(saveBundle(*again.value().project, bundle).ok());
    CHECK(savedScene(bundle, 1).stockMixerLocks);
    CHECK(savedScene(bundle, 2).stockMixerLocks); // a lock an older build adds to it later is not converted
    CHECK(savedScene(bundle, 3).stockMixerLocks);
    CHECK_FALSE(savedScene(bundle, 9).stockMixerLocks);
    CHECK(*openBundle(bundle).value().project == *expected);

    // A project made here and one imported by importer 12 hold the unit's reading: opened as saved, no scene marked.
    // An empty scene is saved as a native project's (the project list counts scenes by their size).
    const auto native = dir / "Native.sixteen";
    for (const auto& [format, importer] :
         {std::pair {std::string {}, 0}, std::pair {std::string("sp16-prj"), kStockMixerLockImporter}})
    {
        INFO("format '" << format << "' importer " << importer);
        const auto p = older(format, importer);
        REQUIRE(saveBundle(*p, native).ok());
        CHECK_FALSE(savedScene(native, 0).stockMixerLocks);
        const auto same = openBundle(native);
        REQUIRE(same.ok());
        CHECK(*same.value().project == *p);
    }
    CHECK(readText(bundle / "scene-10.cbor") == readText(native / "scene-10.cbor"));
}

TEST_CASE("bundle: an earlier build's OFF SET in 1/24 step opens in 1/48 step, once", "[services][bundle][offset]")
{
    using model::LockSlot;
    const auto dir = scratch("offsets");
    const auto bundle = dir / "Song.sixteen";
    // As an earlier build saved them, in 1/24 step: a track's OFF SET, a cell's micro timing and OFF SET locks (the
    // ends, ±24, a whole step, and between); scene 3 holds only a note.
    auto older = model::newProject();
    for (const int s : {0, 1})
    {
        auto& scene = older->scenes[static_cast<std::size_t>(s)];
        scene.tracks[2].seq.offset = -5;
        scene.tracks[3].seq.offset = 24;
        auto& pattern = scene.patterns[4];
        pattern.cells[1][3].trig = model::Trig::Full;
        pattern.cells[1][3].offset = 23;
        pattern.cells[1][5].offset = -24;
        pattern.setLock({7, 1, LockSlot::Offset, -24.0});
        pattern.setLock({8, 1, LockSlot::Offset, 11.0});
        pattern.setLock({9, 1, LockSlot::Offset, 0.0});
        pattern.setLock({9, 1, LockSlot::Volume, 24.0}); // not an OFF SET: kept
        scene.tracks[5].motion.push_back({.param = "seq.offset", .pattern = 4, .points = {{0.0, -24.0}, {2.0, 5.0}}});
        scene.tracks[5].motion.push_back({.param = "track.volume", .pattern = 4, .points = {{0.0, 12.0}}}); // kept
    }
    older->scenes[6].tracks[0].motion.push_back({.param = "seq.offset", .pattern = 0, .points = {{1.0, 3.0}}});
    older->scenes[2].patterns[0].cells[0][0].trig = model::Trig::Full;
    auto expected = model::newProject();
    *expected = *older;
    for (const int s : {0, 1})
    {
        auto& scene = expected->scenes[static_cast<std::size_t>(s)];
        scene.tracks[2].seq.offset = -10;
        scene.tracks[3].seq.offset = 47; // a whole step is more than ±47 reaches
        auto& pattern = scene.patterns[4];
        pattern.cells[1][3].offset = 46;
        pattern.cells[1][5].offset = -47;
        pattern.setLock({7, 1, LockSlot::Offset, -47.0});
        pattern.setLock({8, 1, LockSlot::Offset, 22.0});
        scene.tracks[5].motion[0].points = {{0.0, -47.0}, {2.0, 10.0}};
    }
    expected->scenes[6].tracks[0].motion[0].points = {{1.0, 6.0}}; // a scene holding only an OFFSET lane

    REQUIRE(saveBundle(*older, bundle).ok());
    asOlderBuild(bundle);
    REQUIRE_FALSE(savedScene(bundle, 0).stockOffsets);
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().report.warnings.empty());
    CHECK(*opened.value().project == *expected);

    // A scene saved since says so and does not convert again; one not saved does (at every open until saved). A scene
    // without an OFF SET is not marked: it keeps its size.
    Dirty dirty = Dirty::none();
    dirty.scenes.set(0);
    dirty.scenes.set(2);
    REQUIRE(saveBundle(*opened.value().project, bundle, {.dirty = dirty}).ok());
    CHECK(savedScene(bundle, 0).stockOffsets);
    CHECK_FALSE(savedScene(bundle, 1).stockOffsets);
    CHECK_FALSE(savedScene(bundle, 2).stockOffsets);
    CHECK_FALSE(savedScene(bundle, 6).stockOffsets); // not saved since
    auto again = openBundle(bundle);
    REQUIRE(again.ok());
    CHECK(*again.value().project == *expected);
    REQUIRE(saveBundle(*again.value().project, bundle).ok());
    CHECK(savedScene(bundle, 1).stockOffsets);
    CHECK(savedScene(bundle, 6).stockOffsets);
    CHECK_FALSE(savedScene(bundle, 9).stockOffsets);
    CHECK(*openBundle(bundle).value().project == *expected);

    // This build's own values are not converted, the furthest included.
    auto native = model::newProject();
    native->scenes[0].tracks[0].seq.offset = -47;
    native->scenes[0].patterns[0].setLock({0, 0, LockSlot::Offset, 47.0});
    native->scenes[0].patterns[0].cells[0][0].offset = 1;
    const auto own = dir / "Own.sixteen";
    REQUIRE(saveBundle(*native, own).ok());
    CHECK(savedScene(own, 0).stockOffsets);
    CHECK(*openBundle(own).value().project == *native);
    CHECK(readText(bundle / "scene-10.cbor") == readText(own / "scene-10.cbor"));
}

TEST_CASE("bundle: a Foundry track with SET SCALE untouched opens with its drums on the pads", "[services][bundle][foundry]")
{
    const auto bundle = scratch("foundry-pads") / "Song.sixteen";
    auto p = sampleProject();
    auto& tracks = p->scenes[1].tracks;
    for (const std::size_t t : {0u, 1u, 2u, 3u})
    {
        tracks[t].type = model::TrackType::Plugin;
        tracks[t].plugin.id = "com.hdslave.foundry";
    }
    tracks[1].midiScale.rootNote = 48;                    // changed by the player
    tracks[2].plugin.id = "org.example.synth";            // another instrument
    tracks[3].midiScale = model::drums::foundryPadMap();  // had the map, and then a scale of the player's
    tracks[3].midiScale.type = 0;
    p->scenes[1].patterns[0].cells[0][4].trig = model::Trig::Full;
    p->scenes[1].patterns[0].setLock({4, 0, model::LockSlot::MidiNote, 66.0, {}});
    REQUIRE(saveBundle(*p, bundle).ok());
    auto expected = std::make_unique<model::Project>(*p);
    expected->scenes[1].tracks[0].midiScale = model::drums::foundryPadMap();
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(*opened.value().project == *expected); // nothing else, the stored steps included
    CHECK(opened.value().report.damaged == 0);
    CHECK(*openBundle(bundle).value().project == *expected); // not saved since: again
    REQUIRE(saveBundle(*opened.value().project, bundle).ok());
    CHECK(*openBundle(bundle).value().project == *expected);
}

TEST_CASE("bundle: SWING counts the unit's %; an earlier build's converts once", "[services][bundle][swing]")
{
    const auto dir = scratch("stock-swing");
    // An earlier build counted % of a step: 20 then is the unit's 60 %, 75 (its most) 225 %. A stock project an
    // importer before 14 read holds the stock file's own number (52): it stays. A SWING of 0 is not marked.
    struct Case
    {
        int stored, opens;
        const char* format;
        int importer;
    };
    for (const auto& c : {Case {20, 60, "", 0}, Case {75, 225, "", 0}, Case {0, 0, "", 0},
                          Case {52, 52, "sp16-prj", 13}, Case {52, 156, "freesp16", 3}})
    {
        INFO(c.stored << " " << c.format << " " << c.importer);
        const auto bundle = dir / "Song.sixteen";
        auto p = sampleProject();
        p->settings.swing = c.stored;
        p->origin.format = c.format;
        p->origin.importer = c.importer;
        REQUIRE(saveBundle(*p, bundle).ok());
        CHECK(savedStockSwing(bundle) == (c.stored != 0));
        withoutProjectSetting(bundle, 18); // stockSwing
        auto opened = openBundle(bundle);
        REQUIRE(opened.ok());
        CHECK(opened.value().project->settings.swing == c.opens);
        CHECK_FALSE(opened.value().project->settings.stockSwing);
        // Not saved since: it converts again, from the same number.
        CHECK(openBundle(bundle).value().project->settings.swing == c.opens);
        // Saved: marked, and it opens as it is.
        Dirty dirty = Dirty::none();
        dirty.project = true;
        REQUIRE(saveBundle(*opened.value().project, bundle, {.dirty = dirty}).ok());
        CHECK(savedStockSwing(bundle) == (c.opens != 0));
        auto marked = openBundle(bundle);
        REQUIRE(marked.ok());
        CHECK(marked.value().project->settings.swing == c.opens);
        CHECK_FALSE(marked.value().project->settings.stockSwing); // the mark is the file's, never the model's
    }
    // This build's own value is not converted, the furthest included.
    const auto own = dir / "Own.sixteen";
    auto p = sampleProject();
    p->settings.swing = 225;
    REQUIRE(saveBundle(*p, own).ok());
    CHECK(openBundle(own).value().project->settings.swing == 225);
}

TEST_CASE("bundle: retrigger swing round-trips and older projects keep straight repeats", "[services][bundle][swing]")
{
    const auto dir = scratch("retrigger-swing");
    const auto bundle = dir / "Song.sixteen";
    auto p = model::newProject();
    REQUIRE(p->settings.retriggerSwing);
    p->settings.swing = 150;
    p->settings.masterVolumePerScene = true;
    REQUIRE(saveBundle(*p, bundle).ok());
    CHECK(openBundle(bundle).value().project->settings.retriggerSwing);
    withoutProjectSetting(bundle, 23); // retriggerSwing
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().project->settings.swing == 150);
    CHECK(opened.value().project->settings.masterVolumePerScene);
    CHECK_FALSE(opened.value().project->settings.retriggerSwing);
}

TEST_CASE("bundle: other files and a newer build's chunks survive saves", "[services][bundle]")
{
    const auto dir = scratch("carry");
    const auto bundle = dir / "Song.sixteen";
    auto p = sampleProject();
    REQUIRE(saveBundle(*p, bundle).ok());
    fs::create_directories(bundle / "samples");
    std::ofstream(bundle / "samples" / "k1.wav") << "RIFF";
    fs::create_directories(bundle / "source");
    std::ofstream(bundle / "source" / "original.prj") << "vltrgzip";
    p->settings.swing = 60;
    REQUIRE(saveBundle(*p, bundle).ok());
    CHECK(readText(bundle / "samples" / "k1.wav") == "RIFF");
    CHECK(readText(bundle / "source" / "original.prj") == "vltrgzip");
    CHECK(openBundle(bundle).value().project->settings.swing == 60);
}

TEST_CASE("bundle: a recording or a plug-in state that the bundle has already is not written again", "[services][bundle]")
{
    const auto dir = scratch("kept-by-name");
    const auto bundle = dir / "Song.sixteen";
    const auto source = dir / "session" / "ab.clapstate";
    const auto put = [&](const std::string& text) {
        fs::create_directories(source.parent_path());
        fs::remove(source);
        std::ofstream(source, std::ios::binary) << text;
    };
    const auto p = sampleProject();
    const std::string recorded = "a recording";
    const auto recording = freeze::create(std::as_bytes(std::span(recorded.data(), recorded.size())));
    REQUIRE(recording.ok());
    auto& track = p->scenes[1].tracks[0];
    track.type = model::TrackType::Plugin;
    track.plugin.id = "test.synth";
    track.plugin.frozen.emplace().audio = recording.value();
    SaveOptions options;
    options.folders.push_back({"plugins", {{"ab.clapstate", source}}});
    put("state");
    REQUIRE(saveBundle(*p, bundle, options).ok());
    const auto state = bundle / "plugins" / "ab.clapstate";
    const auto frozen = bundle / "frozen" / (recording.value().id + ".wav");
    const auto inode = [](const fs::path& file) {
        struct stat st {};
        REQUIRE(::stat(file.c_str(), &st) == 0);
        return st.st_ino;
    };
    // The bundle's own files, as on a disk without links.
    for (const auto& file : {state, frozen})
    {
        fs::copy_file(file, file.string() + ".copy");
        fs::rename(file.string() + ".copy", file);
    }
    const auto stateWas = inode(state), frozenWas = inode(frozen);
    REQUIRE(saveBundle(*p, bundle, options).ok());
    CHECK(inode(state) == stateWas);
    CHECK(inode(frozen) == frozenWas);
    CHECK(readText(state) == "state");
    CHECK(readText(frozen) == recorded);

    std::ofstream(state, std::ios::binary) << "st"; // cut short, by whatever
    REQUIRE(saveBundle(*p, bundle, options).ok());
    CHECK(readText(state) == "state");
    options.folders[0].files.clear(); // no longer the project's
    REQUIRE(saveBundle(*p, bundle, options).ok());
    CHECK_FALSE(fs::exists(state));
    CHECK(readText(frozen) == recorded);
}

TEST_CASE("bundle: what is not a project is refused, an interrupted save is finished", "[services][bundle]")
{
    const auto dir = scratch("refuse");
    CHECK_FALSE(openBundle(dir / "Nothing.sixteen").ok());
    fs::create_directories(dir / "Empty.sixteen");
    const auto r = openBundle(dir / "Empty.sixteen");
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message == "This is not a project (no manifest)");

    const auto bundle = dir / "Song.sixteen";
    REQUIRE(saveBundle(*sampleProject(), bundle).ok());
    fs::rename(bundle, AtomicWriter::sealedOf(bundle)); // killed between move-old and install
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK_FALSE(opened.value().recovery.empty());
    CHECK(opened.value().project->settings.tempo == 97.5);
}

TEST_CASE("bundle: crc32c is the Castagnoli CRC", "[services][bundle]")
{
    const std::string check = "123456789";
    CHECK(crc32c({reinterpret_cast<const std::byte*>(check.data()), check.size()}) == 0xE3069283u);
}

#include "services/store/JsonDump.h"

TEST_CASE("bundle: the JSON dump names fields and shows only what differs", "[services][bundle]")
{
    const auto p = sampleProject();
    const auto json = dumpJson(*p);
    CHECK(json.find("\"tempo\": 97.5") != std::string::npos);
    CHECK(json.find("\"name\": \"Verse\"") != std::string::npos);
    CHECK(json.find("\"notes\": [48, 7, 0, -12, 0, 0, 0, 0]") != std::string::npos);
    CHECK(json.find("\"masterVolume\"") == std::string::npos); // a default
    CHECK(dumpJson(model::Project {}) == "{}\n");
    CHECK(dumpJson(*model::newProject()).find("\"colour\": 15") != std::string::npos); // track 16's palette colour
    CHECK(dumpJson(*model::newProject(), {.full = true}).find("\"masterVolume\": 100") != std::string::npos);
    model::Track t;
    t.unknown.fields.push_back({77, {std::byte {0x18}, std::byte {0x2a}}});
    CHECK(dumpJson(t) == "{\n  \"#77\": \"cbor:182a\"\n}\n");
}

TEST_CASE("bundle: a value set back to the member default reopens as set, not as newProject()'s", "[services][bundle]")
{
    const auto bundle = scratch("defaults") / "Song.sixteen";
    auto p = model::newProject();
    p->scenes[1].tracks[8].colour = 0; // newProject() gives track 9 palette colour 8
    p->scenes[2].colour = -1;          // and scene 3 colour 2
    REQUIRE(saveBundle(*p, bundle).ok());
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().project->scenes[1].tracks[8].colour == 0);
    CHECK(opened.value().project->scenes[2].colour == -1);
    CHECK(opened.value().project->scenes[1].tracks[7].colour == 7);
    CHECK(*opened.value().project == *p);
}

TEST_CASE("bundle: valid CBOR with a bad size or checksum keeps the affected chunk at defaults",
          "[services][bundle][project-io]")
{
    const bool size = GENERATE(false, true);
    const auto bundle = scratch(size ? "size" : "checksum") / "Song.sixteen";
    const auto p = sampleProject();
    REQUIRE(saveBundle(*p, bundle));
    const auto file = (bundle / "scene-03.cbor").string();
    const auto original = base::os::readFile(file);
    REQUIRE(original);
    auto scene = cbor::decode(original.value());
    REQUIRE(scene);
    scene->set(1, size ? "Shorter verse" : "Nerse");
    const auto changed = cbor::encode(scene.value());
    REQUIRE(cbor::decode(changed));
    REQUIRE((changed.size() != fs::file_size(file)) == size);
    REQUIRE(base::os::writeFileSynced(file, changed));
    const auto opened = openBundle(bundle);
    REQUIRE(opened);
    CHECK(opened->report.damaged == 1);
    CHECK(opened->project->scenes[2].name.empty());
    CHECK(opened->project->scenes[2].tracks[4].type == model::TrackType::Sample);
    CHECK(opened->project->settings.tempo == p->settings.tempo);
    CHECK(opened->project->scenes[15] == p->scenes[15]);
}

TEST_CASE("bundle: invalid track and step numbers cannot redirect a lock to another track",
          "[services][bundle][project-io]")
{
    const auto bundle = scratch("bad-lock") / "Song.sixteen";
    auto p = model::newProject();
    auto& pattern = p->scenes[0].patterns[0];
    pattern.setLock({0, 15, model::LockSlot::Volume, 63.0});
    pattern.setLock({0, 16, model::LockSlot::Volume, 62.0});
    pattern.setLock({1, 255, model::LockSlot::Volume, 61.0});
    pattern.setLock({128, 0, model::LockSlot::Volume, 60.0});
    pattern.setLock({127, 0, model::LockSlot::Volume, 59.0});
    REQUIRE(saveBundle(*p, bundle));
    const auto opened = openBundle(bundle);
    REQUIRE(opened);
    CHECK(opened->report.damaged == 3);
    const auto& locks = opened->project->scenes[0].patterns[0].locks;
    REQUIRE(locks.size() == 2);
    CHECK(locks.front() == pattern.locks.front());
    CHECK(locks.back() == pattern.locks[3]);
}

TEST_CASE("bundle: a controller linked to GENERATE's ACCENT DEPTH stays linked under its new name",
          "[services][bundle][midi]")
{
    const auto bundle = scratch("renamed-param") / "Song.sixteen";
    auto p = sampleProject();
    p->midiLearn.clear();
    p->midiLearn.push_back({.channel = 1, .controller = 20, .param = "seq.gen.accentDepth", .track = 3});
    p->midiLearn.push_back({.channel = 1, .controller = 21, .param = "seq.gen.woggle", .track = 3});
    REQUIRE(saveBundle(*p, bundle).ok());
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    const auto& links = opened.value().project->midiLearn;
    REQUIRE(links.size() == 2);
    CHECK(links[0].param == "seq.gen.velDepth");
    CHECK(links[0].controller == 20);
    CHECK(links[0].track == 3);
    CHECK(links[1].param == "seq.gen.woggle");
}

TEST_CASE("bundle: migrate plug-in references only when loading a project", "[services][bundle][plugin-ids]")
{
    const auto dir = scratch("plugin-ids");
    const auto bundle = dir / "Old.sixteen";
    auto p = model::newProject();
    auto& scene = p->scenes[3];
    auto& t = scene.tracks[0];
    t.type = model::TrackType::Plugin;
    t.name = "Riptide";
    t.plugin.id = "com.hdslave.tb-mpc-3-p-0";
    t.plugin.name = "TB-MPC-3-P-0";
    t.plugin.state = "saved-sound";
    t.plugin.preset = "plugin:factory-12";
    t.plugin.mark.name = "My sound";
    t.motion.push_back({"plugin:-1:com.hdslave.tb-mpc-3-p-0:3", 0, {{2, 0.7, {}}}, {}, true, "Old", "Slide"});
    t.motion.push_back({"plugin:0:com.hdslave.syllable:30", 0, {}, {}, true, "Old", "Mix"});
    t.motion.push_back({"plugin:-1:lv2:com.hdslave.riptide:freq"});
    t.motion.push_back({"plugin:-1:com.hdslave.riptide:"});
    auto& fx = t.insertFx[0];
    fx.type = model::EffectType::Plugin;
    fx.plugin.id = "com.hdslave.syllable";
    fx.plugin.path = "/Plugins/Syllable.clap";
    fx.plugin.xyParams[1] = 30;
    t.lfo.links.emplace_back().pluginId = t.plugin.id;
    auto& clip = scene.patterns[0].pluginClips.emplace_back();
    clip.pluginId = fx.plugin.id;
    clip.paramId = 30;
    clip.points.push_back({3, 0.8, true});
    scene.tracks[1].plugin.id = "com.hdslave.riptide";
    scene.tracks[2].plugin.id = "io.github.minitonic.minitonic";
    scene.tracks[3].plugin.id = "com.hdslave.pro8-sp16";
    scene.tracks[4].plugin.id = "com.hdslave.riptide.extra";
    p->midiLearn.push_back({1, 74, "plugin", 3, "usb-b", 2, "com.hdslave.pro8-sp16", "23"});
    REQUIRE(saveBundle(*p, bundle));
    const auto before = readText(bundle / "scene-04.cbor");
    REQUIRE(before.find(t.plugin.id) != std::string::npos);
    auto loaded = openBundle(bundle);
    REQUIRE(loaded);
    CHECK(loaded->report.warnings.empty());
    CHECK(loaded->report.migratedPluginIds);
    CHECK(loaded->migratedPlugins.project);
    CHECK(loaded->migratedPlugins.scenes.to_ulong() == 8);
    CHECK(readText(bundle / "scene-04.cbor") == before);
    // Only the IDs and their cached device labels and binary hint change.
    t.plugin.id = "com.hdslave.slink";
    t.plugin.name = "Slink";
    t.motion[0].param = "plugin:-1:com.hdslave.slink:3";
    t.motion[0].device = "Slink";
    t.motion[1].param = "plugin:0:com.hdslave.zilla:30";
    t.motion[1].device = "Zilla";
    fx.plugin.id = "com.hdslave.zilla";
    fx.plugin.name = "Zilla";
    fx.plugin.path = "/Plugins/Zilla.clap";
    t.lfo.links[0].pluginId = t.plugin.id;
    t.lfo.links[0].device = "Slink";
    clip.pluginId = fx.plugin.id;
    clip.device = "Zilla";
    scene.tracks[1].plugin.id = "com.hdslave.mist";
    scene.tracks[1].plugin.name = "Mist";
    scene.tracks[2].plugin.id = "com.hdslave.fonic";
    scene.tracks[2].plugin.name = "Fonic";
    scene.tracks[3].plugin.id = "com.hdslave.pro1";
    scene.tracks[3].plugin.name = "PRO1";
    p->midiLearn[0].pluginId = "com.hdslave.pro1";
    CHECK(*loaded->project == *p);
    REQUIRE(saveBundle(*loaded->project, bundle));
    auto reopened = openBundle(bundle);
    REQUIRE(reopened);
    CHECK_FALSE(reopened->report.migratedPluginIds);
    CHECK(*reopened->project == *p);
}
