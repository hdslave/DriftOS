// domain::packages::savePackage (SAVE AS PACKAGE, manual A p.74): a v2 project becomes a stock .tpkg holding its
// samples (with their .dat sidecars), and opening that package brings the tracks' samples back from
// Samples/[Imported]/<name>/.
#include "base/os/File.h"
#include "base/os/Process.h"
#include "domain/Packages.h"
#include "model/Project.h"
#include "services/interop/sp16/StockPackage.h"

#include "../services/CompressedFixtures.h"

#include <catch_amalgamated.hpp>

#include <filesystem>

namespace fs = std::filesystem;
namespace sp = services::interop::sp16;

namespace
{
fs::path scratch(const char* name)
{
    const auto d = fs::temp_directory_path() / ("freesp16-packages-" + std::to_string(base::os::processId())) / name;
    fs::remove_all(d);
    fs::create_directories(d);
    return d;
}

std::vector<std::byte> payload(std::size_t n, int seed)
{
    std::vector<std::byte> b(n);
    for (std::size_t k = 0; k < n; ++k)
        b[k] = static_cast<std::byte>((k * 31 + static_cast<std::size_t>(seed)) & 0xff);
    return b;
}
} // namespace

TEST_CASE("packages: a loop with no velocity switch exports the same value for older readers", "[shared]")
{
    const auto disk = scratch("loop-velocity");
    const auto bundle = disk / "Sparse.sixteen";
    const sp::Node loop {"PlaybackData", {{"bLoop", sp::Var::ofBool(true)}}, {}};
    const sp::Node stock {"ProjectData", {{"versionNo", sp::Var::ofInt(3)}},
                          {{"SceneData0", {}, {{"TrackData0", {}, {loop}}}}}};
    auto imported = sp::importPrjBytes(sp::writeContainer(stock), "Sparse.prj", bundle, {});
    REQUIRE(imported);
    REQUIRE_FALSE(imported->project->scenes[0].tracks[0].ampEnv.velocitySensitive);
    auto saved = domain::packages::savePackage(*imported->project, "Sparse", disk, {}, bundle);
    REQUIRE(saved);
    auto bytes = base::os::readFile(saved->file.string());
    REQUIRE(bytes);
    auto pkg = sp::readPackage(bytes.value());
    REQUIRE(pkg);
    auto legacy = sp::importTree(pkg->project, {.legacyLoopVelocity = true});
    REQUIRE(legacy);
    CHECK(legacy->project->scenes[0].tracks[0].playback.loop);
    CHECK_FALSE(legacy->project->scenes[0].tracks[0].ampEnv.velocitySensitive);
}

