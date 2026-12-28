// Touch control geometry and drag session for MULTI MODE FILTER's response diagram (filterCurve, ResponseCurves.cpp).
// The cut-off line is the handle: a horizontal drag moves CUT OFF on the 20 Hz–20 kHz log axis, a vertical drag moves
// RESONANCE (Q 0.2–10; the plot's dB scale turns the finger's travel into a Q ratio), and while a step is held the
// drag writes the same two parameters as step locks. The handle is the circle on the cut-off line at the response
// curve; hit testing takes a band around the whole line so it is easy to grab on the panel's touch screen.
#pragma once

#include "base/StepMask.h"

#include "base/FxSlot.h"
#include "gui/core/UiState.h"
#include "gui/screens/effects/visuals/VisualModel.h"

#include <cstdint>
#include <string_view>

namespace gui::screens::fxvis
{
inline constexpr int kFilterPoints = 256;
inline constexpr float kFilterZeroOffset = 64.0f; // 0 dB line, zone.y + 64
inline constexpr float kFilterFloorMargin = 8.0f;
inline constexpr float kFilterPerDb = 2.5f; // lpx per dB (FilterCurve plot scale)
inline constexpr float kFilterHandleRadius = 11.0f;
inline constexpr float kFilterHotRadius = 15.0f;
inline constexpr float kFilterHitHalfWidth = 30.0f; // lpx around the cut-off line
inline constexpr float kFilterQMin = 0.2f, kFilterQMax = 10.0f;
inline constexpr int kFilterCutoffSteps = 1000; // fx.filter.cutoff grid [0, 1001)
inline constexpr int kFilterQSteps = 98; // fx.filter.q grid [2, 101)

float filterFrequencyAt(int i) noexcept; // 20 Hz … 20 kHz log over kFilterPoints
int filterPointAt(float hz) noexcept;     // the point nearest hz, clamped
inline float filterZeroY(RectF zone) noexcept { return zone.y + kFilterZeroOffset + (zone.h - kZone.h) * 0.5f; }
inline float filterFloorY(RectF zone) noexcept { return zone.bottom() - kFilterFloorMargin; }
float filterFrequencyFrom01(float v) noexcept; // 20 · 1000^v
float filter01FromFrequency(float hz) noexcept;
float filterQFrom01(float v) noexcept; // 0.2 + 9.8v
float filter01FromQ(float q) noexcept;
// The plot's lpx-per-dB scale for this model: kFilterPerDb, or finer when a peak would pass the top (FilterCurve).
float filterPlotPerDb(RectF zone, const VisualModel& m) noexcept;

struct FilterHandlePos
{
    float x = 0, y = 0;
};
FilterHandlePos filterHandlePos(RectF zone, const VisualModel& m) noexcept;
bool filterHitLine(RectF zone, const VisualModel& m, float x, float y) noexcept;

// Active touch-drag session locked to (slot, scene, pattern, track, effect, heldSteps, popupSerial): scene/pattern/
// track/effect/bus/step changes or a conflicting encoder turn cancel the drag cleanly without jumping or mutating the
// wrong target. Keys are copied into FixedText buffers and `effect` is a static literal (zero heap, no dangling views).
struct FilterDrag
{
    base::FxSlot slot = base::FxSlot::Fx1;
    int scene = -1;
    int pattern = -1;
    int track = -1;
    std::string_view effect{};
    base::StepMask heldSteps = 0;
    std::uint64_t gesture = 0; // monotonic nonzero id for this drag session (coalesces multi-axis step locks)
    std::uint32_t popupSerial = 0;
    FixedText<40> cutoffKey{};
    FixedText<40> qKey{};
    float grabDx = 0.0f;
    float startY = 0.0f;
    float startQ = 1.0f;
    float perDb = kFilterPerDb;

    bool active() const noexcept
    {
        return ! effect.empty() && ! cutoffKey.view().empty() && ! qKey.view().empty();
    }
    void end() noexcept { *this = {}; }

    bool matches(base::FxSlot curSlot, int curScene, int curPattern, int curTrack, std::string_view curEffect,
                 base::StepMask curHeldSteps, std::uint32_t curPopupSerial) const noexcept
    {
        return active() && curSlot == slot && curScene == scene && curPattern == pattern && curTrack == track &&
               curEffect == effect && curHeldSteps == heldSteps && curPopupSerial == popupSerial;
    }

    bool conflictsWithKey(std::string_view key) const noexcept
    {
        return active() && ! key.empty() && (key == cutoffKey.view() || key == qKey.view());
    }

    void start(RectF zone, const VisualModel& hitModel, base::FxSlot curSlot, int curScene, int curPattern,
               int curTrack, std::string_view curEffect, base::StepMask curHeldSteps, std::uint32_t curPopupSerial,
               std::string_view cKey, std::string_view qKeyView, float cutoff01, float q01, float x, float y) noexcept;

    void valuesAt(RectF zone, float x, float y, float curCutoff01, float curQ01, float& outCutoff01,
                  float& outQ01) const noexcept;
};
} // namespace gui::screens::fxvis
