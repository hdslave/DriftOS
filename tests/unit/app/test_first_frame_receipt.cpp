// app::FirstFrameReceipt (tools/launch-transition/README.md): the BOOTMENU_FRAME_READY file appears only when asked
// for, after the first frame, once — and an absolute path is the only way to ask.
#include "app/FirstFrameReceipt.h"

#include <catch_amalgamated.hpp>

#include <filesystem>

namespace fs = std::filesystem;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("first-frame-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("first-frame receipt: created at the first frame, once", "[app][launcher]")
{
    const auto file = scratch("once") / "ready";
    app::FirstFrameReceipt receipt(file.string());
    REQUIRE(receipt.wanted());
    CHECK_FALSE(fs::exists(file)); // nothing before the first frame
    CHECK_FALSE(receipt.sent());
    CHECK(receipt.send());
    CHECK(fs::is_regular_file(file));
    CHECK(fs::file_size(file) == 0);
    CHECK(receipt.sent());

    fs::remove(file);
    CHECK(receipt.send()); // later frames send nothing more
    CHECK_FALSE(fs::exists(file));
}

TEST_CASE("first-frame receipt: no launcher waiting, or a folder that is not there", "[app][launcher]")
{
    const char* relative = "freesp16-first-frame-receipt-test";
    const bool before = fs::exists(relative);
    for (const std::string path : {"", "freesp16-first-frame-receipt-test", "./freesp16-first-frame-receipt-test"})
    {
        app::FirstFrameReceipt none(path);
        CHECK_FALSE(none.wanted());
        CHECK_FALSE(none.send());
    }
    CHECK(fs::exists(relative) == before); // a relative path is not a receipt: nothing in the working directory

    const auto dir = scratch("missing");
    app::FirstFrameReceipt missing((dir / "gone" / "ready").string());
    REQUIRE(missing.wanted());
    CHECK_FALSE(missing.send()); // logged; the folder is the launcher's to make
    CHECK_FALSE(fs::exists(dir / "gone"));
    CHECK_FALSE(missing.send());
}