TEST_CASE("packages: SAVE AS PACKAGE writes a stock .tpkg the stock path opens again")
{
    const auto lib = scratch("lib");
    const auto out = scratch("out");
    REQUIRE(base::os::writeFileSynced((lib / "kick.wav").string(), payload(3000, 1)));
    REQUIRE(base::os::writeFileSynced((lib / "kick.wav.dat").string(), payload(40, 2)));
    fs::create_directories(lib / "b");
    REQUIRE(base::os::writeFileSynced((lib / "b" / "kick.wav").string(), payload(2000, 4))); // the same file name

    auto p = model::newProject();
    p->samples.push_back({"sha256:a", "$Lib/kick.wav", "kick.wav", {}});
    p->samples.push_back({"sha256:b", "$Lib/b/kick.wav", "kick.wav", {}});
    p->samples.push_back({"sha256:c", "$Lib/gone.wav", "gone.wav", {}});
    p->scenes[0].tracks[0].playback.sample = "sha256:a";
    p->scenes[0].tracks[1].playback.sample = "sha256:b";
    p->scenes[2].tracks[4].playback.sample = "sha256:a"; // used twice: packed once
    p->scenes[0].tracks[2].playback.sample = "sha256:c";
    const auto fileOf = [&](const model::SampleRef& ref) -> std::optional<fs::path> {
        return lib / ref.path.substr(5); // "$Lib/"
    };

    CHECK_FALSE(domain::packages::savePackage(*p, "bad/name", out, fileOf));
    auto saved = domain::packages::savePackage(*p, "My Set", out, fileOf);
    REQUIRE(saved);
    CHECK(saved.value().file == out / "My Set.tpkg");
    CHECK(saved.value().samples == 2);
    CHECK(saved.value().missing == 1);
    CHECK_FALSE(fs::exists(out / "My Set.tpkg.new"));

    auto bytes = base::os::readFile(saved.value().file.string());
    REQUIRE(bytes);
    auto pkg = sp::readPackage(bytes.value());
    REQUIRE(pkg);
    CHECK(pkg.value().projectEntry == "My Set.prj");
    REQUIRE(pkg.value().files.size() == 3);
    CHECK(pkg.value().files[0].name == "kick.wav");
    CHECK(pkg.value().files[1].name == "kick.wav.dat");
    CHECK(pkg.value().files[2].name == "kick (1).wav");

    // Opened again (as the stock unit would): the samples come back on their tracks.
    const auto disk = scratch("disk");
    const auto tpkg = disk / "My Set.tpkg";
    fs::copy_file(saved.value().file, tpkg);
    auto opened = sp::openPackageFile(tpkg, disk, disk / "bundle");
    REQUIRE(opened);
    const auto& q = *opened.value().project;
    const auto fileIn = [&](int s, int t) {
        const auto* ref = q.sample(q.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)].playback.sample);
        return ref != nullptr ? fs::path(ref->path).filename().string() : std::string();
    };
    CHECK(fileIn(0, 0) == "kick.wav");
    CHECK(fileIn(0, 1) == "kick (1).wav");
    CHECK(fileIn(2, 4) == "kick.wav");
    const auto imported = disk / "Samples" / "[Imported]" / "My Set";
    CHECK(base::os::readFile((imported / "kick (1).wav").string()).value() == payload(2000, 4));
    CHECK(fs::is_regular_file(imported / "kick.wav.dat"));
}

TEST_CASE("packages: EXPORT SCENE then IMPORT SCENE brings the scene and its samples into another scene")
{
    const auto lib = scratch("scene-lib");
    const auto out = scratch("scene-out");
    REQUIRE(base::os::writeFileSynced((lib / "loop.wav").string(), payload(5000, 7)));
    auto p = model::newProject();
    p->samples.push_back({"sha256:l", "$Lib/loop.wav", "loop.wav", {}});
    p->scenes[3].tracks[2].playback.sample = "sha256:l";
    p->scenes[3].tracks[2].lfo.useAftertouchMappings = true;
    p->scenes[3].tracks[2].ampEnv.decay = 28;
    p->ribbon.aftertouch[7] = {"track.pan", 0.2, 0.8};
    p->scenes[3].patterns[0].cells[2][4] = {model::Trig::Full, 100, 0, 0};
    const auto fileOf = [&](const model::SampleRef& ref) -> std::optional<fs::path> { return lib / ref.path.substr(5); };

    auto saved = domain::packages::exportScene(*p, 3, "Groove A", out, fileOf);
    REQUIRE(saved);
    CHECK(saved.value().file == out / "Groove A.scn");
    CHECK(saved.value().samples == 1);
    CHECK_FALSE(domain::packages::exportScene(*p, 99, "x", out, fileOf));

    const auto disk = scratch("scene-disk");
    auto im = sp::importScenePackageFile(saved.value().file, disk);
    REQUIRE(im);
    CHECK_FALSE(im.value().project->stockEnvelopeTiming(0));
    auto destination = model::newProject();
    destination->origin.format = "sp16-prj";
    destination->origin.sourceVersion = 3;
    edit::CommandBus bus(std::move(destination));
    REQUIRE(domain::packages::importScene(bus, 7, *im.value().project));
    const auto& q = bus.project();
    CHECK_FALSE(q.stockEnvelopeTiming(7));
    CHECK(q.stockEnvelopeTiming(6));
    CHECK(q.scenes[7].name == "Groove A");
    CHECK(q.scenes[7].tracks[2].lfo.useAftertouchMappings);
    CHECK(q.scenes[7].tracks[2].ampEnv.decay == 28);
    CHECK(q.ribbon.aftertouch == p->ribbon.aftertouch);
    CHECK(q.scenes[7].patterns[0].cells[2][4].trig == model::Trig::Full);
    const auto* ref = q.sample(q.scenes[7].tracks[2].playback.sample);
    REQUIRE(ref != nullptr);
    CHECK(base::os::readFile(ref->path).value() == payload(5000, 7));
    REQUIRE(bus.canUndo());
    bus.undo();
    CHECK(bus.project().scenes[7].name != "Groove A");
    CHECK(bus.project().samples.empty());
    CHECK(bus.project().ribbon.aftertouch[7].target.empty());
}

