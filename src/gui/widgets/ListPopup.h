// ListPopup (components/controls.md "ListPopup"; popups-and-feedback.md; UID-902, UID-904, UI-004, UI-341): 640 wide
// (or ListRequest::width), title band 48 + rows of 44 (max 8 visible, then a Scrollbar), centred (UID-901). Opens with
// the current value focused (accent + ✓); turn moves the focus one row (no wrap, skipping group headers and disabled
// rows, auto-scroll with one row of context); SHIFT + turn jumps by group, or a screenful on where there is
// none (gui/core/FastScroll.h); push or a click on the focused row chooses and closes; BACK, ✕ or a click outside closes
// without change. An editor's page (ListRequest::leave) stays open under what its rows do (ListItem::stays) and lets
// the pads play (onPad). Keyboard: ↑ ↓ PgUp PgDn Home End, letters jump, Return, Esc. Rows may carry a TrackChip
// before the label (ListRequest::chips, UID-842: the SOURCE list).
// Rows may say what they are after the label (ListItem::note), in one column; the focused row's note scrolls when it
// does not fit, from its start each time the focus moves.
// Group headers take one 44 lpx slot inside popups, as the spec's mockups draw them (lfo-destination); the
// 36 lpx header of controls.md is used by inline lists.
#pragma once

#include "gui/core/Popup.h"

#include <optional>
#include <vector>

namespace gui
{
class ListPopup final : public PopupWidget
{
public:
    explicit ListPopup(ListRequest request);
    ~ListPopup() override;
    RectF bounds() const noexcept override;
    void build(DrawList&, const UiContext&) const override;
    bool handle(const hal::ControlEvent&, UiContext&) override;
    bool textKey(TextKey) override;
    bool text(std::string_view utf8) override;
    bool hasTextField() const override { return search_ != nullptr; }
    bool coversStrip() const override;
    bool dirty(double) const override;
    bool capturesPads() const override { return static_cast<bool>(req_.onPad); }
    void cancel() override;
    void back() override;

    int focusedItem() const noexcept; // index into the request's items, -1 = none
    int firstVisibleRow() const noexcept { return first_; }
    int rowCount() const noexcept;
    void choose();

private:
    struct Row
    {
        int item; // -1 = group header
        std::string_view label;
    };
    bool filtered() const noexcept;
    Row row(int index) const noexcept;
    bool focusable(int row) const noexcept;
    bool hasChip(int item) const noexcept
    {
        return item >= 0 && item < static_cast<int>(req_.chips.size()) &&
               req_.chips[static_cast<std::size_t>(item)].track > 0;
    }
    void moveFocus(int detents, bool fast);
    void scrollToFocus();
    void notifyFocus(int before);
    void focusItem(int item);
    int rowAt(float x, float y) const noexcept;
    int visibleRows() const noexcept;
    float rowsTop() const noexcept;
    void buildBrowseRows();
    float detailWidth(const UiContext&) const;
    float noteColumn(const UiContext&) const;
    void updateSearch();
    bool searchTouch(float x, float y, UiContext& ctx);
    void tapRow(float x, float y);
    bool scrollTouch(const hal::ControlEvent&);
    void scrollRows(int first);

    struct ScrollTouch
    {
        float x, y;
        int first;
        bool scrollbar;
        bool dragged = false;
    };
    std::optional<ScrollTouch> scrollTouch_;

    struct Search;
    ListRequest req_;
    std::unique_ptr<Search> search_;
    std::vector<Row> rows_;
    int browseFocus_ = -1, focus_ = -1, first_ = 0;
    bool chosen_ = false;
    mutable float fittedDetail_ = 0; // fitDetail's column, measured once at the first build
    mutable float noteX_ = 0;        // the notes' column, likewise (< 0: no item has a note)
    mutable int noteItem_ = -1;      // the focused item whose note was drawn last, …
    mutable std::uint64_t noteSince_ = 0, noteStep_ = 0; // … the scroll step it got the focus at, and the steps since
};
} // namespace gui
