// What OSCILLOSCOPE's WAVE and STEREO IMAGE's small picture of it share: the inks of the two traces, the gain they are
// drawn at and a trace (ScopeTrace.h) as rectangles.
#pragma once

#include "gui/core/ScreenHost.h"
#include "gui/render/DrawList.h"
#include "gui/screens/mixer/ScopeTrace.h"
#include "gui/screens/mixer/ScopeView.h"
#include "gui/theme/Theme.h"

#include <cmath>
#include <cstdint>

namespace gui::screens::metering
{
inline constexpr float kAutoReach = 0.85f; // AUTO: how much of the way to a lane's edge the peaks reach

// A gain on its way: to GAIN, or AUTO: the peaks reach `full` of the way to the edge; back at once from a louder
// one, forward slowly.
struct ScopeGain
{
    float db = 0.0f, reach = 0.0f;
    float linear() const noexcept { return std::pow(10.0f, db / 20.0f); }
    // `gainDb`: GAIN's (kZoomAuto = AUTO). True: it has not got there yet.
    bool glide(float gainDb, float peak, float full, float seconds, bool snap) noexcept;
};

// The first trace has its track's colour or the accent, the second its track's, or the text's where that is too near
// the first's.
std::uint32_t scopeInk(ScreenHost* host, const tokens::Palette& p, const ScopeView& v, int trace);

// One of the two traces in `lane`, full scale at its edges at a gain of 1 (linear); its columns are `column` lpx wide.
void scopeCurve(DrawList& dl, const ScopeTrace& traces, int trace, RectF lane, std::uint32_t ink, float gain, float px,
                float column);
} // namespace gui::screens::metering
