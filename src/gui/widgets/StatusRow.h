// StatusRow (components/frame.md "StatusRow", "Breadcrumb", "StatusIndicators"; UID-300, UI-200/201): y 0–40 on `bg`.
// Breadcrumb aligned to the first header key, ancestors text-2, current text-1, `›` separators in text-3 with 8 lpx gaps,
// middle segments collapse to `…` beyond 560 lpx. Indicators right-aligned to x 1264, 40 apart: PLAY ▶, REC ●, OUT,
// IN, the SYNC badge when active, and independently enabled DSP usage, RAM usage and CPU temperature. Left of them stand
// MUTE or SOLO and the touch strip's takers. Where these would reach the page's name, some are left out: MUTE's detail
// (SOUND 9 · STEPS 7) first, then RAM, CPU and DSP, then the takers that wait for the strip, and last the one that has it.
// The centre notification slot belongs to toasts and caution chips. MUTE or SOLO sits before the indicators.
// SAMPLING/EDIT's take has a chip left of IN on every screen (REC T04, ARMED T04; its scene too when another one is
// shown): the shell opens the take on a tap.
// The mute latch (freesp16): MUTE LATCH (accent) while its MUTE + TRACK gesture is open, MUTES ARMED (warn) until the
// armed tracks change.
#pragma once

#include "gui/core/UiState.h"
#include "gui/core/Widget.h"

#include <array>
#include <span>
#include <string_view>

namespace gui
{
struct StatusRowModel
{
    std::span<const std::string_view> breadcrumb{}; // titles from HOME to the current screen
    bool playing = false, recArmed = false;
    bool midiIn = false, midiOut = false; // IN and OUT lit: a message has just passed
    std::string_view syncBadge{};
    bool syncLost = false;
    std::string_view dsp{}; // DSP USAGE ON: "37%" (or "--"); empty = hidden
    bool dspHigh = false;   // drawn in `warn` (a high load, or an xrun in the last second)
    UiState::PadMuteView padMute = UiState::PadMuteView::None;
    std::string_view muteMode{}; // the MUTE badge's detail (the tracks' MUTE MODE), empty = none
    std::string_view wallClock{};
    std::string_view cpuTemp{};  // CPU TEMP ON: "47°C" (or "N/A"); empty = hidden
    std::string_view ram{};      // RAM USAGE ON: "63%" (or "N/A"); empty = hidden
    bool ramHigh = false;        // drawn in `warn` (little memory left)
    std::span<const std::string_view> stripOwners{}; // the active owner, then those waiting
    int copySource = 0, copyDestination = 0; // while SHIFT holds the step clipboard
    TakeInFlight take{};
    int scene = 1; // the one shown
};

class StatusRow final : public Widget
{
public:
    static constexpr std::size_t kMaxSegments = 8;
    void set(const StatusRowModel& m) noexcept { model_ = m; }
    RectF bounds() const noexcept override;
    void build(DrawList&, const UiContext&) const override;
    bool dirty(double nowMs) const override; // REC pulse
    // The take's chip as last drawn (empty = none).
    RectF takeChip() const noexcept { return takeChip_; }

    // Which segments are drawn (index into the breadcrumb, -1 = the `…` placeholder) within 560 lpx (UID-300).
    static int layout(std::span<const std::string_view> crumbs, const TextMeasure&, std::array<int, kMaxSegments>& out);

private:
    StatusRowModel model_;
    mutable RectF takeChip_{};
};
} // namespace gui
