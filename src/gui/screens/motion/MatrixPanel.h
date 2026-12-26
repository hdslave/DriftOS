// Automation's Matrix tab. Rows are individual links in List and unique destinations in Grid.
#pragma once

#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/motion/MatrixView.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace gui::screens
{
class MatrixPanel
{
    static constexpr int kRows = 5;
    // Whole pixels on the 800 x 480 screen, including the one-pixel gutters between cells.
    static constexpr float gap = touch::kToCanvas, col = 93 * gap, left = 1264 - kMatrixNames.size() * col,
                           top = 168 * gap, height = 36 * gap;
    static constexpr float kInset = 32, kDestination = 200, kLockWidth = 72, kGridLock = left - kLockWidth,
                           kListLock = 480;
    static constexpr float kDepth = 640, kControl = 816, kLive = 1000, kState = 1176;
    static constexpr RectF kBack{16, 152, 136, 56}, kMatrix{160, 152, 136, 56}, kGrid{312, 152, 104, 56},
        kList{424, 152, 104, 56}, kSources{544, 152, 176, 56}, kTargets{728, 152, 176, 56}, kUndo{920, 152, 96, 56},
        kPrev{1024, 152, 64, 56}, kNext{1200, 152, 64, 56}, kScale{768, 568, 160, 64}, kMute{936, 568, 160, 64},
        kDetails{1104, 568, 160, 64};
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
            if (const int at = place(index); at < static_cast<int>(items().size()))
                page_ = at / kRows;
    }
    // Where the open tab shows a link: its own line in List, its destination's in Grid.
    int place(int index) const
    {
        const auto& all = items();
        return static_cast<int>(
            std::ranges::find_if(all, [&](int n)
                                 { return list_ ? n == index : row(n).target == row(index).target; }) -
            all.begin());
    }
    // The selector goes link by link, SHIFT a page of the open tab for each detent. Both stop at the ends.
    void turnSelection(int detents, bool shift)
    {
        if (selected_ < 0)
            return;
        if (shift)
        {
            // By the tab's lines: the links are in the order of their sources, so the last one can be on any line.
            const auto& all = items();
            const int at = place(selected_);
            const int to = std::clamp(at + detents * kRows, 0, static_cast<int>(all.size()) - 1);
            if (to != at || detents < 0)
                select(all[static_cast<unsigned>(to)]);
            return;
        }
        if (visible_.empty())
            return;
        // A destination that has only a clip is no link: the turn goes on to the link beside it.
        const auto next = std::ranges::lower_bound(visible_, selected_);
        int to = static_cast<int>(next - visible_.begin()) + detents;
        if (detents > 0 && (next == visible_.end() || *next != selected_))
            --to;
        if (to < 0)
            select(std::min(selected_, visible_.front()));
        else if (to >= static_cast<int>(visible_.size()))
            select(std::max(selected_, visible_.back()));
        else
            select(visible_[static_cast<unsigned>(to)]);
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
        specs_[0].label = "MOD DEPTH";
        specs_[0].kind = ColumnSpec::Kind::Integer;
        specs_[0].bipolar = true;
        specs_[1].label = "DEPTH CTRL";
        specs_[1].kind = ColumnSpec::Kind::Bool;
        specs_[2].label = "AT AMT";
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
        const auto name = [&](float x, float y, std::string_view text, auto ink, float width, TextStyleId style)
        { TrackTile::drawName(dl, ctx, x, y + capMidAboveCentre(style), width, style, ink, text); };
        const auto heading = [&](float x, std::string_view text, Align align = Align::Centre)
        { dl.text(x, CapMid{243}, align, TextStyleId::Label, p.text2, text); };
        const auto colour = [&](int s) { return s == 0 ? p.accent : s == 1 ? p.mod : p.text1; };
        const auto* selected = selected_ >= 0 ? &row(selected_) : nullptr;
        button(kBack, clips_ ? "CLIPS" : "MOTION");
        dl.fill(kMatrix, p.accent, 4);
        dl.text(228, CapMid{180}, Align::Centre, controlLabelStyle(ctx, "MATRIX", kMatrix.w), p.onAccent, "MATRIX");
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
        dl.text(1144, CapMid{180}, Align::Centre, TextStyleId::Label, p.text2, label.view());
        dl.fill({16, 216, 1248, top + kRows * height - 216}, p.surface1, 4);
        if (! list_)
        {
            heading(kInset, "DESTINATION", Align::Left);
            for (unsigned s = 0; s < kMatrixNames.size(); ++s)
            {
                const float x = left + col * static_cast<float>(s);
                const bool axis = selected && selected->source == static_cast<int>(s);
                if (axis || filter() == static_cast<int>(s))
                    dl.fill({x + 16, top - 5 * gap, col - 32, 2 * gap}, colour(static_cast<int>(s)));
                dl.text(x + col / 2, CapMid{243}, Align::Centre, TextStyleId::Label,
                        axis ? colour(static_cast<int>(s)) : p.text2, kMatrixNames[s]);
            }
        }
        else
        {
            heading(kInset, "SOURCE", Align::Left);
            heading(kDestination, "DESTINATION", Align::Left);
            heading(kDepth, "MOD DEPTH");
            heading(kControl, "DEPTH CTRL");
            heading(kLive, "LIVE VALUE");
            heading(kState, "STATE");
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
            const float mid = y + (height - gap) / 2;
            dl.fill({16, y, 1248, height - gap}, active ? p.surface3 : p.surface2);
            if (active)
                dl.fill({16, y, 3 * gap, height - gap}, colour(selected->source));
            const float x = list_ ? kDestination : kInset;
            const float lockArea = list_ ? kListLock : kGridLock;
            const float device = lockArea - 120;
            const float end = lockArea + (r.locks ? 0 : kLockWidth) - 8;
            const bool stack = ctx.measure && (ctx.measure(TextStyleId::BodyStrong, r.name) > device - x - 12 ||
                                               ctx.measure(TextStyleId::Caption, r.device) > end - device);
            name(x, stack ? mid - 11 : mid, r.name, p.text1, stack ? end - x : device - x - 12,
                 TextStyleId::BodyStrong);
            name(stack ? x : device, stack ? mid + 12 : mid, r.device, p.text2, end - (stack ? x : device),
                 TextStyleId::Caption);
            if (r.locks)
            {
                const float lock = lockArea + 12;
                dl.stroke({lock, mid - 11, 13, 11}, p.warn, 2, 5);
                dl.fill({lock - 3, mid - 5, 19, 14}, p.warn, 2);
                label.format("%d", r.locks);
                dl.text(lock + 23, CapMid{mid}, Align::Left, TextStyleId::Label, p.warn, label.view());
            }
            if (list_)
            {
                const auto source = kMatrixNames[static_cast<unsigned>(r.source)];
                if (r.readOnly)
                {
                    // Controller numbers and strip banks describe the source, not a modulation depth.
                    label.format("%s  %s", source, r.label.c_str());
                    name(kInset, mid - 11, label.view(), colour(r.source), 152, TextStyleId::Label);
                    name(kInset, mid + 11, r.detail, p.text2, 152, TextStyleId::Caption);
                }
                else
                {
                    dl.text(kInset, CapMid{mid}, Align::Left, TextStyleId::BodyStrong, colour(r.source), source);
                    dl.text(kDepth, CapMid{mid}, Align::Centre, valueStyle(r.label, 152), p.text1, r.label);
                }
                if (r.via >= 0)
                {
                    label.format("AT %d%%", r.via);
                    dl.text(kControl, CapMid{mid}, Align::Centre, valueStyle(label.view(), 160), p.text1, label.view());
                }
                char live[96];
                const auto value =
                    TrackTile::middleTruncate(r.now, 160, TextStyleId::Body, ctx.measure, live, sizeof live);
                dl.text(kLive, CapMid{mid}, Align::Centre, TextStyleId::Body, p.text1, value);
                dl.text(kState, CapMid{mid}, Align::Centre, TextStyleId::Label, r.muted ? p.warn : p.text2,
                        ! r.available ? "OFFLINE"
                        : r.muted     ? "MUTED"
                        : r.bypassed  ? "BYPASS"
                                      : "ON");
                continue;
            }
            for (int s = 0; s < static_cast<int>(kMatrixNames.size()); ++s)
            {
                int count = 0;
                const int j = cell(i, s, count);
                const float x0 = left + col * static_cast<float>(s);
                const RectF box{x0 + gap, y, col - gap, height - gap};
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
                dl.text(x0 + col / 2, CapMid{mid - (*sub ? 9.f : 0.f)}, Align::Centre,
                        valueStyle(label.view(), box.w - 12), ink, label.view());
                if (*sub)
                    dl.text(x0 + col / 2, CapMid{mid + 15}, Align::Centre, TextStyleId::Caption, p.text2, sub);
            }
        }
        if (! selected)
            return;
        const auto& r = *selected;
        label.format("%s  /  %s", r.source < 0 ? "CLIP" : kMatrixNames[static_cast<unsigned>(r.source)],
                     r.path.c_str());
        name(kInset, 600, label.view(), p.text1, kScale.x - kInset - 16, TextStyleId::Body);
        if (r.canScale)
            button(kScale, r.via < 0 ? "OFF" : "AT", r.via >= 0);
        button(kMute, r.muted ? "UNMUTE" : "MUTE", r.muted, r.readOnly || r.source < 0);
        button(kDetails, "DETAILS");
    }

    bool handle(const hal::ControlEvent& e, ScreenHost& host)
    {
        using Kind = hal::ControlEvent::Kind;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            turnSelection(e.value, host.state().shift);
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
        else if (contains(kSources, x, y) || (! list_ && x >= left && x < 1264 && y >= 216 && y < top))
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
            const float lockArea = list_ ? kListLock : kGridLock;
            if (r.clip >= 0 && x >= lockArea && x < lockArea + kLockWidth)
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
            else if (contains(kScale, x, y) && row(selected_).canScale)
                view_->edit(selectedId_, MatrixView::Via);
        }
        return true;
    }
};
} // namespace gui::screens