TEST_CASE("packages: a scene brought in from a project keeps the songs of its DECK tracks")
{
    auto incoming = model::newProject();
    incoming->samples.push_back({"song:a", "$Lib/Samples/a.wav", "a", {}});
    incoming->scenes[0].tracks[6].type = model::TrackType::Deck;
    incoming->scenes[0].tracks[6].deck = {"song:a", -4.5, {}};
    edit::CommandBus bus(model::newProject());
    REQUIRE(domain::packages::importScene(bus, 7, *incoming));
    const auto& deck = bus.project().scenes[7].tracks[6].deck;
    CHECK(deck.tempo == -4.5);
    REQUIRE(bus.project().sample(deck.song) != nullptr);
    CHECK(bus.project().sample(deck.song)->path == "$Lib/Samples/a.wav");
}

TEST_CASE("packages: a stock scene retains its envelope timing in a native project")
{
    auto stock = model::newProject();
    stock->origin.format = "sp16-prj";
    stock->origin.sourceVersion = 3;
    edit::CommandBus bus(model::newProject());
    REQUIRE(domain::packages::importScene(bus, 7, *stock));
    CHECK(bus.project().stockEnvelopeTiming(7));
    CHECK_FALSE(bus.project().stockEnvelopeTiming(6));
}

TEST_CASE("packages: scene import preserves the project's aftertouch ranges on conflict")
{
    auto incoming = model::newProject();
    incoming->scenes[0].tracks[2].lfo.useAftertouchMappings = true;
    incoming->scenes[0].tracks[2].ampEnv.decay = 28;
    incoming->ribbon.aftertouch[7] = {"track.pan", 0.2, 0.8};

    edit::CommandBus empty(model::newProject());
    bool conflict = false;
    REQUIRE(domain::packages::importScene(empty, 7, *incoming, &conflict));
    CHECK_FALSE(conflict);
    CHECK(empty.project().scenes[7].tracks[2].lfo.useAftertouchMappings);
    CHECK(empty.project().ribbon.aftertouch == incoming->ribbon.aftertouch);
    empty.undo();
    CHECK(empty.project().ribbon.aftertouch[7].target.empty());

    auto other = model::newProject();
    other->ribbon.aftertouch[0] = {"track.volume", 0.9, 0.2};
    other->scenes[0].tracks[0].lfo.useAftertouchMappings = true;
    edit::CommandBus existing(std::move(other));
    REQUIRE(domain::packages::importScene(existing, 7, *incoming, &conflict));
    CHECK(conflict);
    CHECK_FALSE(existing.project().scenes[7].tracks[2].lfo.useAftertouchMappings);
    CHECK(existing.project().scenes[0].tracks[0].lfo.useAftertouchMappings);
    CHECK(existing.project().ribbon.aftertouch[0].target == "track.volume");
    CHECK(existing.project().ribbon.aftertouch[7].target.empty());
}

TEST_CASE("stock packages store compressed audio as WAV", "[compressed-package]")
{
    const auto source = scratch("compressed-source");
    const auto dest = scratch("compressed-package");
    auto project = model::newProject();
    project->samples.push_back({"sha256:flac", "$Lib/tone.flac", "tone.flac", {}});
    project->samples.push_back({"sha256:mp3", "$Lib/bass.mp3", "bass.mp3", {}});
    project->scenes[0].tracks[0].playback.sample = "sha256:flac";
    project->scenes[0].tracks[1].playback.sample = "sha256:mp3";
    REQUIRE(base::os::writeFileSynced((source / "tone.flac").string(), std::as_bytes(std::span{compressed_test::flac})));
    REQUIRE(base::os::writeFileSynced((source / "bass.mp3").string(), std::as_bytes(std::span{compressed_test::mp3})));
    auto saved = domain::packages::savePackage(
        *project, "Compressed", dest, [&](const model::SampleRef& ref) -> std::optional<fs::path> {
            return source / ref.name;
        });
    REQUIRE(saved);
    auto bytes = base::os::readFile(saved.value().file.string());
    REQUIRE(bytes);
    auto package = sp::readPackage(bytes.value());
    REQUIRE(package);
    REQUIRE(package.value().files.size() == 2);
    CHECK(package.value().files[0].name == "tone.wav");
    CHECK(package.value().files[1].name == "bass.wav");
    for (const auto& file : package.value().files)
    {
        REQUIRE(file.data.size() >= 44);
        const auto* header = reinterpret_cast<const char*>(file.data.data());
        CHECK(std::string_view(header, 4) == "RIFF");
        CHECK(std::string_view(header + 8, 4) == "WAVE");
    }
}

