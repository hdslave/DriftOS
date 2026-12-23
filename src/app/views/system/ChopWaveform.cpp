// CHOP › WAVEFORM: the slice plan's editor (CHOP › EDIT SLICES › WAVEFORM), with the track CHOP screen's touch
// (gui/widgets/WaveTouch.h).
//   waveform  tap a slice to select and hear it · hold or drag a line to move that cut, the end line too (SHIFT: an
//             eighth of the speed, free of ZERO SNAP) · TAP CUTS lit: a tap cuts there · drag sideways pans a zoomed view ·
//             double-tap fills the screen with the slice, again shows the whole file
//   row below the overview (drag the window to move the view, its ends to zoom) and the zoom keys − / + (WaveNav)
//   tools     TAP CUTS · SPLIT IN HALF · DELETE SLICE (into the slice before) · MARK · ZERO SNAP · LISTEN / STOP · TO PAD ·
//             EDIT
//   knobs     1 = the selected slice · 3 START / 4 END = move the selected slice's start / end (slice 1's start too: the
//             audio before it is in no slice and is not exported), a detent = the visible span / 128, SHIFT = 1 frame ·
//             5 = the pads' sixteen slices · the selector zooms about the selected slice, its push plays it
//   pads      play and select slices, sixteen at a time, SHIFT + pad marks one
// An edited slice carries its edits beside its number ("REV +12"), a dot where they do not fit.
#include "app/views/system/ChopWaveform.h"

