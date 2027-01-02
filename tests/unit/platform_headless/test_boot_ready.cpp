// A launcher's receipt is also the point where it can uncover HOME. Exercise the real boot wiring.
#include "app/Bootstrap.h"
#include "app/FirstFrameReceipt.h"
#include "app/StandbyHandoff.h"
#include "base/os/File.h"
#include "edit/CommandBus.h"
#include "model/Project.h"
#include "platform/shared/audio/WavWriter.h"
#include "services/store/Autosave.h"
#include "services/store/Bundle.h"
#include "services/store/Resume.h"

#include <catch_amalgamated.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace
{
namespace fs = std::filesystem;

constexpr int kPulseFrames = 4410;

struct Launch
{
    fs::path root, data = root / "data", receipt = root / "ready", standby = root / "standby";
    hal::PlatformSettings settings {{"clock", "system"}, {"display", "offscreen"}, {"data_root", root.string()},
                                    {"resources", std::string(APP_SOURCE_DIR) + "/resources"},
                                    {"audio_device", "null"}, {"plugins", "0"}, {"midi", "0"}, {"standby", "1"},
                                    {"realtime", "off"}, {"run_seconds", "0.000000001"}}; // one UI pass

    explicit Launch(const char* name) : root(fs::absolute(fs::path(APP_ARTIFACT_DIR) / name))
    {
        fs::remove_all(root);
        const auto bundle = data / "Projects" / "Start.sixteen";
        fs::create_directories(bundle.parent_path());
        auto p = model::newProject();
        p->samples.push_back({"pulse", "$Bundle/pulse.wav", "pulse", {}});
        p->scenes[0].tracks[0].playback.sample = "pulse";
        p->scenes[0].patterns[0].cells[0][0].trig = model::Trig::Full;
        REQUIRE(services::store::saveBundle(*p, bundle));
        fs::create_directories(bundle / "samples");
        platform::shared::WavWriter wav;
        REQUIRE(wav.open((bundle / "samples/pulse.wav").string(), 44100, 1, platform::shared::WavSampleFormat::Pcm16));
        std::vector<std::int16_t> pulse(kPulseFrames);
        for (std::size_t i = 0; i < pulse.size(); ++i)
            pulse[i] = i % 100 < 50 ? 4000 : -4000;
        REQUIRE(wav.write(pulse));
        REQUIRE(wav.close());
        services::store::Resume resume({data / "System", data / "System" / "autosave"});
        REQUIRE(resume.markLoaded(bundle, {}));
    }

    int run()
    {
        REQUIRE(::setenv(app::FirstFrameReceipt::kVariable, receipt.c_str(), 1) == 0);
        REQUIRE(::setenv(app::StandbyHandoff::kVariable, standby.c_str(), 1) == 0);
        const int status = app::run(settings);
        ::unsetenv(app::StandbyHandoff::kVariable);
        ::unsetenv(app::FirstFrameReceipt::kVariable);
        return status;
    }
};
} // namespace

TEST_CASE("boot: the launcher cannot uncover the resumed project on its first update", "[boot-ready][serial]")
{
    Launch launch("boot-one-pass");
    SECTION("the engine has yet to acknowledge the installs")
    {
        REQUIRE(launch.run() == 0);
        CHECK_FALSE(fs::exists(launch.receipt));
    }
    SECTION("an untitled autosave is also a resume")
    {
        const auto system = launch.data / "System";
        services::store::Resume resume({system, system / "autosave"});
        edit::CommandBus bus;
        services::store::Autosave autosave(bus, {.folder = system / "autosave",
                                                  .recordUntitled = [&] { return resume.recordUntitled(); }});
        autosave.setTarget("Untitled", {});
        bus.markModified(edit::DirtyChunks::all());
        autosave.setUnsaved(bus.dirtyChunks());
        REQUIRE(autosave.writeBlocking());
        REQUIRE(resume.atStartup(true).source == autosave.file());
        REQUIRE(launch.run() == 0);
        CHECK_FALSE(fs::exists(launch.receipt));
    }
    SECTION("POWER still reaches standby during the wait")
    {
        launch.settings["keys"] = "play,power";
        REQUIRE(launch.run() == app::StandbyHandoff::kExitCode);
        CHECK(fs::exists(launch.standby));
        CHECK_FALSE(fs::exists(launch.receipt));
    }
    SECTION("a blank project or an absent engine callback can draw immediately")
    {
        SECTION("new project") { launch.settings["resume"] = "0"; }
        SECTION("offline") { launch.settings["audio_device"] = "offline"; }
        SECTION("diagnostic oscillator") { launch.settings["test_tone"] = "220"; }
        REQUIRE(launch.run() == 0);
        CHECK(fs::exists(launch.receipt));
    }
}

TEST_CASE("boot: PLAY during resume sounds the bundled first step when HOME appears", "[boot-ready][serial]")
{
    Launch launch("boot-play");
    const auto capture = launch.root / "out.wav";
    launch.settings["audio_device"] = "file:" + capture.string();
    launch.settings["keys"] = "play";
    launch.settings["run_seconds"] = "1";
    REQUIRE(launch.run() == 0);
    REQUIRE(fs::exists(launch.receipt));
    const auto bytes = base::os::readFile(capture.string());
    REQUIRE(bytes);
    REQUIRE(bytes->size() > 44);
    // The square pulse has no silent samples. Count consecutive frames from its first edge
    // in the left PCM16 channel. A missed step cannot sound again during this run.
    int audible = 0;
    for (std::size_t i = 45; i < bytes->size(); i += 4)
    {
        const auto high = std::to_integer<unsigned>(bytes.value()[i]);
        if (high > 2 && high < 253)
            ++audible;
        else if (audible)
            break;
    }
    CHECK(audible == kPulseFrames);
}
