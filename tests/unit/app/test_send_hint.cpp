// The send hint in the app (app/views/track/SendHint.cpp): a frame hook polls the project every 200 ms and shows one
// caution toast, held 3 s, when a track's SEND AMOUNT modulation turns silent; once per change, and once more after
// the bus holds another project (open, new, import).
#include "app/UiRouter.h"
#include "app/views/track/TrackShared.h"

#include "domain/SendHint.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/Feeds.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <memory>
#include <string>
#include <vector>

namespace
{
// The shell as the hint sees it: the selection and the toasts it is shown.
struct ToastHost final : gui::ScreenHost
{
    using gui::ScreenHost::showToast;
    gui::ScreenSpec page {};
    gui::UiState ui;
    gui::EngineFeeds feeds_;
    std::vector<gui::ToastRequest> toasts;
    bool open(std::string_view) override { return false; }
    void back() override {}
    void home() override {}
    void selectTrack(int) override {}
    void bindStrip(const gui::StripSpec*) override {}
    void showToast(std::string_view) override {}
    void dragColumn(int) override {}
    bool command(const gui::UiCommand&) override { return false; }
    const void* view(std::string_view) const override { return nullptr; }
    gui::UiState& state() override { return ui; }
    const gui::EngineFeeds& feeds() const override { return feeds_; }
    gui::ParamSource& values() override { return *source; }
    const gui::ScreenSpec& current() const override { return page; }
    gui::Toast* showToast(gui::ToastRequest r) override
    {
        toasts.push_back(std::move(r));
        return nullptr;
    }
    gui::ParamSource* source = nullptr;
};

// Track 3's LFO DEST 2 on SEND AMOUNT; the scene's SEND FX in place (heard) or not (a new project has none).
std::unique_ptr<model::Project> project(bool sendFx)
{
    auto p = model::newProject();
    p->scenes[0].tracks[2].lfo.destination2 = "send.amount";
    if (sendFx)
        p->scenes[0].sendFx.type = model::EffectType::Reverb;
    return p;
}

struct Rig
{
    edit::CommandBus bus {project(true)};
    ToastHost host;
    app::AppContext ctx;
    app::UiRouter router;
    std::unique_ptr<app::track::Shared> shared;
    double now = 1000;
    Rig()
    {
        ctx.bus = &bus;
        ctx.host = &host;
        host.source = &router.values();
        shared = std::make_unique<app::track::Shared>(ctx);
        app::track::registerSendHint(router, *shared);
    }
    // `ms` of GUI frames at 60 Hz.
    void run(double ms)
    {
        for (const double end = now + ms; now < end; now += 1000.0 / 60.0)
            router.frame(now);
    }
    void fxMode(model::FxMode m)
    {
        REQUIRE(bus.execute(std::make_unique<edit::SetParam>(params::ParamId::RoutingFxMode,
                                                             base::Scope::ofScene(base::SceneIndex {0}),
                                                             static_cast<double>(m))));
    }
};
} // namespace

TEST_CASE("send hint: a SEND AMOUNT modulation that turns silent shows one caution toast for 3 s", "[app][send-hint]")
{
    Rig r;
    r.run(1000);
    CHECK(r.host.toasts.empty()); // heard

    r.fxMode(model::FxMode::Master);
    r.run(250); // the next poll
    REQUIRE(r.host.toasts.size() == 1);
    const auto& t = r.host.toasts[0];
    CHECK(t.text == "Track 3 SEND mod silent: FX MODE is MASTER");
    CHECK(t.hasGlyph);
    CHECK(t.glyph == gui::glyph::Kind::Caution);
    CHECK(t.holdMs == 3000.0);
    r.run(2000);
    CHECK(r.host.toasts.size() == 1); // once per change

    r.fxMode(model::FxMode::Send); // heard again: nothing
    r.run(500);
    CHECK(r.host.toasts.size() == 1);

    r.bus.replaceProject(project(false)); // a project that opens silent (no SEND FX): told once
    r.run(250);
    REQUIRE(r.host.toasts.size() == 2);
    CHECK(r.host.toasts[1].text == "Track 3 SEND mod silent: SEND FX is NONE");
    r.run(2000);
    CHECK(r.host.toasts.size() == 2);

    r.host.ui.scene = 2; // scene 2 of that project is silent too, but nothing there targets SEND AMOUNT
    r.run(500);
    CHECK(r.host.toasts.size() == 2);
}
