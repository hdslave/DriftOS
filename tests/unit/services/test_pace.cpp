// The pace of a background save (services/store/Pace.h): it rests between small pieces of work wherever a save spends
// its time, writes the same files, and stops resting when someone waits for it.
#include "base/os/Time.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Autosave.h"
#include "services/store/Bundle.h"
#include "services/store/Cbor.h"
#include "services/store/ModelCodec.h"
#include "services/store/Pace.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace services::store;
namespace fs = std::filesystem;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "services" / ("pace-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

constexpr int kLocks = 2 * base::kTracks * base::kStepsPerPattern; // two on every step of one pattern
constexpr std::uint32_t kLockPoints = kLocks / Pace::kSteps;

std::unique_ptr<model::Project> lockedProject()
{
    auto p = model::newProject();
    auto& pattern = p->scenes[2].patterns[3];
    for (int step = 0; step < base::kStepsPerPattern; ++step)
        for (int track = 0; track < base::kTracks; ++track)
            for (const auto slot : {model::LockSlot::Volume, model::LockSlot::Start})
                pattern.setLock({static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), slot,
                                 1.0 + step % 7, {}});
    REQUIRE(pattern.locks.size() == static_cast<std::size_t>(kLocks));
    return p;
}

std::map<std::string, std::string> contents(const fs::path& folder)
{
    std::map<std::string, std::string> out;
    for (const auto& e : fs::recursive_directory_iterator(folder))
        if (e.is_regular_file())
        {
            // (not istreambuf_iterator: GCC 13 -O3 sees a null streambuf in its inlined sbumpc)
            std::ostringstream bytes;
            bytes << std::ifstream(e.path(), std::ios::binary).rdbuf();
            out[e.path().lexically_relative(folder).generic_string()] = bytes.str();
        }
    return out;
}

// How often `work` offers to rest: every point rests, for no time.
std::uint32_t points(const std::function<void()>& work)
{
    Pace pace({.workNs = 0, .restNs = 0});
    const Pace::Scope paced(pace);
    work();
    return pace.rests();
}
} // namespace

TEST_CASE("save pace: every stage of a scene can rest among its step locks", "[services][autosave][pace]")
{
    const auto project = lockedProject(), empty = model::newProject();
    cbor::Value tree;
    CHECK(points([&] { tree = toCbor(project->scenes[2]); }) >= kLockPoints);
    CHECK(points([&] { (void) cbor::encode(tree); }) >= kLockPoints);
    // The whole save: both of those, then the tree is freed. The rest of the save is the same without the locks.
    const auto dir = scratch("stages");
    const auto without = points([&] { REQUIRE(saveBundle(*empty, dir / "Empty.sixteen")); });
    CHECK(points([&] { REQUIRE(saveBundle(*project, dir / "Song.sixteen")); }) >= without + 3 * kLockPoints - 1);
}

TEST_CASE("save pace: a scene can rest between its patterns and tracks", "[services][autosave][pace]")
{
    const auto project = model::newProject();
    auto& scene = project->scenes[0];
    // The patterns are compared (nothing to write), the tracks hold their colours.
    CHECK(points([&] { (void) toCbor(scene); }) >= base::kPatterns + base::kTracks);
    CHECK(points([&] { (void) holdsOffsets(scene); }) == base::kPatterns);
    scene.patterns[0].length = scene.patterns[0].length == 16 ? 32 : 16; // each is looked at now
    scene.tracks[0].volume = 7;
    CHECK(points([&] { (void) toCbor(scene); }) >= base::kPatterns + base::kTracks);
    for (auto& track : scene.patterns[0].cells)
        track[5].velocity = 99; // each of these rows is looked at, cell by cell
    CHECK(points([&] { (void) toCbor(scene); }) >=
          base::kPatterns + base::kTracks + base::kTracks * base::kStepsPerPattern / Pace::kSteps);
    CHECK(points([&] { (void) crc32c(std::vector<std::byte>(100 * 1024)); }) == 4); // 32 KB at a time

    // A whole save looks at every pattern twice more, for eight bars and for an OFF SET, and once more for steps when
    // an earlier build imported the project (scene 1 has steps in its first pattern: found at once).
    std::uint32_t values = 0;
    for (const auto& s : project->scenes)
        values += points([&] { (void) toCbor(s); });
    const auto dir = scratch("scenes");
    const auto here = points([&] { REQUIRE(saveBundle(*project, dir / "Song.sixteen")); });
    CHECK(here >= values + 2 * base::kPatterns * base::kScenes);
    project->origin.format = "sp16-prj";
    CHECK(points([&] { REQUIRE(saveBundle(*project, dir / "Imported.sixteen")); }) >=
          here + base::kPatterns * (base::kScenes - 1));
}

