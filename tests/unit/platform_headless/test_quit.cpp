// The whole program on the headless platform: start, open a page with the panel's keys, end.
#include "app/Bootstrap.h"
#include "app/StandbyHandoff.h"
#include "base/os/File.h"
#include "domain/PluginState.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"
#include "params/Params.h"
#include "services/store/Bundle.h"
#include "services/store/Resume.h"

#include <catch_amalgamated.hpp>

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

namespace
{
namespace fs = std::filesystem;

// A data folder whose last project has a PLUGIN track first. The plug-in is not installed: its page opens all the same.
struct Unit
{
    fs::path root, data = root / "data", bundle = data / "Projects" / "Song.sixteen", shot = root / "last.ppm";

    explicit Unit(const std::string& name) : root(fs::path(APP_ARTIFACT_DIR) / name)
    {
        fs::remove_all(root);
        fs::create_directories(bundle.parent_path());
        edit::CommandBus bus;
        bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                     base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                                                     static_cast<double>(model::TrackType::Plugin)));
        REQUIRE(domain::plugins::setTrackPlugin(bus, 0, 0, "org.driftos.not-installed", "Not installed"));
        REQUIRE(services::store::saveBundle(bus.project(), bundle));
        services::store::Resume resume({data / "System", data / "System" / "autosave"});
        REQUIRE(resume.markLoaded(bundle, {}));
    }
    // Presses `keys`, runs for half a second at most and returns the exit status.
    int run(const std::string& keys) const
    {
        return app::run({{"clock", "virtual"},
                         {"display", "offscreen"},
                         {"data_root", root.string()},
                         {"resources", std::string(APP_SOURCE_DIR) + "/resources"},
                         {"audio_device", "null"},
                         {"realtime", "off"},
                         {"run_seconds", "0.5"},
                         {"standby", "1"},
                         {"screenshot", shot.string()},
                         {"keys", keys}});
    }
};
// HOME's selected track opens its TRACK MENU, with SELECT PLUGIN in focus; three on are SET SCALE, NOTE and PLUGIN.
constexpr const char* kPluginPage = "sel.push,sel:3,sel.push";
} // namespace

TEST_CASE("quitting with a PLUGIN track's page on screen ends cleanly", "[quit]")
{
    const Unit unit("headless-quit");
    const auto lastFrame = [&](const std::string& keys)
    {
        fs::remove(unit.shot);
        CHECK(unit.run(keys) == 0);
        const auto picture = base::os::readFile(unit.shot.string());
        REQUIRE(picture.ok());
        return picture.value();
    };
    const auto page = lastFrame(kPluginPage);
    for (const char* other : {"", "sel.push", "sel.push,sel:3", "sel.push,sel.push"}) // HOME, the menu, its plug-in list
    {
        CAPTURE(other);
        CHECK(page != lastFrame(other));
    }
}

TEST_CASE("POWER with a PLUGIN track's page on screen reaches the boot menu's switch-off", "[quit][standby]")
{
    const Unit unit("headless-power");
    const auto receipt = unit.root / "receipt";
    REQUIRE(::setenv(app::StandbyHandoff::kVariable, receipt.c_str(), 1) == 0);
    const int status = unit.run(std::string(kPluginPage) + ",power");
    ::unsetenv(app::StandbyHandoff::kVariable);
    CHECK(status == app::StandbyHandoff::kExitCode);
    CHECK(fs::exists(receipt));
}
