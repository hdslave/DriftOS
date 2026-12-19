#include "gui/screens/effects/PluginXy.h"

#include "base/FxSlot.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/effects/ChainScreens.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/OptionSelector.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace gui::screens
{
namespace
{
constexpr RectF kPad{24, 164, 810, 428};
constexpr RectF kAxisKeys[] = {{864, 252, 384, 92}, {864, 432, 384, 92}};
constexpr std::string_view kAxisNames[] = {"X PARAMETER", "Y PARAMETER"};

class PluginXyPad final : public Widget, public SelectionKeeper
{
public:
    explicit PluginXyPad(ScreenHost* host) : host_(host)
    {
        const auto* view = host ? host->viewAs<PluginXyView>("fx.plugin.xy") : nullptr;
        source_ = view ? view->source : nullptr;
        if (source_)
            target_ = source_->bind(static_cast<int>(host_->state().rackSlot), host_->state().trackScope());
    }

    bool keepsSelection(int) const override
    {
        return base::validFxSlot(target_.slot) && base::insertFxUnit(static_cast<base::FxSlot>(target_.slot)) >= 0;
    }

    RectF bounds() const noexcept override { return {16, 152, 1248, 456}; }
    bool dirty(double) const override { return source_ && revision_ != source_->revision(target_); }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        draw::plotPanel(dl, p, bounds(), tokens::radiusM);
        const auto state = source_ ? source_->read(target_) : PluginXyState{};
        revision_ = source_ ? source_->revision(target_) : 0;
        if (state.plugin.empty())
        {
            dl.text(640, 378, Align::Centre, TextStyleId::Body, p.text2, "Plug-in unavailable");
            return;
        }
        draw::plotPanel(dl, p, kPad, tokens::radiusS);
        for (int i = 1; i < 8; ++i)
        {
            const float pos = static_cast<float>(i) / 8;
            const auto colour = i == 4 ? p.borderStrong : p.border;
            dl.fill({kPad.x + kPad.w * pos, kPad.y, 1, kPad.h}, colour);
            dl.fill({kPad.x, kPad.y + kPad.h * pos, kPad.w, 1}, colour);
        }
        dl.text(864, 204, Align::Left, TextStyleId::Title, p.text1, state.plugin, 0, {864, 1248});
        for (int i = 0; i < 2; ++i)
        {
            const auto& a = state.axes[i];
            const auto& r = kAxisKeys[i];
            const std::string_view label = ! a.name.empty() ? a.name : a.unavailable ? "Unavailable" : "Assign…";
            OptionSelector::draw(dl, ctx, r, {kAxisNames[i], label, false, false, focus_ == i});
            dl.text(r.x + 12, r.bottom() + 24, Align::Left, TextStyleId::BodyStrong,
                    i == 0 ? p.accent : p.mod, a.value, 0, {r.x, r.right()});
        }
        const bool hasX = ! state.axes[0].name.empty(), hasY = ! state.axes[1].name.empty();
        if (! hasX && ! hasY)
        {
            dl.text(kPad.x + kPad.w / 2, kPad.y + kPad.h / 2, Align::Centre,
                    TextStyleId::Body, p.text2, "Assign X or Y to play");
            return;
        }
        const float x = kPad.x + 6 + state.axes[0].position * (kPad.w - 12);
        const float y = kPad.bottom() - 6 - state.axes[1].position * (kPad.h - 12);
        if (hasX)
            dl.fill({x - 1, kPad.y, 2, kPad.h}, p.accent);
        if (hasY)
            dl.fill({kPad.x, y - 1, kPad.w, 2}, p.mod);
        dl.fill({x - 7, y - 7, 14, 14}, p.text1, 7);
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (! source_)
            return false;
        using Kind = hal::ControlEvent::Kind;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            focus_ = e.value > 0 ? 1 : 0;
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            choose(focus_);
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kDown)
        {
            for (int i = 0; i < 2; ++i)
                if (contains(kAxisKeys[i], x, y))
                {
                    focus_ = i;
                    choose(i);
                    return true;
                }
            dragging_ = contains(kPad, x, y);
        }
        if (! dragging_)
            return false;
        const float nx = std::clamp((x - kPad.x - 6) / (kPad.w - 12), 0.0f, 1.0f);
        const float ny = std::clamp((kPad.bottom() - 6 - y) / (kPad.h - 12), 0.0f, 1.0f);
        source_->touchPad(target_, e.value == touch::kDown ? 0 : e.value == touch::kDrag ? 1 : 2, nx, ny);
        dragging_ = e.value != touch::kUp;
        return true;
    }

private:
    void choose(int axis)
    {
        const auto state = source_->read(target_);
        if (state.plugin.empty())
            return;
        auto choices = std::make_shared<std::vector<PluginXyChoice>>(source_->choices(target_));
        ListRequest req;
        req.title = kAxisNames[axis];
        req.items.push_back({"Unassigned"});
        req.current = state.axes[axis].id == UINT32_MAX && ! state.axes[axis].unavailable ? 0 : -1;
        for (const auto& c : *choices)
        {
            if (c.id == state.axes[axis].id)
                req.current = static_cast<int>(req.items.size());
            req.items.push_back({c.name, {}, {}, 0, c.id != state.axes[1 - axis].id, c.module});
        }
        // The list owns its strings through the fade-out, even if the plug-in rescans or is replaced.
        req.onChoose = [source = source_, t = target_, axis, choices](int index, const ListItem&) {
            source->assign(t, axis, index == 0 ? UINT32_MAX : (*choices)[static_cast<std::size_t>(index - 1)].id);
        };
        host_->showList(std::move(req));
    }

    ScreenHost* host_;
    PluginXySource* source_ = nullptr;
    PluginXyTarget target_;
    mutable std::uint64_t revision_ = 0;
    int focus_ = 0;
    bool dragging_ = false;
};
}

void registerPluginXy(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("PluginXyPad", [](const ScreenSpec&, const BodyArgs& args) -> std::unique_ptr<Widget> {
        return std::make_unique<PluginXyPad>(args.host);
    });
    // One under each DEVICE CHAIN (ChainScreens.h), so BACK returns to the chain it was opened from.
    for (const auto& [id, parent] : {std::pair{chain::kTrackXy, chain::kTrack}, std::pair{chain::kMixerXy, chain::kMixer}})
        screens.add(ScreenSpec{.id = id, .title = "PLUGIN XY", .parent = parent,
                               .body = BodyTemplate::Full, .contextBar = ContextBarKind::TrackContext,
                               .rail = {}, .bodyComponent = "PluginXyPad", .strip = {"XY PAD", {}}});
}
} // namespace gui::screens
