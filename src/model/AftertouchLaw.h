// The aftertouch feel's shared vocabulary (UTILITY › PADS › AFTERTOUCH FEEL, the AFTERTOUCH SETTING page; own design):
// the choice lists of AT ATTACK and AT RELEASE, and the ranges of AT SENSITIVITY and AT THRESHOLD — constexpr, used by
// the domain (the static shaping of a pad's pressure), the engine (the time stages), the stores and the screens, so
// they agree. No state, no allocation.
//
//   AT SENSITIVITY 1–16 (machine)   gain n / 8 on the pressure above the threshold; 8 = as played (the default)
//   AT CURVE (machine)              the pad velocity curves' own law (domain/VelocityCurve), HARD 3 … SOFT 3
//   AT THRESHOLD 0–64 (machine)     pressure units 0–127 ignored at the bottom, the rest spread over 0–127; 0 = OFF
//   AT ATTACK (machine)             how slowly a rising pressure is followed (a one-pole time constant); OFF = at once
//   AT RELEASE (project, and per AFTERTOUCH SETTING place)
//                                   how fast the value may fall: while the pad is held and after it is lifted (the
//                                   target glides back to its own value over this time). AUTO keeps each route's
//                                   built-in behaviour (AT DEST and MIDI pressure let go at once, the AT MAPPINGS
//                                   places fade over 60 ms); a place's PROJECT follows the project's RELEASE.
// Every default leaves the pressure exactly as it was before these settings existed.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace model::aftertouch
{
inline constexpr int kSensitivityMin = 1, kSensitivityMax = 16, kSensitivityNeutral = 8;
inline constexpr int kThresholdMax = 64;
inline constexpr int kDefaultCurve = 3; // LINEAR in HARD 3 … SOFT 3

// AT RELEASE: index 0 = AUTO (the project) or PROJECT (a place); 1 = INSTANT; then the times. Stored as the index.
inline constexpr std::array<int, 15> kReleaseMs {-1, 0, 10, 25, 50, 100, 200, 350, 500, 750, 1000, 1500, 2000, 3000, 5000};
inline constexpr std::array<std::string_view, 15> kReleaseLabels {
    "AUTO", "INSTANT", "10 ms", "25 ms", "50 ms", "100 ms", "200 ms", "350 ms", "500 ms", "750 ms", "1.0 s", "1.5 s",
    "2.0 s", "3.0 s", "5.0 s"};
inline constexpr std::array<std::string_view, 15> kPlaceReleaseLabels {
    "PROJECT", "INSTANT", "10 ms", "25 ms", "50 ms", "100 ms", "200 ms", "350 ms", "500 ms", "750 ms", "1.0 s", "1.5 s",
    "2.0 s", "3.0 s", "5.0 s"};
inline constexpr int kReleaseChoices = static_cast<int>(kReleaseMs.size());

// AT ATTACK: index 0 = OFF; stored as the index (a machine setting).
inline constexpr std::array<int, 12> kAttackMs {0, 5, 10, 20, 35, 50, 75, 100, 150, 200, 300, 500};
inline constexpr std::array<std::string_view, 12> kAttackLabels {"OFF",    "5 ms",   "10 ms",  "20 ms",
                                                                  "35 ms",  "50 ms",  "75 ms",  "100 ms",
                                                                  "150 ms", "200 ms", "300 ms", "500 ms"};
inline constexpr int kAttackChoices = static_cast<int>(kAttackMs.size());

constexpr int clampIndex(int i, int n) noexcept { return i < 0 ? 0 : (i >= n ? n - 1 : i); }
// −1 = AUTO (the project) / PROJECT (a place), 0 = INSTANT, else ms.
constexpr int releaseMs(int index) noexcept
{
    return kReleaseMs[static_cast<std::size_t>(clampIndex(index, kReleaseChoices))];
}
constexpr int attackMs(int index) noexcept { return kAttackMs[static_cast<std::size_t>(clampIndex(index, kAttackChoices))]; }

// The choice nearest to a time in ms (0 = INSTANT; a negative time = AUTO / PROJECT): imports that store times.
constexpr int releaseIndexNear(int ms) noexcept
{
    if (ms < 0)
        return 0;
    int best = 1;
    for (int i = 2; i < kReleaseChoices; ++i)
    {
        const int d = kReleaseMs[static_cast<std::size_t>(i)] - ms, b = kReleaseMs[static_cast<std::size_t>(best)] - ms;
        if ((d < 0 ? -d : d) < (b < 0 ? -b : b))
            best = i;
    }
    return best;
}
} // namespace model::aftertouch
