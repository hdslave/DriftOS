// SAVE AS PACKAGE for DriftOS and OPEN, through the PROJECT source with real plug-ins: the package takes the plug-in and
// its settings as they are now, the other machine offers to install it, and the track plays it once it is installed.
// Also: the package beside the projects and on a stick, REPLACE, and what is refused.
#include "app/SampleHost.h"
#include "domain/DriftPackage.h"
#include "hal/Platform.h"
#include "plugin/clap/StateFiles.h"
#include "HeldWorkers.h"
#include "PackageRig.h"
#include "StickPlatform.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
namespace
{
namespace fs = std::filesystem;
using namespace packagerig;
using gui::screens::SaveTarget;
constexpr const char* kSynth = "test.synth.clap";
constexpr const char* kSynthLabel = "Synth (CLAP notes) 1.2.3-sp16.4";
constexpr const char* kSynthFile = "clap_behaviour_fixture";
} // namespace

TEST_CASE("DriftOS package: a project moves to another machine with its plug-in, which is installed when the player agrees",
          "[drift-package]")
{
    Scratch tmp {"app-drift-package"};
    std::string state;
    {
        Machine a(tmp.dir() / "A", {kSynthFile});
        a.makePlugin(2, kSynth);
        REQUIRE(a.host->tracks().live(0, 2));
        REQUIRE(a.host->tracks().node(0, 2)->instance().setValue(1, 0.25)); // not saved anywhere yet
        CHECK_FALSE(a.source->wouldReplaceDriftPackage(SaveTarget::SaveAs, "Set"));
        const auto saved = a.package({SaveTarget::SaveAs, "Set"});
        INFO(saved.message);
        REQUIRE(saved.saved);
        CHECK(saved.message == "Saved Set.driftos");
        CHECK(a.document->bundle().empty()); // the open project stays what it was
        state = a.document->bus().project().scenes[0].tracks[2].plugin.state;
        REQUIRE_FALSE(state.empty());

        // The same name again: only after the question.
        CHECK_FALSE(a.package({SaveTarget::SaveAs, "Set", true}).saved);
        CHECK(a.source->wouldReplaceDriftPackage(SaveTarget::SaveAs, "Set"));
        CHECK(a.package({SaveTarget::SaveAs, "Set", true}).saved);
        CHECK_FALSE(a.package({SaveTarget::SaveAs, "a:b"}).saved);
        fs::create_directories(tmp.dir() / "B" / "data" / "Projects");
        fs::copy_file(a.document->projectsDir() / "Set.driftos", tmp.dir() / "Set.driftos");
    }
    Machine b(tmp.dir() / "B", {});
    fs::copy_file(tmp.dir() / "Set.driftos", b.document->projectsDir() / "Set.driftos");
    CHECK(b.open("Set").empty());
    CHECK(b.document->bundle() == b.document->projectsDir() / "Set.sixteen");
    CHECK(b.document->bus().project().scenes[0].tracks[2].plugin.state == state);
    b.host->frame(1, 0, -1);
    CHECK_FALSE(b.host->tracks().live(0, 2));

    auto plugins = b.source->packagePlugins();
    CHECK(plugins.offered == std::vector<std::string> {kSynthLabel});
    CHECK(plugins.unknown == plugins.offered);
    CHECK(plugins.absent.empty());
    CHECK(plugins.other.empty());
    CHECK(fs::is_empty(b.plugins)); // nothing is installed by itself

    bool installed = false;
    std::string message;
    b.source->installPlugins([&](bool ok, std::string text) { installed = ok, message = std::move(text); });
    INFO(message);
    REQUIRE(installed);
    CHECK(message == "Installed Synth (CLAP notes)");
    CHECK(fs::is_regular_file(b.plugins / "clap_behaviour_fixture.clap"));
    b.host->frame(2, 0, -1);
    REQUIRE(b.host->tracks().live(0, 2));
    CHECK(b.host->tracks().node(0, 2)->instance().value(1) == Catch::Approx(0.25));
    plugins = b.source->packagePlugins();
    CHECK(plugins.offered.empty());
    CHECK(plugins.other.empty()); // the same version

    REQUIRE(b.document->save()); // an ordinary project from here on
    CHECK(fs::exists(b.document->bundle() / "plugins" / plugin::clap::StateStore::fileNameOf(state)));
}

