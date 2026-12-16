// app::StandbyHandoff (the boot menu's standby handoff): the receipt in BOOTMENU_STANDBY_READY appears only after
// every write succeeded, never without a launcher that offers the handoff, and a refused request can be made again.
#include "app/StandbyHandoff.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("standby-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("standby handoff: the receipt only after every write succeeded", "[app][launcher]")
{
    const auto receipt = scratch("checked") / "ready";
    app::StandbyHandoff standby(receipt.string());
    REQUIRE(standby.offered());
    CHECK(app::StandbyHandoff::kExitCode == 76);

    int writes = 0;
    const auto failed = standby.prepare(
        [&]
        {
            ++writes;
            return base::Result<void>::failure("Could not write the unsaved changes", "disk full");
        });
    REQUIRE_FALSE(failed.ok());
    CHECK(failed.error().message == "Could not write the unsaved changes"); // what the screen shows
    CHECK(writes == 1);
    CHECK_FALSE(fs::exists(receipt)); // the launcher must not switch off: the unit stays on
    CHECK_FALSE(standby.ready());

    const auto ok = standby.prepare(
        [&]
        {
            ++writes;
            CHECK_FALSE(fs::exists(receipt)); // the writes come first
            return base::Result<void> {};
        });
    REQUIRE(ok.ok());
    CHECK(writes == 2);
    CHECK(fs::is_regular_file(receipt));
    CHECK(fs::file_size(receipt) == 0);
    CHECK(standby.ready());
}

TEST_CASE("standby handoff: refused without a launcher that offers it, or when the receipt cannot be made",
          "[app][launcher]")
{
    for (const std::string value : {"", "ready", "./power/ready"})
    {
        app::StandbyHandoff none(value, "2");
        CHECK_FALSE(none.offered());
        CHECK_FALSE(none.keepTimer());
        int writes = 0;
        const auto r = none.prepare(
            [&]
            {
                ++writes;
                return base::Result<void> {};
            });
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().message.find("Boot menu") != std::string::npos);
        CHECK(writes == 0); // nothing would release the stick: no switch-off, so nothing to prepare
        CHECK_FALSE(none.ready());
    }

    const auto dir = scratch("missing");
    app::StandbyHandoff missing((dir / "gone" / "ready").string());
    REQUIRE(missing.offered());
    const auto r = missing.prepare([] { return base::Result<void> {}; });
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message.find("Boot menu") != std::string::npos);
    CHECK_FALSE(missing.ready());
    CHECK_FALSE(fs::exists(dir / "gone"));
}

TEST_CASE("standby handoff: an unknown protocol cannot request legacy standby", "[app][launcher]")
{
    const auto receipt = scratch("unsupported") / "ready";
    for (const char* protocol : {"3", "2x", " 2"})
    {
        app::StandbyHandoff standby(receipt.string(), protocol);
        CHECK_FALSE(standby.offered());
        CHECK_FALSE(standby.keepTimer());
        bool wrote = false;
        const auto result = standby.prepare([&] {
            wrote = true;
            return base::Result<void> {};
        }, true);
        REQUIRE_FALSE(result);
        CHECK_FALSE(wrote);
        CHECK_FALSE(standby.ready());
        CHECK_FALSE(fs::exists(receipt));
    }
}

TEST_CASE("standby handoff: a compatible launcher receives the timer receipt", "[app][launcher]")
{
    const auto receipt = scratch("keep-timer") / "ready";
    app::StandbyHandoff standby(receipt.string(), "1");
    REQUIRE(standby.keepTimer());
    REQUIRE(standby.prepare([&] {
        CHECK_FALSE(fs::exists(receipt));
        return base::Result<void> {};
    }).ok());
    std::ifstream file(receipt);
    std::string marker;
    REQUIRE(std::getline(file, marker));
    CHECK(marker == "keep-timer");
    CHECK_FALSE(standby.savePanel({}));
    CHECK(standby.savePanel(std::array<std::uint8_t, 128> {}));
    CHECK_FALSE(fs::exists(receipt.string() + ".panel"));
}

TEST_CASE("standby handoff: requests wait for the next frame and are taken once", "[app][launcher]")
{
    app::StandbyHandoff standby("/nonexistent/ready");
    CHECK_FALSE(standby.takeRequest());
    standby.request();
    standby.request(); // POWER pressed twice before the frame ran: one standby
    CHECK(standby.takeRequest());
    CHECK_FALSE(standby.takeRequest());
}

TEST_CASE("standby handoff: only a physical request needs the final POWER check", "[app][launcher]")
{
    for (bool byKey : {true, false})
    {
        const auto receipt = scratch(byKey ? "manual" : "software") / "ready";
        app::StandbyHandoff standby(receipt.string(), "2");
        REQUIRE(standby.preservePanel());
        REQUIRE(standby.keepTimer());
        const std::array<std::uint8_t, 128> frame {2, 0, 1, 255};
        CHECK_FALSE(standby.savePanel(frame));
        REQUIRE(standby.prepare({}, byKey));
        std::ifstream file(receipt);
        std::string marker;
        REQUIRE(std::getline(file, marker));
        CHECK(marker == (byKey ? "panel-power" : "panel-software"));
        CHECK_FALSE(standby.savePanel({}));
        CHECK_FALSE(standby.savePanel(std::span(frame).first(127)));
        CHECK_FALSE(standby.savePanel(std::array<std::uint8_t, 129> {}));
        CHECK_FALSE(fs::exists(receipt.string() + ".panel"));
        REQUIRE(standby.savePanel(frame));
        const auto path = receipt.string() + ".panel";
        CHECK(fs::file_size(path) == frame.size());
        std::ifstream saved(path, std::ios::binary);
        for (auto byte : frame)
            CHECK(saved.get() == byte);
        fs::remove(path);
        fs::create_directory(path);
        CHECK_FALSE(standby.savePanel(frame));
    }
}
