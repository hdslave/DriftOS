#include "gui/screens/effects/visuals/GateGrid.h"
#include "gui/screens/effects/visuals/VisualDraw.h"

namespace gui::screens::fxvis
{
namespace
{
class GateVisual final : public FxVisual
{
public:
    using FxVisual::FxVisual;
    std::string_view kind() const noexcept override { return "gateGrid"; }
    bool setModel(const VisualModel& m) override
    {
        model_ = m;
        return true;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        using namespace base::trance;
        constexpr std::string_view numbers[] = {"1", "2",  "3",  "4",  "5",  "6",  "7",  "8",
                                                "9", "10", "11", "12", "13", "14", "15", "16"};
        constexpr std::string_view labels[] = {"OFF", "1", "2", "3"};
        const auto& p = ctx.palette;
        zoneBox(dl, p, zone_);
        const GateGrid grid{zone_};
        const auto y = [&](int level) { return grid.top() + static_cast<float>(3 - level) * grid.row(); };
        for (int j = 0; j <= 3; ++j)
            dl.text(zone_.x + 28, y(j) + grid.row() / 2, Align::Centre, TextStyleId::Caption, p.text2, labels[j]);
        for (int i = 0; i < kSteps; ++i)
        {
            const float x = grid.start() + static_cast<float>(i) * grid.pitch();
            const bool enabled = i < model_.gateLength;
            const float opacity = enabled ? 1.0f : 0.25f;
            const int amount = level(model_.gatePattern, i);
            if (i > 0 && i % kGroupSize == 0)
                vline(dl, x, grid.top(), zone_.bottom() - 8, p.borderStrong, 2);
            for (int j = 1; j <= 3; ++j)
            {
                const auto colour = j <= amount ? ink(model_, p, opacity * (0.55f + 0.15f * static_cast<float>(j)))
                                                : theme::withOpacity(p.surface3, opacity);
                dl.fill({x + 5, y(j) + 3, grid.pitch() - 10, grid.row() - 6}, colour, 4);
            }
            const float mid = x + grid.pitch() / 2;
            dl.text(mid, y(0) + grid.row() / 2, Align::Centre, TextStyleId::Caption,
                    theme::withOpacity(amount ? p.text1 : p.text2, opacity), numbers[i]);
            if (model_.playing && enabled)
            {
                if (model_.gateLeft == i)
                    hline(dl, x + 4, mid, zone_.y + 5, p.play, 5);
                if (model_.gateRight == i)
                    hline(dl, mid, x + grid.pitch() - 4, zone_.y + 5, p.play, 5);
            }
        }
    }
};
} // namespace

std::unique_ptr<FxVisual> makeGateGrid(RectF zone)
{
    return std::make_unique<GateVisual>(zone);
}
} // namespace gui::screens::fxvis
