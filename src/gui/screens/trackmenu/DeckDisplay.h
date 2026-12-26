// The song on a DECK track's TRACK MENU: it runs through a playhead that stands still in the middle, below it lies the
// whole song, and below that the time gone and left, what the deck does and its tempo (DeckWave.h for the fingers).
#pragma once

#include "gui/core/UiState.h"
#include "gui/core/Widget.h"
#include "gui/screens/trackmenu/DeckView.h"
#include "gui/screens/trackmenu/DeckWave.h"

#include <cstdint>
#include <string_view>

namespace gui::screens
{
class DeckDisplay
{
public:
    static constexpr RectF kArea {32, 268, 864, 268};
    explicit DeckDisplay(ScreenHost* host) noexcept : wave_(host, kArea.x + 3.2f, 272, 536, 96) {}

    DeckWave& wave() noexcept { return wave_; }
    void draw(DrawList& dl, const UiContext& ctx, const DeckView* v, std::uint32_t colour, bool focused);
    bool dirty(const DeckView* v, double nowMs) const noexcept;

    // What the deck does, in a word or two, and its ink; and why nothing plays, for a page without a song (`v` null:
    // the track is no DECK track).
    static std::string_view doing(const DeckView& v) noexcept;
    static std::uint32_t inkOf(const DeckView& v, const tokens::Palette& p) noexcept;
    static void nothing(DrawList& dl, const UiContext& ctx, const DeckView* v, RectF area);

private:
    // What of the view the texts show: another one draws the frame again.
    struct Shown
    {
        DeckView::State state = DeckView::State::Empty;
        std::string_view doing {};
        bool broken = false, searching = false, sync = false;
        std::int64_t tenths = 0, length = 0, bpm = 0, speed = 0;
        friend bool operator== (const Shown&, const Shown&) = default;
    };
    Shown shownOf(const DeckView* v) const noexcept;
    void texts(DrawList& dl, const UiContext& ctx, const DeckView& v) const;

    DeckWave wave_;
    Shown shown_ {};
};
} // namespace gui::screens
