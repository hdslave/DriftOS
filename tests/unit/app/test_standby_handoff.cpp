// app::StandbyHandoff (the boot menu's standby handoff): POWER always leads to a power-off, through the launcher's receipt
// or without it. The receipt in BOOTMENU_STANDBY_READY appears only after the writes, and a request that keeps the unit
// on can be made again.
#include "app/StandbyHandoff.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
using Request = app::StandbyHandoff::Request;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("standby-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

std::string text(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    std::ostringstream all; // (not istreambuf_iterator: GCC 13 -O3 sees a null streambuf in its inlined sbumpc)
    all << file.rdbuf();
    return all.str();
}

base::Result<void> written() { return {}; }
} // namespace

TEST_CASE("standby handoff: the receipt only after the writes, and none when the unit stays on", "[app][launcher]")
{
    const auto receipt = scratch("checked") / "ready";
    app::StandbyHandoff standby(receipt.string());
    REQUIRE(standby.offered());
    CHECK(standby.receipt() == receipt.string());
    CHECK(app::StandbyHandoff::kExitCode == 76);

    const auto stays = standby.prepare([] { return base::Result<void>::failure("POWER is on again"); });
    REQUIRE_FALSE(stays.ok());
    CHECK(stays.error().message == "POWER is on again");
    CHECK_FALSE(fs::exists(receipt));
    CHECK_FALSE(standby.ready());
    CHECK_FALSE(standby.alone());

    const auto ok = standby.prepare(
        [&]
        {
            CHECK_FALSE(fs::exists(receipt)); // the writes come first
            return base::Result<void> {};
        });
    REQUIRE(ok.ok());
    CHECK(fs::is_regular_file(receipt));
    CHECK(fs::file_size(receipt) == 0);
    CHECK(standby.ready());
    CHECK_FALSE(standby.alone());
}

TEST_CASE("standby handoff: without a launcher that takes it the program switches off by itself", "[app][launcher]")
{
    const auto dir = scratch("alone");
    struct Case
    {
        std::string receipt;
        std::string_view protocol;
    };
    for (const auto& c : {Case {"", "2"}, Case {"ready", "2"}, Case {"./power/ready", "2"}, // nothing offered
                          Case {(dir / "ready").string(), "3"}, Case {(dir / "ready").string(), "2x"},
                          Case {(dir / "ready").string(), " 2"}}) // a protocol this build does not know
    {
        app::StandbyHandoff standby(c.receipt, c.protocol);
        CHECK_FALSE(standby.offered());
        CHECK_FALSE(standby.keepTimer());
        CHECK(standby.receipt() == nullptr);
        int writes = 0;
        REQUIRE(standby.prepare(
                           [&]
                           {
                               ++writes;
                               return base::Result<void> {};
                           },
                           true)
                    .ok());
        CHECK(writes == 1); // still saved first
        CHECK(standby.alone());
        CHECK_FALSE(standby.ready());
        CHECK(fs::is_empty(dir));
    }

    app::StandbyHandoff missing((dir / "gone" / "ready").string(), "2"); // offered, but the receipt cannot be written
    REQUIRE(missing.offered());
    REQUIRE(missing.prepare(written, true).ok());
    CHECK(missing.alone());
    CHECK_FALSE(missing.ready());
    missing.stayOn(); // POWER is back on before the panel was asked
    CHECK_FALSE(missing.alone());
}

TEST_CASE("standby handoff: a compatible launcher receives the timer receipt", "[app][launcher]")
{
    const auto receipt = scratch("keep-timer") / "ready";
    app::StandbyHandoff standby(receipt.string(), "1");
    REQUIRE(standby.keepTimer());
    REQUIRE(standby.prepare(written).ok());
    CHECK(text(receipt) == "keep-timer\n");
    CHECK(standby.handOver(std::array<std::uint8_t, 128> {}));
    CHECK(text(receipt) == "keep-timer\n");
    CHECK_FALSE(fs::exists(receipt.string() + ".panel"));
}