TEST_CASE("packages: imported extensions and sample URLs survive editing and repacking", "[shared][packages]")
{
    using sp::Node;
    using sp::Var;
    const auto disk = scratch("exchange");
    const auto bundle = disk / "Import.sixteen";
    const auto input = disk / "Original.prj";
    fs::create_directories(disk / "Samples");
    const auto sample = disk / "Samples" / "kick.wav";
    REQUIRE(base::os::writeFileSynced(sample.string(), payload(250, 13)));
    REQUIRE(base::os::writeFileSynced(sample.string() + ".dat", payload(32, 5)));
    const Node other {"livesp16State", {{"audioSourceUrl", Var::ofString("opaque")}}, {}};
    const Node fx {"InsertFx0", {{"effectType", Var::ofString("FutureVerb")}, {"future", Var::ofInt(42)}}, {}};
    const Node playback {"PlaybackData", {{"audioSourceUrl", Var::ofString("$Int0/%Smp/kick.wav")}}, {}};
    const Node lfo {"LfoData", {{"destination", Var::ofInt(154)}, {"depth", Var::ofInt(42)}}, {}};
    const Node track {"TrackData0", {{"sp16xPluginFxName", Var::ofString("Guest")}}, {playback, fx, other, lfo}};
    const Node guest {"TrackData1", {{"trackMode", Var::ofString("GuestInstrument")}}, {other}};
    const Node pattern {"PatternData0", {{"sp16appSteps", Var::ofBinary(payload(15, 3))}}, {}};
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}, {"freesp16Value", Var::ofInt(7)}},
                      {{"SceneData0", {}, {track, pattern, guest}}}};
    const auto original = sp::writeContainer(stock);
    REQUIRE(base::os::writeFileSynced(input.string(), original));
    const auto foreign = payload(73, 9);
    REQUIRE(base::os::writeFileSynced(input.string() + ".sp16x", foreign));
    auto im = sp::importPrjFile(input, bundle);
    REQUIRE(im);
    const auto report = im->report.toJson();
    CHECK(report.find("FutureVerb") != std::string::npos);
    CHECK(report.find("GuestInstrument") != std::string::npos);
    CHECK(report.find("LFO destination kept in the source") != std::string::npos);
    CHECK(im->project->scenes[0].tracks[0].insertFx[0].type == model::EffectType::Off);
    CHECK(im->project->scenes[0].tracks[0].lfo.destination.empty());
    auto opened = services::store::openBundle(bundle);
    REQUIRE(opened);
    auto& project = *opened->project;
    project.settings.tempo = 143;
    project.midi.output.programPerPattern = true;
    project.scenes[0].tracks[0].name = "Drift";
    project.scenes[0].tracks[0].playback.stretch = model::StretchMode::TwoBand;
    auto& gen = project.scenes[0].tracks[0].seq.gen;
    gen.enabled = true;
    gen.part = model::GenPart::Half;
    gen.route = model::GenRoute::Add;
    gen.woggle = 0;
    gen.groove = true;
    gen.roll = 75;
    gen.kitRole = model::kit::Shaker;
    auto& longPattern = project.scenes[0].patterns[0];
    longPattern.length = 96;
    longPattern.midiPrograms[4] = {.bankMsb = 127, .program = 0};
    longPattern.cells[4][80] = {model::Trig::Half, 102, 21, 2};
    longPattern.setLock({80, 4, model::LockSlot::Volume, 71});
    longPattern.setLock({80, 0, model::LockSlot::Stretch, 5});
    const auto locate = [](const model::SampleRef& ref) { return fs::path(ref.path); };
    auto saved = domain::packages::savePackage(project, "Set", disk, locate, bundle);
    INFO((saved ? "" : saved.error().message));
    REQUIRE(saved);
    CHECK(saved->samples == 1);
    CHECK(saved->missing == 0);
    CHECK(saved->inlineOnly);
    auto bytes = base::os::readFile(saved->file.string());
    REQUIRE(bytes);
    auto archive = sp::readPackage(bytes.value());
    REQUIRE(archive);
    CHECK(archive->projectSidecar == foreign);
    REQUIRE(archive->files.size() == 2);
    CHECK(archive->files[0].data == payload(250, 13));
    CHECK(archive->files[1].data == payload(32, 5));
    REQUIRE(archive->project.prop("freesp16Value"));
    CHECK(archive->project.prop("freesp16Value")->i == 7);
    REQUIRE(archive->project.prop("driftosExtrasV1"));
    const auto& scene = archive->project.children.at(0);
    const auto& first = scene.children.at(0);
    CHECK(first.children.at(1) == fx);
    CHECK(first.children.at(2) == other);
    CHECK(first.children.at(3) == lfo);
    CHECK(scene.children.at(2) == guest);
    REQUIRE(first.prop("sp16xPluginFxName"));
    CHECK(first.prop("sp16xPluginFxName")->s == "Guest");
    REQUIRE(first.children.at(0).prop("audioSourceUrl"));
    CHECK(first.children.at(0).prop("audioSourceUrl")->s == "$Int0/%Tmp/kick.wav");
    REQUIRE(scene.children.at(1).prop("sp16appSteps"));
    CHECK(scene.children.at(1).prop("sp16appSteps")->bin == payload(15, 3));

    const auto copy = disk / "Copy.sixteen";
    auto reopened = sp::openPackageFile(saved->file, disk, copy);
    REQUIRE(reopened);
    const auto& after = *reopened->project;
    CHECK(after.settings.tempo == 143);
    CHECK(after.midi.output.programPerPattern);
    CHECK(after.scenes[0].tracks[0].name == "Drift");
    CHECK(after.scenes[0].tracks[0].playback.stretch == model::StretchMode::TwoBand);
    CHECK(after.scenes[0].tracks[0].seq.gen == gen);
    CHECK(after.scenes[0].patterns[0] == longPattern);
    CHECK(after.sample(after.scenes[0].tracks[0].playback.sample) != nullptr);
    auto repacked = domain::packages::savePackage(after, "Set", disk, locate, copy);
    REQUIRE(repacked);
    const auto repackedFile = sp::openPackageFile(repacked->file, disk, disk / "Repacked.sixteen");
    REQUIRE(repackedFile);
    CHECK(repackedFile->project->midi.output.programPerPattern);
    CHECK(repackedFile->project->scenes[0].tracks[0].playback.stretch == model::StretchMode::TwoBand);
    CHECK(repackedFile->project->scenes[0].tracks[0].seq.gen == gen);
    CHECK(repackedFile->project->scenes[0].patterns[0] == longPattern);
    const auto second = base::os::readFile(saved->file.string());
    REQUIRE(second);
    auto twice = sp::readPackage(second.value());
    REQUIRE(twice);
    CHECK(twice->projectSidecar == foreign);
    CHECK(twice->files.size() == 2);
    CHECK(base::os::readFile(input.string()).value() == original);
    CHECK(base::os::readFile(input.string() + ".sp16x").value() == foreign);

    // Neither an unrelated save nor a mismatched source may replace this archive.
    CHECK_FALSE(domain::packages::savePackage(*model::newProject(), "Set", disk, {}));
    CHECK_FALSE(domain::packages::savePackage(project, "Set", disk, locate, copy));
    CHECK(base::os::readFile(saved->file.string()).value() == second.value());
}

