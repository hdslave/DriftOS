// The touch strip's shared vocabulary (RIB-001…006, UI-157; ported from v1 core/util/ribbon/Ribbon): the four MODE choices,
// the position laws of PITCH / REPEAT / USER and the 8-LED mask — constexpr, used by the engine (engine/mod/Ribbon),
// the controllers and the screens, so the sound, the LEDs and the screens agree. No state, no allocation.
#pragma once

#include "model/Project.h"

#include <algorithm>
#include <cstdint>
#include <span>

namespace model::ribbon
{
enum class Mode : std::uint8_t
{
    Pitch,
    Repeat,
    User1,
    User2,
    Scratch
}; // MODE cycles Pitch..User2 in order (RIB-001), PITCH at start-up; Scratch via SHIFT+MODE
enum class RepeatZones : std::uint8_t { Four, Six, Eight };
enum class RepeatPriority : std::uint8_t { HeldFirst, ModeOnly };

constexpr RepeatZones repeatZonesOf(int value) noexcept
{
    return static_cast<RepeatZones>(std::clamp(value, 0, static_cast<int>(RepeatZones::Eight)));
}

constexpr RepeatPriority repeatPriorityOf(int value) noexcept
{
    return value > 0 ? RepeatPriority::ModeOnly : RepeatPriority::HeldFirst;
}

constexpr int kModes = 4;
constexpr int kUserSets = kRibbonUserSets, kUserItems = kRibbonItems; // USER1/USER2 × 8 items (RIB-004, M p.43)
constexpr int kPositions = 128;              // 0 bottom … 127 top
constexpr int kCentre = 64;                  // PITCH: no bend
constexpr int kLeds = 8;

// PITCH MODE (our preference ribbon.pitchMode): how the strip's PITCH position maps onto the range — BIPOLAR (the
// reference: the middle is 0, linear to the ends) or UP (the bottom is 0, linear to the top).
enum class PitchMode : std::uint8_t
{
    Bipolar,
    Up
};
inline constexpr int kDefaultPitchMode = static_cast<int>(PitchMode::Bipolar);

constexpr PitchMode pitchModeOf(int value) noexcept
{
    return value > 0 ? PitchMode::Up : PitchMode::Bipolar;
}

constexpr Mode nextMode(Mode m) noexcept
{
    if (m == Mode::Scratch)
        return Mode::Pitch;
    return static_cast<Mode>((static_cast<int>(m) + 1) % kModes);
}
constexpr const char* modeName(Mode m) noexcept
{
    switch (m)
    {
    case Mode::Pitch: return "PITCH";
    case Mode::Repeat: return "REPEAT";
    case Mode::User1: return "USER1";
    case Mode::User2: return "USER2";
    case Mode::Scratch: return "SCRATCH";
    }
    return "PITCH";
}
constexpr int clampPosition(int p) noexcept { return p < 0 ? 0 : (p > kPositions - 1 ? kPositions - 1 : p); }

// RIB-002: BIPOLAR: centre 64 = 0 cents, linear to topCents at 127 and to bottomCents at 0 (default +200 / −200).
// UP: 0 at the bottom, linear to topCents at 127 (bottomCents is ignored).
constexpr float pitchCents(int position, int bottomCents, int topCents, PitchMode mode = PitchMode::Bipolar) noexcept
{
    const int p = clampPosition(position);
    if (mode == PitchMode::Up)
        return static_cast<float>(topCents) * static_cast<float>(p) / 127.0f;
    return p >= kCentre ? static_cast<float>(topCents) * static_cast<float>(p - kCentre) / 63.0f
                        : static_cast<float>(bottomCents) * static_cast<float>(kCentre - p) / 64.0f;
}
// Incoming MIDI pitch bend (RIB-007): 14-bit value, 8192 = centre, onto the same range.
constexpr float bendCents(int value14, int bottomCents, int topCents) noexcept
{
    const int v = value14 < 0 ? 0 : (value14 > 16383 ? 16383 : value14);
    return v >= 8192 ? static_cast<float>(topCents) * static_cast<float>(v - 8192) / 8191.0f
                     : static_cast<float>(bottomCents) * static_cast<float>(8192 - v) / 8192.0f;
}

// RIB-003: the LiveSP16 layouts in bottom-to-top order. The interval, label and LEDs share one mapping.
namespace detail
{
struct RepeatRate
{
    const char* name;
    double quarters;
    std::uint8_t leds;
};

inline constexpr RepeatRate kFour[] {{"1/4", 1.0, 0x03}, {"1/8", 0.5, 0x0c},
                                     {"1/16", 0.25, 0x30}, {"1/32", 0.125, 0xc0}};
inline constexpr RepeatRate kSix[] {{"1/4", 1.0, 0x01}, {"1/8", 0.5, 0x02}, {"1/8T", 1.0 / 3.0, 0x0c},
                                    {"1/16", 0.25, 0x30}, {"1/16T", 1.0 / 6.0, 0x40}, {"1/32", 0.125, 0x80}};
inline constexpr RepeatRate kEight[] {{"1/2", 2.0, 0x01}, {"1/4", 1.0, 0x02}, {"1/8", 0.5, 0x04},
                                      {"1/8T", 1.0 / 3.0, 0x08}, {"1/16", 0.25, 0x10},
                                      {"1/16T", 1.0 / 6.0, 0x20}, {"1/32", 0.125, 0x40}, {"1/64", 0.0625, 0x80}};

constexpr std::span<const RepeatRate> repeatRates(RepeatZones zones) noexcept
{
    switch (zones)
    {
        case RepeatZones::Four: return kFour;
        case RepeatZones::Six: return kSix;
        case RepeatZones::Eight: return kEight;
    }
    return kFour;
}

constexpr const RepeatRate& repeatRate(int zone, RepeatZones zones) noexcept
{
    const auto rates = repeatRates(zones);
    return rates[static_cast<std::size_t>(std::clamp(zone, 0, static_cast<int>(rates.size()) - 1))];
}
} // namespace detail

constexpr int repeatZone(int position, RepeatZones zones = RepeatZones::Four) noexcept
{
    return clampPosition(position) * static_cast<int>(detail::repeatRates(zones).size()) / kPositions;
}

constexpr double repeatQuarters(int zone, RepeatZones zones = RepeatZones::Four) noexcept
{
    return detail::repeatRate(zone, zones).quarters;
}

constexpr const char* repeatName(int zone, RepeatZones zones = RepeatZones::Four) noexcept
{
    return detail::repeatRate(zone, zones).name;
}

// RIB-004: an item maps the position linearly from BOTTOM VALUE (0) to TOP VALUE (127), normalised 0–1.
constexpr float userValue(int position, float bottom01, float top01) noexcept
{
    return bottom01 + (top01 - bottom01) * static_cast<float>(clampPosition(position)) / 127.0f;
}

// RIB-006 / UI-157: bit i = LED i (bottom → top). PITCH and USER light up to the touched segment (position / 16);
// REPEAT lights its rate zone. shown = touched, or HOLD keeps a value.
constexpr int ledSegment(int position) noexcept { return clampPosition(position) * kLeds / kPositions; }
constexpr std::uint8_t ledMask(Mode m, int position, bool shown, RepeatZones zones = RepeatZones::Four) noexcept
{
    if (! shown)
        return 0;
    if (m == Mode::Scratch)
        return static_cast<std::uint8_t>(1u << ledSegment(position));
    if (m == Mode::Repeat)
        return detail::repeatRate(repeatZone(position, zones), zones).leds;
    return static_cast<std::uint8_t>((2u << ledSegment(position)) - 1u);
}

// Where PITCH and USER act (our preference ribbon.applyTo, RIB-002): the held pads' tracks (the reference), the
// selected track or every track. REPEAT can also use this scope.
enum class ApplyTo : std::uint8_t
{
    HeldPads,
    SelectedTrack,
    AllTracks
};
inline constexpr int kDefaultApplyTo = static_cast<int>(ApplyTo::HeldPads);
} // namespace model::ribbon
