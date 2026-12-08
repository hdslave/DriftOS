// RECORDED MOTION (TRACK MENU › MOTION › RECORDED LANES, or a tap on an M badge; ported from tristantinus's SP-16 APP,
// its own design): the MOTION RECORD lanes of the selected track in the current pattern, one row each — the
// parameter, a picture of the movement as the playback plays it (its own line, sampled at every 1/8 step and drawn in
// 2 lpx columns, so a sweep reads smooth), ON / OFF and CLEAR. Template full, context bar trackContext.
//   - Header: the track chip, the scene / pattern / length, MOTION RECORD (track.motionRec).
//   - Rows (4 visible, the list scrolls with the selection): the picture in the theme's accent (text-3 when OFF, the
//     REC colour while a move records it) under the playhead while the pattern plays.
//   - The rotary walks rows and CLEAR ALL; a push on a row = ON / OFF, SHIFT + push = CLEAR (asks). A touch on ON /
//     OFF toggles, on CLEAR clears that lane (asks; SHIFT = every lane of the track, asks), elsewhere selects.
//   - A badge's tap (motion.open) selects its lane. Commands in motion/Commands.md; the rows come from the
//     "motion.lanes" view (MotionLanesView.h).
#include "gui/screens/motion/MotionLanesView.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Toggle.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr int kVisibleRows = 4;
constexpr int kBuckets = 8; // curve samples per step
constexpr float kRowY = 208, kRowH = 84, kNameX = 32;
constexpr float kPlotX = 264, kPlotW = 712;
constexpr RectF kRecToggle {1056, 152, 208, 48};
constexpr RectF kClearAll {16, 544, 240, 64};
constexpr RectF rowRect(int row) noexcept
{
    return {16, kRowY + kRowH * static_cast<float>(row), 1248, kRowH - 4};
}
constexpr RectF plotRect(const RectF& r) noexcept { return {kPlotX, r.y + 8, kPlotW, r.h - 16}; }
constexpr RectF onRect(const RectF& r) noexcept { return {992, r.y + 18, 120, 44}; }
constexpr RectF clearRect(const RectF& r) noexcept { return {1128, r.y + 18, 120, 44}; }

class MotionLanesBody final : public Widget
{
public:
    explicit MotionLanesBody(const BodyArgs& a) noexcept : host_(a.host) {}

    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        refresh();
        const auto& p = ctx.palette;
        auto& h = *host_;
        const auto& st = h.state();
        const int t = st.selectedTrack;
        const auto colour = padInk(h, t);

        header_.format("TRACK %d", t);
        dl.fill({16, 152, 104, 48}, colour, tk::radiusS);
        dl.text(68, CapMid{176}, Align::Centre, TextStyleId::Label, p.onAccent, header_.view());
        dl.text(136, CapMid{176}, Align::Left, TextStyleId::Title, p.text1, "RECORDED MOTION");
        info_.format("SCENE %02d \xC2\xB7 PATTERN %02d \xC2\xB7 %d STEPS", st.scene, st.pattern, length_);
        dl.text(520, CapMid{176}, Align::Left, TextStyleId::Caption, p.text2, info_.view());
        const bool rec = trackFlag(h, "track.motionRec", t);
        Toggle::draw(dl, ctx, kRecToggle, {{}, rec, false, false, focus_ == kRecItem, p.rec});
        dl.text(kRecToggle.x + kRecToggle.w / 2, kRecToggle.y + 26, Align::Centre, TextStyleId::Label, p.text1,
                rec ? "MOTION RECORD: ON" : "MOTION RECORD: OFF");

