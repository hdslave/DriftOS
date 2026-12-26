// The plug-in tab of Automation. Tapping a cell selects it. Only movement writes points.
#pragma once

#include "gui/core/FastScroll.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/motion/ClipEditor.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"

#include <algorithm>
#include <cmath>

namespace gui::screens
{
class ClipsPanel
{
    static constexpr int kRows = 4;
    static constexpr float kLeft = 310, kRight = 1080, kTop = 253, kHeight = 76;
    static constexpr RectF kNative {151, 152, 137, 56}, kDevice {448, 152, 182, 56}, kZoom {639, 152, 86, 56},
                           kUndo {734, 152, 108, 56}, kPrev {851, 152, 84, 56}, kNext {1166, 152, 98, 56},
                           kClear {828, 568, 224, 64}, kDetails {1062, 568, 202, 64};
    const ClipEditor* editor_ = nullptr;
    int scope_ = -1, selected_ = 0, step_ = 0, length_ = 1, filter_ = -2, first_ = 0;
    int nativeCount_ = 0, openNative_ = -1;
    int drawing_ = -1, drawStep_ = 0, drawValue_ = 0;
    float downX_ = 0, downY_ = 0;
    bool active_ = false, zoom_ = false, moved_ = false;
    unsigned stroke_ = 0;
    StripSpec strip_ {"CLIPS", {"clip.step", "clip.value", "clip.end", "", "", ""}, 0};
    std::array<ColumnSpec, 3> specs_ {};
    mutable std::array<FixedText<24>, 3> labels_ {};

