#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/units/djs1000/DjsSection.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "gui/screens/effects/FxView.h"
#include "gui/widgets/Progress.h"
#include "model/Project.h"
#include "surface/LampRules.h"
#include "surface/ShellPort.h"

#include <catch_amalgamated.hpp>

namespace
{
using hal::Control;
using Kind = hal::ControlEvent::Kind;
constexpr int kMaster = static_cast<int>(base::FxSlot::Master);

struct DjRig final : surface::ShellPort
{
    edit::CommandBus bus;
    app::GuiHost gui {bus, nullptr, ""};
    gui::Shell& shell = gui.shell();
    app::DjsSection dj {shell, *this, nullptr, gui.context().settings};
    void forward(const hal::ControlEvent&, double) override {}
    int selectedTrack() const override { return 0; }
    void selectTrack(int) override {}
    bool showing(surface::Destination) const override { return false; }
    void open(surface::Destination) override {}
    void back() override {}
    bool blocksNavigation() const override { return shell.blocksNavigation(); }

    bool lit(Control key)
    {
        surface::LampFrame frame;
        dj.lamps(frame);
        return frame[key].mode == surface::LampMode::On;
    }
};
} // namespace

TEST_CASE("DJS-1000 save progress blocks DJ edits until the overlay closes", "[app][djs1000]")
{
    DjRig r;
    REQUIRE(domain::selectFxType(r.bus, kMaster, 0, 0, model::EffectType::Chorus));
    const auto& scene = r.bus.project().scenes[0];
    const auto before = scene.masterFx;
    const bool clock = r.bus.project().midi.output.clock;
    gui::ProgressRequest saving;
    saving.title = "SAVING";
    auto* progress = r.shell.showProgress(std::move(saving));
    REQUIRE(progress != nullptr);
    for (auto c : {Control::Master, Control::Sync, Control::FxOn, Control::LiveSampling})
        CHECK_FALSE(r.dj.control({Kind::Press, c}));
    CHECK_FALSE(r.dj.control({Kind::Value, Control::FxLevel, 1023}));
    CHECK(r.bus.project().midi.output.clock == clock);
    CHECK_FALSE(r.lit(Control::Sync));
    CHECK(scene.masterFx == before);

    progress->done();
    CHECK(r.dj.control({Kind::Press, Control::Master}));
    CHECK(r.bus.project().midi.output.clock != clock);
    CHECK(r.dj.control({Kind::Press, Control::Sync}));
    CHECK(r.lit(Control::Sync));
    CHECK(r.dj.control({Kind::Press, Control::FxOn}));
    CHECK(scene.masterFx.bypass != before.bypass);
}

TEST_CASE("DJS-1000 FX lamp and LEVEL follow master 1 without rebuilding the rack", "[app][djs1000]")
{
    int rackReads = 0;
    DjRig r;
    r.gui.router().addView("fx.slots", [&]() -> const void* { ++rackReads; return nullptr; });
    CHECK_FALSE(r.lit(Control::FxOn));
    REQUIRE(domain::selectFxType(r.bus, kMaster, 0, 0, model::EffectType::Chorus));
    CHECK(r.lit(Control::FxOn));
    REQUIRE(r.dj.control({Kind::Value, Control::FxLevel, 0}));
    const auto& first = r.bus.project().scenes[0].masterFx;
    const auto low = first.params.back();
    REQUIRE(r.dj.control({Kind::Value, Control::FxLevel, 1023}));
    CHECK(first.params.back() > low);
    REQUIRE(r.dj.control({Kind::Press, Control::FxOn}));
    CHECK_FALSE(r.lit(Control::FxOn));
    REQUIRE(r.dj.control({Kind::Press, Control::FxOn}));
    r.shell.command({"fx.setMode", 0, static_cast<int>(model::FxMode::Send)});
    CHECK_FALSE(r.lit(Control::FxOn));
    r.shell.command({"fx.setMode", 0, static_cast<int>(model::FxMode::Master)});
    CHECK(r.lit(Control::FxOn));
    r.shell.state().scene = 2;
    CHECK_FALSE(r.lit(Control::FxOn));
    REQUIRE(domain::selectFxPlugin(r.bus, kMaster, 1, 0, "test.stereo", "Stereo gain", ""));
    REQUIRE(r.lit(Control::FxOn));
    const auto* master = r.shell.viewAs<gui::screens::MasterFxView>("fx.master");
    REQUIRE(master != nullptr);
    CHECK(master->mixKey == "master.plugin.mix");
    REQUIRE(r.dj.control({Kind::Value, Control::FxLevel, 0}));
    const auto& plugin = r.bus.project().scenes[1].masterFx;
    const auto dry = plugin.params.back();
    REQUIRE(r.dj.control({Kind::Value, Control::FxLevel, 1023}));
    CHECK(plugin.params.back() > dry);
    CHECK(rackReads == 0);
}

TEST_CASE("DJS-1000 panel discovery leaves the saved MASTER mix intact until LEVEL moves", "[app][djs1000]")
{
    DjRig r;
    REQUIRE(domain::selectFxType(r.bus, kMaster, 0, 0, model::EffectType::Chorus));
    const auto& master = r.bus.project().scenes[0].masterFx;
    const auto saved = master;
    const std::int16_t first = saved.params.back() > 0 ? 0 : 1023;
    REQUIRE(r.dj.control({Kind::Value, Control::FxLevel, first, hal::kSourcePanel}));
    CHECK(master == saved);
    REQUIRE(r.dj.control({Kind::Value, Control::FxLevel, 512, hal::kSourcePanel}));
    const auto middle = master.params.back();
    REQUIRE(r.dj.control({Kind::Value, Control::FxLevel, 0, hal::kSourcePanel}));
    CHECK(master.params.back() < middle);
}

TEST_CASE("DJS-1000 waits for the engine clock switch even if the UI has already switched", "[app][djs1000]")
{
    DjRig r;
    app::EngineHost host {4, 2, 44100, app::EngineHost::ChannelMap::MainPhones};
    app::DjsSection dj {r.shell, r, &host, r.gui.context().settings};
    engine::UiFeed feed {};
    feed.blocks = 100;
    feed.bpm = 120;
    dj.frame(feed, false);
    REQUIRE(dj.control({Kind::Press, Control::Sync}));
    feed.syncSource = 2;
    feed.blocks = 140;
    dj.frame(feed, false);
    REQUIRE(dj.control({Kind::Press, Control::Sync}));
    REQUIRE(dj.control({Kind::Value, Control::TempoFader, 1023}));
    feed.blocks = 200;
    dj.frame(feed, false);
    host.bridge().drain(host.engine());
    CHECK(host.bridge().applied() == 0);
    feed.syncSource = 0;
    feed.blocks = 240;
    dj.frame(feed, false);
    host.bridge().drain(host.engine());
    CHECK(host.bridge().applied() == 1);
    CHECK(host.engine().transport().bpm() == Catch::Approx(127.2));
}
