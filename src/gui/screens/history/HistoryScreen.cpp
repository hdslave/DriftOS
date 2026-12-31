// UNDO / REDO, on SHIFT + the UTILITY key (HistoryView.h): one row for each step, the newest first, with what it
// changed, where, and the value before and after. The line NOW stands between the steps that were undone (above it,
// dimmed) and those UNDO takes back (below it). The selector or a tap picks a step; its push, a second tap or the key
// in the title row undoes or redoes everything from NOW up to and including it. SHIFT + BACK and SHIFT + HOME go one
// step at a time here as everywhere, and the list follows. SHIFT + turn = a screenful on, stopping at NOW.
#include "gui/core/FastScroll.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/ScreenSpec.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/history/HistoryView.h"
#include "gui/theme/CloudPop.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/FileListTouch.h"
#include "gui/widgets/ListRow.h"
#include "gui/widgets/Scrollbar.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string_view>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
using Kind = hal::ControlEvent::Kind;

constexpr RectF kTitle {16, 152, 1248, 48};
constexpr float kRowH = 48;
constexpr int kRows = 9;
constexpr RectF kList {16, 200, 1240, kRowH * kRows};
RectF keyRect(const tk::Palette& p) // CLOUD POP: inside the glass of the title
{
    return p.cloudPop ? RectF {992, 156, 256, 36} : RectF {1000, 155, 256, 42};
}
constexpr RectF rowRect(int place, int total)
{
    const float width = total > kRows ? kTitle.w - 16 : kTitle.w;
    return {kList.x, kList.y + static_cast<float>(place) * kRowH, width, kRowH};
}
constexpr float kCountX = 64, kNameX = 88, kPlaceX = 424, kChangeX = 908, kRight = 1232; // the count: its right edge

class HistoryBody final : public Widget
{
public:
    explicit HistoryBody(const BodyArgs& a) : host_(a.host) {}
    RectF bounds() const noexcept override { return {16, 152, 1248, 480}; }

    bool dirty(double) const override
    {
        const auto* v = view();
        return v != nullptr && v->changes != drawn_;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const auto* v = view();
        drawn_ = v != nullptr ? v->changes : 0;
        const auto fill = p.classic && ! p.driftos ? p.accentWeak : p.surface2; // the band of UTILITY's lists
        const int n = count(), rows = rowCount(), first = shownFirst();
        if (p.cloudPop)
        {
            theme::cloud::Panels glass;
            glass.add(theme::cloud::utilityTitle, 16);
            for (int i = 0; i < std::min(rows, kRows); ++i)
                if (first + i != undone())
                    glass.add(theme::cloud::listFace(rowRect(i, rows)), 14);
            if (n == 0)
                glass.add({192, kList.y + kList.h / 2 - 52, 896, 104}, 20);
            glass.draw(dl, p.onAccent);
        }
        else
        {
            dl.fill(kTitle, fill, p.classic ? 1 : tk::radiusM);
            dl.fill({kTitle.x, kTitle.bottom() - 8, kTitle.w, 8}, fill);
            draw::hline(dl, kTitle.x, kTitle.right(), kTitle.bottom(), p.border);
        }
        dl.text(kTitle.x + 24, CapMid {p.cloudPop ? 174.0f : 176.0f}, Align::Left,
                p.cloudPop ? TextStyleId::Title : TextStyleId::Value, p.text1, "UNDO / REDO");
        if (v == nullptr || v->steps.empty())
        {
            const float mid = kList.y + kList.h / 2;
            dl.text(640, CapMid {mid - 14}, Align::Centre, TextStyleId::Title, p.text2, "NOTHING TO UNDO");
            dl.text(640, CapMid {mid + 16}, Align::Centre, TextStyleId::Body, p.text3,
                    "Your last 16 edits are listed here until another project is opened");
            return;
        }
        for (int i = first; i < std::min(rows, first + kRows); ++i)
            if (i == undone())
                now(dl, ctx, rowRect(i - first, rows));
            else
                row(dl, ctx, *v, i < undone() ? i : i - 1, i, rowRect(i - first, rows));
        Scrollbar::draw(dl, ctx, {p.cloudPop ? kTitle.right() - 4 : 1256, kList.y + 4, 4, kList.h - 8},
                        {static_cast<float>(rows), static_cast<float>(kRows), static_cast<float>(first)});
        FixedText<24> name;
        const int steps = stepsTo(shownFocus()), many = steps < 0 ? -steps : steps;
        if (v->recording)
            name.set("RECORDING");
        else
            name.format("%s %d STEP%s", steps < 0 ? "UNDO" : "REDO", many, many == 1 ? "" : "S");
        Button::draw(dl, ctx, keyRect(p), {name.view(), ButtonStyle::Primary, v->recording});
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        const auto* v = view();
        if (v == nullptr)
            return false;
        const int n = count();
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            settle(*v);
            if (n > 0)
                focus_ = host_->state().shift
                             ? fastScroll(focus_, e.value, 0, n, kRows, [](int) { return true; },
                                          [now = undone()](int i) { return i == now; })
                             : std::clamp(focus_ + e.value, 0, n - 1);
            first_ = std::clamp(first_, std::max(0, rowOf(focus_) - kRows + 1), rowOf(focus_));
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            go(*v, shownFocus());
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        if (e.value == touch::kDown)
        {
            settle(*v);
            if (n > 0 && contains(keyRect(ctx.palette), touch::x(e), touch::y(e)))
            {
                go(*v, focus_);
                return true;
            }
        }
        else if (following()) // the list changed under the finger: what it holds is not what it touched
        {
            touch_.cancel();
            return true;
        }
        return touch_.handle(e, kList, kRowH, kRows, rowCount(), first_, [&](int i) {
            if (n == 0 || i == undone())
                return;
            const int step = i < undone() ? i : i - 1;
            step == focus_ ? go(*v, step) : void(focus_ = step);
        });
    }

private:
    const HistoryView* view() const { return host_ != nullptr ? host_->viewAs<HistoryView>(kHistoryView) : nullptr; }
    int count() const
    {
        const auto* v = view();
        return v != nullptr ? static_cast<int>(v->steps.size()) : 0;
    }
    int undone() const
    {
        const auto* v = view();
        return v != nullptr ? v->undone : 0;
    }
    int rowCount() const { return count() > 0 ? count() + 1 : 0; } // NOW is a row too
    int rowOf(int step) const { return step < undone() ? step : step + 1; }
    int stepsTo(int step) const { return step < undone() ? undone() - step : undone() - step - 1; }