TEST_CASE("packages: clearing imported settings survives repacking with the original properties", "[shared][packages]")
{
    using sp::Node;
    using sp::Var;
    const auto disk = scratch("cleared");
    const auto bundle = disk / "Imported.sixteen";
    const Node send {"SendData", {{"sp16SendMode", Var::ofString("POST")}}, {}};
    const Node lfo {"LfoData", {{"grainOn", Var::ofInt(1)}}, {}};
    const Node track {"TrackData0", {}, {send, lfo}};
    const Node stock {"ProjectData", {{"versionNo", Var::ofInt(3)}, {"masterKey", Var::ofString("8B")},
                                      {"sp16BusFx", Var::ofString("BOTH")}}, {{"SceneData0", {}, {track}}}};
    const auto foreign = payload(73, 7);
    auto imported = sp::importPrjBytes(sp::writeContainer(stock), "Original.prj", bundle, {}, foreign);
    REQUIRE(imported);
    auto& project = *imported->project;
    auto& scene = project.scenes[0];
    REQUIRE(project.settings.masterKey == 16);
    REQUIRE(project.settings.sendIntoMaster);
    REQUIRE(scene.tracks[0].send.postFader);
    REQUIRE(scene.tracks[0].playback.stretch == model::StretchMode::Grain);
    project.settings.tempo = 146;
    project.settings.masterKey = 0;
    project.settings.sendIntoMaster = false;
    scene.routing.fxMode = model::FxMode::Send;
    scene.tracks[0].send.postFader = false;
    scene.tracks[0].playback.stretch = model::StretchMode::Off;
    auto saved = domain::packages::savePackage(project, "Cleared", disk, {}, bundle);
    REQUIRE(saved);
    const auto bytes = base::os::readFile(saved->file.string());
    REQUIRE(bytes);
    auto pkg = sp::readPackage(bytes.value());
    REQUIRE(pkg);
    CHECK(pkg->projectSidecar == foreign);
    // What EMBER16 would read is not left at the old value.
    CHECK(pkg->project.prop("masterKey") == nullptr);
    CHECK(pkg->project.prop("sp16BusFx") == nullptr);
    auto reopened = sp::openPackageFile(saved->file, disk, disk / "Reopened.sixteen");
    REQUIRE(reopened);
    const auto& after = *reopened->project;
    CHECK(after.settings.masterKey == 0);
    CHECK_FALSE(after.settings.sendIntoMaster);
    CHECK(after.scenes[0].routing.fxMode == model::FxMode::Send);
    CHECK_FALSE(after.scenes[0].tracks[0].send.postFader);
    CHECK(after.scenes[0].tracks[0].playback.stretch == model::StretchMode::Off);

    // A stock editor can remove the inline copy. A verified native sidecar still wins over old properties.
    REQUIRE(pkg->project.prop("driftosExtrasV1"));
    const auto native = pkg->project.prop("driftosExtrasV1")->bin;
    std::erase_if(pkg->project.props, [](const auto& prop) { return prop.first == "driftosExtrasV1"; });
    auto stripped = sp::importPrjBytes(sp::writeContainer(pkg->project), "Stripped.prj", disk / "Stripped.sixteen",
                                       {}, native);
    REQUIRE(stripped);
    CHECK_FALSE(stripped->project->settings.sendIntoMaster);
    CHECK(stripped->project->scenes[0].routing.fxMode == model::FxMode::Send);
    CHECK_FALSE(stripped->project->scenes[0].tracks[0].send.postFader);
    CHECK(stripped->project->scenes[0].tracks[0].playback.stretch == model::StretchMode::Off);

    // Once the stock content changes, the unverified copy is not used, and the other app's fields say the same.
    REQUIRE(pkg->project.prop("projectBpm"));
    for (auto& [key, value] : pkg->project.props)
        if (key == "projectBpm")
            value = Var::ofDouble(163);
    auto edited = sp::importPrjBytes(sp::writeContainer(pkg->project), "Edited.prj", disk / "Edited.sixteen",
                                     {}, native);
    REQUIRE(edited);
    CHECK(edited->project->settings.tempo == 163);
    CHECK(edited->project->settings.masterKey == 0);
    CHECK_FALSE(edited->project->scenes[0].tracks[0].send.postFader);
}

