#include "app/Settings.h"
#include "gui/screens/utility/SettingsColumns.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdlib>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

TEST_CASE("command line keys")
{
    const std::array<const char*, 4> args {"--audio_device=null", "run_seconds=2", "--list_audio", "--x=a=b"};
    auto s = app::parseCommandLine(args);
    REQUIRE(s.ok());
    REQUIRE(s.value().at("audio_device") == "null");
    REQUIRE(s.value().at("run_seconds") == "2");
    REQUIRE(s.value().at("list_audio") == "1");
    REQUIRE(s.value().at("x") == "a=b");
    const std::array<const char*, 1> bad {"oops"};
    REQUIRE_FALSE(app::parseCommandLine(bad).ok());
    const std::array<const char*, 1> help {"-h"};
    REQUIRE(app::parseCommandLine(help).value().contains("help"));
}

TEST_CASE("the SP-16 skips the boot film even with an old launch setting", "[app][boot-film]")
{
    hal::PlatformSettings settings;
    CHECK_FALSE(app::previewBootFilm(settings, true));
    CHECK_FALSE(app::previewBootFilm(settings, false));
    app::mergeConfigText("boot_film=1", settings);
    CHECK_FALSE(app::previewBootFilm(settings, true));
    CHECK(app::previewBootFilm(settings, false));
    settings["gui"] = "0";
    CHECK_FALSE(app::previewBootFilm(settings, false));
    settings["boot_film"] = "preview";
    CHECK_FALSE(app::previewBootFilm(settings, true));
    settings["gui"] = "1";
    CHECK(app::previewBootFilm(settings, true));
    CHECK_FALSE(app::previewBootFilm(settings, false));
}

TEST_CASE("config text merges under the command line")
{
    hal::PlatformSettings s {{"audio_rate", "48000"}};
    app::mergeConfigText("# comment\n audio_rate = 44100\naudio_period=128 # trailing\n\nnoequals\n=x\r\n", s);
    REQUIRE(s.at("audio_rate") == "48000");
    REQUIRE(s.at("audio_period") == "128");
    REQUIRE(s.size() == 2);
}

TEST_CASE("environment prefix follows the boot menu's rule")
{
    REQUIRE(app::environmentPrefix("driftos") == "DRIFTOS_");
    REQUIRE(app::environmentPrefix("freesp16") == "FREESP16_");
    REQUIRE(app::environmentPrefix("freesp16-v2") == "FREESP16_V2_");
    REQUIRE(app::environmentPrefix("My App.2") == "MY_APP_2_");
}

TEST_CASE("environment merges under the command line and over the config file")
{
    hal::PlatformSettings s {{"audio_rate", "48000"}};
    const std::vector<std::pair<std::string, std::string>> env {
        {"FREESP16_AUDIO_RATE", "44100"}, {"FREESP16_AUDIO_DEVICE", "null"}, {"FREESP16_", "empty"},
        {"FREESP16_V2_SCALE", "2"}, {"OTHER_KEY", "x"}};
    app::mergeEnvironment(env, "FREESP16_", s);
    REQUIRE(s.at("audio_rate") == "48000");
    REQUIRE(s.at("audio_device") == "null");
    REQUIRE(s.at("v2_scale") == "2"); // an unknown key, ignored like any other
    REQUIRE(s.size() == 3);
    app::mergeConfigText("audio_device=default\nresume=0\n", s);
    REQUIRE(s.at("audio_device") == "null");
    REQUIRE(s.at("resume") == "0");

    hal::PlatformSettings v2;
    app::mergeEnvironment(env, "FREESP16_V2_", v2);
    REQUIRE(v2 == hal::PlatformSettings {{"scale", "2"}});
}

TEST_CASE("DriftOS keeps the previous environment prefix as a fallback")
{
    ::setenv("BOOTMENU_APP_ID", "test-custom-name", 1);
    ::setenv("TEST_CUSTOM_NAME_TEST_CUSTOM", "from-config", 1);
    ::setenv("DRIFTOS_TEST_CUSTOM", "current", 1);
    ::setenv("DRIFTOS_TEST_SETTING", "current", 1);
    ::setenv("HDSLAVEOS_SP16_TEST_SETTING", "legacy", 1);
    ::setenv("HDSLAVEOS_SP16_TEST_FALLBACK", "legacy", 1);
    ::setenv("DRIFTOS_TEST_OVERRIDE", "current", 1);

    hal::PlatformSettings settings {{"test_override", "command-line"}};
    app::mergeSettingsEnvironment(settings);

    for (const char* key : {"BOOTMENU_APP_ID", "TEST_CUSTOM_NAME_TEST_CUSTOM", "DRIFTOS_TEST_CUSTOM",
                            "DRIFTOS_TEST_SETTING", "HDSLAVEOS_SP16_TEST_SETTING", "HDSLAVEOS_SP16_TEST_FALLBACK",
                            "DRIFTOS_TEST_OVERRIDE"})
        ::unsetenv(key);
    CHECK(settings.at("test_custom") == "from-config");
    CHECK(settings.at("test_setting") == "current");
    CHECK(settings.at("test_fallback") == "legacy");
    CHECK(settings.at("test_override") == "command-line");
}

#include "app/DevConsole.h"

TEST_CASE("dev console dispatches commands")
{
    app::DevConsole c;
    int calls = 0;
    c.add("echo", "say it back", [&](std::string_view a) {
        ++calls;
        return std::string(a) + "\n";
    });
    REQUIRE(c.run("  echo hello world ") == "hello world\n");
    REQUIRE(calls == 1);
    REQUIRE(c.run("").empty());
    REQUIRE(c.run("nope").starts_with("unknown command: nope"));
    const auto help = c.run("help");
    REQUIRE(help.find("echo") != std::string::npos);
    REQUIRE(help.find("say it back") != std::string::npos);
    REQUIRE(c.poll() == 0);
}

TEST_CASE("BUFFER SIZE: the setting's labels are the sizes the codecs are asked for")
{
    const auto* setting = gui::screens::utility::findSetting("audio_buffer");
    REQUIRE(setting != nullptr);
    CHECK(setting->defaultValue == 0.0f);
    for (std::size_t i = 0; i < std::size(app::kCodecBuffers); ++i)
    {
        const auto size = app::codecBuffer(static_cast<float>(i));
        char text[16];
        setting->column.format(setting->column.ctx, static_cast<float>(i), text, sizeof text);
        CHECK(std::string(text) == std::to_string(size.frames) + " x " + std::to_string(size.periods));
    }
    for (const float unknown : {-1.0f, static_cast<float>(std::size(app::kCodecBuffers)), 1.0e9f})
    {
        CHECK(app::codecBuffer(unknown).frames == 64);
        CHECK(app::codecBuffer(unknown).periods == 2);
    }
}
