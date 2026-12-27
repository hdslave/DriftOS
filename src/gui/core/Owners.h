// Optional interfaces a screen body implements to refine the frame (v1 ui/shell/RailOwner.h, StripOwner.h,
// LeaveGuard.h): its own rail item actions, states and drawing; its own knob-strip columns and turns; a guard asked
// before the screen is left.
#pragma once

#include "gui/core/ColumnSpec.h"
#include "gui/core/Presets.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/ScreenSpec.h"
#include "gui/core/Widget.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/RailItem.h"

#include <optional>
#include <string_view>

namespace gui
{
// A rail slot with no label is a hole: not drawn, not focusable (a screen keeps an item's position free).
inline bool isRailHole(const RailItemSpec& s) noexcept
{
    return s.label.empty();
}

class RailOwner
{
public:
    virtual ~RailOwner() = default;
    // The item was activated (push or tap at canvas x, y; −1 for push): true = handled by the screen.
    virtual bool railActivate(int index, const RailItemSpec& item, float x, float y)
    {
        (void)index, (void)item, (void)x, (void)y;
        return false;
    }
    virtual void railState(int index, const RailItemSpec& item, RailItemState& state) const
    {
        (void)index, (void)item, (void)state;
    }
    // Draws the item itself: true = drawn (the shell draws nothing for it).
    virtual bool railDraw(int index, const RailItemSpec& item, const RailItemState& state, DrawList& dl,
                          const UiContext& ctx) const
    {
        (void)index, (void)item, (void)state, (void)dl, (void)ctx;
        return false;
    }
    virtual bool railRect(int index, const RailItemSpec& item, RectF& rect) const
    {
        (void)index, (void)item, (void)rect;
        return false;
    }
    // The rotary went past the last rail item: true = the body takes the focus.
    virtual bool railFocusEnter() { return false; }
    // Backward detents the body can use before the next detent enters the rail.
    virtual std::optional<int> detentsBeforeRail() const { return std::nullopt; }
    // Tab rails can give the rotary back to the content as soon as a tab is activated.
    virtual bool railActivationKeepsFocus() const { return true; }
    virtual bool ownsShiftPush() const { return false; }
};

class StripOwner
{
public:
    virtual ~StripOwner() = default;
    // While a step is held: the strip that stands in for the bound one (TRACK MENU: knob 6 = the step's chance), or
    // null.
    virtual const StripSpec* heldStrip() const { return nullptr; }
    virtual const StripSpec* contextualStrip() const { return nullptr; }
    virtual std::string_view stripTab() const { return {}; }
    virtual bool activateStripTab() { return false; }
    // A column key the screen defines itself (a screen setting with no parameter row, v1's UI-only ParamSpecs): its
    // ColumnSpec (static storage), or null = the ParamSource's. The screen fills such a column's value in stripColumn
    // and applies its turns in stripTurn.
    virtual const ColumnSpec* stripSpec(std::string_view key) const
    {
        (void)key;
        return nullptr;
    }
    // Refines a column the shell filled from its ColumnSpec and value.
    virtual void stripColumn(int column0, ParamColumnModel& column) const { (void)column0, (void)column; }
    // Applies a turn itself: true = handled.
    virtual bool stripTurn(int column0, const ColumnSpec& spec, int detents, bool fine)
    {
        (void)column0, (void)spec, (void)detents, (void)fine;
        return false;
    }
    // A tap on a bound column, after excluding drags, SHIFT resets and step locks.
    virtual void stripTap(std::string_view key) { (void)key; }
    // Capture a dynamic column's displayed target at touch-down, to be checked again on release.
    virtual UiCommand stripTapCommand(int) const { return {}; }
    virtual bool stripReset(int column0, std::string_view key)
    {
        (void)column0, (void)key;
        return false;
    }
    // The steps the column's turn spans (encoder acceleration cap), −1 = the spec's.
    virtual long long stripSteps(int column0, const ColumnSpec& spec, bool fine) const
    {
        (void)column0, (void)spec, (void)fine;
        return -1;
    }
};

// A body that shows a slot with presets (gui/core/Presets.h): the shell draws the slot's PRESET card in the context
// bar's slot E in place of the track box or the menu buttons (BACK in slot A then), opens the PRESETS browser from it
// and steps the presets with its ‹ ›.
class PresetOwner
{
public:
    virtual ~PresetOwner() = default;
    // The slot's source now (null: no card).
    virtual PresetSource* presetSource() const = 0;
    // A key the card shows in its origin badge's place, left of ‹ › (static text; "" = none): FX (SELECT FX) while an FX
    // slot's plug-in fills the page with its own screen. Its tap.
    virtual std::string_view presetKey() const { return {}; }
    virtual void presetKeyPressed() {}
};

class LeaveGuard
{
public:
    virtual ~LeaveGuard() = default;
    // Asked before the screen is left for `target` (empty = BACK): false = stay (the guard shows its own question).
    virtual bool mayLeave(std::string_view target) = 0;
    // Where the context bar's BACK button (slot A) goes at once, without asking mayLeave: for a screen whose BACK key
    // acts inside it first (BROWSE's folder up). Empty = the button does what the BACK key does.
    virtual std::string_view backButtonTarget() const { return {}; }
    // Called before project undo/redo so uncommitted inline edits or key captures do not linger on screen.
    virtual void cancelInlineEdit() {}
};

// A body with a control that acts for as long as it is pressed (an effect's KILL INPUT).
class HoldOwner
{
public:
    virtual ~HoldOwner() = default;
    // A popup opened over the body and takes the release: end the hold now, without the edit a short press makes.
    virtual void releaseHold() = 0;
    // What it holds is the selected track's: the hold ends before another one is selected, too.
    virtual bool holdsTrack() const { return false; }
};

// A body that holds on to the selected track: a pad of a track it does not take still plays, but the selection (and so
// the screen) stays where it is.
class SelectionKeeper
{
public:
    virtual ~SelectionKeeper() = default;
    // Asked before track `track` (1-based) is selected: true = keep the current selection.
    virtual bool keepsSelection(int track) const = 0;
};
} // namespace gui
