// The MIDI FX knobs on the strip (the MIDI FX page and the TRACK MENU's MIDI FX tiles; ported from tristantinus's
// SP-16 APP, its own design): a slot's values the effect shows now (TIME or MS by SYNC, LENGTH or FIXED by MODE, …;
// the one shown takes the other's place) as columns, six, then the SHIFT layer's. The keys "midiFx.<slot>.<k>" are
// this class's own (no parameter rows): their ColumnSpecs come from params::midifx, their values from the view
// "midiFx.slots", a turn is the command midiFx.setValue. A new effect, a value that changes what is shown, or another
// slot is a new strip object (double-buffered), so the shell rebinds. Not lockable: a held step greys them.
#pragma once

#include "gui/core/ColumnSpec.h"
#include "gui/core/ScreenSpec.h"
#include "gui/widgets/ParamColumn.h"

#include "params/MidiFx.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace gui
{
class ScreenHost;
}

namespace gui::screens
{
struct MidiFxSlotsView;

class MidiFxKnobs
{
public:
    explicit MidiFxKnobs(ScreenHost* host) noexcept : host_(host) {}

    // The slot's strip (tab "MIDI FX1 : ARP"); its shown values in order, the first six on the knobs. Null: no view.
    const StripSpec* strip(int slot) const;
    // The value indices the slot shows now, in column order; returns how many (≤ 12).
    static int columns(params::midifx::Type, const params::midifx::Values&, std::array<int, params::midifx::kValues>&) noexcept;

    static bool parseKey(std::string_view key, int& slot, int& k) noexcept;
    static bool isKey(std::string_view key) noexcept;
    const ColumnSpec* stripSpec(std::string_view key) const;
    // A column holding one of these keys: its value from the view (true), else nothing done (false).
    bool stripColumn(ParamColumnModel& c) const;
    bool stripTurn(const ColumnSpec& spec, int detents, bool fine);
    bool stripReset(std::string_view key);

    const MidiFxSlotsView* view() const;

private:
    ScreenHost* host_;
    mutable std::array<StripSpec, 2> strips_ {};
    mutable std::array<std::array<char, 40>, 2> tabs_ {};
    mutable std::array<std::array<char, 40>, 2> shiftTabs_ {};
    mutable int index_ = 0;
    mutable std::uint64_t key_ = ~0ull;
};
} // namespace gui::screens