TEST_CASE("standby handoff: only a physical request needs the final POWER check", "[app][launcher]")
{
    for (const bool byKey : {true, false})
    {
        const auto receipt = scratch(byKey ? "manual" : "software") / "ready";
        app::StandbyHandoff standby(receipt.string(), "2");
        REQUIRE(standby.preservePanel());
        REQUIRE(standby.keepTimer());
        const std::array<std::uint8_t, 128> frame {2, 0, 1, 255};
        REQUIRE(standby.prepare(written, byKey).ok());
        CHECK(text(receipt) == (byKey ? "panel-power\n" : "panel-software\n"));
        REQUIRE(standby.handOver(frame));
        CHECK(text(receipt.string() + ".panel") == std::string(frame.begin(), frame.end()));
        CHECK(text(receipt) == (byKey ? "panel-power\n" : "panel-software\n"));
    }
}

TEST_CASE("standby handoff: a panel link that cannot be handed over leaves the plain receipt", "[app][launcher]")
{
    const std::array<std::uint8_t, 129> bytes {2};
    for (const int length : {0, 127, 129, 128})
    {
        const auto receipt = scratch("no-panel") / "ready";
        if (length == 128) // a complete frame that cannot be written
            fs::create_directory(receipt.string() + ".panel");
        app::StandbyHandoff standby(receipt.string(), "2");
        REQUIRE(standby.prepare(written, true).ok());
        CHECK_FALSE(standby.handOver(std::span(bytes).first(static_cast<std::size_t>(length))));
        CHECK(standby.ready()); // the unit still goes off: the launcher opens the panel itself
        REQUIRE(fs::is_regular_file(receipt));
        CHECK(fs::file_size(receipt) == 0);
        CHECK(fs::is_regular_file(receipt.string() + ".power")); // and looks at the switch again
    }
    const auto receipt = scratch("no-panel-software") / "ready";
    app::StandbyHandoff standby(receipt.string(), "2");
    REQUIRE(standby.prepare(written).ok());
    CHECK_FALSE(standby.handOver({}));
    CHECK_FALSE(fs::exists(receipt.string() + ".power")); // AUTO STANDBY: the switch is on
}

TEST_CASE("standby handoff: requests wait for the next frame and are taken once", "[app][launcher]")
{
    app::StandbyHandoff standby("/nonexistent/ready");
    CHECK(standby.takeRequest() == Request::None);
    standby.request();
    standby.request(); // twice before the frame ran: one standby
    CHECK(standby.takeRequest() == Request::Software);
    CHECK(standby.takeRequest() == Request::None);
    standby.request(true);
    standby.request(); // AUTO STANDBY in the same frame changes nothing
    CHECK(standby.takeRequest() == Request::Power);
    CHECK(standby.takeRequest() == Request::None);
    standby.request();
    CHECK(standby.takeRequest(true) == Request::Software); // does not wait: a busy unit stays on
}

TEST_CASE("standby handoff: POWER waits for a save or file operation only while the disks are busy", "[app][launcher]")
{
    constexpr double quiet = app::StandbyHandoff::kQuietMs;
    app::StandbyHandoff standby("/tmp/unused/ready");

    standby.request(true);
    CHECK(standby.takeRequest(true, false, 100, 1000) == Request::None);
    CHECK(standby.waiting());
    CHECK(standby.takeRequest(true, false, 200, 1000 + quiet - 1) == Request::None); // still writing
    CHECK(standby.takeRequest(true, false, 300, 1000 + 2 * quiet) == Request::None); // however long it takes
    CHECK(standby.takeRequest(false, false, 300, 1001 + 2 * quiet) == Request::Power); // done
    CHECK_FALSE(standby.waiting());
    CHECK(standby.takeRequest(false, false, 300, 1002 + 2 * quiet) == Request::None); // once

    standby.request(true);
    CHECK(standby.takeRequest(true, false, 300, 0) == Request::None);
    CHECK(standby.takeRequest(true, false, 300, quiet - 1) == Request::None);
    CHECK(standby.takeRequest(true, false, 300, quiet) == Request::Power); // nothing moves: goes on without it

    standby.request(true); // something else keeps the disks busy for ever
    double now = 0;
    std::uint64_t activity = 0;
    while (standby.takeRequest(true, false, ++activity, now) == Request::None)
        now += quiet / 2;
    CHECK(now == app::StandbyHandoff::kMostMs);

    standby.request(true);
    CHECK(standby.takeRequest(true, false, 300, 0) == Request::None);
    CHECK(standby.takeRequest(true, true, 300, 1) == Request::None); // switched back on: forgotten
    CHECK_FALSE(standby.waiting());
    CHECK(standby.takeRequest(false, false, 300, 2) == Request::None);
}