TEST_CASE("save pace: once nobody waits any more it rests again, and the hurry is no piece of work",
          "[services][autosave][pace]")
{
    Pace pace({.workNs = 0, .restNs = 0});
    const Pace::Scope paced(pace);
    pace.hurry();
    Pace::point();
    base::os::sleepForNs(200'000'000);
    Pace::point();
    CHECK(pace.rests() == 0);
    pace.hurry(false);
    Pace::point(); // work counts from here
    CHECK(pace.rests() == 0);
    Pace::point();
    CHECK(pace.rests() == 1);
    CHECK(pace.longestUs() < 150'000);
    pace.hurry();
    Pace::rest();
    CHECK(pace.rests() == 1);
    pace.hurry(false);
    Pace::rest(); // asked for outright: at once
    CHECK(pace.rests() == 2);
}

TEST_CASE("save pace: what cannot wait is looked after between two pieces of work", "[services][pace]")
{
    int asked = 0;
    Pace* own = nullptr;
    Pace pace({.workNs = 0, .restNs = 0}, [&] {
        ++asked;
        for (int i = 0; i < 100; ++i)
            Pace::step(); // unpaced: it does not rest in its rests
        if (asked == 6)
            own->hurry();
        return asked % 3 != 0; // two more rests after each
    });
    own = &pace;
    const Pace::Scope scope(pace);
    Pace::point();
    CHECK(asked == 3);
    CHECK(pace.rests() == 3);
    Pace::point();
    CHECK(asked == 6);
    Pace::point(); // in a hurry
    CHECK(asked == 6);
    CHECK(pace.rests() == 6);
}

TEST_CASE("save pace: a piece of work is short in memory too", "[services][autosave][pace]")
{
    // Looking through a scene that holds nothing: far too quick for the time to end a piece.
    const auto project = model::newProject();
    const auto pieces = [](std::size_t bytes, const std::function<void()>& work)
    {
        Pace pace({.workNs = 3'600'000'000'000, .restNs = 0, .bytes = bytes});
        const Pace::Scope paced(pace);
        work();
        return pace.rests();
    };
    constexpr std::size_t kPiece = 64 * 1024;
    // The scene and the default one it is compared with: all of the patterns and the tracks.
    constexpr auto kRead = 2 * (sizeof(model::Scene::patterns) + sizeof(model::Scene::tracks));
    const auto rests = pieces(kPiece, [&] { (void) toCbor(project->scenes[1]); });
    CHECK(rests >= kRead / (kPiece + 2 * sizeof(model::Pattern)));
    CHECK(rests <= 2 * kRead / kPiece);
    // A piece is the patterns that fill it.
    constexpr auto kFill = (kPiece + sizeof(model::Pattern) - 1) / sizeof(model::Pattern);
    CHECK(pieces(kPiece, [&] { (void) holdsOffsets(project->scenes[1]); }) == base::kPatterns / kFill);
    CHECK(pieces(kPiece, [&] { (void) crc32c(std::vector<std::byte>(256 * 1024)); }) == 4);
    CHECK(Pace::Rate {}.bytes == kPiece);
}

TEST_CASE("save pace: files can rest between them and inside a long copy", "[services][autosave][pace]")
{
    const auto dir = scratch("files");
    const auto from = dir / "from";
    fs::create_directories(from);
    std::ofstream(from / "long.wav", std::ios::binary) << std::string(1024 * 1024, 'x');
    AtomicWriter copying(dir / "Copy.sixteen");
    CHECK(points([&] { REQUIRE(copying.copyOver(from)); }) >= 16); // 64 KB at a time

    AtomicWriter writing(dir / "Song.sixteen");
    CHECK(points(
              [&]
              {
                  for (int i = 0; i < 5; ++i)
                      REQUIRE(writing.writeFile(std::to_string(i), std::string_view("a")));
              }) == 5);
    fs::create_directories(from / "carried");
    for (int i = 0; i < 5; ++i)
        std::ofstream(from / "carried" / std::to_string(i)) << i;
    AtomicWriter carrying(dir / "Carried.sixteen");
    CHECK(points([&] { REQUIRE(carrying.carryOver(from / "carried")); }) >= 5);
    CHECK(points([&] { REQUIRE(carrying.commit()); }) >= 5); // each flushed
}

TEST_CASE("save pace: it rests around every call that writes, however little was done", "[services][autosave][pace]")
{
    const auto dir = scratch("around-writes");
    Pace pace({.workNs = 3'600'000'000'000, .restNs = 0, .bytes = std::size_t {1} << 30});
    const Pace::Scope paced(pace);
    Pace::point(1000);
    CHECK(pace.rests() == 0);
    AtomicWriter writer(dir / "Song.sixteen");
    CHECK(pace.rests() == 2); // before and after its folder is made
    REQUIRE(writer.writeFile("a", std::string_view("1")));
    CHECK(pace.rests() == 3);
    REQUIRE(writer.writeFile("b", std::string_view("2")));
    CHECK(pace.rests() == 4);
    REQUIRE(writer.commit());
}

TEST_CASE("save pace: a paced save writes the same files, and only its own thread rests", "[services][autosave][pace]")
{
    const auto dir = scratch("same");
    const auto project = lockedProject();
    REQUIRE(saveBundle(*project, dir / "Plain.sixteen"));
    Pace pace({.workNs = 20'000, .restNs = 1'000});
    {
        const Pace::Scope paced(pace);
        REQUIRE(saveBundle(*project, dir / "Paced.sixteen"));
        const auto rests = pace.rests();
        CHECK(rests > 16);
        CHECK(pace.longestUs() >= 20);
        std::thread([&] { REQUIRE(saveBundle(*project, dir / "Other.sixteen")); }).join();
        CHECK(pace.rests() == rests);
    }
    const auto rests = pace.rests();
    REQUIRE(saveBundle(*project, dir / "After.sixteen"));
    CHECK(pace.rests() == rests);
    const auto plain = contents(dir / "Plain.sixteen");
    CHECK(plain.size() == 18); // the manifest, the project and 16 scenes
    CHECK(contents(dir / "Paced.sixteen") == plain);
}

TEST_CASE("autosave: whoever waits for a background copy does not wait for its rests",
          "[services][autosave][pace][serial]")
{
    const auto dir = scratch("hurry");
    // Resting at every point, a copy of this project takes over half a minute. One that does not rest is done well
    // before it is looked at.
    constexpr std::int64_t kRest = 20'000'000;
    const auto unpacedFrom = base::os::monotonicNs();
    REQUIRE(saveBundle(*lockedProject(), dir / "Unpaced.sixteen"));
    const auto unpaced = base::os::monotonicNs() - unpacedFrom;
    constexpr double kLongMs = 10'000;
    edit::CommandBus bus;
    bus.replaceProject(lockedProject());
    auto autosave = std::make_unique<Autosave>(
        bus, Autosave::Config {.folder = dir / "autosave", .pace = {.workNs = 0, .restNs = kRest}});
    autosave->setTarget("Song", {});
    double value = 1;
    const auto edit = [&]
    {
        bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackVolume,
                                                     base::Scope::ofTrack(base::SceneIndex {2}, base::TrackIndex {1}),
                                                     ++value));
        bus.flush();
        REQUIRE(autosave->writeNow());
        base::os::sleepForNs(3 * unpaced);
        autosave->tick(0, false);
        REQUIRE(autosave->busy());
    };
    const auto began = base::os::monotonicNs();
    const auto copied = [&]
    {
        const auto opened = openBundle(autosave->file());
        REQUIRE(opened);
        return opened.value().project->scenes[2].tracks[1].volume;
    };

    edit();
    autosave->waitForWrite();
    CHECK(copied() == value);
    edit();
    REQUIRE(autosave->writeBlocking());
    CHECK(copied() == value);
    edit();
    autosave->hurry(true); // told to be quick, it is done without anyone standing still for it
    while (autosave->busy() && static_cast<double>(base::os::monotonicNs() - began) / 1e6 < kLongMs)
    {
        base::os::sleepForNs(1'000'000);
        autosave->tick(0, false);
    }
    CHECK_FALSE(autosave->busy());
    CHECK(copied() == value);
    edit();
    const auto file = autosave->file();
    autosave->setTarget("Other", {});
    CHECK(openBundle(file).value().project->scenes[2].tracks[1].volume == value);
    edit();
    const auto last = autosave->file();
    autosave.reset();
    CHECK(openBundle(last).value().project->scenes[2].tracks[1].volume == value);
    // (on a slow machine the copies themselves take their time: some twenty of them)
    const double least = 40 * static_cast<double>(unpaced) / 1e6;
    CHECK(static_cast<double>(base::os::monotonicNs() - began) / 1e6 < kLongMs + least);
}
