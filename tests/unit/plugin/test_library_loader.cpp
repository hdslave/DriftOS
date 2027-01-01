// plugin::clap::LibraryLoader: a CLAP binary read through at a pace, opened and initialised, and locked in pieces on
// its own thread before the message thread creates a plug-in from it; DsoRegistry's LockMode::Later, whose lock any
// acquire(…, Now) finishes.
#include "LockedMappings.h"
#include "PluginTestUtil.h"
#include "base/os/Memory.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/LibraryLoader.h"

#include <catch_amalgamated.hpp>

#include <chrono>
#include <filesystem>
#include <thread>

using plugin::clap::DsoRegistry;
using plugin::clap::LibraryLoader;
using State = LibraryLoader::State;

namespace
{
std::string canonical(const std::string& p) { return std::filesystem::canonical(p).string(); }
std::string fixturePath() { return canonical(plugintest::behaviourFixture()); }
// The lock cases each lock a binary no other case locks: a fixture can stay loaded, its pages locked, after its
// registry closes (a GNU unique symbol keeps it), so a case that needs unlocked pages must not share one.
std::string piecesFixture() { return canonical(plugintest::fixture("clap_delay_fixture.clap")); }
std::string laterFixture() { return canonical(plugintest::fixture("clap_screen1_fixture.clap")); }

// Asks until the state is Ready or Failed (the message thread's every-frame request), at most `limitMs`.
State settle(LibraryLoader& loader, const std::string& path, int limitMs = 20000)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(limitMs);
    State s = loader.request(path);
    while (s != State::Ready && s != State::Failed && std::chrono::steady_clock::now() < until)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        s = loader.request(path);
    }
    return s;
}

struct AssumeLocked
{
    explicit AssumeLocked(bool on) { base::os::assumeCurrentMemoryLocked(on); }
    ~AssumeLocked() { base::os::assumeCurrentMemoryLocked(false); }
};
} // namespace

TEST_CASE("library loader: a read is paced by its size and never paced longer than maxMs", "[plugin][clap][loader]")
{
    LibraryLoader::Pace pace;
    pace.bytesPerSecond = 8ull << 20;
    pace.maxMs = 2000;
    CHECK(LibraryLoader::plannedMs(pace, 1ull << 20) == 125);
    CHECK(LibraryLoader::plannedMs(pace, (36ull << 20) / 10) == 450);   // 3.6 MiB
    CHECK(LibraryLoader::plannedMs(pace, 35ull << 20) == 2000);          // 4375 ms at the pace: capped
    CHECK(LibraryLoader::plannedMs(pace, 1) == 1);                       // rounded up: never 0 for a byte
    CHECK(LibraryLoader::plannedMs(pace, 0) == 0);
    pace.bytesPerSecond = 0; // unpaced
    CHECK(LibraryLoader::plannedMs(pace, 35ull << 20) == 0);
}

TEST_CASE("library loader: a binary is read at its pace, then opened; the registry then holds it",
          "[plugin][clap][loader][serial]")
{
    const std::string path = fixturePath();
    const auto size = std::filesystem::file_size(path);
    DsoRegistry reg;
    LibraryLoader::Pace pace;
    pace.readChunkBytes = 16 << 10; // several pieces even for a small fixture
    pace.maxMs = 10000;
    SECTION("at the rate")
    {
        pace.bytesPerSecond = size * 1000 / 250; // 250 ms for this file
    }
    SECTION("at maxMs")
    {
        pace.bytesPerSecond = 1; // days at the rate
        pace.maxMs = 250;
    }
    LibraryLoader loader(reg, pace);
    const auto started = std::chrono::steady_clock::now();
    CHECK(loader.request(path) != State::Ready); // queued or loading: the slot waits
    REQUIRE(settle(loader, path) == State::Ready);
    const auto took = std::chrono::steady_clock::now() - started;
    const auto load = loader.load(path);
    REQUIRE(load.has_value());
    CHECK(load->bytes == size);
    CHECK(load->plannedMs >= 249);
    CHECK(load->plannedMs <= 251);
    CHECK(load->readMs + 1 >= load->plannedMs); // the last piece waited for its time
    CHECK(took >= std::chrono::milliseconds(load->plannedMs - 1));
    CHECK(reg.holds(path));
    CHECK(reg.loaded() == 1);
    auto dso = reg.acquire(path); // what the message thread's create() gets: the binary already loaded
    REQUIRE(dso);
    CHECK(reg.loaded() == 1);
}

TEST_CASE("library loader: a binary the registry holds is ready at once; a missing one fails with the registry's error",
          "[plugin][clap][loader]")
{
    const std::string path = fixturePath();
    DsoRegistry reg;
    REQUIRE(reg.acquire(path));
    LibraryLoader loader(reg, {});
    CHECK(loader.request(path) == State::Ready);
    CHECK_FALSE(loader.load(path).has_value()); // nothing was read

    const std::string missing = path + ".missing";
    CHECK(settle(loader, missing) == State::Failed);
    const auto again = reg.acquire(missing); // the slot's mount reports it as it always did
    REQUIRE_FALSE(again);
    CHECK(again.error().message == "The plug-in file does not load");
    CHECK(loader.state("never.asked") == State::Unknown);
}

