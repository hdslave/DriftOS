// The knob strip of a DECK track's pages: TEMPO, SEEK, KEY and the track's level. TEMPO and the level are the project's
// parameters; SEEK is the place in the song and KEY what the SCALE pads set, both the deck's own (DeckView.h).
#pragma once

#include "gui/core/ColumnSpec.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/ScreenSpec.h"
#include "gui/core/UiState.h"
#include "gui/screens/trackmenu/DeckView.h"

#include <string_view>

namespace gui::screens
{
class DeckKnobs
{
public:
    static constexpr StripSpec kStrip {"DECK", {"deck.tempo", "deck.position", kDeckKey, "track.volume", "track.pan",
                                                "send.amount"}};
    explicit DeckKnobs(ScreenHost* host) noexcept : host_(host) {}

    static const ColumnSpec* spec(std::string_view key) noexcept; // null: a parameter of the project
    void column(int column0, ParamColumnModel& c) const;
    bool turn(int column0, int detents, bool fine); // false: a parameter's
    bool reset(std::string_view key);
    static void time(double seconds, FixedText<16>& out) noexcept; // lint-ok: text size. "1:02:03.4", "4:05.6"
    static void key(int semitones, FixedText<8>& out) noexcept;    // lint-ok: text size. "+3", "0"

private:
    static constexpr int kTempo = 0, kSeek = 1, kKey = 2;
    static constexpr int kKeys = 12; // semitones, up and down
    const DeckView* view() const { return host_ != nullptr ? host_->viewAs<DeckView>(kDeckView) : nullptr; }

    ScreenHost* host_;
    mutable FixedText<16> seek_ {}; // lint-ok: text size
    mutable FixedText<8> key_ {};   // lint-ok: text size
};
} // namespace gui::screens
