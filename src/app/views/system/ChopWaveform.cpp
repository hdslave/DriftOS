// CHOP WAVEFORM: the slice plan's editor (Files › CHOP › EDIT SLICES › WAVEFORM).
//   tools    SELECT (a tap selects the slice under it) · START / END (a tap or a drag places the selected slice's
//            start / end; a touch within kGrab (16 px) of that line takes hold of it without moving it, so a tap on
//            the line leaves it where it is and only a drag moves it) · SPLIT · MARK · ZOOM − / + · EDIT
//   knobs    1 = the selected slice · 3 START / 4 END = move the selected slice's start / end (slice 1's start too:
//            the audio before it is in no slice and is not exported), a detent = the visible span / 128, SHIFT = 1
//            frame · 5 = the pads' 16-slice window · the selector walks slices (SELECT) or nudges a line by 1 frame
#include "app/views/system/ChopWaveform.h"

#include "app/views/system/Chop.h"
#include "base/Limits.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/WaveformEditor.h"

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
    Waveform(std::shared_ptr<SlicePlan> plan, std::function<void()> back, std::function<void(std::size_t)> edit,
             std::function<void(std::size_t)> audition, std::function<void()> stop)
        : PopupWidget(PopupSpec::Kind::Modal), plan_(std::move(plan)), back_(std::move(back)), edit_(std::move(edit)),
          audition_(std::move(audition)), stop_(std::move(stop))
    {
        syncPoints();
    }

    RectF bounds() const noexcept override { return place({64, 104, 1152, 544}); }

    bool capturesPads() const override { return true; }

    void cancel() override
    {
        if (stop_)
            stop_();
        closed = true;
    }

    void back() override
    {
        if (! closed)
        {
            cancel();
            back_();
        }
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto b = bounds();
        const auto& p = ctx.palette;
        draw::panel(dl, p, b);
        draw::titleBand(dl, p, b, 48, "CHOP WAVEFORM", false, false, false);
        const WaveOverview::Level level {plan_->low.data(), plan_->high.data(),
            static_cast<std::int64_t>(plan_->low.size()), static_cast<double>(plan_->framesPerBin),
            plan_->power.size() == plan_->low.size() ? plan_->power.data() : nullptr};
        const WaveOverview overview {{&level, 1}, plan_->frames};
        auto m = model();
        m.overview = &overview;
        m.colour = p.accent;
        WaveformEditor::drawEditor(dl, ctx, wave(), m);
        char status[128];
        std::snprintf(status, sizeof(status), "SLICE %u / %u     %.3f - %.3f s     %dx    PADS %u-%u%s",
                      static_cast<unsigned>(selected_ + 1), static_cast<unsigned>(plan_->slices.size()),
                      static_cast<double>(plan_->boundary(selected_)) / plan_->rate,
                      static_cast<double>(plan_->boundary(selected_ + 1)) / plan_->rate, zoom_,
                      static_cast<unsigned>(window_ + 1),
                      static_cast<unsigned>(std::min(window_ + base::kPads, plan_->slices.size())),
                      plan_->slices[selected_].marked ? "     MARKED" : "");
        dl.text(b.x + 16, b.y + 424, Align::Left, TextStyleId::BodyStrong, p.text1, status);
        if (audition_)
        {
            Button::draw(dl, ctx, listenButton(), {.label = "AUDITION"});
            Button::draw(dl, ctx, stopButton(), {.label = "STOP"});
        }
        for (std::size_t n = 0; n < kTools.size(); ++n)
        {
            const auto r = button(n);
            const bool active = n == mode_ || (n == Mark && plan_->slices[selected_].marked);
            Button::draw(dl, ctx, r, {.label = kTools[n], .style = active ? ButtonStyle::Primary : ButtonStyle::Plain});
        }
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        using enum hal::Control;
        if (hal::isPad(e.control))
        {
            const auto slice = window_ + static_cast<std::size_t>(hal::indexOf(e.control) - 1);
            if (e.kind == Kind::Press && slice < plan_->slices.size())
            {
                selected_ = slice;
                centreSelection();
                if (state && state->shift)
                    activate(Mark);
                else if (audition_)
                    audition_(slice);
            }
        }
        else if (e.control == Knob1 && e.kind == Kind::Turn)
        {
            selected_ = static_cast<std::size_t>(std::clamp(static_cast<int>(selected_) + e.value, 0,
                                                        static_cast<int>(plan_->slices.size()) - 1));
            centreSelection();
        }
        else if ((e.control == Knob3 || e.control == Knob4) && e.kind == Kind::Turn)
        {
            const bool fine = state != nullptr && state->shift;
            const auto step = fine ? std::int64_t {1} : coarseStep();
            nudge(selected_ + (e.control == Knob4 ? 1u : 0u), step * e.value);
        }
        else if (e.control == Knob5 && e.kind == Kind::Turn)
        {
            const auto last = std::max(0, static_cast<int>(plan_->slices.size()) - base::kPads);
            window_ = static_cast<std::size_t>(std::clamp(static_cast<int>(window_) + e.value, 0, last));
            selected_ = std::clamp(selected_, window_, std::min(plan_->slices.size(), window_ + base::kPads) - 1);
            centreSelection();
        }
        else if (e.control == Back && e.kind == Kind::Press)
            back();
        else if (e.control == SelectorPush && e.kind == Kind::Press)
            details();
        else if (e.control == Selector && e.kind == Kind::Turn)
        {
            if (mode_ == Start || mode_ == End)
            {
                const auto i = selected_ + (mode_ == End ? 1u : 0u);
                if (plan_->move(i, plan_->boundary(i) + e.value))
                    syncPoints();
            }
            else
            {
                selected_ = static_cast<std::size_t>(std::clamp(static_cast<int>(selected_) + e.value, 0,
                                                            static_cast<int>(plan_->slices.size()) - 1));
                centreSelection();
            }
        }
        else if (touch::isTouch(e))
        {
            const float x = touch::x(e), y = touch::y(e);
            if (e.value == touch::kUp)
                dragging_ = false;
            else if (e.value == touch::kDown && ! contains(bounds(), x, y))
                back();
            else if (e.value == touch::kDown && audition_ && contains(listenButton(), x, y))
                audition_(selected_);
            else if (e.value == touch::kDown && stop_ && contains(stopButton(), x, y))
                stop_();
            else if (contains(wave(), x, y) && (e.value == touch::kDown || dragging_))
            {
                const auto m = model();
                const auto plot = plotRect();
                const std::int64_t at = WaveformEditor::frameAt(m, plot, x);
                if (e.value == touch::kDown)
                {
                    dragging_ = mode_ == Start || mode_ == End;
                    grab_ = 0;
                    if (dragging_)
                    {
                        // On the line (within kGrab): hold it where it is; the drag moves it by the finger's travel.
                        const auto line = plan_->boundary(selected_ + (mode_ == End ? 1u : 0u));
                        if (std::abs(WaveformEditor::xOf(m, plot, line) - x) <= kGrab)
                        {
                            grab_ = line - at;
                            return true;
                        }
                    }
                }
                touchFrame(at + grab_);
            }
            else if (e.value == touch::kDown)
            {
                for (std::size_t n = 0; n < kTools.size(); ++n)
                    if (contains(button(n), x, y))
                        activate(n);
            }
        }
        else
            return false;
        return true;
    }

