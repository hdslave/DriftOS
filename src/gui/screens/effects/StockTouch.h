// The STOCK picker's performance controls. Axes use encoder columns in display order.
#pragma once

#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/screens/effects/FxView.h"

namespace gui::screens
{
namespace fxvis
{
struct VisualModel;
}

class StockTouch
{
public:
    void bind(const FxSlotView&, RectF plot);
    void setPlot(RectF plot) { plot_ = plot; }
    bool down(ScreenHost&, const FxSlotView&, bool shifted, float x, float y, RectF eqMeter);
    bool move(ScreenHost&, float x, float y);
    void end() { drag_ = {}; }
    bool active() const { return drag_.gesture != 0; }
    bool owns(std::string_view key) const;
    bool current(ScreenHost&) const;

    int horizontal() const { return views_[view_].x; }
    int vertical() const { return views_[view_].y; }
    enum class Plot { Graph, Tone, Space, Filter, Drive, Band, Duck, Timing, Crush };
    Plot picture() const { return views_[view_].picture; }
    bool customPlot() const { return picture() != Plot::Graph && picture() != Plot::Duck; }
    RectF plot() const { return plot_; }
    void drawDuck(DrawList&, const UiContext&, const fxvis::VisualModel&);
    int selected() const { return view_; }
    // High and low passes have Q instead of gain.
    void eqGain(int band, bool gain)
    {
        const int y = band * 3 + (gain ? 2 : 0);
        if (view_ == band && vertical() != y)
            end();
        views_[band].y = y;
    }
    bool hasSwitch() const { return ! views_[1].name.empty(); }
    void select(bool second) { view_ = second && hasSwitch() ? 1 : 0; }
    void drawSwitch(DrawList&, const UiContext&, RectF) const;
    int qColumn() const { return view_ * 3; }
    bool editingQ() const { return drag_.qMeter; }
    void drawEqQ(DrawList&, const UiContext&, RectF, float q) const;
    void drawAxes(DrawList&, const UiContext&) const;
    void drawXY(DrawList&, const UiContext&, float x, float y, std::uint32_t ink);

private:
    static RectF qRail(RectF r) { return {r.x + 54, r.y + r.h / 2 - 3, r.w - 78, 6}; }
    struct View
    {
        int x = 0, y = 1;
        std::string_view name{};
        Plot picture = Plot::Graph;
    };
    struct Stroke
    {
        std::uint64_t gesture = 0;
        std::uint32_t popup = 0;
        int pattern = 0;
        bool shift = false;
        base::StepMask steps{};
        std::array<FixedText<64>, 2> key{};
        std::array<float, 2> start{};
        std::array<float, 2> position{}; // finger space, computed once when the parameter is picked up
        std::array<bool, 2> moved{};
        std::array<float, 2> origin{};
        std::array<bool, 2> engaged{};
        float rangeX = 680, rangeY = 0;
        bool ratio = false;
        bool toneHandle = false;
        bool qMeter = false;
        int horizontalHandle = -1; // A/R or LO/HI cutoff, picked up directly.
        int bend = -1; // Ducker curve column, independent of the selected endpoint.
        bool downIncreases = false;
    };
    std::array<View, 2> views_{};
    int view_ = 0;
    RectF plot_{};
    Stroke drag_{};
    std::array<float, 2> handleValues_{}; // Last drawn pair for Timing or Band.
    float toneCutoff_ = 0;
    // Release, attack, attack bend, release bend, in the most recently drawn frame.
    std::array<float, 4> duckX_{}, duckY_{};
};
} // namespace gui::screens
