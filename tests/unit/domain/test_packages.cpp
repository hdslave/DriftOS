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