TEST_CASE("packages: DriftOS extras survive a stock re-save, but never a fingerprint mismatch", "[shared][packages]")
{
    const auto disk = scratch("stock-resave");
    auto project = model::newProject();
    auto& pattern = project->scenes[3].patterns[2];
    pattern.length = 128;
    pattern.cells[7][127].trig = model::Trig::Full;
    pattern.setLock({127, 7, model::LockSlot::Pitch, 3});
    const auto saved = domain::packages::exportScene(*project, 3, "Long", disk, {});
    REQUIRE(saved);
    CHECK_FALSE(saved->inlineOnly);
    const auto bytes = base::os::readFile(saved->file.string());
    REQUIRE(bytes);
    auto pkg = sp::readPackage(bytes.value());
    REQUIRE(pkg);
    REQUIRE_FALSE(pkg->projectSidecar.empty());
    REQUIRE(pkg->project.prop("driftosExtrasV1"));
    CHECK(pkg->project.prop("driftosExtrasV1")->bin == pkg->projectSidecar);
    auto stock = sp::importTree(pkg->project);
    REQUIRE(stock);
    CHECK(stock->project->scenes[0].patterns[2].length == 64);
    auto scene = sp::importScenePackageFile(saved->file, disk);
    REQUIRE(scene);
    CHECK(scene->project->scenes[0].patterns[2] == pattern);
    auto tree = pkg->project;
    std::erase_if(tree.props, [](const auto& prop) { return prop.first == "driftosExtrasV1"; });
    auto imported = sp::importPrjBytes(sp::writeContainer(tree), "Stock.prj", disk / "Stock.sixteen", {},
                                       pkg->projectSidecar);
    REQUIRE(imported);
    CHECK(imported->project->scenes[0].patterns[2] == pattern);
    for (auto& [key, value] : pkg->project.props)
        if (key == "projectBpm")
            value = sp::Var::ofDouble(157);
    imported = sp::importPrjBytes(sp::writeContainer(pkg->project), "Edited.prj", disk / "New.sixteen", {},
                                  pkg->projectSidecar);
    REQUIRE(imported);
    CHECK(imported->project->settings.tempo == 157);
    CHECK_FALSE(imported->project->scenes[0].patterns[2].hasSequenceAfter(64));
}