TEST_CASE("DriftOS package: a plug-in is installed on the stick that has the Plugins folder, or not at all",
          "[drift-package]")
{
    Scratch tmp {"app-drift-package-stick"};
    const auto stick = tmp.dir() / "usb1", emptied = tmp.dir() / "pulled";
    {
        Machine a(tmp.dir() / "A", {kSynthFile});
        a.makePlugin(2, kSynth);
        REQUIRE(a.package({SaveTarget::SaveAs, "Set"}).saved);
        fs::create_directories(tmp.dir() / "B" / "data" / "Projects");
        fs::copy_file(a.document->projectsDir() / "Set.driftos", tmp.dir() / "B" / "data" / "Projects" / "Set.driftos");
    }
    enum class Stick { In, OutBefore, OutDuring };
    const auto when = GENERATE(Stick::In, Stick::OutBefore, Stick::OutDuring);
    CAPTURE(static_cast<int>(when));
    Machine b(tmp.dir() / "B", {}, stick / "Plugins");
    auto base = hal::createPlatform({{"data_root", (tmp.dir() / "root").string()}});
    REQUIRE(base.ok());
    StickPlatform platform(std::move(base.value()), {stick}, false);
    app::SampleHost samples(base::threads::ThreadMap {}, tmp.dir() / "B" / "data", [&] { return b.document->bundle(); });
    b.context.platform = &platform;
    b.context.samples = &samples; // file operations on its workers
    app::UiRouter router;
    app::registerFrameArea(router, b.context);
    auto& source = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;
    bool open = false;
    source.open(b.listed("Set"), {}, [&](bool ok, std::string, std::vector<std::string>) { open = ok; });
    samples.workers().drain();
    REQUIRE(open);
    bool there = true; // as the platform has it
    b.host->findInstallFolder = [&] { return there ? (stick / "Plugins").string() : std::string {}; };
    const auto pull = [&] { // its mount point stays, and what is written there is lost
        fs::rename(stick, emptied);
        fs::create_directories(stick / "Plugins");
        there = false;
    };
    if (when == Stick::OutBefore)
        pull();
    bool installed = false;
    std::string message = "nothing happened";
    {
        HeldWorkers held(samples.workers());
        source.installPlugins([&](bool ok, std::string text) { installed = ok, message = std::move(text); });
        if (when == Stick::OutDuring)
            pull();
    }
    samples.workers().drain();
    INFO(message);
    CHECK(installed == (when == Stick::In));
    CHECK(fs::exists(stick / "Plugins" / "clap_behaviour_fixture.clap") == (when == Stick::In));
    CHECK_FALSE(message.empty());
    CHECK(message != "nothing happened");
    if (when != Stick::In)
        CHECK(fs::is_empty(stick / "Plugins"));
}

TEST_CASE("DriftOS package: a plug-in that is not installed is named, and SAVE ANYWAY leaves it out", "[drift-package]")
{
    Scratch tmp {"app-drift-absent"};
    Machine a(tmp.dir() / "A", {});
    a.makePlugin(2, "not.here");
    auto saved = a.package({SaveTarget::SaveAs, "Set"});
    CHECK_FALSE(saved.saved);
    CHECK(saved.message.empty());
    CHECK(saved.missing == std::vector<std::string> {"not.here (plug-in)"});
    CHECK(a.source->list(ProjectSort::Name).empty());
    saved = a.package({SaveTarget::SaveAs, "Set", false, true});
    INFO(saved.message);
    REQUIRE(saved.saved);
    CHECK(saved.message == "Saved Set.driftos without what is missing");
    CHECK(a.open("Set").empty());
    const auto plugins = a.source->packagePlugins();
    CHECK(plugins.offered.empty());
    CHECK(plugins.absent == std::vector<std::string> {"not.here"});
}

TEST_CASE("DriftOS package: another version of the plug-in stays", "[drift-package]")
{
    Scratch tmp {"app-drift-version"};
    Machine a(tmp.dir() / "A", {kSynthFile});
    a.makePlugin(2, kSynth);
    domain::driftPackage::Source source;
    source.plugins = {{kSynth, "Synth (CLAP notes)", "0.9", a.plugins / "clap_behaviour_fixture.clap"}};
    source.anyway = true;
    REQUIRE(domain::driftPackage::save(a.document->bus().project(), a.document->projectsDir() / "Old.driftos", source));
    CHECK(a.open("Old").empty());
    const auto plugins = a.source->packagePlugins();
    CHECK(plugins.offered.empty());
    CHECK(plugins.other == std::vector<std::string> {std::string(kSynthLabel) + " (saved with 0.9)"});
}

TEST_CASE("DriftOS package: a file that is no package leaves the open project and the projects folder alone",
          "[drift-package]")
{
    Scratch tmp {"app-drift-bad"};
    Machine a(tmp.dir() / "A", {});
    a.document->bus().execute(
        std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), 91.0));
    std::ofstream(a.document->projectsDir() / "Bad.driftos") << "not a package";
    CHECK(a.open("Bad").starts_with("failed: "));
    CHECK(a.document->bus().project().settings.tempo == 91.0);
    CHECK(a.source->list(ProjectSort::Name).size() == 1); // the file itself
}

TEST_CASE("DriftOS package: one that is unpacked but not opened leaves no project behind", "[drift-package]")
{
    Scratch tmp {"app-drift-refused"};
    Machine a(tmp.dir() / "A", {});
    REQUIRE(a.package({SaveTarget::SaveAs, "Set"}).saved);
    int asked = 0;
    a.context.projectChangeBlocked = [&asked] { return std::string(asked++ == 0 ? "" : "A recording has started"); };
    CHECK(a.open("Set") == "failed: A recording has started");
    CHECK(asked == 2);
    CHECK_FALSE(fs::exists(a.document->projectsDir() / "Set.sixteen"));
    CHECK(fs::exists(a.document->projectsDir() / "Set.driftos"));
    a.context.projectChangeBlocked = {};
    CHECK(a.open("Set").empty());
    CHECK(fs::exists(a.document->projectsDir() / "Set.sixteen"));
}
#endif