        const auto rows = this->rows();
        if (rows.empty())
        {
            draw::plotPanel(dl, p, {16, kRowY, 1248, kRowH * kVisibleRows - 4}, tk::radiusM);
            dl.text(640, kRowY + 140, Align::Centre, TextStyleId::Label, p.text2,
                    "NO RECORDED MOTION ON THIS TRACK IN THIS PATTERN");
            dl.text(640, kRowY + 172, Align::Centre, TextStyleId::Caption, p.text3,
                    "Turn MOTION RECORD on, arm REC and play, then turn a knob or play the touch strip");
        }
        for (int row = 0; row < kVisibleRows && top_ + row < static_cast<int>(rows.size()); ++row)
            drawRow(dl, ctx, row, rows[static_cast<std::size_t>(top_ + row)], top_ + row == focus_);
        if (static_cast<int>(rows.size()) > kVisibleRows)
        {
            const int last = std::min(static_cast<int>(rows.size()), top_ + kVisibleRows);
            scroll_.format("%d\xE2\x80\x93%d / %zu", top_ + 1, last, rows.size());
            dl.text(1040, CapMid{176}, Align::Right, TextStyleId::Caption, p.text3, scroll_.view());
        }
        Button::draw(dl, ctx, kClearAll,
                     {"CLEAR ALL", ButtonStyle::Destructive, rows.empty(), false, focus_ == clearAllItem()});
    }

    bool dirty(double) const override { return host_ != nullptr && host_->state().playing; }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        refresh();
        const auto rows = this->rows();
        const int n = static_cast<int>(rows.size());
        const bool shift = host_->state().shift;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            focus_ = std::clamp(focus_ + e.value, kRecItem, clearAllItem());
            keepVisible();
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (focus_ == kRecItem)
                toggleRec();
            else if (focus_ == clearAllItem())
                clear(-1);
            else if (focus_ >= 0 && focus_ < n)
            {
                const int lane = rows[static_cast<std::size_t>(focus_)].lane;
                shift ? clear(lane) : toggle(lane);
            }
            return true;
        }
        if (! touch::isTouch(e) || e.value != touch::kDown)
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (contains(kRecToggle, x, y))
        {
            focus_ = kRecItem;
            toggleRec();
            return true;
        }
        if (contains(kClearAll, x, y))
        {
            focus_ = clearAllItem();
            clear(-1);
            return true;
        }
        for (int row = 0; row < kVisibleRows && top_ + row < n; ++row)
        {
            const auto r = rowRect(row);
            if (! contains(r, x, y))
                continue;
            focus_ = top_ + row;
            const int lane = rows[static_cast<std::size_t>(focus_)].lane;
            if (contains(onRect(r), x, y))
                toggle(lane);
            else if (contains(clearRect(r), x, y))
                clear(shift ? -1 : lane);
            return true;
        }
        return contains(bounds(), x, y);
    }