    int width() const { return std::min(length_, zoom_ ? base::kStepsPerBar / 2 : base::kStepsPerBar); }
    float cellWidth() const { return (kRight - kLeft) / static_cast<float>(width()); }
    int visible(int n) const
    {
        for (int i = 0; i < editor_->count(); ++i)
            if ((filter_ == -2 || editor_->row(i).insert == filter_) && n-- == 0)
                return i;
        return -1;
    }
    int total() const
    {
        if (filter_ == -2)
            return editor_->count() + nativeCount_;
        int n = 0;
        for (int i = 0; i < editor_->count(); ++i)
            n += editor_->row(i).insert == filter_ ? 1 : 0;
        return n;
    }
    void cursor(int step)
    {
        step_ = std::clamp(step, 0, length_ - 1);
        if (step_ < first_ || step_ >= first_ + width())
            first_ = std::min(step_ / width() * width(), length_ - width());
    }
    void drawPoint(float x, float y)
    {
        const int next = first_ + std::clamp(static_cast<int>((x - kLeft) / cellWidth()), 0, width() - 1);
        const float top = kTop + kHeight * static_cast<float>(selected_ % kRows);
        const int value = static_cast<int>(1000 * std::clamp((top + kHeight - 9 - y) / (kHeight - 18), 0.f, 1.f));
        if (! moved_)
        {
            if (std::abs(x - downX_) + std::abs(y - downY_) < 7)
                return;
            moved_ = true;
            drawValue_ = static_cast<int>(1000 * std::clamp((top + kHeight - 9 - downY_) / (kHeight - 18), 0.f, 1.f));
            if (drawStep_ != next)
                editor_->edit(drawing_, drawStep_, ClipEditor::Draw, drawValue_, stroke_);
        }
        const int distance = std::max(1, std::abs(next - drawStep_));
        for (int n = 1; n <= distance; ++n)
            editor_->edit(drawing_, drawStep_ + (next - drawStep_) * n / distance, ClipEditor::Draw,
                          drawValue_ + (value - drawValue_) * n / distance, stroke_);
        cursor(next);
        drawStep_ = next;
        drawValue_ = value;
    }

public:
    ClipsPanel()
    {
        specs_[0].label = "STEP";
        specs_[0].minValue = 1;
        specs_[0].maxValue = base::kStepsPerPattern;
        specs_[0].kind = ColumnSpec::Kind::Integer;
        specs_[1].label = "VALUE";
        specs_[1].coarseStep = 0.01f;
        specs_[1].fineStep = 0.001f;
        specs_[2].label = "END";
        specs_[2].kind = ColumnSpec::Kind::Bool;
    }
    bool active() const { return active_; }
    bool available() const { return editor_ && editor_->count() > 0; }
    int nativeIndex() const { return openNative_; }
    void refresh(ScreenHost& host, int length, int nativeCount)
    {
        editor_ = host.viewAs<ClipEditor>("plugin.clips");
        nativeCount_ = nativeCount;
        openNative_ = -1;
        const auto& state = host.state();
        const int scope = (state.scene * base::kPatterns + state.pattern) * base::kTracks + state.selectedTrack;
        length_ = std::clamp(length, 1, base::kStepsPerPattern);
        if (scope_ != scope || ! editor_)
        {
            scope_ = scope;
            active_ = available();
            step_ = first_ = 0;
            selected_ = active_ ? editor_->focus(step_) : 0;
            drawing_ = -1;
            filter_ = -2;
        }
        if (! active_)
            return;
        if (! total())
            filter_ = -2;
        selected_ = std::clamp(selected_, 0, std::max(0, total() - 1));
        first_ = std::clamp(first_, 0, length_ - width());
        cursor(step_);
        host.bindStrip(&strip_);
    }
    void show() { active_ = available(); }
    void focusClip(int index)
    {
        show();
        selected_ = index;
        filter_ = -2;
        if (active_)
        {
            const auto r = editor_->row(index);
            for (int i = 0; i < length_; ++i)
                if (r.points[static_cast<unsigned>(i)].value >= 0)
                {
                    cursor(i);
                    break;
                }
        }
    }
    const ColumnSpec* spec(std::string_view key) const
    {
        for (unsigned i = 0; i < specs_.size(); ++i)
            if (strip_.columns[i] == key)
                return &specs_[i];
        return nullptr;
    }
    void column(int n, ParamColumnModel& c) const
    {
        if (n < 0 || n > 2 || ! available() || visible(selected_) < 0)
        {
            c.spec = nullptr;
            return;
        }
        const auto r = editor_->row(visible(selected_));
        const auto& pt = r.points[static_cast<unsigned>(step_)];
        const bool has = pt.value >= 0;
        auto& text = labels_[static_cast<unsigned>(n)];
        if (n == 0)
        {
            text.format("%02d / %02d", step_ + 1, length_);
            c.value = static_cast<float>(step_ + 1);
        }
        else if (n == 1)
        {
            c.locked = has;
            c.value = has ? pt.value : r.base;
            text.format(has ? "%.1f%%" : "BASE %.1f%%", 100.0 * static_cast<double>(c.value));
        }
        else
        {
            c.value = pt.latch ? 1 : 0;
            c.disabled = ! has;
            text.set(! has ? "-" : pt.latch ? "LATCH" : "STEP");
        }
        c.valueText = text.view();
    }
    bool turn(int n, int delta)
    {
        if (n == 0)
            cursor(step_ + delta);
        else if (available() && (n == 1 || n == 2))
            editor_->edit(visible(selected_), step_, n == 1 ? ClipEditor::Turn : ClipEditor::End, delta);
        return true;
    }
    template <typename Native>
    void build(DrawList& dl, const UiContext& ctx, int playStep, Native drawNative) const
    {
        const auto& p = ctx.palette;
        const auto gold = p.warn;
        const int count = total(), page = selected_ / kRows;
        FixedText<96> label;
        auto button = [&](RectF r, std::string_view name, bool on = false, bool disabled = false) {
            Button::draw(dl, ctx, r, {name, ButtonStyle::Plain, disabled, on, false});
        };
        dl.fill({16, 152, 127, 56}, gold, 4);
        dl.text(79, CapMid{180}, Align::Centre, TextStyleId::Label, p.onAccent, "CLIPS");
        button(kNative, "MOTION");
        if (filter_ >= 0)
            label.format("FX %d", filter_ + 1);
        else
            label.set(filter_ == -1 ? "INSTRUMENT" : "ALL USED");
        button(kDevice, label.view());
        button(kZoom, zoom_ ? "2x" : "1x");
        button(kUndo, "UNDO");
        button(kPrev, "<", false, ! page);
        button(kNext, ">", false, (page + 1) * kRows >= count);
        label.format("%d / %d", page + 1, std::max(1, (count + kRows - 1) / kRows));
        dl.text(1048, CapMid{180}, Align::Centre, TextStyleId::Label, p.text1, label.view());
        if (! count)
        {
            dl.text(640, CapMid{382}, Align::Centre, TextStyleId::Title, p.text1, "NO PLUGIN CLIPS");
            dl.text(640, CapMid{424}, Align::Centre, TextStyleId::Label, p.text2,
                    "Hold a step and turn a plug-in knob to create a clip");
            return;
        }
        const float w = cellWidth();
        dl.fill({16, 217, 1248, 340}, p.surface1, 4);
        dl.text(32, CapMid{235}, Align::Left, TextStyleId::Caption, p.text2, "PARAMETER");
        dl.text(1172, CapMid{235}, Align::Centre, TextStyleId::Caption, p.text2, "CLIP");
        for (int j = 0; j < width(); ++j)
        {
            label.format("%02d", first_ + j + 1);
            const float x = kLeft + w * static_cast<float>(j);
            dl.text(x + w / 2, CapMid{235}, Align::Centre, TextStyleId::Caption,
                    first_ + j == step_ ? gold : p.text2, label.view());
        }
        for (int n = 0; n < kRows && page * kRows + n < count; ++n)
        {
            const int i = page * kRows + n;
            const float y = kTop + kHeight * static_cast<float>(n);
            if (filter_ == -2 && i >= editor_->count())
            {
                drawNative(i - editor_->count(), y, first_, width(), i == selected_);
                button({1086, y + 5, 174, 64}, "EDIT");
                continue;
            }
            const auto r = editor_->row(visible(i));
            const bool chosen = i == selected_;
            const auto ink = r.enabled && r.available ? gold : p.text3;
            if (chosen)
            {
                dl.fill({16, y, kLeft - 16, kHeight - 2}, theme::withOpacity(gold, 0.11f));
                dl.fill({16, y, 5, kHeight - 2}, gold);
            }
            dl.text(32, CapMid{y + 25}, Align::Left, TextStyleId::Label, chosen ? gold : p.text1, r.name, 0, {32, 238});
            label.format("%d", r.count);
            dl.stroke({249, y + 16, 14, 11}, ink, 2, 5);
            dl.fill({246, y + 22, 20, 14}, ink, 2);
            dl.text(298, CapMid{y + 27}, Align::Right, TextStyleId::Caption, ink, label.view());
            FixedText<32> device;
            if (r.insert >= 0)
                device.format("FX%d %.*s", r.insert + 1, static_cast<int>(r.device.size()), r.device.data());
            else
                device.set(r.device);
            if (! r.available)
                label.format("OFFLINE / %s", device.view().data());
            else if (r.group.empty())
                label.set(device.view());
            else
                label.format("%s / %.*s", device.view().data(), static_cast<int>(r.group.size()), r.group.data());
            dl.text(32, CapMid{y + 52}, Align::Left, TextStyleId::Caption, p.text2, label.view(), 0, {32, kLeft - 8});
            float tail = -1;
            for (int j = 0; j < first_ + width(); ++j)
            {
                const auto pt = r.points[static_cast<unsigned>(j)];
                if (pt.value >= 0)
                    tail = pt.latch ? pt.value : -1;
                if (j < first_)
                    continue;
                const float x = kLeft + w * static_cast<float>(j - first_);
                dl.fill({x, y, w - 2, kHeight - 2}, (j / 4) % 2 ? p.surface2 : p.bg);
                if (pt.value >= 0)
                {
                    const float h = 5 + pt.value * (kHeight - 23);
                    dl.fill({x + 7, y + kHeight - 9 - h, w - 16, h}, theme::withOpacity(ink, 0.66f), 2);
                    dl.fill({x + 7, y + kHeight - 9 - h, w - 16, 4}, ink);
                }
                else if (tail >= 0)
                    dl.fill({x, y + kHeight - 14 - tail * (kHeight - 23), w, 3}, ink);
                if (chosen && j == step_)
                    dl.stroke({x, y, w - 2, kHeight - 2}, gold, 3);
                if (j + 1 == playStep)
                    dl.fill({x, y, 3, kHeight - 2}, p.playhead);
            }
            button({1086, y + 5, 84, 64}, r.enabled ? "ON" : "OFF", r.enabled);
            const float x = 1218;
            dl.fill({1178, y + 5, 86, 64}, p.surface2, 4);
            dl.stroke({x - 11, y + 31, 22, 24}, p.text2, 3, 2);
            dl.fill({x - 16, y + 25, 32, 3}, p.text2);
            dl.fill({x - 6, y + 20, 12, 3}, p.text2);
        }
        if (visible(selected_) < 0)
        {
            dl.text(26, CapMid{600}, Align::Left, TextStyleId::Label, p.text2, "Press the selector to edit in Motion");
            return;
        }
        const auto r = editor_->row(visible(selected_));
        label.format("%.*s  /  %.*s", static_cast<int>(r.device.size()), r.device.data(),
                     static_cast<int>(r.name.size()), r.name.data());
        dl.text(26, CapMid{600}, Align::Left, TextStyleId::Label, gold, label.view(), 0, {26, 606});
        label.format("BASE %.1f%%", 100.0 * static_cast<double>(r.base));
        dl.text(804, CapMid{600}, Align::Right, TextStyleId::Caption, p.text2, label.view());
        button(kClear, "CLEAR STEP", false, r.points[static_cast<unsigned>(step_)].value < 0);
        button(kDetails, "DETAILS");
    }
    bool handle(const hal::ControlEvent& e, bool shift)
    {
        using Kind = hal::ControlEvent::Kind;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            const int rows = total(), native = filter_ == -2 ? editor_->count() : rows;
            selected_ = shift ? fastScroll(selected_, e.value, 0, rows, kRows, [](int) { return true; },
                                           [native](int row) { return row == 0 || row == native; })
                              : std::clamp(selected_ + e.value, 0, std::max(0, rows - 1));
            return true;
        }
        const bool push = e.control == hal::Control::SelectorPush && e.kind == Kind::Press;
        if (! push && ! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (! push && e.value != touch::kDown)
        {
            if (drawing_ >= 0 && e.value == touch::kDrag)
                drawPoint(x, y);
            else
                drawing_ = -1;
            return true;
        }
        drawing_ = -1;
        if (push && visible(selected_) < 0 && total())
        {
            openNative_ = selected_ - editor_->count();
            active_ = false;
        }
        else if (push || contains(kZoom, x, y))
        {
            zoom_ = ! zoom_;
            first_ = std::clamp(step_ - width() / 2, 0, length_ - width());
        }
        else if (contains(kNative, x, y))
            active_ = false;
        else if (contains(kUndo, x, y))
            editor_->edit(-1, 0, ClipEditor::Undo);
        else if (! total())
            return true;
        else if (contains(kDevice, x, y))
        {
            do { filter_ = filter_ == base::kInsertsPerTrack - 1 ? -2 : filter_ + 1; } while (! total());
            selected_ = 0;
        }
        else if (contains(kPrev, x, y) && selected_ >= kRows)
            selected_ -= kRows;
        else if (contains(kNext, x, y) && (selected_ / kRows + 1) * kRows < total())
            selected_ = (selected_ / kRows + 1) * kRows;
        else if (contains(kClear, x, y))
            editor_->edit(visible(selected_), step_, ClipEditor::Clear);
        else if (contains(kDetails, x, y))
            editor_->edit(visible(selected_), step_, ClipEditor::Details);
        else if (y >= kTop && y < kTop + kHeight * kRows)
        {
            const int i = selected_ / kRows * kRows + static_cast<int>((y - kTop) / kHeight);
            if (i >= total())
                return true;
            selected_ = i;
            if (filter_ == -2 && i >= editor_->count())
            {
                openNative_ = i - editor_->count();
                active_ = false;
            }
            else if (x >= kLeft && x < kRight)
            {
                cursor(first_ + static_cast<int>((x - kLeft) / cellWidth()));
                drawing_ = visible(i);
                drawStep_ = step_;
                downX_ = x;
                downY_ = y;
                moved_ = false;
                // Separate drags even after closing and reopening Automation.
                static unsigned nextStroke = 0;
                stroke_ = ++nextStroke;
            }
            else if (x >= 1086)
                editor_->edit(visible(i), step_, x < 1174 ? ClipEditor::Toggle : ClipEditor::Delete);
        }
        return true;
    }
};
} // namespace gui::screens
