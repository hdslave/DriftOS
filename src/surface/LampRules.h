// Lamp and colour rules of the panel (plan §12.3; ported from v1 io/controllers/LampRules, spec 03-ui/control-surface.md
// Part 3, UI-150…161): the lamp states (off, on, dim, faint, blink 2 Hz / 6 Hz, flash, pulse), the fixed signal colours,
// the LED palettes of the track colours, the brightness preference, and the per-group rules that turn transport, mode
// and sequence facts into lamp states. surface/LampModel fills a LampFrame with these rules once per UI frame; apply()
// resolves every lamp at `nowMs` and stages it on the hal::Panel.
//
// The pads follow one brightness ladder in every pad mode (padLamp, own-design over UI-151/152):
//   off      the track is muted, soloed or not (the corrections list, A p.83: a muted pad is not lit as audible);
//            SLICE: also a pad without a slice. MUTE LED BRIGHTNESS can light a muted pad instead, steadily at one of
//            kMutedPadLevels
//   faint    the track is silent because another track is soloed — the smallest light that still shows
//   dim      audible, not selected, empty or not (SLICE: a slice; SCALE: a note that is not a root)
//   on       the selected track (SCALE: a root note) in its full colour
//   pulse    a soloed track breathes between its level and full
//   flash    a hit jumps to full white and eases back to the state above within 1 s; a silent pad, or an empty track's
//            pad in PLAY / TRACK / MUTE / solo (it plays nothing), never flashes
//
// An empty track lights like any other, so muting it shows on its pad too.
//
// Device-independent and allocation-free; resolve() is a few multiplies per lamp. Message thread.
#pragma once

#include "base/Limits.h"
#include "base/TrackPalette.h"
#include "hal/Controls.h"

#include <array>
#include <cstdint>
#include <span>

namespace hal
{
class Panel;
}

