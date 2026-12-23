// SLICE's two ways to make new cuts (setslice/Commands.md):
//   slice.grid  GRID SLICE: big cells, one tap each. WHOLE SAMPLE, 2 … 64 equal slices, or every cut to a zero crossing. It
//               asks first when moved cuts, pad colors or slice sounds would be lost, and names them.
//   slice.auto  AUTO SLICE: the cuts at the hits, shown on the waveform as SENSITIVITY changes; APPLY makes them.
#include "gui/popups/Popups.h"

#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/setslice/SlicePages.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/GridPopup.h"
#include "gui/widgets/WaveNav.h"
#include "gui/widgets/WaveTouch.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace gui::popups
{
namespace
{
namespace tk = ::gui::tokens;
namespace slice = screens::slice;
using Kind = hal::ControlEvent::Kind;

// "3 moved cuts, 1 pad color and 4 slice sounds": what GRID SLICE would replace; empty when there is nothing.
std::string sliceLosses(const screens::SliceView& v)
{
    const std::pair<int, const char*> kinds[] {{std::popcount(v.edited >> 1u), "moved cut"}, // GRID keeps the first cut
                                               {std::popcount(v.colourOverrides), "pad color"},
                                               {std::popcount(v.sounds), "slice sound"}};
    std::vector<std::string> parts;
    for (const auto& [n, name] : kinds)
        if (n > 0)
            parts.push_back(std::to_string(n) + " " + name + (n == 1 ? "" : "s"));
    std::string text;
    for (std::size_t i = 0; i < parts.size(); ++i)
        text += (i == 0 ? "" : i + 1 == parts.size() ? " and " : ", ") + parts[i];
    return text;
}

constexpr int kToZero = 0; // the cell that makes no grid
constexpr std::array<int, 8> kCells {1, 2, 4, 8, 16, 32, 64, kToZero}; // lint-ok: GRID SLICE's counts (SLC-001)

void drawGridCell(DrawList& dl, const GridCell& c)
{
    const auto& p = *c.palette;
    if (! c.focused && ! c.current) // some themes give the cells the panel's own color
        dl.stroke(c.cell, p.border, 1.5f, tk::radiusM);
    const int count = kCells[static_cast<std::size_t>(c.item)];
    const float cx = c.cell.x + c.cell.w / 2, cy = c.cell.y + c.cell.h / 2;
    const auto lines = [&](std::string_view a, std::string_view b) {
        dl.text(cx, CapMid {cy - 14}, Align::Centre, TextStyleId::ValueS, c.ink, a);
        dl.text(cx, CapMid {cy + 16}, Align::Centre, TextStyleId::ValueS, c.ink, b);
    };
    if (count == kToZero)
        lines("SNAP CUTS", "TO ZERO");
    else if (count == 1)
        lines("WHOLE", "SAMPLE");
    else
    {
        slice::ShortText text;
        text.format("%d", count);
        dl.text(cx, CapMid {cy - 14}, Align::Centre, TextStyleId::ValueL, c.ink, text.view());
        dl.text(cx, CapMid {cy + 28}, Align::Centre, TextStyleId::Body, p.text2, "equal slices");
    }
    if (c.slotOnPage > 0)
        return;
    static constexpr std::string_view kUnder[] {"A new grid replaces the cuts. Slice steps follow their audio to the new slices.",
                                                "SNAP CUTS TO ZERO keeps the cuts and moves each to the nearest zero crossing.",
                                                "Tap one, or turn and push the selector. BACK leaves the cuts as they are."};
    float y = c.popup.y + 472;
    for (const auto line : kUnder)
    {
        dl.text(c.popup.x + 24, CapMid {y}, Align::Left, TextStyleId::Title, p.text2, line);
        y += 40;
    }
}

std::unique_ptr<PopupWidget> makeSliceGrid(const PopupSpec& s, ScreenHost& h)
{
    GridRequest req;
    req.title = s.title;
    req.hint = " "; // said under the cells, large enough to read
    req.drawCell = &drawGridCell;
    const auto* v = h.viewAs<screens::SliceView>("slices");
    const int now = v != nullptr ? static_cast<int>(v->starts.size()) : 0;
    // No cut was moved; WHOLE SAMPLE also begins where the sample does.
    const bool grid = v != nullptr && v->edited == 0 && (now != 1 || v->starts.front() == 0);
    for (std::size_t i = 0; i < kCells.size(); ++i)
    {
        req.items.push_back({});
        if (kCells[i] == now)
            (grid ? req.current : req.focus) = static_cast<int>(i);
    }
    req.onChoose = [&h, now, grid, losses = v != nullptr ? sliceLosses(*v) : std::string {},
                    still = slice::sameScene(h), t = (h.state().selectedTrack - 1) & (base::kTracks - 1)](int item) {
        const int count = kCells[static_cast<std::size_t>(item)];
        if (! still())
            return;
        if (count == kToZero)
        {
            h.command({"slice.snapAll", t});
            return;
        }
        if (count == now && grid) // with moved cuts the same count divides the sample again
            return;
        if (losses.empty())
        {
            h.command({"slice.setCount", t, count});
            return;
        }
        MessageRequest m;
        m.icon = glyph::Kind::Caution;
        m.title = "GRID SLICE";
        m.lines = {"Replace " + losses + "?", "Slice steps follow their audio to the new slices."};
        m.buttons = {{"CANCEL", ButtonStyle::Plain}, {"REPLACE", ButtonStyle::Destructive}};
        m.defaultButton = 0;
        m.onResult = [&h, still, t, count](int button) {
            if (button == 1 && still())
                h.command({"slice.setCount", t, count});
        };
        h.showMessage(std::move(m));
    };
    return std::make_unique<GridPopup>(std::move(req));
}

class AutoSlice final : public PopupWidget
{
public:
    explicit AutoSlice(ScreenHost& h) : PopupWidget(PopupSpec::Kind::Modal), desk_(h) { listen(0); }

    RectF bounds() const noexcept override { return place(layout::gridPopup); }
    bool swallowsEncoders() const override { return true; } // the cuts behind it wait

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (held_ >= 0 && nowIsRepeat(ctx.nowMs))
        {
            repeatMs_ = ctx.nowMs + WaveNav::kRepeatMs;
            turn(held_ == kMore ? kStep : -kStep);
        }
        const auto& p = ctx.palette;
        const auto b = bounds();
        draw::panel(dl, p, b);
        draw::titleBand(dl, p, b, layout::gridTitleH, "AUTO SLICE", false, true, true);
        const auto* found = view();
        const int count = found != nullptr ? static_cast<int>(found->cuts.size()) : 0;
        drawn_ = found != nullptr ? found->serial : 0;
        if (auto v = desk_.view(); v.shows == slice::Shows::Slices)
        {
            if (count > 0)
                v.starts = found->cuts;
            v.selected = -1; // none of them is picked yet
            v.silent = 0;
            slice::drawWave(dl, ctx, at(kWave), slice::waveModel(desk_, v), v, 0);
        }
        const bool busy = found != nullptr && found->busy;
        FixedText<64> text;
        if (count > 0)
            text.format(count == 1 ? "%d slice" : "%d slices", count);
        else
            text.set(busy ? "Listening for the hits" : "No sound above -60 dB");
        dl.text(b.x + b.w / 2, CapMid {b.y + 316}, Align::Centre, TextStyleId::Value, p.text1, text.view());
        dl.text(b.x + b.w / 2, CapMid {b.y + 356}, Align::Centre, TextStyleId::Title, p.text2,
                "Cuts that stay keep their sound and pad color. UNDO brings the old cuts back.");
        const int value = found != nullptr ? found->sensitivity : 0;
        for (const int key : {kLess, kMore})
        {
            const auto r = at(kKeys[static_cast<std::size_t>(key)]);
            const bool off = atEnd(key);
            draw::controlFace(dl, p, r, off ? p.surface1 : held_ == key ? p.surface3 : p.surface2, tk::radiusS);
            dl.text(r.x + r.w / 2, CapMid {r.y + r.h / 2}, Align::Centre, TextStyleId::ValueL, off ? p.text3 : p.text1,
                    key == kLess ? "\xE2\x88\x92" : "+"); // −
        }
        text.format("%d", value);
        dl.text(b.x + b.w / 2, CapMid {b.y + 424}, Align::Centre, TextStyleId::ValueS, p.text2, "SENSITIVITY");
        dl.text(b.x + b.w / 2, CapMid {b.y + 470}, Align::Centre, TextStyleId::ValueL, p.text1, text.view());
        slice::drawKey(dl, ctx, at(kKeys[kCancel]), {.label = "CANCEL", .pressed = held_ == kCancel});
        slice::drawKey(dl, ctx, at(kKeys[kApply]), {.label = "APPLY", .pressed = held_ == kApply, .disabled = count == 0, .primary = true});
    }

    bool dirty(double nowMs) const override
    {
        const auto* found = view();
        return (found != nullptr && found->serial != drawn_) || (held_ >= 0 && nowIsRepeat(nowMs));
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            turn(e.value);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            apply();
            return true;
        }
        if (e.control == hal::Control::Back && e.kind == Kind::Press)
        {
            cancel();
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        const auto over = [&](int key) { return contains(at(kKeys[static_cast<std::size_t>(key)]), x, y); };
        if (e.value == touch::kDown)
        {
            const auto b = bounds();
            held_ = -1;
            if (ctx.nowMs - openedMs < kBounceMs) // the tap that opened it, bouncing: APPLY lies under that key
                return true;
            downX_ = x;
            downY_ = y;
            if (! contains(b, x, y) || (y < b.y + layout::gridTitleH && x >= b.right() - 72))
            {
                cancel();
                return true;
            }
            for (const int key : {kLess, kMore, kCancel, kApply})
                if (over(key))
                    held_ = key;
            if (held_ == kLess || held_ == kMore)
            {
                if (atEnd(held_))
                    desk_.host.showToast(held_ == kMore ? "SENSITIVITY goes no higher" : "SENSITIVITY goes no lower");
                turn(held_ == kMore ? kStep : -kStep);
                repeatMs_ = ctx.nowMs + WaveNav::kRepeatAfterMs;
            }
            return true;
        }
        if (e.value == touch::kUp)
        {
            const int key = std::exchange(held_, -1);
            if (key == kCancel)
                cancel();
            else if (key == kApply)
                apply();
        }
        else if (held_ >= 0 && ! over(held_) && std::max(std::fabs(x - downX_), std::fabs(y - downY_)) > WaveTouch::kSlop)
            held_ = -1; // slid off, further than a tap drifts
        return true;
    }

private:
    enum : int { kLess, kMore, kCancel, kApply };
    static constexpr int kLeast = 1, kMost = 100, kStep = 5;
    static constexpr double kBounceMs = 200;
    static constexpr RectF kWave {24, 72, 1136, 208};
    static constexpr std::array<RectF, 4> kKeys {{{24, 392, 280, 112}, {880, 392, 280, 112}, {24, 544, 556, 104}, {604, 544, 556, 104}}};

    RectF at(RectF r) const noexcept
    {
        const auto b = bounds();
        return {b.x + r.x, b.y + r.y, r.w, r.h};
    }
    const screens::AutoSliceView* view() const { return desk_.host.viewAs<screens::AutoSliceView>("slice.auto"); }
    bool atEnd(int key) const
    {
        const auto* found = view();
        return found != nullptr && (key == kMore ? found->sensitivity >= kMost : found->sensitivity <= kLeast);
    }
    bool nowIsRepeat(double nowMs) const noexcept { return (held_ == kLess || held_ == kMore) && nowMs >= repeatMs_; }
    void listen(int sensitivity) const
    {
        desk_.host.command({"slice.auto", (desk_.host.state().selectedTrack - 1) & (base::kTracks - 1), sensitivity});
    }
    void turn(int by) const
    {
        const auto* found = view();
        if (found == nullptr)
            return;
        const int next = std::clamp(found->sensitivity + by, kLeast, kMost);
        if (next != found->sensitivity)
            listen(next);
    }
    void apply()
    {
        const auto* found = view();
        if (found == nullptr || found->cuts.empty())
            return desk_.host.showToast(found != nullptr && found->busy ? "Still listening for the hits" : "There is nothing to cut at");
        closed = true;
        desk_.host.command({"slice.autoApply", (desk_.host.state().selectedTrack - 1) & (base::kTracks - 1)});
    }

    slice::Desk desk_;
    mutable std::uint64_t drawn_ = 0; // the scan shown
    mutable double repeatMs_ = 0;
    int held_ = -1; // the key under the finger, -1 = none
    float downX_ = 0, downY_ = 0;
};

std::unique_ptr<PopupWidget> makeAutoSlice(const PopupSpec&, ScreenHost& h) { return std::make_unique<AutoSlice>(h); }
} // namespace

void registerSlicePopups(PopupRegistry& r)
{
    r.add({.kind = PopupSpec::Kind::Grid, .id = "slice.grid", .title = "GRID SLICE", .create = &makeSliceGrid});
    r.add({.kind = PopupSpec::Kind::Modal, .id = "slice.auto", .title = "AUTO SLICE", .create = &makeAutoSlice});
}
} // namespace gui::popups
