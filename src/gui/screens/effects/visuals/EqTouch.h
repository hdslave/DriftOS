// Touch-draggable EQ band handle geometry, per-effect parameter mapping, and drag session controller for
// 2 BAND EQ ("eq2", 2 bands), PARAMETRIC EQ ("parameq", 4 bands), and CHANNEL EQ ("channeleq", 5 bands).
// Shared between the curve renderer (ResponseCurves.cpp) and EffectPanel (EffectScreens.cpp) so handle layout,
// hit testing, and coordinate-to-parameter inversion stay locked to the exact same pixel grid.
#pragma once

#include "base/StepMask.h"

#include "base/FxSlot.h"
#include "gui/core/UiState.h"
#include "gui/screens/effects/visuals/VisualModel.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace gui::screens::fxvis
{
inline constexpr int kBandColours[] = {4, 8, 11, 15}; // track palette indices, shared by tabs and graph
inline constexpr float kEqHandleRadius = 14.0f; // Ø 28 lpx circular handle badge
inline constexpr float kEqHotRadius = 17.0f;    // Ø 34 lpx outer ring while dragged
inline constexpr float kEqHitRadius = 34.0f;    // ≈ 21.25 physical px on 800×480
inline constexpr float kEqMinSep = 32.0f;       // horizontal spread between coinciding handles at rest
inline constexpr float kEqDbScale = 3.2f;       // lpx per dB (matches EqCurve plot scale)
inline constexpr float kEqPadY = 18.0f;         // top/bottom inner padding so hot ring stays inside zone

inline constexpr float eqPlotX0(RectF zone) noexcept { return zone.x + 24.0f; }
inline constexpr float eqPlotX1(RectF zone) noexcept { return zone.x + zone.w - 24.0f; }
inline constexpr float eqZeroY(RectF zone) noexcept { return zone.y + zone.h * 0.5f; }

// The extended graph uses the available height for ±20 dB with a 12 lpx margin at both ends.
// Keep the same transform for the curves, the handles and the inverse touch coordinates.
inline constexpr float eqDbScale(RectF zone) noexcept
{
    return zone.h > kZone.h ? (zone.h - 24.0f) / 40.0f : kEqDbScale;
}

// Unclamped curve-coordinate mapping between (freqNorm [0..1] over 20 Hz–20 kHz log, totalDb) and canvas (x, y).
void eqPos(RectF zone, float freqNorm, float totalDb, float& x, float& y) noexcept;
void eqFromPos(RectF zone, float x, float y, float& freqNorm, float& totalDb) noexcept;

// Laid-out handle centres inside `zone`: clamped within plot bounds, with deterministic ordered horizontal
// separation at rest (when `m.dragBand < 0`) so coinciding bands stay individually visible and grabbable.
void eqLayoutHandles(RectF zone, const VisualModel& m, std::array<float, VisualModel::kMaxBands>& hx,
                     std::array<float, VisualModel::kMaxBands>& hy) noexcept;

// Nearest handle index within kEqHitRadius of canvas point (x, y), or -1 on miss / outside zone margin.
int eqHitHandle(RectF zone, const VisualModel& m, float x, float y) noexcept;

// Indices into the normal/SHIFT rows, or allKnobs for a paged EQ. -1 means absent.
struct EqBandColumns
{
    int freq = -1;
    int gain = -1;
    int output = -1;
};

int eqBandCount(std::string_view effect) noexcept;
inline bool eqSupportsTouch(std::string_view effect) noexcept { return eqBandCount(effect) > 0; }
EqBandColumns eqBandColumns(std::string_view effect, int band) noexcept;
bool eqBandHasGain(std::string_view effect, int band, const std::array<int, 4>& options) noexcept;
std::string_view eqBandTag(std::string_view effect, int band) noexcept;
std::string_view eqBandPrefix(std::string_view effect, int band) noexcept;

// Bijective mapping between each effect's normalized parameter [0..1] and the curve's 20 Hz..20 kHz log axis / dB.
// On CHANNEL EQ, LO CUT = 0 (OFF) sits one step left of 20 Hz and HI CUT = 1 (OFF) sits one step right of 20 kHz
// so grabs have zero jump and cuts sweep cleanly OFF ↔ ON across all 101 steps (0..100).
float eqFreqToNorm(std::string_view effect, int band, float value01) noexcept;
float eqFreqFromNorm(std::string_view effect, int band, float norm, float fallback01) noexcept;
float eqGainDb(std::string_view effect, int band, float value01) noexcept;
float eqGainFromDb(std::string_view effect, int band, float totalDb, float outDb, float fallback01) noexcept;
float eqOutputGainDb(std::string_view effect, float outputVal01) noexcept;

// Active touch-drag session locked to (slot, scene, pattern, track, effect, heldSteps) so scene/pattern/track/effect/
// bus/step changes or conflicting hardware encoder turns cancel the drag cleanly without jumping or mutating the wrong
// target. Keys are copied into FixedText buffers and `effect` is canonicalized to a static literal (zero heap, no
// dangling views).
struct EqDrag
{
    int band = -1;
    base::FxSlot slot = base::FxSlot::Fx1;
    int scene = -1;
    int pattern = -1;
    int track = -1;
    std::string_view effect{};
    base::StepMask heldSteps = 0;
    std::uint64_t gesture = 0; // monotonic nonzero id for this drag session (coalesces multi-axis step locks)
    std::uint32_t popupSerial = 0;
    bool hasGain = true;
    FixedText<40> freqKey{};
    FixedText<40> gainKey{};
    FixedText<40> outputKey{};
    float grabDx = 0.0f;
    float grabDy = 0.0f;

    bool active() const noexcept { return band >= 0 && ! effect.empty() && ! freqKey.view().empty(); }
    void end() noexcept { *this = {}; }

    bool matches(base::FxSlot curSlot, int curScene, int curPattern, int curTrack, std::string_view curEffect,
                 base::StepMask curHeldSteps, std::uint32_t curPopupSerial) const noexcept
    {
        return active() && curSlot == slot && curScene == scene && curPattern == pattern && curTrack == track &&
               curEffect == effect && curHeldSteps == heldSteps && curPopupSerial == popupSerial;
    }

    // True when an external edit (hardware encoder) modifies a parameter anchoring this drag: the dragged band's
    // own freq/gain, or CHANNEL EQ's OUTPUT GAIN. Unrelated knobs (e.g. band Q / MID Q) do not conflict.
    bool conflictsWithKey(std::string_view key) const noexcept
    {
        if (! active() || key.empty())
            return false;
        if (key == freqKey.view())
            return true;
        if (hasGain && ! gainKey.view().empty() && key == gainKey.view())
            return true;
        if (! outputKey.view().empty() && key == outputKey.view())
            return true;
        return false;
    }

    void start(RectF zone, int hitBand, base::FxSlot curSlot, int curScene, int curPattern, int curTrack,
               std::string_view curEffect, base::StepMask curHeldSteps, std::uint32_t curPopupSerial, bool bandGain,
               std::string_view fKey, std::string_view gKey, std::string_view oKey, float freqVal01, float gainVal01,
               float outDb, float x, float y) noexcept;

    void valuesAt(RectF zone, float x, float y, float outDb, float curFreq01, float curGain01, float& outFreq01,
                  float& outGain01) const noexcept;
};
} // namespace gui::screens::fxvis