TEST_CASE("packages: 2000 MODE is saved with the project and read back", "[packages][mode2000]")
{
    const auto disk = scratch("mode2000");
    auto project = model::newProject();
    project->settings.mode2000 = true;
    auto& amp = project->scenes[0].tracks[0].ampEnv;
    amp.velocityToAttack = 23;
    amp.velocityToLevel = 77;
    auto saved = domain::packages::savePackage(*project, "Mode2000", disk, {});
    REQUIRE(saved);
    auto reopened = sp::openPackageFile(saved->file, disk, disk / "Reopened.sixteen");
    REQUIRE(reopened);
    CHECK(reopened->project->settings.mode2000);
    CHECK(reopened->project->scenes[0].tracks[0].ampEnv.velocityToAttack == 23);
    CHECK(reopened->project->scenes[0].tracks[0].ampEnv.velocityToLevel == 77);

    project->settings.mode2000 = false; // and OFF stays OFF
    saved = domain::packages::savePackage(*project, "Mode2000Off", disk, {});
    REQUIRE(saved);
    reopened = sp::openPackageFile(saved->file, disk, disk / "ReopenedOff.sixteen");
    REQUIRE(reopened);
    CHECK_FALSE(reopened->project->settings.mode2000);
    CHECK(reopened->project->scenes[0].tracks[0].ampEnv.velocityToAttack == 23);
    CHECK(reopened->project->scenes[0].tracks[0].ampEnv.velocityToLevel == 77);
}

TEST_CASE("packages: SP-16 STOCK round-trips through the project sidecar", "[packages][stock-playback]")
{
    const auto disk = scratch("stock-playback");
    auto project = model::newProject();
    project->settings.stockPlayback = true;
    auto saved = domain::packages::savePackage(*project, "StockPlayback", disk, {});
    REQUIRE(saved);
    auto reopened = sp::openPackageFile(saved->file, disk, disk / "Reopened.sixteen");
    REQUIRE(reopened);
    CHECK(reopened->project->settings.stockPlayback);
    CHECK_FALSE(reopened->project->settings.mode2000);
    CHECK(reopened->project->scenes[0].tracks[0].ampEnv.velocityToAttack == 0);
    CHECK(reopened->project->scenes[0].tracks[0].ampEnv.velocityToLevel == 100);
}