private:
    static constexpr int kRecItem = -1;

    const MotionLanesView* view() const noexcept
    {
        return host_ != nullptr ? host_->viewAs<MotionLanesView>("motion.lanes") : nullptr;
    }
    std::span<const MotionLaneRow> rows() const noexcept
    {
        const auto* v = view();
        return v != nullptr ? v->rows : std::span<const MotionLaneRow> {};
    }
    int clearAllItem() const noexcept { return static_cast<int>(rows().size()); }

    // The view's length, a badge's lane to select, a focus still in the list.
    void refresh() const
    {
        const auto* v = view();
        length_ = v != nullptr ? std::max(1, v->length) : 16; // lint-ok: the default pattern length
        if (v != nullptr && v->focusRequest != request_)
        {
            request_ = v->focusRequest;
            for (std::size_t i = 0; i < v->rows.size(); ++i)
                if (v->rows[i].lane == v->focusLane)
                    focus_ = static_cast<int>(i);
        }
        const int n = clearAllItem();
        if (focus_ > n)
            focus_ = n;
        if (focus_ == n && n > 0 && fresh_)
            focus_ = 0;
        fresh_ = false;
        keepVisible();
    }
    void keepVisible() const
    {
        const int n = static_cast<int>(rows().size());
        if (focus_ >= 0 && focus_ < n)
        {
            if (focus_ < top_)
                top_ = focus_;
            if (focus_ >= top_ + kVisibleRows)
                top_ = focus_ - kVisibleRows + 1;
        }
        top_ = std::clamp(top_, 0, std::max(0, n - kVisibleRows));
    }

    int track0() const noexcept { return host_->state().selectedTrack - 1; }
    void toggle(int lane) const { host_->command({"motion.lanes.toggle", track0(), lane, 0}); }
    void clear(int lane) const
    {
        if (! rows().empty())
            host_->command({"motion.lanes.clear", track0(), lane, 0}); // the app asks first
    }
    void toggleRec() const
    {
        auto& h = *host_;
        const int t = h.state().selectedTrack;
        setTrackParam(h, "track.motionRec", t, trackFlag(h, "track.motionRec", t) ? 0.0f : 1.0f);
    }

    void drawRow(DrawList& dl, const UiContext& ctx, int row, const MotionLaneRow& lane, bool focused) const
    {
        const auto& p = ctx.palette;
        const auto r = rowRect(row);
        dl.fill(r, p.surface1, tk::radiusS); // the focus ring marks the selection: the controls keep their faces
        dl.text(kNameX, r.y + 28, Align::Left, p.driftos ? TextStyleId::ValueS : TextStyleId::Label,
                lane.on ? p.text1 : p.text3, lane.name);
        auto& sub = sub_[static_cast<std::size_t>(row)];
        if (lane.recording)
            sub.set("RECORDING");
        else
            sub.format("%d POINT%s%s", lane.points, lane.points == 1 ? "" : "S", lane.on ? "" : " \xC2\xB7 OFF");
        dl.text(kNameX, r.y + 56, Align::Left, TextStyleId::Caption, lane.recording ? p.rec : p.text3, sub.view());

        const auto plot = plotRect(r);
        draw::plotPanel(dl, p, plot, 0);
        for (int s = 0; s <= length_; s += 4) // beat ticks
            dl.fill({plot.x + plot.w * static_cast<float>(s) / static_cast<float>(length_), plot.y + plot.h - 4, 1, 4},
                    p.borderStrong);
        const auto ink = lane.recording ? p.rec : lane.on ? p.accent : p.text3;
        drawCurve(dl, plot, lane.curve, ink);
        const auto* v = view();
        if (v != nullptr && v->playStep >= 0 && host_->state().playing)
        {
            const float at = std::fmod(v->playStep, static_cast<float>(length_)) / static_cast<float>(length_);
            dl.fill({plot.x + plot.w * at - 1, plot.y, 2, plot.h}, theme::withOpacity(p.playhead, 0.7f));
        }

        Toggle::draw(dl, ctx, onRect(r), {lane.on ? "ON" : "OFF", lane.on, false, false, false, p.accent});
        Button::draw(dl, ctx, clearRect(r), {"CLEAR", ButtonStyle::Destructive, false, false, false});
        if (focused)
            draw::focusRing(dl, p, r, tk::radiusS);
    }

    // The lane's line in 2 lpx columns, each from its left edge's value to its right edge's (the curve's samples read
    // linearly between them), so slopes are continuous and a held stretch is one flat run.
    void drawCurve(DrawList& dl, const RectF& plot, std::span<const float> curve, std::uint32_t ink) const
    {
        if (curve.size() < 2)
            return;
        const auto at = [&](float x01) {
            const float f = std::clamp(x01, 0.0f, 1.0f) * static_cast<float>(length_ * kBuckets);
            const auto i = std::min(static_cast<std::size_t>(f), curve.size() - 2);
            const float k = std::clamp(f - static_cast<float>(i), 0.0f, 1.0f);
            const float v = curve[i] + (curve[i + 1] - curve[i]) * k;
            return plot.y + 4 + (plot.h - 8) * (1.0f - std::clamp(v, 0.0f, 1.0f));
        };
        constexpr float kColumn = 2, kThick = 2;
        const int columns = static_cast<int>(plot.w / kColumn);
        float ya = at(0);
        for (int c = 0; c < columns; ++c)
        {
            const float yb = at(static_cast<float>(c + 1) / static_cast<float>(columns));
            dl.fill({plot.x + kColumn * static_cast<float>(c), std::min(ya, yb) - kThick / 2, kColumn,
                     std::fabs(yb - ya) + kThick},
                    ink);
            ya = yb;
        }
    }

    ScreenHost* host_;
    mutable int length_ = 16, focus_ = 0, top_ = 0; // lint-ok: the default pattern length
    mutable std::uint32_t request_ = 0;
    mutable bool fresh_ = true;
    mutable FixedText<24> header_ {}, scroll_ {};
    mutable FixedText<64> info_ {};
    mutable std::array<FixedText<32>, kVisibleRows> sub_ {};
};

std::unique_ptr<Widget> makeMotionLanesBody(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<MotionLanesBody>(a);
}
} // namespace

void registerMotionLanes(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("MotionLanes", &makeMotionLanesBody);
    screens.add(ScreenSpec {.id = "track.motionLanes",
                            .title = "RECORDED MOTION",
                            .parent = "track.motion",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "MotionLanes",
                            .strip = {"MOTION", {"", "", "", "", "", ""}}});
}
} // namespace gui::screens
