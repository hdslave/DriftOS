// TOUCH PANEL CALIBRATION (the stock UTILITY row; v1 dropped it, so there is no v1 screen to follow: a plain page in
// the v2 frame). Template Full, context bar menu, breadcrumb HOME › UTILITY › TOUCH PANEL CALIBRATION. The body shows
// one cross at a time. Each completed panel tap supplies a raw point independent of the saved map. After three
// taps the app validates and saves the calibration. BACK on the panel exits even with a badly aligned screen.
#include "gui/screens/touchcal/TouchCalibrationView.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/theme/Draw.h"

#include <cstdio>
#include <cstdlib>

namespace gui::screens
{
namespace touchcal
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;

constexpr float kArm = 28; // half a cross, lpx
constexpr int kTapTravel = 24; // raw panel units, allowing for small contact shifts

class TouchCalibrationBody final : public Widget
{
public:
    explicit TouchCalibrationBody(const BodyArgs& a) noexcept : host_(a.host) {}
    RectF bounds() const noexcept override { return L::body; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        dl.fill(L::body, p.bg);
        const float cx = L::canvasW / 2, ty = L::bodyY + 172;
        if (result_ == Result::Pending)
        {
            const auto& t = kTargets[static_cast<std::size_t>(step_)];
            const float x = static_cast<float>(t.x) * touch::kToCanvas, y = static_cast<float>(t.y) * touch::kToCanvas;
            draw::hline(dl, x - kArm, x + kArm, y, p.accent);
            draw::vline(dl, x, y - kArm, y + kArm, p.accent);
            dl.stroke({x - 10, y - 10, 20, 20}, p.accent, 2, 10);
            char buf[64];
            std::snprintf(buf, sizeof buf, "Touch the centre of the cross (%d of 3)", step_ + 1);
            dl.text(cx, ty, Align::Centre, TextStyleId::Title, p.text1, buf);
            dl.text(cx, ty + 40, Align::Centre, TextStyleId::Body, p.text2,
                    "Tap and release each cross. Press BACK to leave.");
            return;
        }
        const bool ok = result_ == Result::Done;
        dl.text(cx, ty, Align::Centre, TextStyleId::Title, ok ? p.text1 : p.warn,
                ok ? "Calibration saved" : "Not calibrated");
        dl.text(cx, ty + 40, Align::Centre, TextStyleId::Body, p.text2,
                ok ? "Tap to calibrate again, or press BACK."
                   : "Check the crosses and tap to retry, or press BACK.");
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (! touch::isTouch(e))
            return false;
        const bool raw = e.rawX >= 0 && e.rawY >= 0;
        if (e.value == touch::kDown)
        {
            tap_ = raw;
            downX_ = e.rawX;
            downY_ = e.rawY;
            return true;
        }
        tap_ = tap_ && raw && std::abs(e.rawX - downX_) <= kTapTravel && std::abs(e.rawY - downY_) <= kTapTravel;
        if (e.value != touch::kUp || ! tap_)
            return true;
        tap_ = false;
        if (result_ != Result::Pending)
        {
            result_ = Result::Pending; // another round
            step_ = 0;
            return true;
        }
        touched_[static_cast<std::size_t>(step_)] = {downX_, downY_};
        if (++step_ < 3)
            return true;
        bool ok = host_ != nullptr;
        for (int i = 0; ok && i < 3; ++i)
            ok = host_->command({"touch.calibrationPoint", i, touched_[static_cast<std::size_t>(i)].x,
                                 touched_[static_cast<std::size_t>(i)].y});
        ok = ok && host_->command({"touch.calibrate"});
        result_ = ok ? Result::Done : Result::Failed;
        step_ = 0;
        return true;
    }

private:
    enum class Result
    {
        Pending,
        Done,
        Failed,
    };
    ScreenHost* host_;
    int step_ = 0;
    int downX_ = 0, downY_ = 0;
    bool tap_ = false;
    std::array<Target, 3> touched_ {};
    Result result_ = Result::Pending;
};

std::unique_ptr<Widget> makeTouchCalibration(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<TouchCalibrationBody>(a);
}
} // namespace
} // namespace touchcal

void registerTouchCalibration(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("TouchCalibration", &touchcal::makeTouchCalibration);
    screens.add(ScreenSpec {.id = "utility.touchCalibration",
                            .title = "TOUCH PANEL CALIBRATION",
                            .parent = "utility.display",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "TouchCalibration",
                            .strip = {"CALIBRATION", {}},
                            .captureScreenTouch = true});
}
} // namespace gui::screens