namespace surface
{
// Level: a steady `level`. Pulse: breathes between `level` and full over kPulseMs, in phase for every lamp.
enum class LampMode : std::uint8_t { Off, On, Dim, BlinkSlow, BlinkFast, Flash, Faint, Level, Pulse };

struct LampState
{
    LampMode mode = LampMode::Off;
    std::uint32_t rgb = 0xFFFFFF;   // 0xRRGGBB (mono lamps: any non-zero colour = lit)
    double sinceMs = 0;             // flash start; blink phase origin
    std::uint8_t level = 255;       // Level: the level; Pulse: the lowest level; Flash: the level it settles at
    LampMode settle = LampMode::On; // Flash: the state it fades back to; BlinkSlow: Dim = dim between blinks
    std::uint32_t dimRgb = 0;       // the colour's own dim light (LedColour::dim); 0 = rgb at kDimLevel
    bool operator== (const LampState&) const noexcept = default;
};

struct LampOutput
{
    std::uint32_t rgb = 0;
    std::uint8_t level = 0; // 0 = off … 255 = full
};

enum class LampBrightness : std::uint8_t { Normal, Dimmed1, Dimmed2, Dimmed3 }; // UI-159 (`lamps.brightness`)

namespace lampcolour // UI-160 fixed signal colours (own values; the reference's were not recovered)
{
inline constexpr std::uint32_t white = 0xFFFFFF, blue = 0x2050FF, red = 0xFF1E28, green = 0x28F03C, amber = 0xFFB020;
}

// PAD PALETTE (`lamps.padPalette`): how the pads' and step keys' RGB LEDs show the 16 PAD COLORs (base/TrackPalette.h,
// generated). The screen's colours are the theme's own and do not change with it.
//   Stock   the stock unit's colours, the default
//   Soft    SP-16 CLASSIC's strips as light: paler
//   Amber   every pad in stock's amber, so only the light level tells pads apart; not white, which marks hits, the
//           playhead and the ends of a track's loop
enum class PadPalette : std::uint8_t { Stock, Soft, Amber };
inline constexpr int kPadPalettes = 3;

struct LedColour
{
    std::uint32_t rgb = 0; // fully on, 0xRRGGBB
    std::uint32_t dim = 0; // the light of a dim pad, as the panel is driven at full level; 0 = rgb at kDimLevel
};
constexpr LedColour ledColour(int colourIndex, PadPalette palette = PadPalette::Stock) noexcept
{
    constexpr std::size_t kAmber = 3; // PAD COLOR AMBER
    const auto n = palette == PadPalette::Amber ? kAmber
                                                : static_cast<std::size_t>(colourIndex) % base::kStockLedColours.size();
    if (palette == PadPalette::Soft)
        return {base::kSoftLedColours[n], 0};
    return {base::kStockLedColours[n], base::kStockLedDimColours[n]};
}

inline constexpr double kBlinkSlowHz = 2.0, kBlinkFastHz = 6.0; // UI-150
inline constexpr double kFlashMs = 1000.0;                      // UI-151: back to the base colour in about 1 s
inline constexpr double kPulseMs = 1500.0;                      // a soloed pad's breath (own)
// "dim" ≈ 35 % (own). A colour with a dim light of its own (LampState::dimRgb) shows that light at this level and goes
// from it to the full colour above. Below, that light counts as kOwnDimLevel (stock's strongest dim channel is mostly
// 22 of 74 steps), so FAINT and MUTE LED BRIGHTNESS are as bright in one palette as in another.
inline constexpr std::uint8_t kDimLevel = 90, kOwnDimLevel = 76;
inline constexpr std::uint8_t kFaintLevel = 6;                  // the smallest light that still shows (v1 feedback)
inline constexpr std::uint8_t kPulseSelectedLevel = 170;        // a selected soloed pad breathes near full (own)
// MUTE LED BRIGHTNESS (`lamps.mutedBrightness`, own): a muted pad's level for OFF (the default), FAINT, LOW, MEDIUM and
// HIGH. Each step doubles the one before, so the steps look even, and HIGH stays near half of kDimLevel, so a muted pad
// never looks like an audible one. FAINT is the light a pad a solo elsewhere silences keeps, so under a solo a muted pad
// is dark whatever the setting (padLamp).
inline constexpr std::array<std::uint8_t, 5> kMutedPadLevels = {0, kFaintLevel, 12, 24, 48};
constexpr std::uint8_t mutedPadLevel(int setting) noexcept // the setting's index → the level (out of range: OFF)
{
    return setting > 0 && setting < static_cast<int>(kMutedPadLevels.size())
               ? kMutedPadLevels[static_cast<std::size_t>(setting)]
               : std::uint8_t {0};
}

LampOutput resolve(const LampState&, double nowMs, LampBrightness = LampBrightness::Normal) noexcept;

// One state per control (only controls with a lamp are sent).
struct LampFrame
{
    std::array<LampState, hal::kControlCount> lamps {};
    LampState& operator[] (hal::Control c) noexcept { return lamps[static_cast<std::size_t>(c)]; }
    const LampState& operator[] (hal::Control c) const noexcept { return lamps[static_cast<std::size_t>(c)]; }
};

// Resolves and commits the panel lamps. Returns true while any lamp has a timed animation.
bool apply(const LampFrame&, double nowMs, LampBrightness, hal::Panel&);

// ---- rules ----

enum class LampPadMode : std::uint8_t { Play, Track, Mute, Slice, Scale, Solo }; // Solo: MUTE held
enum class StripMode : std::uint8_t { Pitch, Repeat, User1, User2, Scratch = 4 };

// UI-156: pad-mode keys white while on; REC red while armed, blinking during the pre-count, dim otherwise; PLAY green
// while running, blinking while paused; STOP white while stopped, dim otherwise (own); SCENE / PATTERN white while on;
// HOLD lit; ACTIVE red; strip MODE indicators one-hot; OVER.
struct ModeLamps
{
    LampPadMode padMode = LampPadMode::Play;
    double muteHeldSinceMs = -1; // MUTE held (solo): the key blinks fast from then; < 0 = not held
    bool recArmed = false, recWaiting = false, playing = false, paused = false;
    bool sceneMode = false, patternMode = false, hold = false, afsActive = false, over = false;
    StripMode stripMode = StripMode::Pitch;
};
void modeLamps(const ModeLamps&, LampFrame&) noexcept;

// UI-157: the 8 strip LEDs (bottom → top), bit i = LED i: the mask the engine and the screens use too
// (domain::Performer::stripLeds, model::ribbon::ledMask: the touched position, the held one under HOLD).
void stripLamps(std::uint8_t mask, LampFrame&) noexcept;

// UI-151/152: one pad by the ladder above.
struct PadLamp
{
    bool hasContent = false;
    std::uint32_t rgb = 0;
    double lastHitMs = -1e12; // ≤ −1e11 = never
    bool selected = false;
    bool muted = false;
    bool inSlices = true; // SLICE: the pad holds a slice of the selected track
    bool root = true;     // SCALE: a root note
    bool soloed = false;
    bool anySolo = false;
    std::uint8_t mutedLevel = 0; // a muted pad's level (mutedPadLevel of MUTE LED BRIGHTNESS); 0 = off
    std::uint32_t dimRgb = 0;    // LedColour::dim of the pad's colour
};
LampState padLamp(LampPadMode, const PadLamp&) noexcept;

// PAD TRIG FLASH: when each track was last triggered, from the engine's per-track hit counters (NoteRouter::hits: On /
// Half from steps, MIDI, REPEAT and pads; they wrap). observe() once per lamp frame: a counter that moved since the last
// call was hit about now. The first call, and a call whose block count went back (a new engine counts from 0), only
// set the baseline, so neither flashes. trigMs(t) is that time while the flash runs (kFlashMs), else ≤ −1e11.
class TrigFlashes
{
public:
    void observe(std::span<const std::uint16_t, base::kTracks> hits, std::uint64_t blocks, double nowMs) noexcept;
    double trigMs(int track, double nowMs) const noexcept;

private:
    std::array<std::uint16_t, base::kTracks> hits_ {};
    std::array<double, base::kTracks> atMs_ {};
    std::uint64_t blocks_ = 0;
    bool seen_ = false;
};

// UI-153: the step keys of the shown bar on the selected track (step entry). trig per step: 0 none, 1 FULL (on),
// 2 HALF (dim), 3 PARAM. A locked trigger breathes in the track colour. On steps without a note, motion bit k
// lights key k + 1 dim white (PARAM, locks or recorded movement when MOTION STEP LEDS is ON).
// playStep = 1…16 within the shown bar while playing, else 0. The playhead always wins (bright white).
void sequenceStepLamps(std::span<const std::uint8_t, 16> trig, std::uint16_t locked, std::uint16_t motion,
                       LedColour track, int playStep, LampFrame&) noexcept;
// UI-154/161: PATTERN mode (the current scene's patterns) and SCENE mode (scenes): one state per key (Chained: a
// pattern of the pattern chain, dim white).
enum class SlotState : std::uint8_t { Empty, Recorded, Current, Pending, Chained };
void slotStepLamps(std::span<const SlotState, 16> slots, std::span<const LedColour, 16> colours,
                   LampFrame&) noexcept;
// UI-154 pattern-length mode: every step key white, BAR keys 1…bars blue.
void lengthModeLamps(LampFrame&) noexcept;
// POLYMETER's TRACK LENGTH mode: the shown bar's steps inside the selected track's loop in the track colour, its first
// and last step white (bit k = step key k + 1), the others off.
void trackLengthLamps(std::uint16_t inLoop, std::uint16_t ends, LedColour track, LampFrame&) noexcept;
// UI-155: BAR keys lit inside the pattern length, the shown bar brighter; the position lamp shows the playing bar and
// pulses on the beat (beatPhase 0…1, on for the first half).
void barLamps(int lengthBars, int shownBar, int playingBar, double beatPhase, bool lengthMode, LampFrame&) noexcept;
// BAR MODE 4 BARS (stock, UI-154 / UI-155): the BAR keys lit white inside the pattern length, the shown bar full and the
// others dim (LENGTH mode: blue up to the length); the position lamp of the playing bar pulses green on the beat
// (playingBar 0 = not playing).
void stockBarLamps(int lengthBars, int shownBar, int playingBar, double beatPhase, bool lengthMode, LampFrame&) noexcept;
} // namespace surface