    // Until the page is used, and after every change from elsewhere, the next step UNDO takes back is picked (with
    // none left the next one REDO brings back) and NOW is in view.
    bool following() const
    {
        const auto* v = view();
        return v != nullptr && v->changes != settled_;
    }
    int shownFocus() const { return std::clamp(following() ? undone() : focus_, 0, std::max(0, count() - 1)); }
    int shownFirst() const
    {
        const int first = std::clamp(first_, 0, std::max(0, rowCount() - kRows));
        return following() ? std::min(undone(), std::max(first, rowOf(shownFocus()) - kRows + 1)) : first;
    }
    void settle(const HistoryView& v)
    {
        const int focus = shownFocus(), first = shownFirst();
        focus_ = focus;
        first_ = first;
        settled_ = v.changes;
    }

    void go(const HistoryView& v, int step)
    {
        if (v.steps.empty() || v.recording || v.changes != drawn_) // only what the player has seen
            return;
        settle(v);
        focus_ = step;
        host_->command({kHistoryGo, stepsTo(step)});
        if (const auto* after = view())
            settled_ = after->changes; // the picked step stays picked: pushed again, it comes back
        // That step and NOW in view, or NOW alone where a step may not run and the way between them is too long.
        const auto [top, bottom] = std::minmax({rowOf(focus_), undone()});
        const bool both = bottom - top < kRows;
        first_ = std::clamp(first_, std::max(0, (both ? bottom : undone()) - kRows + 1), both ? top : undone());
    }

    void now(DrawList& dl, const UiContext& ctx, RectF r) const
    {
        const auto& p = ctx.palette;
        const float mid = r.y + r.h / 2;
        dl.text(r.x + 24, CapMid {mid}, Align::Left, TextStyleId::Label, p.accent, "NOW");
        dl.fill({kNameX, mid - 1, r.right() - 24 - kNameX, 2}, p.accent);
    }
    void row(DrawList& dl, const UiContext& ctx, const HistoryView& v, int step, int i, RectF r) const
    {
        const auto& p = ctx.palette;
        const auto& s = v.steps[static_cast<std::size_t>(step)];
        const bool focused = step == shownFocus(), gone = step < undone();
        if (! p.cloudPop)
            r.w = kList.w;
        ListRowModel m;
        m.glassBacking = p.cloudPop;
        m.zebra = i;
        m.focused = focused;
        ListRow::draw(dl, ctx, r, m);
        const float mid = r.y + r.h / 2;
        FixedText<8> steps;
        steps.format("%+d", stepsTo(step));
        dl.text(kCountX, CapMid {mid}, Align::Right, TextStyleId::Body, p.text3, steps.view());
        const auto style = ListRow::labelStyle(ctx, focused);
        TrackTile::drawName(dl, ctx, kNameX, mid, kPlaceX - 16 - kNameX, style, gone ? p.text3 : p.text1, s.name);
        const auto quiet = gone ? p.text3 : p.text2;
        TrackTile::drawName(dl, ctx, kPlaceX, mid, kChangeX - 16 - kPlaceX, TextStyleId::Body, quiet, s.place);
        ListRow::drawValue(dl, ctx, kChangeX, kRight, mid, TextStyleId::BodyStrong, gone ? p.text3 : p.text1, s.change,
                           false);
    }

    ScreenHost* host_;
    FileListTouch touch_;
    int focus_ = 0, first_ = 0;                    // a step, and the row at the top (NOW is a row, no step)
    std::uint64_t settled_ = ~std::uint64_t {0}; // HistoryView::changes these two were chosen for
    mutable std::uint64_t drawn_ = ~std::uint64_t {0};
};

std::unique_ptr<Widget> makeHistory(const ScreenSpec&, const BodyArgs& a) { return std::make_unique<HistoryBody>(a); }
} // namespace

void registerHistory(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("History", &makeHistory);
    screens.add(ScreenSpec {.id = kHistoryScreen,
                            .title = "UNDO / REDO",
                            .parent = "utility",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "History",
                            .strip = {"UNDO / REDO", {}}});
}
} // namespace gui::screens
