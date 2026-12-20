// What MASTER METER's pages share: the headline tile, the footer and its page tabs, the
// phase column and the small drawing helpers.
#pragma once

#include "gui/core/Layout.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/mixer/MasterMeterRamp.h"
#include "gui/screens/mixer/MasterMeterView.h"
#include "gui/theme/Theme.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string_view>

namespace gui::screens::metering
{
// The headline's five tiles: a wide one, then four.
inline constexpr float kTileY = 152, kTileH = 84, kTileGap = 10, kHeroW = 300;
inline constexpr float kTileW = (1248 - kHeroW - 4 * kTileGap) / 4;
constexpr RectF tileRect(int i) noexcept
{
    return i == 0 ? RectF {16, kTileY, kHeroW, kTileH}
                  : RectF {16 + kHeroW + kTileGap + static_cast<float>(i - 1) * (kTileW + kTileGap), kTileY, kTileW,
                           kTileH};
}
inline constexpr float kHeadY = 264; // the panels' first row
inline constexpr double kKeepAliveMs = 250;

// `c` at alpha `a`, scaled by c's own alpha: a faded palette (a screen fading in) fades every ink drawn from it.
inline std::uint32_t withAlpha(std::uint32_t c, std::uint32_t a) noexcept
{
    return ((a * (c >> 24) + 127) / 255) << 24 | (c & 0x00FFFFFFu);
}
inline float fadeOf(const tokens::Palette& p) noexcept
{
    return static_cast<float>(p.text1 >> 24) / 255.0f;
}
inline constexpr std::uint32_t kOpaque = 0xFFFFFFFFu; // an image as it is
inline std::uint32_t opacityOf(const tokens::Palette& p) noexcept
{
    return theme::withOpacity(kOpaque, fadeOf(p));
}
// One surface pixel in canvas lpx.
inline float pixelOf(const UiContext& ctx) noexcept
{
    return 1.0f / std::max(ctx.textScale, 0.25f);
}
inline float snapped(float v, float px) noexcept
{
    return std::round(v / px) * px;
}
inline bool none(float v) noexcept
{
    return v <= MasterMeterView::kNone + 1;
}
// An empty lane: a neutral well a little off the panel's face.
std::uint32_t laneInk(const tokens::Palette& p) noexcept;
// The skin's level colours (the ones MIXER's meters use).
const tokens::Palette& meterInks(const tokens::Palette& p) noexcept;
// PHASE: green from +0.36 up, yellow at 0, red from −0.36 down.
void setPhaseRamp(MasterMeterRamp& ramp, const tokens::Palette& p) noexcept;
// A phase reads red below this.
inline constexpr float kPhaseCaution = -0.2f;

// The lit part of a column from `y` down to the lane's bottom. An image covers whole pixels, so it starts at the next
// one and the part pixel above it is a fill: the edge moves by fractions of a pixel.
void litColumn(DrawList& dl, float px, RectF lane, float y, const MasterMeterRamp& ramp, float fade);
// A line's way across one column of `column` lpx at `x`, from the height `l` to `r`, `thick` however steep it runs and
// clipped to top … bottom. Where the stretch is taller than a pixel its two slanted ends are laid at half strength,
// which is what they cover.
void lineColumn(DrawList& dl, float px, float x, float column, float l, float r, float thick, float top, float bottom,
                std::uint32_t ink);
// A correlation as a column, +1 at the top, from 0 to its mark in the gradient's ink where it stands; `valid` false:
// the empty lane.
void phaseColumn(DrawList& dl, const tokens::Palette& p, float px, RectF lane, float value, bool valid,
                 const MasterMeterRamp& ramp);

// One decimal with a true minus sign ("−12.8"); `plus` writes "+0.8" for a positive value; −0.04 prints 0.0.
void number(char* buf, std::size_t n, float v, bool plus = false);
// A level in dB: "--" before anything was measured, "−∞" for silence while measuring.
void level(char* buf, std::size_t n, float v, bool live);
// "+0.72", "−0.10", "0.00".
void correlationText(char* buf, std::size_t n, float v);

// The METER knob's signal where it is not MAIN OUT: the track's colour, else the accent (MAIN OUT: text-1).
std::uint32_t signalInk(ScreenHost* host, const tokens::Palette& p, MeterSignal signal, int track);

struct Tile
{
    std::string_view caption, aside;
    const char* value;
    std::string_view unit;
    std::uint32_t ink;
    const char* status;
    std::uint32_t statusInk;
    std::uint32_t rail = 0; // the reading's zone, a bar down the tile's left edge (0: none)
    std::uint32_t asideInk = 0; // 0: text-3
};
void tile(DrawList& dl, const UiContext& ctx, int index, const Tile& t); // 0 = the wide one

// The footer at the right panels' foot: the state and the program time, the page switch, RESET and PAUSE.
enum class Page
{
    Levels,
    Stereo,
    Tuner,
    Spectrum
};
void pageTabs(DrawList& dl, const UiContext& ctx, Page page);
bool tabTouch(ScreenHost& host, Page page, float x, float y);
struct Footer
{
    Page page;
    bool live, accumulating, paused;
    double seconds;
};
void footer(DrawList& dl, const UiContext& ctx, const Footer& f);
// A touch on one of the footer's keys: true = it was one.
bool footerTouch(ScreenHost& host, Page page, float x, float y);
} // namespace gui::screens::metering
