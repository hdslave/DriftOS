// SLICE's CUTS page: where each slice begins and ends. A tap on the waveform picks the slice, plays it and puts the
// green line there; only the selected slice's START and END grips move a cut, so no tap can. CUT HERE cuts at the green
// line, TAP TO CUT makes every tap a cut, JOIN takes the selected slice's cut away, GRID SLICE and AUTO SLICE make new
// ones. A cut under the finger is moved here and written when it is let go: one undo step a drag.
#include "gui/screens/setslice/SlicePages.h"

#include "gui/theme/Draw.h"
#include "gui/widgets/WaveTouch.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace gui::screens::slice
{
namespace
{
namespace tk = ::gui::tokens;
constexpr RectF kWave {16, 236, 1248, 224}, kPlot = plotOf(kWave); // lint-ok: the page margin
constexpr RectF kOverview {16, 468, 1016, 64}, kOut {1048, 468, 100, 64}, kIn {1164, 468, 100, 64}; // lint-ok: the page margin
constexpr RectF tool(int i) noexcept { return {16 + 252.0f * static_cast<float>(i), 544, 240, 88}; } // lint-ok: the page margin
constexpr float kGripW = 72, kGripH = 56, kGripReachX = 44, kGripReachY = 100;
constexpr float kEdgePan = 10;         // a cut carried to the plot's end brings this much more in a frame
constexpr double kLeastMs = 10;        // no slice is shorter by CUT HERE or a tap
constexpr double kBounceMs = 200;      // a second tap to cut this soon and this near is the glass bouncing
constexpr std::int64_t kDetents = 128; // a coarse detent of POSITION, START and END is this part of what is shown

class Cuts final : public CutsPage
{
public:
    using CutsPage::CutsPage;

    void keys(const View&, Keys& out) const override
    {
        out.add(kZoomOut, kOut, Press::Repeat);
        out.add(kZoomIn, kIn, Press::Repeat);
        out.add(kCutHere, tool(0));
        out.add(kTapToCut, tool(1), Press::Touch);
        out.add(kJoin, tool(2));
        out.add(kGrid, tool(3));
        out.add(kAuto, tool(4));
    }

    const char* refusal(int id, const View& v) const override
    {
        const auto& at = desk.place();
        switch (id)
        {
        case kZoomOut: return at.zoom > 1.001 ? nullptr : "The whole sample is on the screen";
        case kZoomIn: return at.zoom < WaveView::maxZoom(v.frames, kPlot.w) * 0.999 ? nullptr : "This is as near as it goes";
        case kTapToCut:
            if (tapToCut_)
                return nullptr;
            [[fallthrough]];
        case kCutHere: return v.slices->canAdd ? nullptr : "A track has 64 slices at most. JOIN two first";
        case kJoin: return v.selected > 0 ? nullptr : "Slice 1 has nothing before it";
        default: return nullptr;
        }
    }

    void act(int id, const View& v, double nowMs) override
    {
        switch (id)
        {
        case kZoomOut: zoomBy(v, 0.5); break;
        case kZoomIn: zoomBy(v, 2); break;
        case kCutHere: cut(v, line(v), nowMs); break;
        case kTapToCut: tapToCut_ = ! tapToCut_; break;
        case kJoin:
            if (desk.edit("slice.delete", v))
            {
                desk.select(desk.view(), v.selected - 1);
                desk.sound.changed(nowMs);
            }
            break;
        case kGrid: desk.host.open("slice.grid"); break;
        case kAuto: desk.host.open("slice.auto"); break;
        default: break;
        }
    }

    // ---- touch ----
    bool down(float x, float y, double nowMs, const View& v) override
    {
        cancel();
        auto view = zoomOf();
        if (overview_.down(kOverview, x, y, view))
        {
            keep(view);
            return true;
        }
        if (! contains(kWave, x, y))
            return false;
        const auto m = model(v);
        for (const bool end : {false, true})
            if (const auto g = grip(m, v, end); g.w > 0 && std::fabs(x - (g.x + g.w / 2)) <= kGripReachX &&
                (end ? y >= kWave.bottom() - kGripReachY : y <= kWave.y + kGripReachY))
            {
                if (end && v.selected + 1 >= v.count())
                {
                    desk.host.showToast("The last slice ends with the sample");
                    return true;
                }
                held_ = v.selected + (end ? 1 : 0);
                frame_ = from_ = v.start(held_);
                touch_.grip(x, y, nowMs, {.id = held_, .x = WaveformEditor::xOf(m, kPlot, from_)});
                return true;
            }
        touch_.down(x, y, nowMs, {}, zoomOf().zoomed());
        return true;
    }

    void drag(float x, float y, double nowMs, const View& v) override
    {
        if (overview_.held())
        {
            auto view = zoomOf();
            overview_.drag(x, view, v.frames, kPlot.w);
            keep(view);
        }
        else if (const auto out = touch_.drag(x, y, nowMs, desk.host.state().shift); out.act == WaveTouch::Act::Move)
            place(v, WaveformEditor::frameAt(model(v), kPlot, out.x));
        else if (out.act == WaveTouch::Act::Pan)
        {
            auto view = zoomOf();
            view.pan(out.dx, kPlot.w);
            keep(view);
        }
    }

    void up(double nowMs, const View& v) override
    {
        overview_.up();
        const auto m = model(v);
        const auto out = touch_.up(nowMs);
        const int cutHeld = std::exchange(held_, -1);
        if (out.act == WaveTouch::Act::Release)
        {
            if (holds(v, cutHeld) && frame_ != from_ && desk.host.command({"slice.place", v.track, cutHeld, static_cast<int>(frame_)}))
                desk.sound.changed(nowMs);
        }
        else if (out.act != WaveTouch::Act::Tap && out.act != WaveTouch::Act::DoubleTap)
            return;
        else if (cutHeld >= 0 && contains(grip(m, v, cutHeld != v.selected), out.x, out.y)) // a tap on the grip itself
            hear(v, nowMs);
        else
            tap(v, WaveformEditor::frameAt(m, kPlot, out.x), out.x, nowMs);
    }

    void cancel() override
    {
        touch_.cancel();
        overview_.up();
        held_ = -1;
    }

    void frame() override // a cut held at the end of a zoomed plot brings more of the sample in
    {
        const int edge = towardsEdge();
        if (edge == 0)
            return;
        auto view = zoomOf();
        view.pan(static_cast<float>(-edge) * kEdgePan, kPlot.w);
        if (view.centre == desk.place().centre)
            return;
        keep(view);
        const auto v = desk.view();
        place(v, WaveformEditor::frameAt(model(v), kPlot, touch_.lineX()));
    }
    bool moving() const override { return towardsEdge() != 0; }

    // ---- knobs ----
    std::int64_t line(const View& v) const override
    {
        const auto at = desk.place().line;
        const bool inside = at >= (v.selected > 0 ? v.start(v.selected) : 0) && at < v.end(v.selected); // slice 1 may begin late
        return inside ? at : v.start(v.selected);
    }
    std::int64_t cutFrame(const View& v, bool end) const override
    {
        const int k = v.selected + (end ? 1 : 0);
        return k == held_ ? frame_ : end ? v.end(v.selected) : v.start(k);
    }
    std::int64_t coarseStep(const View& v) const override
    {
        return std::max<std::int64_t>(1, std::llround(static_cast<double>(v.frames) / (static_cast<double>(kDetents) * zoomOf().zoomX)));
    }
    void turnLine(const View& v, int detents, bool fine) override
    {
        const auto target = std::clamp<std::int64_t>(line(v) + (fine ? 1 : coarseStep(v)) * detents, 0, v.frames - 1);
        const auto at = fine || ! desk.zeroSnap() ? target : zeroNext(v.sample.overview, v.rate, target, detents > 0);
        const auto frame = std::min(at, v.frames - 1);
        desk.select(v, v.sliceAt(frame), frame);
        auto view = zoomOf();
        view.centre = WaveformEditor::keepInView(model(v), frame);
        keep(view);
    }
    void turnCut(const View& v, bool end, int detents, bool fine) override
    {
        const int k = v.selected + (end ? 1 : 0);
        if (k >= v.count())
            return;
        const auto from = v.start(k);
        const auto [lo, hi] = room(v, k);
        if (hi < lo)
            return;
        auto target = std::clamp(from + (fine ? 1 : coarseStep(v)) * detents, lo, hi);
        if (! fine && desk.zeroSnap()) // the first crossing at or past the step, so a detent always moves on
        {
            const bool forward = detents > 0;
            auto zero = zeroNext(v.sample.overview, v.rate, target, forward);
            if (zero < lo || zero > hi) // none before the next cut: the last one on the way there
                zero = zeroNext(v.sample.overview, v.rate, target, ! forward);
            if (forward ? zero <= from : zero >= from)
                return;
            target = zero;
        }
        if (desk.host.command({"slice.move", v.track, k, static_cast<int>(target)}) && ! end)
            desk.place().line = -1; // the green line goes with the start
    }
    void zoom(const View& v, double steps) override { zoomBy(v, std::pow(2.0, steps / 2)); }

    // ---- drawing ----
    void draw(DrawList& dl, const UiContext& ctx, const View& v, int pressed) const override
    {
        const auto& p = ctx.palette;
        follow(v);
        const auto shown = withHeldCut(v);
        auto m = model(shown);
        points_ = starts_;
        points_[static_cast<std::size_t>(v.count())] = v.frames;
        m.slices = v.count();
        m.slicePoints = {points_.data(), static_cast<std::size_t>(v.count() + 1)};
        drawWave(dl, ctx, kWave, m, shown, kWave.y + kWave.h / 2 - 13);
        if (held_ < 0)
            if (const float x = WaveformEditor::xOf(m, kPlot, line(v)); x >= kPlot.x - 1 && x <= kPlot.right() + 1)
            {
                dl.fill({x - 1.5f, kWave.y + 4, 3, kWave.h - 8}, p.play);
                dl.fill({x - 8, kWave.bottom() - 16, 16, 12}, p.play, tk::radiusXs); // its foot: a cut has none
            }
        if (tapToCut_)
            dl.stroke({kWave.x + 2, kWave.y + 2, kWave.w - 4, kWave.h - 4}, p.accent, 4, tk::radiusM);
        else
            for (const bool end : {false, true})
                drawGrip(dl, ctx, m, shown, end);
        if (held_ >= 0)
            drawLoupe(dl, ctx, kWave, m, frame_, WaveformEditor::xOf(m, kPlot, frame_));
        WaveformEditor::drawOverview(dl, ctx, kOverview, m);
        for (const int id : {kZoomOut, kZoomIn})
        {
            const auto r = id == kZoomIn ? kIn : kOut;
            const bool off = refusal(id, v) != nullptr;
            draw::controlFace(dl, p, r, off ? p.surface1 : pressed == id ? p.surface3 : p.surface2, tk::radiusS);
            dl.text(r.x + r.w / 2, CapMid {r.y + r.h / 2}, Align::Centre, TextStyleId::ValueL, off ? p.text3 : p.text1,
                    id == kZoomIn ? "+" : "\xE2\x88\x92"); // −
        }
        ShortText join;
        if (v.selected > 0)
            join.format("%d into slice %d", v.selected + 1, v.selected);
        else
            join.set("into the one before");
        const KeyLook looks[] {{.label = "CUT HERE", .hint = "at the green line"},
                               {.label = "TAP TO CUT", .hint = tapToCut_ ? "ON: every tap cuts" : "OFF: a tap selects", .lamp = tapToCut_},
                               {.label = "JOIN", .hint = join.view()},
                               {.label = "GRID SLICE", .hint = "equal parts"},
                               {.label = "AUTO SLICE", .hint = "at the hits"}};
        for (int i = 0; i < 5; ++i)
        {
            auto look = looks[i];
            look.pressed = pressed == kCutHere + i;
            look.disabled = refusal(kCutHere + i, v) != nullptr;
            drawKey(dl, ctx, tool(i), look);
        }
    }

private:
    int towardsEdge() const { return held_ >= 0 && zoomOf().zoomed() ? touch_.towardsEdge(kPlot) : 0; }
    WaveView zoomOf() const { return {desk.place().zoom, 1, desk.place().centre}; }
    void keep(const WaveView& view) const
    {
        desk.place().zoom = view.zoomX;
        desk.place().centre = view.centre;
    }
    void zoomBy(const View& v, double factor)
    {
        auto view = zoomOf();
        view.zoomOn(factor, line(v), v.frames, kPlot.w);
        keep(view);
    }
    WaveformModel model(const View& v) const
    {
        auto m = waveModel(desk, v);
        zoomOf().apply(m);
        return m;
    }
    // Zoomed, the window follows the slice another control picked or moved; a slice picked by a tap is there already.
    void follow(const View& v) const
    {
        const auto start = v.start(v.selected);
        if (std::exchange(followed_, start) == start || ! zoomOf().zoomed())
            return;
        auto view = zoomOf();
        view.centre = WaveformEditor::keepInView(model(v), start);
        keep(view);
    }

    // The frames cut k may stand at: between its neighbours.
    static std::pair<std::int64_t, std::int64_t> room(const View& v, int k) noexcept
    {
        return {k > 0 ? v.start(k - 1) + 1 : 0, v.end(k) - 1};
    }
    // The cut in hand is still the one that was taken (no UNDO under the finger).
    bool holds(const View& v, int k) const noexcept { return k >= 0 && k < v.count() && v.start(k) == from_; }
    void place(const View& v, std::int64_t frame)
    {
        if (! holds(v, held_))
            return;
        const auto [lo, hi] = room(v, held_);
        if (hi < lo)
            return;
        frame = std::clamp(frame, lo, hi);
        if (desk.zeroSnap() && ! desk.host.state().shift)
            if (const auto zero = zeroNear(v.sample.overview, v.rate, frame); zero >= lo && zero <= hi)
                frame = zero;
        frame_ = frame;
    }

    void tap(const View& v, std::int64_t frame, float x, double nowMs)
    {
        if (tapToCut_)
        {
            if (nowMs - cutMs_ < kBounceMs && std::fabs(x - cutX_) <= WaveTouch::kSlop)
                return;
            if (const char* no = refusal(kCutHere, v))
                desk.host.showToast(no);
            else if (cut(v, frame, nowMs))
            {
                cutMs_ = nowMs;
                cutX_ = x;
            }
            return;
        }
        const int k = v.sliceAt(frame);
        followed_ = v.start(k);
        desk.select(v, k, frame);
        hear(desk.view(), nowMs);
    }
    void hear(const View& v, double nowMs)
    {
        if (desk.place().listen)
            desk.sound.strike(desk.host, v, nowMs);
    }

    bool cut(const View& v, std::int64_t frame, double nowMs)
    {
        if (desk.zeroSnap() && ! desk.host.state().shift)
            frame = zeroNear(v.sample.overview, v.rate, frame);
        const auto least = static_cast<std::int64_t>(v.rate * kLeastMs / 1000);
        const bool near = std::ranges::any_of(v.starts, [&](auto at) { return std::llabs(at - frame) < least; });
        if (near || v.frames - frame < least)
        {
            desk.host.showToast(near ? "There is a cut here already. Tap where the new one should go"
                                     : "The sample ends here. Tap where the new cut should go");
            return false;
        }
        if (! desk.host.command({"slice.cut", v.track, static_cast<int>(frame)}))
            return false;
        const auto now = desk.view();
        const int k = now.sliceAt(frame);
        followed_ = now.start(k);
        desk.select(now, k);
        desk.sound.changed(nowMs);
        return true;
    }

    // `v` with the cut under the finger where the finger has it.
    View withHeldCut(View v) const
    {
        std::ranges::copy(v.starts, starts_.begin());
        if (holds(v, held_))
            starts_[static_cast<std::size_t>(held_)] = frame_;
        v.starts = {starts_.data(), v.starts.size()};
        return v;
    }

    // The grip of the selected slice's START (at the top) or END (at the bottom); no width = off the screen.
    RectF grip(const WaveformModel& m, const View& v, bool end) const
    {
        const float x = WaveformEditor::xOf(m, kPlot, end ? v.end(v.selected) : v.start(v.selected));
        if (tapToCut_ || x < kPlot.x - 1 || x > kPlot.right() + 1)
            return {};
        return {std::clamp(x - kGripW / 2, kPlot.x, kPlot.right() - kGripW), end ? kWave.bottom() - 4 - kGripH : kWave.y + 4,
                kGripW, kGripH};
    }
    void drawGrip(DrawList& dl, const UiContext& ctx, const WaveformModel& m, const View& v, bool end) const
    {
        const auto& p = ctx.palette;
        const auto r = grip(m, v, end);
        if (r.w <= 0)
            return;
        const bool fixed = end && v.selected + 1 >= v.count(); // the sample's end
        const bool held = held_ == v.selected + (end ? 1 : 0);
        dl.fill({WaveformEditor::xOf(m, kPlot, end ? v.end(v.selected) : v.start(v.selected)) - 2, kWave.y + 4, 4, kWave.h - 8},
                fixed ? p.text3 : p.text1);
        dl.fill(r, fixed ? p.surface3 : held ? p.accent : p.text1, tk::radiusS);
        drawFitted(dl, ctx, r.x + r.w / 2, r.y + r.h / 2, r.w - 4, {TextStyleId::ValueS, TextStyleId::BodyStrong, TextStyleId::Label},
                   fixed ? p.text2 : held ? p.onAccent : p.bg, end ? "END" : "START");
    }

    WaveTouch touch_;
    OverviewTouch overview_;
    bool tapToCut_ = false;
    int held_ = -1;                      // the cut under the finger, -1 = none
    std::int64_t frame_ = 0, from_ = 0;  // where it is now, and where it was
    double cutMs_ = -kBounceMs;          // the last tap that cut
    float cutX_ = 0;
    mutable std::int64_t followed_ = -1; // the selected slice's start when the window last followed it
    mutable std::array<std::int64_t, base::kSlices + 1> starts_ {}, points_ {};
};
} // namespace

std::unique_ptr<CutsPage> cutsPage(Desk& d) { return std::make_unique<Cuts>(d); }
} // namespace gui::screens::slice
