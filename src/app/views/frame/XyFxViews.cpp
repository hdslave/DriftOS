// XY FX (freesp16; engine/fx/XyFx.h, gui/screens/xyfx): the xy.* values and the view "xyfx" (app/XyPad.h). They are
// preferences (the settings file, text values "xy.*"); every change reaches the engine as ControlId::Xy.
#include "app/DeckHost.h"
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/XyPad.h"
#include "app/views/frame/FrameParts.h"

#include "engine/Engine.h"

#include <memory>
#include <optional>
#include <string>

namespace app::frame
{
namespace
{
XyPad::Home home(AppContext& ctx, UiRouter& router)
{
    XyPad::Home h;
    h.prefix = "xy.";
    h.output = true;
    h.text = [&ctx](std::string_view name) {
        return ctx.settings != nullptr ? std::string(ctx.settings->text("xy." + std::string(name))) : std::string();
    };
    h.setText = [&ctx, &router](std::string_view name, const std::string& value) {
        if (ctx.settings != nullptr)
            ctx.settings->setText("xy." + std::string(name), value);
        if (name == "strip" && value != "0") // one at a time has the strip
        {
            if (router.values().get("xf.strip", 0) >= 0.5f)
                router.values().set("xf.strip", 0, 0.0f);
            if (ctx.decks != nullptr)
                ctx.decks->setStrip(-1, DeckHost::Strip::Off);
        }
    };
    h.send = [&ctx](engine::fxbank::XyField field, float value, int b) {
        return ctx.engine == nullptr || ctx.engine->bridge().control(engine::bridge::ControlId::Xy, value, false,
                                                                     static_cast<int>(field), b);
    };
    h.feed = [&ctx]() -> std::optional<XyPad::Feed> {
        if (ctx.engine == nullptr)
            return std::nullopt;
        const auto feed = ctx.engine->engine().uiFeed();
        return XyPad::Feed {feed.blocks, feed.xyMarbleSteps, feed.xyX, feed.xyY};
    };
    return h;
}
} // namespace

void registerXyFxViews(UiRouter& r, AppContext& context)
{
    auto pad = std::make_shared<XyPad>(home(context, r));
    r.addValues("xy.", pad.get());
    r.addView(gui::screens::kXyFxView, [pad] { return static_cast<const void*>(&pad->view()); });
    r.addFrame([pad](double) { pad->follow(); });
}
} // namespace app::frame
