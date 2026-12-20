// Automation's Matrix tab. Rows are individual links in List and unique destinations in Grid.
#pragma once

#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/motion/MatrixView.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ParamColumn.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace gui::screens
{
class MatrixPanel
{
    static constexpr int kRows = 5;
    static constexpr float left = 370, col = 149, top = 268, height = 57;
    static constexpr RectF kBack{16, 152, 137, 56}, kMatrix{161, 152, 137, 56}, kGrid{313, 152, 100, 56},
        kList{421, 152, 100, 56}, kSources{537, 152, 178, 56}, kTargets{723, 152, 184, 56}, kUndo{918, 152, 100, 56},
        kPrev{1027, 152, 62, 56}, kNext{1202, 152, 62, 56}, kMute{960, 568, 138, 64}, kDetails{1108, 568, 156, 64};
    bool active_ = false, list_ = false, clips_ = false;
    int scope_ = -1, source_ = -1, peek_ = -1, selected_ = -1, page_ = 0, openClip_ = -1;
    const MatrixView* view_ = nullptr;
    std::span<const MatrixRow> rows_;
    std::vector<int> visible_, grid_;
    std::string target_, selectedId_, pendingTarget_;
    int pendingSource_ = -1;
    StripSpec strip_{"MATRIX", {"matrix.depth", "matrix.via", "matrix.weight", "", "", ""}, 0};
    std::array<ColumnSpec, 3> specs_{};
    mutable std::array<FixedText<32>, 3> text_{};
    int filter() const { return peek_ >= 0 ? peek_ : source_; }
    const MatrixRow& row(int i) const { return rows_[static_cast<unsigned>(i)]; }
    const auto& items() const { return list_ ? visible_ : grid_; }
    int pages() const { return std::max(1, (static_cast<int>(items().size()) + kRows - 1) / kRows); }
    int cell(int i, int src, int& count) const
    {
        int found = -1;
        count = 0;
        for (int j : visible_)
            if (row(j).target == row(i).target && row(j).source == src)
            {
                if (found < 0 || j == selected_)
                    found = j;
                ++count;
            }
        return found;
    }
    void select(int index)
    {
        selected_ = index;
        selectedId_ = index < 0 ? "" : row(index).id;
        if (index >= 0)
        {
            const auto& all = items();
            const auto found = std::ranges::find_if(
                all, [&](int n) { return list_ ? n == index : row(n).target == row(index).target; });
            if (found != all.end())
                page_ = static_cast<int>(found - all.begin()) / kRows;
        }
    }
    void rebuild()
    {
        visible_.clear();
        grid_.clear();
        int selected = -1;
        for (unsigned i = 0; i < rows_.size(); ++i)
        {
            const auto& r = rows_[i];
            if ((! target_.empty() && target_ != r.target) ||
                (filter() >= 0 && filter() != r.source && ! (filter() == 0 && r.via >= 0)))
                continue;
            const int n = static_cast<int>(i);
            if (r.source >= 0)
                visible_.push_back(n);
            if (std::ranges::none_of(grid_, [&](int j) { return row(j).target == r.target; }))
                grid_.push_back(n);
            if (r.id == selectedId_ && (! list_ || r.source >= 0))
                selected = n;
        }
        if (selected == -1 && ! items().empty())
            selected = items().front();
        select(selected);
        page_ = std::clamp(page_, 0, pages() - 1);
    }

public:
    MatrixPanel()
    {
        specs_[0].label = "DEPTH";
        specs_[0].kind = ColumnSpec::Kind::Integer;
        specs_[0].bipolar = true;
        specs_[1].label = "MOD SRC";
        specs_[1].kind = ColumnSpec::Kind::Bool;
        specs_[2].label = "MOD AMT";
        specs_[2].kind = ColumnSpec::Kind::Integer;
        specs_[2].maxValue = 100;
    }
    bool active() const { return active_; }
    bool liveList() const { return active_ && list_ && ! visible_.empty(); }
    void close() { active_ = false; }
    int openClip() const { return openClip_; }
    void show(ScreenHost& host)
    {
        active_ = true;
        openClip_ = -1;
        host.state().quickSource = 0;
    }
    void refresh(ScreenHost& host, bool clips)
    {
        view_ = host.viewAs<MatrixView>("mod.matrix");
        if (! view_)
            active_ = false;
        if (! active_)
            return;
        clips_ = clips;
        const int scope = host.state().trackScope();
        if (scope_ != scope)
        {
            scope_ = scope;
            pendingSource_ = -1;
            source_ = -1;
            target_.clear();
            selectedId_.clear();
        }
        peek_ = host.state().quickSource - 1;
        rows_ = view_->rows();
        if (pendingSource_ >= 0 && ! host.popupOpen())
        {
            // Only a confirmed draft has a matching link. Cancel preserves the prior selection.
            for (const auto& r : rows_)
                if (r.target == pendingTarget_ && r.source == pendingSource_)
                {
                    selectedId_ = r.id;
                    break;
                }
            pendingSource_ = -1;
        }
        rebuild();
        if (selected_ >= 0)
        {
            specs_[0].minValue = static_cast<float>(row(selected_).low);
            specs_[0].maxValue = static_cast<float>(row(selected_).high);
            specs_[0].bipolar = row(selected_).low < 0;
        }
        host.bindStrip(&strip_);
    }
    const ColumnSpec* spec(std::string_view key) const
    {
        for (unsigned i = 0; i < specs_.size(); ++i)
            if (key == strip_.columns[i])
                return &specs_[i];
        return nullptr;
    }
    void column(int n, ParamColumnModel& c) const
    {
        if (selected_ < 0 || n < 0 || n > 2)
        {
            c.spec = nullptr;
            return;
        }
        const auto& r = row(selected_);
        if (r.readOnly || r.source < 0 || (n >= 1 && ! r.canScale) || (n == 2 && r.via < 0))
        {
            c.spec = nullptr;
            return;
        }
        auto& label = text_[static_cast<unsigned>(n)];
        if (n == 0)
        {
            label.set(r.label);
            c.value = static_cast<float>(r.amount);
        }
        else if (n == 1)
        {
            label.set(r.via < 0 ? "OFF" : "AT");
            c.value = r.via < 0 ? 0 : 1;
        }
        else
        {
            label.format("%d%%", r.via);
            c.value = static_cast<float>(r.via);
        }
        c.valueText = label.view();
    }
    bool turn(int n, int delta)
    {
        if (selected_ < 0)
            return true;
        const auto& r = row(selected_);
        if (n == 0)
            view_->edit(r.id, MatrixView::Depth, r.amount + delta);
        else if (n == 1 && (delta > 0) == (r.via < 0))
            view_->edit(r.id, MatrixView::Via);
        else if (n == 2 && r.via >= 0)
            view_->edit(r.id, MatrixView::ViaAmount, r.via + delta);
        return true;
    }
    void build(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        FixedText<120> label;
        const auto button = [&](RectF r, std::string_view text, bool on = false, bool disabled = false)
        { Button::draw(dl, ctx, r, {text, ButtonStyle::Plain, disabled, on, false}); };
        const auto valueStyle = [&](std::string_view text, float width)
        {
            return text.ends_with('%')
                       ? fitStyle(ctx.measure, {TextStyleId::Value, TextStyleId::ValueS, TextStyleId::Label}, text,
                                  width)
                       : TextStyleId::Label;
        };
        const auto caption = [&](float x, float y, std::string_view s, auto colour, float width)
        { dl.text(x, CapMid{y}, Align::Left, TextStyleId::Label, colour, s, 0, {x, x + width}); };
        const auto colour = [&](int s) { return s == 0 ? p.accent : s == 1 ? p.mod : p.text1; };
        const auto* selected = selected_ >= 0 ? &row(selected_) : nullptr;
        button(kBack, clips_ ? "CLIPS" : "MOTION");
        dl.fill(kMatrix, p.accent, 4);
        dl.text(229, CapMid{180}, Align::Centre, TextStyleId::Label, p.onAccent, "MATRIX");
        button(kGrid, "GRID", ! list_);
        button(kList, "LIST", list_);
        button(kSources, filter() < 0 ? "ALL SOURCES" : kMatrixNames[static_cast<unsigned>(filter())], filter() >= 0);
        button(kTargets, target_.empty() ? "ALL TARGETS" : "ONE TARGET", ! target_.empty());
        button(kUndo, "UNDO");
        if (pages() > 1)
        {
            button(kPrev, "<", false, page_ == 0);
            button(kNext, ">", false, page_ + 1 >= pages());
            label.format("%d / %d", page_ + 1, pages());
        }
        else
            label.format("%d LINK%s", static_cast<int>(visible_.size()), visible_.size() == 1 ? "" : "S");
        dl.text(1145, CapMid{180}, Align::Centre, TextStyleId::Label, p.text2, label.view());
        dl.fill({16, 217, 1248, 337}, p.surface1, 4);
        if (! list_)
        {
            caption(36, 242, "DESTINATION", p.text2, 305);
            for (unsigned s = 0; s < kMatrixNames.size(); ++s)
            {
                const float x = left + col * static_cast<float>(s);
                const bool axis = selected && selected->source == static_cast<int>(s);
                if (axis || filter() == static_cast<int>(s))
                    dl.fill({x + 17, 261, col - 34, 4}, colour(static_cast<int>(s)));
                dl.text(x + col / 2, CapMid{242}, Align::Centre, TextStyleId::Label,
                        axis ? colour(static_cast<int>(s)) : p.text2, kMatrixNames[s]);
            }
        }
        else
        {
            caption(36, 242, "SOURCE", p.text2, 128);
            caption(184, 242, "DESTINATION", p.text2, 321);
            caption(571, 242, "DEPTH / ID", p.text2, 160);
            caption(747, 242, "MOD SRC / MODE", p.text2, 155);
            caption(928, 242, "NOW", p.text2, 138);
            caption(1110, 242, "STATE", p.text2, 135);
        }
        if (items().empty())
        {
            const bool empty = rows_.empty();
            dl.text(640, CapMid{372}, Align::Centre, TextStyleId::Title, p.text1,
                    empty ? "NO LINKS ON THIS TRACK" : "NO MATCHING LINKS");
            dl.text(640, CapMid{418}, Align::Centre, TextStyleId::Label, p.text2,
                    empty ? "Hold SHIFT, tap AT or LFO, then turn a knob on a parameter page."
                          : "Choose another source or clear the filter.");
        }
        for (int line = 0; line < kRows; ++line)
        {
            const int n = page_ * kRows + line;
            if (n >= static_cast<int>(items().size()))
                break;
            const int i = items()[static_cast<unsigned>(n)];
            const auto& r = row(i);
            const float y = top + static_cast<float>(line) * height;
            const bool active = selected && (list_ ? i == selected_ : r.target == selected->target);
            dl.fill({16, y, 1248, height - 2}, active ? p.surface3 : p.surface2);
            if (active)
                dl.fill({16, y, 5, height - 2}, colour(selected->source));
            const float x = list_ ? 184 : 36;
            caption(x, y + 28, r.name, active ? p.text1 : p.text2, 165);
            dl.text(x + 173, CapMid{y + 28}, Align::Left, TextStyleId::Caption, p.text2, r.device, 0,
                    {x + 173, x + 273});
            if (r.locks)
            {
                const float lock = list_ ? 477 : 312;
                dl.stroke({lock, y + 17, 13, 11}, p.warn, 2, 5);
                dl.fill({lock - 3, y + 23, 19, 14}, p.warn, 2);
                label.format("%d", r.locks);
                caption(lock + 23, y + 28, label.view(), p.warn, 44);
            }
            if (list_)
            {
                const auto readout = [&](float leftX, std::string_view text, auto ink, float width)
                {
                    dl.text(leftX, CapMid{y + 28}, Align::Left, valueStyle(text, width), ink, text, 0,
                            {leftX, leftX + width});
                };
                caption(36, y + 28, kMatrixNames[static_cast<unsigned>(r.source)], colour(r.source), 130);
                readout(571, r.label, p.text1, 158);
                if (r.via >= 0)
                    label.format("AT %d%%", r.via);
                else
                    label.set(r.detail);
                readout(747, label.view(), r.via >= 0 ? p.text1 : p.text2, 164);
                readout(928, r.now, p.text1, 163);
                caption(1110, y + 28,
                        ! r.available ? "OFFLINE"
                        : r.muted     ? "MUTED"
                        : r.bypassed  ? "BYPASS"
                                      : "ON",
                        r.muted ? p.warn : p.text2, 130);
                continue;
            }
            for (int s = 0; s < static_cast<int>(kMatrixNames.size()); ++s)
            {
                int count = 0;
                const int j = cell(i, s, count);
                const float x0 = left + col * static_cast<float>(s);
                const RectF box{x0 + 1, y, col - 3, height - 2};
                const bool chosen = j >= 0 && j == selected_;
                dl.fill(box, chosen ? p.surface3 : p.bg, 2);
                if (j < 0)
                    continue;
                const auto& link = row(j);
                const auto ink = link.muted || link.bypassed || ! link.available ? p.text3 : colour(s);
                if (chosen)
                    dl.stroke(box, ink, 3, 2);
                if (count > 1)
                    label.format("%d LINKS", count);
                else
                    label.set(link.label);
                const char* sub = ! link.available ? "OFFLINE"
                                  : link.muted     ? "MUTED"
                                  : link.bypassed  ? "BYPASS"
                                  : link.via >= 0  ? "AT"
                                                   : "";
                dl.text(x0 + col / 2, CapMid{y + (*sub ? 18.f : 28.f)}, Align::Centre,
                        valueStyle(label.view(), box.w - 12), ink, label.view());
                if (*sub)
                    dl.text(x0 + col / 2, CapMid{y + 42}, Align::Centre, TextStyleId::Caption, p.text2, sub);
            }
        }
        if (! selected)
            return;
        const auto& r = *selected;
        label.format("%s  /  %s", r.source < 0 ? "CLIP" : kMatrixNames[static_cast<unsigned>(r.source)],
                     r.path.c_str());
        caption(28, 600, label.view(), p.text1, 696);
        if (r.canScale)
            button({747, 568, 198, 64}, r.via < 0 ? "OFF" : "AT", r.via >= 0);
        button(kMute, r.muted ? "UNMUTE" : "MUTE", r.muted, r.readOnly || r.source < 0);
        button(kDetails, "DETAILS");
    }

    bool handle(const hal::ControlEvent& e, ScreenHost& host)
    {
        using Kind = hal::ControlEvent::Kind;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (! visible_.empty())
            {
                const int current = static_cast<int>(std::ranges::find(visible_, selected_) - visible_.begin());
                select(visible_[static_cast<unsigned>(
                    std::clamp(current + e.value, 0, static_cast<int>(visible_.size()) - 1))]);
            }
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (selected_ >= 0)
                view_->edit(selectedId_, MatrixView::Details);
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        if (e.value != touch::kDown)
            return true;
        const float x = touch::x(e), y = touch::y(e);
        if (contains(kBack, x, y))
        {
            active_ = false;
            host.state().quickSource = 0;
        }
        else if (contains(kGrid, x, y) || contains(kList, x, y))
            list_ = contains(kList, x, y);
        else if (contains(kUndo, x, y))
            view_->edit({}, MatrixView::Undo);
        else if (contains(kTargets, x, y))
        {
            if (! target_.empty())
                target_.clear();
            else if (selected_ >= 0)
                target_ = row(selected_).target;
        }
        else if (contains(kSources, x, y) || (! list_ && x >= left && x < 1264 && y >= 217 && y < top))
        {
            const int s = contains(kSources, x, y) ? (filter() + 2) % (static_cast<int>(kMatrixNames.size()) + 1) - 1
                                                   : static_cast<int>((x - left) / col);
            source_ = filter() == s ? -1 : s;
            host.state().quickSource = 0;
        }
        else if (pages() > 1 && (contains(kPrev, x, y) || contains(kNext, x, y)))
        {
            page_ = std::clamp(page_ + (contains(kPrev, x, y) ? -1 : 1), 0, pages() - 1);
            select(items()[static_cast<unsigned>(page_ * kRows)]);
        }
        else if (y >= top && y < top + kRows * height)
        {
            const int n = page_ * kRows + static_cast<int>((y - top) / height);
            if (n >= static_cast<int>(items().size()))
                return true;
            const int i = items()[static_cast<unsigned>(n)];
            const auto& r = row(i);
            if (r.clip >= 0 && x >= (list_ ? 464.f : 297.f) && x < (list_ ? 553.f : left))
            {
                openClip_ = r.clip;
                active_ = false;
                host.state().quickSource = 0;
            }
            else if (list_)
                select(i);
            else if (x < left)
            {
                if (r.source < 0)
                    select(i);
                else
                {
                    target_ = r.target;
                    list_ = true;
                    select(i);
                }
            }
            else if (x < 1264)
            {
                const int s = static_cast<int>((x - left) / col);
                int count = 0;
                const int j = cell(i, s, count);
                if (j >= 0)
                {
                    if (count > 1)
                    {
                        target_ = r.target;
                        source_ = s;
                        host.state().quickSource = 0;
                        list_ = true;
                    }
                    select(j);
                }
                else if ((filter() < 0 || filter() == s) && (r.eligible & (1u << s)))
                {
                    pendingSource_ = s;
                    pendingTarget_ = r.target;
                    view_->edit(r.id, MatrixView::Add, s);
                }
            }
        }
        else if (selected_ >= 0)
        {
            if (contains(kMute, x, y))
                view_->edit(selectedId_, MatrixView::Mute);
            else if (contains(kDetails, x, y))
                view_->edit(selectedId_, MatrixView::Details);
            else if (contains({747, 568, 198, 64}, x, y) && row(selected_).canScale)
                view_->edit(selectedId_, MatrixView::Via);
        }
        return true;
    }
};
} // namespace gui::screens