TEST_CASE("library loader: closing stops a long paced read at its next piece", "[plugin][clap][loader][serial]")
{
    const std::string path = fixturePath();
    DsoRegistry reg;
    LibraryLoader::Pace pace;
    pace.bytesPerSecond = 1;
    pace.maxMs = 60000;
    pace.readChunkBytes = 4096;
    auto loader = std::make_unique<LibraryLoader>(reg, pace);
    loader->request(path);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (loader->state(path) != State::Loading && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(loader->state(path) == State::Loading);
    const auto closing = std::chrono::steady_clock::now();
    loader.reset();
    CHECK(std::chrono::steady_clock::now() - closing < std::chrono::seconds(1));
    CHECK_FALSE(reg.holds(path)); // stopped before the open
}

TEST_CASE("library loader: with the app's memory locked, a binary's segments are locked in pieces",
          "[plugin][clap][loader][registry]")
{
    const std::string path = piecesFixture();
    {
        // The fixture's pages start unlocked in this process (another test's registry may have mapped it before).
        DsoRegistry reg;
        REQUIRE(reg.acquire(path));
        if (plugintest::lockedMappingsUnavailable() == nullptr)
            REQUIRE(plugintest::lockedMappings(path).lockedKiB == 0);
    }
    const AssumeLocked locked(true);
    DsoRegistry reg;
    LibraryLoader::Pace pace;
    pace.bytesPerSecond = 0; // unpaced read
    pace.lockChunkBytes = 4096;
    pace.lockGapMs = 0;
    LibraryLoader loader(reg, pace);
    REQUIRE(settle(loader, path) == State::Ready);
    const auto load = loader.load(path);
    REQUIRE(load.has_value());
    auto dso = reg.acquire(path, DsoRegistry::LockMode::Later); // (Later: this check must not lock anything itself)
    REQUIRE(dso);
    std::size_t bytes = 0;
    for (const auto& seg : base::os::moduleSegments(&dso.value()->entry()))
        bytes += seg.bytes;
    REQUIRE(bytes > 4096);
    CHECK(load->lockPieces == static_cast<int>(bytes / 4096)); // one mlock a page: in pieces, every one of them
    CHECK(load->lockedBytes == bytes);
    CHECK(load->refusedBytes == 0);
    if (const char* why = plugintest::lockedMappingsUnavailable())
        SKIP(why);
    const auto mapped = plugintest::lockedMappings(path);
    REQUIRE(mapped.mappings > 0);
    CHECK(mapped.rssKiB > 0);
    CHECK(mapped.lockedKiB == mapped.rssKiB);
}

TEST_CASE("plugin registry: a binary opened to be locked later is locked by the next acquire that needs it now",
          "[plugin][clap][registry]")
{
    if (const char* why = plugintest::lockedMappingsUnavailable())
        SKIP(why);
    const std::string path = laterFixture();
    const AssumeLocked locked(true);
    DsoRegistry reg;
    REQUIRE(reg.acquire(path, DsoRegistry::LockMode::Later));
    const auto later = plugintest::lockedMappings(path);
    REQUIRE(later.mappings > 0);
    CHECK(later.lockedKiB == 0); // left to the loader
    REQUIRE(reg.acquire(path, DsoRegistry::LockMode::Now)); // a plug-in created before the loader is done
    const auto now = plugintest::lockedMappings(path);
    CHECK(now.rssKiB > 0);
    CHECK(now.lockedKiB == now.rssKiB);
}

TEST_CASE("library loader: an urgent binary loads before the others waiting", "[plugin][clap][loader][serial]")
{
    const std::string first = fixturePath();
    const std::string other = canonical(plugintest::effectFixture());
    const std::string urgent = canonical(plugintest::exampleSynth());
    DsoRegistry reg;
    LibraryLoader::Pace pace;
    pace.bytesPerSecond = 1; // every read takes maxMs
    pace.maxMs = 300;
    pace.readChunkBytes = 16 << 10;
    LibraryLoader loader(reg, pace);
    loader.request(first);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (loader.state(first) != State::Loading && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(loader.state(first) == State::Loading);
    CHECK(loader.request(other) == State::Queued);
    SECTION("asked for as urgent")
    {
        CHECK(loader.request(urgent, true) == State::Queued);
    }
    SECTION("queued, then asked for again as urgent")
    {
        CHECK(loader.request(urgent) == State::Queued);
        CHECK(loader.request(urgent, true) == State::Queued); // moved ahead
    }
    REQUIRE(settle(loader, first) == State::Ready);
    // The next one taken (each read takes 300 ms, so the one after it cannot have started yet).
    const auto by = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (loader.state(urgent) == State::Queued && loader.state(other) == State::Queued &&
           std::chrono::steady_clock::now() < by)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto next = loader.state(urgent);
    CHECK((next == State::Loading || next == State::Ready));
    CHECK(loader.state(other) == State::Queued); // still waiting: the urgent one went first
    CHECK(settle(loader, urgent) == State::Ready);
    CHECK(settle(loader, other) == State::Ready);
}