private:
    enum Tool : std::size_t { Select, Start, End, Split, Mark, ZoomOut, ZoomIn, Edit };
    static constexpr std::array<std::string_view, 8> kTools {
        "SELECT", "START", "END", "SPLIT", "MARK", "ZOOM -", "ZOOM +", "EDIT"};
    static constexpr float kGrab = 16.0f; // canvas px either side of a line that take hold of it (our choice)
    static constexpr std::int64_t kCoarseDetents = 128; // a knob detent = the visible span / 128 (as SET SLICE's)
    RectF wave() const noexcept { return place({80, 168, 1120, 340}); }
    RectF plotRect() const noexcept
    {
        auto plot = wave();
        plot.x += 8;
        plot.w -= 16;
        return plot;
    }
    std::int64_t coarseStep() const noexcept
    {
        const auto span = static_cast<std::int64_t>(WaveformEditor::windowLength(model()));
        return std::max<std::int64_t>(1, span / kCoarseDetents);
    }
    // Moves line i (slice i's start; i = slices: the end) by `delta` frames, stopping a frame short of its neighbours.
    void nudge(std::size_t i, std::int64_t delta)
    {
        if (delta == 0 || plan_->slices.empty() || i > plan_->slices.size())
            return;
        const std::int64_t lo = i > 0 ? plan_->boundary(i - 1) + 1 : 0;
        const std::int64_t hi = i < plan_->slices.size() ? plan_->boundary(i + 1) - 1 : plan_->frames;
        if (hi >= lo && plan_->move(i, std::clamp(plan_->boundary(i) + delta, lo, hi)))
            syncPoints();
    }
    RectF listenButton() const noexcept { return place({910, 516, 174, 39}); }
    RectF stopButton() const noexcept { return place({1090, 516, 110, 39}); }
    RectF button(std::size_t n) const noexcept { return place({80 + 140 * static_cast<float>(n), 558, 132, 64}); }

    void syncPoints()
    {
        points_.resize(plan_->slices.size() + 1);
        for (std::size_t i = 0; i < points_.size(); ++i)
            points_[i] = plan_->boundary(i);
    }
    WaveformModel model() const
    {
        WaveformModel m;
        m.frames = plan_->frames;
        m.zoomCentre = centre_;
        m.zoomX = zoom_;
        m.currentSlice = static_cast<int>(selected_ + 1);
        m.slices = static_cast<int>(plan_->slices.size());
        m.firstBox = static_cast<int>(window_);
        m.slicePoints = points_;
        return m;
    }
    void centreSelection()
    {
        if (selected_ < window_)
            window_ = selected_;
        else if (selected_ >= window_ + base::kPads)
            window_ = selected_ - base::kPads + 1;
        const auto a = plan_->boundary(selected_), b = plan_->boundary(selected_ + 1);
        centre_ = static_cast<double>(a + (b - a) / 2) / static_cast<double>(plan_->frames);
    }
    void details()
    {
        cancel();
        edit_(selected_);
    }
    void activate(std::size_t tool)
    {
        if (tool <= Split)
            mode_ = tool;
        else if (tool == Mark)
            plan_->slices[selected_].marked = ! plan_->slices[selected_].marked;
        else if (tool == Edit)
            details();
        else
        {
            zoom_ = std::clamp(tool == ZoomIn ? zoom_ * 2 : zoom_ / 2, 1, 64);
            centreSelection();
        }
    }
    void touchFrame(std::int64_t frame)
    {
        if (mode_ == Select)
        {
            const auto it = std::upper_bound(points_.begin(), points_.end(), frame);
            const auto index = std::max<std::ptrdiff_t>(0, it - points_.begin() - 1);
            selected_ = std::min(static_cast<std::size_t>(index), plan_->slices.size() - 1);
            centreSelection();
        }
        else if (mode_ == Split)
        {
            if (plan_->split(selected_, frame))
            {
                ++selected_;
                centreSelection();
                mode_ = Select;
                syncPoints();
            }
        }
        else if (plan_->move(selected_ + (mode_ == End ? 1u : 0u), frame))
            syncPoints();
    }

    std::shared_ptr<SlicePlan> plan_;
    std::function<void()> back_;
    std::function<void(std::size_t)> edit_, audition_;
    std::function<void()> stop_;
    std::vector<std::int64_t> points_;
    std::size_t selected_ = 0, window_ = 0, mode_ = Select;
    double centre_ = 0.5;
    int zoom_ = 1;
    bool dragging_ = false;
    std::int64_t grab_ = 0; // a held line's offset from the finger (frames)
};
} // namespace

std::unique_ptr<gui::PopupWidget> waveformPopup(std::shared_ptr<SlicePlan> plan, std::function<void()> back,
                                               std::function<void(std::size_t)> edit, std::function<void(std::size_t)> audition,
                                               std::function<void()> stop)
{
    return std::make_unique<Waveform>(std::move(plan), std::move(back), std::move(edit), std::move(audition), std::move(stop));
}
} // namespace app::chop
