#include "gui/widgets/ListPopup.h"

#include "base/Limits.h"
#include "gui/core/FastScroll.h"
#include "gui/core/Layout.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/ListRow.h"
#include "gui/widgets/Scrollbar.h"
#include "gui/widgets/SoftwareKeyboard.h"
#include "gui/widgets/TextField.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <limits>

namespace gui
{
namespace
{
namespace L = layout;
namespace tk = ::gui::tokens;
using Kind = hal::ControlEvent::Kind;
constexpr float kSearchPanelX = 192, kSearchPanelY = 80, kSearchPanelW = 896;
constexpr float kSearchHeader = 68;
constexpr RectF kSearchField {kSearchPanelX + 16, kSearchPanelY + L::popupTitleH + 8, kSearchPanelW - 32, 52};
constexpr int kSearchRows = 7;

// TrackChip, inline variant (components/visuals.md): 32 × 24, radius 4, track-colour fill, body-strong number in
// on-accent; an empty track uses the colour's dim variant (number in text-1), a muted one gets a 10 lpx corner mark.
void drawChip(DrawList& dl, const UiContext& ctx, float x, float y, const ListChip& c)
{
    const auto& p = ctx.palette;
    const int colour = c.colour > 0 ? c.colour : c.track;
    dl.fill({x, y, 32, 24}, theme::trackColour(p, colour, c.dim), tk::radiusXs);
    static constexpr const char* numbers[] = {"1", "2",  "3",  "4",  "5",  "6",  "7",  "8",
                                              "9", "10", "11", "12", "13", "14", "15", "16"};
    dl.text(x + 16, CapMid{y + 12}, Align::Centre, TextStyleId::BodyStrong, theme::trackLabelInk(p, c.dim),
            numbers[(c.track - 1) & (base::kTracks - 1)]);
    if (c.muted)
        dl.fill({x + 22, y, 10, 10}, p.surface3, tk::radiusXs);
}
} // namespace

struct ListPopup::Search
{
    TextField field {kSearchField};
    SoftwareKeyboard keyboard;
    std::vector<int> matches;
    bool drawnCaret = false;
    int drawnPress = -1;
};

ListPopup::ListPopup(ListRequest request) : PopupWidget(PopupSpec::Kind::List), req_(std::move(request))
{
    if (req_.search)
    {
        search_ = std::make_unique<Search>();
        search_->field.placeholder = "Manufacturer or device";
        search_->keyboard.doneLabel = "ENTER";
        search_->matches.reserve(req_.items.size());
    }
    buildBrowseRows();
}

ListPopup::~ListPopup() = default;

void ListPopup::buildBrowseRows()
{
    std::string_view group;
    rows_.reserve(req_.items.size());
    for (int i = 0; i < static_cast<int>(req_.items.size()); ++i)
    {
        const auto& it = req_.items[static_cast<std::size_t>(i)];
        if (req_.grouped && it.group != group && ! it.group.empty())
            rows_.push_back({-1, it.group});
        group = it.group;
        if (it.enabled && (browseFocus_ < 0 || i == (req_.focus >= 0 ? req_.focus : req_.current)))
            browseFocus_ = static_cast<int>(rows_.size());
        rows_.push_back({i, it.label});
    }
    focus_ = browseFocus_;
    scrollToFocus();
}

bool ListPopup::filtered() const noexcept
{
    return search_ && ! search_->field.text().empty();
}

int ListPopup::rowCount() const noexcept
{
    return static_cast<int>(filtered() ? search_->matches.size() : rows_.size());
}

ListPopup::Row ListPopup::row(int index) const noexcept
{
    const auto i = static_cast<std::size_t>(index);
    if (! filtered())
        return rows_[i];
    const int item = search_->matches[i];
    return {item, req_.items[static_cast<std::size_t>(item)].label};
}

int ListPopup::visibleRows() const noexcept
{
    return search_ ? kSearchRows : L::listVisibleRows;
}

float ListPopup::rowsTop() const noexcept
{
    return L::popupTitleH + (search_ ? kSearchHeader : 0);
}

bool ListPopup::coversStrip() const
{
    return search_ != nullptr;
}

bool ListPopup::dirty(double nowMs) const
{
    return search_ && (search_->drawnCaret != search_->field.caretVisible(nowMs) ||
                       search_->drawnPress != search_->keyboard.highlightedKey(nowMs));
}

void ListPopup::updateSearch()
{
    first_ = 0;
    if (filtered())
    {
        req_.search(search_->field.text(), search_->matches);
        focus_ = 0;
        while (focus_ < rowCount() && ! focusable(focus_))
            ++focus_;
        if (focus_ == rowCount())
            focus_ = -1;
    }
    else
        focus_ = browseFocus_;
    scrollToFocus();
    if (host != nullptr)
        host->requestRedraw();
}

bool ListPopup::focusable(int r) const noexcept
{
    if (r < 0 || r >= rowCount())
        return false;
    const auto item = row(r).item;
    return item >= 0 && req_.items[static_cast<std::size_t>(item)].enabled;
}

int ListPopup::focusedItem() const noexcept
{
    return focus_ >= 0 ? row(focus_).item : -1;
}

RectF ListPopup::bounds() const noexcept
{
    if (search_)
        return place({kSearchPanelX, kSearchPanelY, kSearchPanelW, rowsTop() + L::rowH * static_cast<float>(visibleRows())});
    const int n = std::min(rowCount(), visibleRows());
    return place(L::centred(req_.width > 0 ? req_.width : L::popupW, rowsTop() + L::rowH * static_cast<float>(n)));
}

void ListPopup::scrollToFocus()
{
    const int visible = visibleRows();
    if (rowCount() <= visible || focus_ < 0)
    {
        first_ = 0;
        return;
    }
    first_ = std::min(first_, rowCount() - visible);
    // One row of context above and below the focus (UID-170).
    if (focus_ - 1 < first_)
        first_ = std::max(0, focus_ - 1);
    if (focus_ + 1 >= first_ + visible)
        first_ = std::min(rowCount() - visible, focus_ + 2 - visible);
}

void ListPopup::moveFocus(int detents, bool fast)
{
    const int before = focus_;
    const auto takesFocus = [this](int r) { return focusable(r); };
    if (fast && req_.shiftStep <= 0)
    {
        const auto header = [this](int r) { return row(r).item < 0; };
        focus_ = scrollSections(focus_, detents, rowCount(), visibleRows(), takesFocus, header);
    }
    else
    {
        if (fast)
            detents *= req_.shiftStep;
        const int dir = detents > 0 ? 1 : -1;
        for (int d = std::abs(detents); d > 0; --d)
        {
            int t = focus_ + dir;
            while (t >= 0 && t < rowCount() && ! focusable(t))
                t += dir;
            if (t >= 0 && t < rowCount())
                focus_ = t; // no wrap
            else
                break;
        }
    }
    scrollToFocus();
    notifyFocus(before);
}

void ListPopup::notifyFocus(int before)
{
    if (before != focus_ && focus_ >= 0 && req_.onFocus)
        req_.onFocus(req_.items[static_cast<std::size_t>(focusedItem())]);
}

// Without a word to onFocus: whoever asks has chosen the item.
void ListPopup::focusItem(int item)
{
    for (int r = 0; r < rowCount(); ++r)
        if (row(r).item == item && focusable(r))
            focus_ = r;
    scrollToFocus();
}

void ListPopup::choose()
{
    const int item = focusedItem();
    if (item < 0 || chosen_)
        return;
    const auto& picked = req_.items[static_cast<std::size_t>(item)];
    chosen_ = closed = ! picked.stays;
    if (req_.onChoose)
        req_.onChoose(item, picked);
}

void ListPopup::back()
{
    if (closed || (req_.leave && ! req_.leave()))
        return;
    cancel();
    if (req_.onBack)
        req_.onBack();
}

void ListPopup::cancel()
{
    if (! closed && ! chosen_ && req_.onCancel)
        req_.onCancel();
    closed = true;
}

int ListPopup::rowAt(float x, float y) const noexcept
{
    const auto b = bounds();
    if (x < b.x || x >= b.x + b.w || y < b.y + rowsTop() || y >= b.y + b.h)
        return -1;
    const int r = first_ + static_cast<int>((y - b.y - rowsTop()) / L::rowH);
    return r < rowCount() ? r : -1;
}

bool ListPopup::searchTouch(float x, float y, UiContext& ctx)
{
    if (contains(place(kSearchField), x, y))
    {
        search_->field.caretSinceMs = ctx.nowMs;
        search_->field.moveCaret(static_cast<int>(TextField::kMaxBytes));
        scrollToFocus();
        return true;
    }
    if (! contains(search_->keyboard.bounds(), x, y))
        return false;
    auto& keyboard = search_->keyboard;
    const int index = keyboard.keyAt(x, y);
    if (index < 0)
        return true;
    keyboard.pressedKey = index;
    keyboard.pressedAtMs = ctx.nowMs;
    search_->field.caretSinceMs = ctx.nowMs;
    using Key = SoftwareKeyboard::KeyKind;
    switch (const auto kind = keyboard.key(index).kind)
    {
    case Key::Done: choose(); break;
    case Key::Backspace: textKey(TextKey::Backspace); break;
    case Key::Left: textKey(TextKey::Left); break;
    case Key::Right: textKey(TextKey::Right); break;
    default:
        if (const auto entry = keyboard.press(index); ! entry.empty())
        {
            text(entry);
            if (kind == Key::Char)
                keyboard.shift = false;
        }
        break;
    }
    return true;
}

void ListPopup::tapRow(float x, float y)
{
    const auto b = bounds();
    if (rowCount() > visibleRows() && x >= b.right() - L::rowH / 2)
    {
        const bool pageUp = y < b.y + (rowsTop() + b.h) / 2;
        moveFocus(pageUp ? -visibleRows() : visibleRows(), false);
        return;
    }
    const int r = rowAt(x, y);
    if (! focusable(r))
        return;
    if (r == focus_)
        choose();
    else
    {
        const int before = focus_;
        focus_ = r;
        notifyFocus(before);
    }
}

void ListPopup::scrollRows(int first)
{
    first_ = std::clamp(first, 0, std::max(0, rowCount() - visibleRows()));
    const int end = std::min(first_ + visibleRows(), rowCount());
    if (focus_ >= first_ && focus_ < end)
        return;

    // Keep the selector on screen so turning it after a swipe continues from the visible rows.
    const int before = focus_;
    const int direction = focus_ >= end ? -1 : 1;
    focus_ = -1;
    for (int r = direction < 0 ? end - 1 : first_; r >= first_ && r < end; r += direction)
        if (focusable(r))
        {
            focus_ = r;
            break;
        }
    notifyFocus(before);
}

bool ListPopup::scrollTouch(const hal::ControlEvent& e)
{
    auto& gesture = *scrollTouch_;
    const float x = touch::x(e), y = touch::y(e);
    const float delta = y - gesture.y;
    constexpr float slop = 12.0f;
    gesture.dragged |= std::abs(delta) >= slop || std::abs(x - gesture.x) >= slop;
    const auto b = bounds();
    if (gesture.dragged)
    {
        if (gesture.scrollbar)
        {
            const float position = (y - b.y - rowsTop()) / (b.h - rowsTop());
            const float clamped = std::clamp(position, 0.0f, 1.0f);
            const auto range = static_cast<float>(std::max(0, rowCount() - visibleRows()));
            scrollRows(static_cast<int>(std::lround(clamped * range)));
        }
        else
            scrollRows(gesture.first - static_cast<int>(std::lround(delta / L::rowH)));
    }
    if (e.value == touch::kUp)
    {
        const bool tap = ! gesture.dragged && rowAt(x, y) >= 0;
        scrollTouch_.reset();
        if (tap)
            tapRow(x, y);
    }
    return true;
}

bool ListPopup::handle(const hal::ControlEvent& e, UiContext& ctx)
{
    const bool shift = state != nullptr && state->shift;
    if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
    {
        moveFocus(e.value, shift);
        return true;
    }
    if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
    {
        choose();
        return true;
    }
    if (e.control == hal::Control::Back && e.kind == Kind::Press)
    {
        back();
        return true;
    }
    if (req_.onPad && hal::isPad(e.control))
    {
        if (e.kind == Kind::Press)
            if (const int item = req_.onPad(hal::indexOf(e.control)); item >= 0)
                focusItem(item);
        return true;
    }
    if (touch::isTouch(e))
    {
        if (e.value != touch::kDown)
            return scrollTouch_ && scrollTouch(e);
        scrollTouch_.reset();
        const float x = touch::x(e), y = touch::y(e);
        if (search_ && searchTouch(x, y, ctx))
            return true;
        const auto b = bounds();
        if (! contains(b, x, y)) // click outside: close, no change
        {
            if (! req_.leave)
                cancel();
            return true;
        }
        if (y < b.y + L::popupTitleH)
        {
            if (x >= b.x + b.w - 28 - L::rowH / 2) // ✕ (44 × 44 hit)
                req_.leave ? back() : cancel();
            return true;
        }
        if (req_.touchScroll && rowAt(x, y) >= 0)
            scrollTouch_ = ScrollTouch{x, y, first_, rowCount() > visibleRows() && x >= b.right() - L::rowH / 2};
        else
            tapRow(x, y);
        return true;
    }
    if (e.control == hal::Control::Shift)
        return false; // SHIFT state is tracked by the shell
    return false;
}

bool ListPopup::textKey(TextKey k)
{
    if (search_)
    {
        if (host != nullptr)
            host->requestRedraw();
        switch (k)
        {
        case TextKey::Backspace:
            search_->field.backspace();
            updateSearch();
            return true;
        case TextKey::Delete:
            search_->field.deleteForward();
            updateSearch();
            return true;
        case TextKey::SelectAll: search_->field.selectAll(); return true;
        case TextKey::Left: search_->field.moveCaret(-1); return true;
        case TextKey::Right: search_->field.moveCaret(1); return true;
        case TextKey::WordLeft: search_->field.moveWord(-1); return true;
        case TextKey::WordRight: search_->field.moveWord(1); return true;
        default: break;
        }
    }
    switch (k)
    {
    case TextKey::Up:
        moveFocus(-1, false);
        return true;
    case TextKey::Down:
        moveFocus(1, false);
        return true;
    case TextKey::PageUp:
        moveFocus(-visibleRows(), false);
        return true;
    case TextKey::PageDown:
        moveFocus(visibleRows(), false);
        return true;
    case TextKey::Home:
        moveFocus(-rowCount(), false);
        return true;
    case TextKey::End:
        moveFocus(rowCount(), false);
        return true;
    case TextKey::Return:
        choose();
        return true;
    case TextKey::Escape:
        back();
        return true;
    default:
        return false;
    }
}

bool ListPopup::text(std::string_view s)
{
    if (s.empty())
        return false;
    if (search_)
    {
        search_->field.insert(s);
        updateSearch();
        return true;
    }
    const auto want = std::toupper(static_cast<unsigned char>(s[0]));
    for (int k = 1; k <= rowCount(); ++k) // the next row starting with the letter, wrapping
    {
        const int r = (std::max(focus_, 0) + k) % rowCount();
        const auto label = row(r).label;
        if (focusable(r) && ! label.empty() && std::toupper(static_cast<unsigned char>(label[0])) == want)
        {
            const int before = focus_;
            focus_ = r;
            scrollToFocus();
            notifyFocus(before);
            return true;
        }
    }
    return true;
}

// One column for the whole list, so it stays put while the rows scroll. Each row ends 48 before the edge, where the
// current one has its ✓.
float ListPopup::detailWidth(const UiContext& ctx) const
{
    if (search_)
        return 312;
    if (! req_.fitDetail || ! ctx.measure)
        return req_.detailW;
    if (fittedDetail_ == 0)
    {
        fittedDetail_ = req_.detailW;
        for (const auto& it : req_.items)
            if (! it.detail.empty())
                fittedDetail_ = std::max(fittedDetail_, std::ceil(ctx.measure(TextStyleId::Body, it.detail)) + 48);
        fittedDetail_ = std::min(fittedDetail_, bounds().w / 2);
    }
    return fittedDetail_;
}

// The notes start behind the longest label that has one, and leave them more than half of the list.
float ListPopup::noteColumn(const UiContext& ctx) const
{
    if (noteX_ == 0)
    {
        noteX_ = -1;
        for (std::size_t i = 0; i < req_.items.size(); ++i)
            if (const auto& it = req_.items[i]; ! it.note.empty())
            {
                const float labelX = it.icon.empty() && ! hasChip(static_cast<int>(i)) ? 24.0f : 72.0f;
                const float label = ctx.measure ? std::ceil(ctx.measure(ListRow::labelStyle(ctx, false), it.label)) : 0;
                noteX_ = std::max(noteX_, labelX + (req_.grouped ? 16.0f : 0.0f) + label + 24);
            }
        noteX_ = std::min(noteX_, std::round(bounds().w * 0.4f));
    }
    return noteX_;
}

void ListPopup::build(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const auto b = bounds();
    draw::panel(dl, p, b);
    draw::titleBand(dl, p, b, L::popupTitleH, req_.title, false, true, false);
    if (search_)
    {
        search_->field.setBounds(place(kSearchField));
        search_->field.build(dl, ctx);
        search_->drawnCaret = search_->field.caretVisible(ctx.nowMs);
        search_->drawnPress = search_->keyboard.highlightedKey(ctx.nowMs);
        if (rowCount() == 0)
            dl.text(b.x + b.w / 2, CapMid{b.y + rowsTop() + L::rowH / 2}, Align::Centre, TextStyleId::Body,
                    p.text2, "No matching devices");
        search_->keyboard.build(dl, ctx);
    }
    const int n = std::min(rowCount(), visibleRows());
    const float detailW = detailWidth(ctx);
    const float noteX = noteColumn(ctx);
    // The focused row's note scrolls on the popup's own clock, from the step the row got the focus at. A list that is
    // closing keeps it where it was.
    if (const int item = focusedItem(); item != noteItem_ || ctx.popupText.step < noteSince_)
    {
        noteItem_ = item;
        noteSince_ = ctx.popupText.step;
        noteStep_ = 0;
    }
    if (ctx.popupTextWake != nullptr)
        noteStep_ = ctx.popupText.step - noteSince_;
    auto noteWake = std::numeric_limits<std::uint64_t>::max();
    auto focusedCtx = ctx;
    focusedCtx.trackTextStep = noteStep_;
    focusedCtx.trackTextHoldSteps = ctx.popupText.holdSteps;
    focusedCtx.trackTextWakeStep = ctx.popupTextWake != nullptr ? &noteWake : nullptr;
    focusedCtx.sharedTextScroll = false;
    for (int i = 0; i < n; ++i)
    {
        const int r = first_ + i;
        const auto entry = row(r);
        const RectF rr{b.x, b.y + rowsTop() + L::rowH * static_cast<float>(i), b.w, L::rowH};
        ListRowModel m;
        m.label = entry.label;
        m.zebra = r;
        if (entry.item < 0)
            m.header = true;
        else
        {
            const auto& it = req_.items[static_cast<std::size_t>(entry.item)];
            m.focused = r == focus_;
            m.current = entry.item == req_.current;
            m.disabled = ! it.enabled;
            m.value = req_.rowDetail ? req_.rowDetail(entry.item) : it.detail;
            if (! m.value.empty())
                m.valueX = b.w - detailW;
            m.indent = req_.grouped ? 16.0f : 0.0f;
            m.labelX = it.icon.empty() && ! hasChip(entry.item) ? 24.0f : 72.0f;
            m.note = it.note;
            m.noteX = noteX;
            m.scrollNote = m.focused && (ctx.popupTextWake != nullptr || noteStep_ > 0);
        }
        ListRow::draw(dl, m.focused ? focusedCtx : ctx, rr, m);
        if (entry.item >= 0 && hasChip(entry.item)) // UID-842: the track's chip before the name
            drawChip(dl, ctx, rr.x + 24 + m.indent, rr.y + (L::rowH - 24) / 2,
                     req_.chips[static_cast<std::size_t>(entry.item)]);
    }
    if (noteWake != std::numeric_limits<std::uint64_t>::max())
        *ctx.popupTextWake = std::min(*ctx.popupTextWake, noteSince_ + noteWake);
    if (rowCount() > visibleRows())
        Scrollbar::draw(
            dl, ctx, {b.x + b.w - 8, b.y + rowsTop() + 4, 4, b.h - rowsTop() - 8},
            {static_cast<float>(rowCount()), static_cast<float>(visibleRows()), static_cast<float>(first_)});
}
} // namespace gui