#include "app/views/system/Chop.h"
#include "base/Limits.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/popups/PadPicker.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/WaveNav.h"
#include "gui/widgets/WaveTouch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace app::chop
{
namespace
{
using namespace gui;
using Kind = hal::ControlEvent::Kind;

class Waveform final : public PopupWidget
{
public:
    Waveform(std::shared_ptr<SlicePlan> plan, WaveformActions actions, std::shared_ptr<SliceView> view)
        : PopupWidget(PopupSpec::Kind::Modal), plan_(std::move(plan)), act_(std::move(actions)), view_(std::move(view))
    {
    }

    RectF bounds() const noexcept override { return place({16, 48, 1248, 592}); }

    bool capturesPads() const override { return true; }

    void cancel() override
    {
        if (closed)
            return;
        closed = true;
        if (act_.stop)
            act_.stop();
        if (act_.closed)
            act_.closed();
    }

    void back() override
    {
        if (! closed)
        {
            cancel();
            act_.back();
        }
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (touch_.tick(ctx.nowMs))
            take(static_cast<std::size_t>(touch_.held()));
        nav_.moveTo(place(kNavRow));
        if (const auto key = nav_.tick(ctx.nowMs); key != WaveNav::Key::None)
            zoomKey(key);
        select(std::min(selected(), plan_->slices.size() - 1));
        const auto b = bounds();
        const auto& p = ctx.palette;
        draw::panel(dl, p, b);
        draw::titleBand(dl, p, b, kTitleH, "CHOP \xE2\x80\xBA WAVEFORM", false, true, false); // ›
        const WaveOverview::Level level {plan_->low.data(), plan_->high.data(),
            static_cast<std::int64_t>(plan_->low.size()), static_cast<double>(plan_->framesPerBin),
            plan_->power.size() == plan_->low.size() ? plan_->power.data() : nullptr};
        const WaveOverview overview {{&level, 1}, plan_->frames};
        auto m = model();
        m.overview = &overview;
        m.colour = p.accent;
        WaveformEditor::drawEditor(dl, ctx, wave(), m);
        drawEdits(dl, ctx, m);
        nav_.draw(dl, ctx, m, plot().w, false);
        if (touch_.held() >= 0)
        {
            const float x = WaveformEditor::xOf(m, plot(), plan_->boundary(static_cast<std::size_t>(touch_.held())));
            dl.fill({x - 1.5f, wave().y + 4, 3, wave().h - 8}, p.accent);
        }
        const auto now = selected();
        const auto edits = plan_->slices[now].edits();
        char status[192];
        std::snprintf(status, sizeof(status), "SLICE %u / %u     %.3f - %.3f s     PADS %u-%u%s%s%s",
                      static_cast<unsigned>(now + 1), static_cast<unsigned>(plan_->slices.size()),
                      static_cast<double>(plan_->boundary(now)) / plan_->rate,
                      static_cast<double>(plan_->boundary(now + 1)) / plan_->rate,
                      static_cast<unsigned>(firstPad() + 1),
                      static_cast<unsigned>(std::min(firstPad() + base::kPads, plan_->slices.size())),
                      plan_->slices[now].marked ? "     MARKED" : "", edits.empty() ? "" : "     ", edits.c_str());
        dl.text(b.x + 16, b.y + 484, Align::Left, TextStyleId::BodyStrong, p.text1, status);
        for (std::size_t n = 0; n < kTools.size(); ++n)
        {
            const bool lit = (n == Cut && cut_) || (n == Zero && zeroSnap()) || (n == Mark && plan_->slices[now].marked);
            auto key = kTools[n];
            const auto& slice = plan_->slices[now];
            if (n == Listen && slice.paulStretch &&
                static_cast<double>(slice.paul.frames(plan_->boundary(now + 1) - slice.start)) > plan_->rate * 30)
                key.line2 = "FIRST 30 s";
            key.on = lit;
            key.disabled = ! usable(n);
            drawWaveKey(dl, ctx, button(n), key);
        }
    }

    bool dirty(double) const override { return touch_.waiting() || nav_.held(); }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        using enum hal::Control;
        select(std::min(selected(), plan_->slices.size() - 1));
        if (hal::isPad(e.control))
        {
            const auto slice = firstPad() + static_cast<std::size_t>(hal::indexOf(e.control) - 1);
            if (e.kind == Kind::Press && slice < plan_->slices.size())
            {
                show(slice);
                if (shift())
                    use(Mark);
                else
                    hear();
            }
        }
        else if (e.control == Knob1 && e.kind == Kind::Turn)
            show(static_cast<std::size_t>(std::clamp(static_cast<int>(selected()) + e.value, 0,
                                                     static_cast<int>(plan_->slices.size()) - 1)));
        else if ((e.control == Knob3 || e.control == Knob4) && e.kind == Kind::Turn)
            nudge(selected() + (e.control == Knob4 ? 1u : 0u), (shift() ? std::int64_t {1} : coarseStep()) * e.value);
        else if (e.control == Knob5 && e.kind == Kind::Turn)
        {
            // The same pad of the sixteen before or after, the last slice where there are fewer.
            const auto last = static_cast<int>(plan_->slices.size() - 1);
            const auto page = std::clamp(static_cast<int>(selected()) / base::kPads + e.value, 0, last / base::kPads);
            show(static_cast<std::size_t>(std::min(page * base::kPads + static_cast<int>(selected()) % base::kPads, last)));
        }
        else if (e.control == Back && e.kind == Kind::Press)
            back();
        else if (e.control == SelectorPush && e.kind == Kind::Press)
            hear();
        else if (e.control == Selector && e.kind == Kind::Turn)
            zoom().zoomOn(std::pow(2.0, e.value / 2.0), plan_->boundary(selected()), plan_->frames, plot().w); // as the track CHOP
        else if (touch::isTouch(e))
            touchAt(e, ctx.nowMs);
        else
            return false;
        return true;
    }

private:
    enum Tool : std::size_t { Cut, Split, Merge, Mark, Zero, Listen, Stop, ToPad, Edit };
    static constexpr std::array<WaveKey, 9> kTools {{{.label = "TAP CUTS", .toggle = true},
                                                     {.label = "SPLIT", .line2 = "IN HALF"},
                                                     {.label = "DELETE", .line2 = "SLICE"},
                                                     {.label = "MARK", .toggle = true},
                                                     {.label = "ZERO SNAP", .toggle = true},
                                                     {.label = "LISTEN"},
                                                     {.label = "STOP"},
                                                     {.label = "TO PAD"},
                                                     {.label = "EDIT"}}};
    static constexpr float kTitleH = 48;
    static constexpr RectF kNavRow {24, 448, 1232, 52};
    static constexpr std::int64_t kCoarseDetents = 128; // a knob detent = the visible span / 128 (as the track CHOP's)
    RectF wave() const noexcept { return place({24, 104, 1232, 336}); }
    RectF button(std::size_t n) const noexcept { return place({24 + 137.5f * static_cast<float>(n), 556, 132, 68}); }
    RectF plot() const noexcept
    {
        auto r = wave();
        r.x += 8;
        r.w -= 16;
        return r;
    }
    std::size_t selected() const noexcept { return view_->selected; }
    std::size_t firstPad() const noexcept { return selected() / base::kPads * base::kPads; } // the slice pad 1 plays
    WaveView& zoom() const noexcept { return view_->zoom; }
    void zoomKey(WaveNav::Key key) const
    {
        zoom().zoomOn(key == WaveNav::Key::ZoomIn ? 2.0 : 0.5, plan_->boundary(selected()), plan_->frames, plot().w);
    }
    bool shift() const noexcept { return state != nullptr && state->shift; }
    bool zeroSnap() const { return host != nullptr && act_.snap && host->values().get("wave.zeroSnap", 0) >= 0.5f; }
    bool usable(std::size_t tool) const
    {
        switch (tool)
        {
        case Cut: return cut_ || plan_->slices.size() < kMaxSlices;
        case Split: return plan_->slices.size() < kMaxSlices;
        case Merge: return selected() > 0;
        case Zero: return act_.snap != nullptr;
        case Listen:
        case Stop: return act_.audition != nullptr;
        case ToPad: return act_.toPad != nullptr;
        default: return true;
        }
    }
    double middle() const
    {
        const auto a = plan_->boundary(selected()), b = plan_->boundary(selected() + 1);
        return static_cast<double>(a + (b - a) / 2);
    }
    std::int64_t coarseStep() const
    {
        return std::max<std::int64_t>(1, static_cast<std::int64_t>(WaveformEditor::windowLength(model())) / kCoarseDetents);
    }
    // Moves line i (slice i's start; i = slices: the end), stopping a frame short of its neighbours.
    bool moveTo(std::size_t i, std::int64_t frame) const
    {
        if (i > plan_->slices.size())
            return false;
        const std::int64_t lo = i > 0 ? plan_->boundary(i - 1) + 1 : 0;
        const std::int64_t hi = i < plan_->slices.size() ? plan_->boundary(i + 1) - 1 : plan_->frames;
        return hi >= lo && plan_->move(i, std::clamp(frame, lo, hi));
    }
    void nudge(std::size_t i, std::int64_t delta)
    {
        if (delta != 0 && moveTo(i, plan_->boundary(i) + delta))
            settle(i, delta > 0 ? 1 : -1);
    }
    // A line came to rest: ZERO SNAP looks for the crossing beside it. SHIFT leaves it where it was put.
    void settle(std::size_t line, int direction = 0)
    {
        if (zeroSnap() && ! shift())
            act_.snap(line, direction);
    }
    WaveformModel model() const
    {
        points_.resize(plan_->slices.size() + 1);
        for (std::size_t i = 0; i < points_.size(); ++i)
            points_[i] = plan_->boundary(i);
        WaveformModel m;
        m.frames = plan_->frames;
        zoom().apply(m);
        m.currentSlice = static_cast<int>(selected() + 1);
        m.slices = static_cast<int>(plan_->slices.size());
        m.firstBox = static_cast<int>(firstPad());
        m.slicePoints = points_;
        return m;
    }
    // The edits of the slices the pads play, beside their numbers.
    void drawEdits(DrawList& dl, const UiContext& ctx, const WaveformModel& m) const
    {
        const auto& p = ctx.palette;
        const auto r = plot();
        for (auto i = firstPad(); i < std::min(firstPad() + base::kPads, plan_->slices.size()); ++i)
        {
            if (! plan_->slices[i].edited())
                continue;
            const float x = std::max(WaveformEditor::xOf(m, r, plan_->boundary(i)) + 30, r.x);
            const float right = std::min(WaveformEditor::xOf(m, r, plan_->boundary(i + 1)) - 4, r.right());
            const auto text = plan_->slices[i].edits();
            const float w = ctx.measure ? ctx.measure(TextStyleId::Caption, text) + 12 : r.w;
            if (x + w <= right)
            {
                dl.fill({x, r.y + 6, w, 20}, p.surface1, tokens::radiusXs);
                dl.text(x + 6, CapMid {r.y + 16}, Align::Left, TextStyleId::Caption, p.text1, text);
            }
            else if (const float dot = x - 21; dot >= r.x && dot + 8 <= r.right()) // under the number
                dl.fill({dot, r.y + 30, 8, 8}, p.accent, tokens::radiusXs);
        }
    }
    void select(std::size_t slice) const { view_->selected = slice; }
    void show(std::size_t slice)
    {
        select(slice);
        const auto m = model(); // its start comes into view when it is not
        zoom().centre = WaveformEditor::keepInView(m, plan_->boundary(slice));
        zoom().keepInside();
    }
    void take(std::size_t line) const { select(std::min(line, plan_->slices.size() - 1)); }
    void hear()
    {
        if (act_.audition)
            act_.audition(selected());
    }
    void cutAt(std::int64_t frame)
    {
        const auto slice = sliceAt(frame);
        if (! plan_->split(slice, frame))
            return;
        select(slice + 1);
        settle(slice + 1);
        hear();
    }
    std::size_t sliceAt(std::int64_t frame) const
    {
        const auto& s = plan_->slices;
        const auto after = std::upper_bound(s.begin(), s.end(), frame, [](std::int64_t f, const Slice& v) { return f < v.start; });
        return after == s.begin() ? 0 : static_cast<std::size_t>(after - s.begin() - 1);
    }
    void use(std::size_t tool)
    {
        if (! usable(tool))
            return;
        switch (tool)
        {
        case Cut: cut_ = ! cut_; break;
        case Split: cutAt(static_cast<std::int64_t>(middle())); break;
        case Merge:
            if (plan_->mergePrevious(selected()))
                show(selected() - 1);
            break;
        case Mark: plan_->slices[selected()].marked = ! plan_->slices[selected()].marked; break;
        case Zero: host->values().set("wave.zeroSnap", 0, zeroSnap() ? 0.0f : 1.0f); break;
        case Listen: hear(); break;
        case Stop:
            if (act_.stop)
                act_.stop();
            break;
        case ToPad:
        {
            popups::PadPickRequest request;
            request.title = "SLICE " + std::to_string(selected() + 1) + " TO PAD";
            request.source = act_.source;
            request.onPick = [send = act_.toPad, slice = selected()](int pad) { send(slice, pad); };
            if (host != nullptr)
                host->showPopup(popups::padPicker(std::move(request)));
            break;
        }
        case Edit:
        {
            cancel();
            act_.edit(selected());
            break;
        }
        default: break;
        }
    }
    void touchAt(const hal::ControlEvent& e, double nowMs)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kDown)
        {
            touch_.cancel();
            overview_.up();
            const auto b = bounds();
            if (contains({b.right() - 28 - kTitleH / 2, b.y, kTitleH, kTitleH}, x, y)) // ✕; a touch beside the page does nothing
                return back();
            for (std::size_t n = 0; n < kTools.size(); ++n)
                if (contains(button(n), x, y))
                    return use(n);
            if (const auto key = nav_.down(x, y, nowMs); key != WaveNav::Key::None)
                return zoomKey(key);
            if (overview_.down(nav_.overview(), x, y, zoom()) || ! contains(wave(), x, y))
                return;
            const auto m = model();
            near_.clear();
            for (std::size_t i = 0; i <= plan_->slices.size(); ++i)
                if (const WaveTouch::Line line {static_cast<int>(i), WaveformEditor::xOf(m, plot(), plan_->boundary(i))};
                    line.takes(x) && line.x >= plot().x - 1 && line.x <= plot().right() + 1) // only a line that shows
                    near_.push_back(line);
            touch_.down(x, y, nowMs, near_, zoom().zoomed());
            return;
        }
        if (nav_.held())
        {
            if (e.value == touch::kUp)
                nav_.up();
            return;
        }
        if (overview_.held())
        {
            if (e.value == touch::kDrag)
                overview_.drag(x, zoom(), plan_->frames, plot().w);
            else
                overview_.up();
            return;
        }
        if (touch_.idle())
            return;
        const auto out = e.value == touch::kDrag ? touch_.drag(x, y, nowMs, shift()) : touch_.up(nowMs);
        const auto at = WaveformEditor::frameAt(model(), plot(), out.x);
        switch (out.act)
        {
        case WaveTouch::Act::Move:
            take(static_cast<std::size_t>(out.line));
            moveTo(static_cast<std::size_t>(out.line), at);
            break;
        case WaveTouch::Act::Release:
            settle(static_cast<std::size_t>(out.line));
            break;
        case WaveTouch::Act::Pan: zoom().pan(out.dx, plot().w); break;
        case WaveTouch::Act::Tap:
        case WaveTouch::Act::DoubleTap:
            if (cut_ && plan_->slices.size() < kMaxSlices)
            {
                cutAt(at);
                break;
            }
            select(sliceAt(at));
            if (out.act == WaveTouch::Act::Tap)
                hear();
            else if (zoom().zoomed())
                zoom() = {};
            else
                zoom().show(static_cast<double>(plan_->boundary(selected())), static_cast<double>(plan_->boundary(selected() + 1)),
                            plan_->frames, plot().w);
            break;
        default: break;
        }
    }

    std::shared_ptr<SlicePlan> plan_;
    WaveformActions act_;
    std::shared_ptr<SliceView> view_;
    mutable std::vector<std::int64_t> points_;
    std::vector<WaveTouch::Line> near_;
    mutable WaveTouch touch_;
    OverviewTouch overview_;
    mutable WaveNav nav_ {kNavRow, false};
    bool cut_ = false;
};
} // namespace

std::unique_ptr<gui::PopupWidget> waveformPopup(std::shared_ptr<SlicePlan> plan, WaveformActions actions,
                                                std::shared_ptr<SliceView> view)
{
    return std::make_unique<Waveform>(std::move(plan), std::move(actions), std::move(view));
}
} // namespace app::chop
