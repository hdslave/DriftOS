// MASTER METER's knobs: the meter.* preferences the GUI
// declares here (labels, ranges, formats) and the app serves and keeps in the settings file
// (app/views/frame/MasterMeterViews.cpp):
//
//   meter.target   TARGET      the loudness to aim for, −30 … −5 LUFS (1 LU steps; default −14)
//   meter.ceiling  TP CEILING  the highest true peak allowed, −6.0 … 0.0 dBTP in tenths (value ×10; default −1.0)
//   meter.time     HISTORY     the graph's width: 10 S, 30 S, 1 MIN, 2 MIN, 5 MIN (default 1 MIN)
//   meter.range    RANGE       the level meters' span below 0 dBFS: 60, 48, 36, 24 dB (default 60; less is finer)
//   meter.hold     PEAK HOLD   how long the held peak and the clip lamp stay: 1 S, 2 S, 5 S, 10 S, HOLD (until RESET)
//   meter.measure  MEASURE     when INTEGRATED, the range and the maxima grow: ALWAYS or PLAYING (the sequencer runs)
// On the SHIFT page of both pages:
//   meter.output   METER       the signal measured: MAIN OUT, DRIFTNET (the master DriftNet sends), TRACK 1 … 16 (after the
//                              fader), EXT IN 1-2 (the unit's inputs). A session value: a start measures MAIN OUT again
// STEREO IMAGE's own (it shares PEAK HOLD, for the field's outline, and MEASURE):
//   meter.source   SOURCE      the point of the master it looks at: OUTPUT, POST FILTER, PRE FILTER (default OUTPUT)
//   meter.field    RANGE       the stereo field's span below its edge at −10 dBFS: 60, 48, 36, 24 dB (default 36)
//   meter.zoom     ZOOM        the goniometer's gain: AUTO (follows the peaks), 0, +6, +12, +18, +24 dB
//   meter.trail    TRAIL       how long the goniometer's points glow: 0.2 S, 0.5 S, 1 S, 2 S (default 0.5 S)
//   meter.fieldView            what its large panel shows, changed by a touch on it: FIELD (default) or GONIOMETER
// TUNER and SPECTRUM share METER and A4 (400 … 480 Hz, default 440) and CHANNEL (stereo power, left or right).
// SPAN sets the tuner's reach, LOCK the tolerance in cents. RANGE sets the spectrum's depth below 0 dBFS.
// CURSOR is local to the session. Zero follows the peak, 1 … 361 inspect the bands from low to high.
// OSCILLOSCOPE's controls, with their own trail independent of STEREO IMAGE (whose small picture of it has TIME and GAIN
// on its strip and follows INPUT 2, TRIGGER and CHANNEL):
//   meter.scope1       INPUT 1  METER's own value (the pages look at the same signal)
//   meter.scope2       INPUT 2  OFF, or one of the same signals. A session value
//   meter.scopeView    VIEW     WAVE (a lane each), OVERLAY (one over the other), PHASE (compare), XY (art)
//   meter.scopeTime    TIME     the width of the screen: 5 MS … 1 S (default 20 MS); from 200 MS on it rolls
//   meter.scopeGain    GAIN     AUTO (follows the peaks), 0, +6, … +36 dB
//   meter.scopeTrail   TRAIL    PHASE and XY beam lifetime: 1 FRAME, then 20 ms to 2 s (default 80 ms)
//   meter.scopeTrigger TRIGGER  the trace whose rise through zero the picture stands on: INPUT 1, INPUT 2, or FREE
//   meter.scopeChannel CHANNEL  with both inputs set, what of each is shown: L + R, LEFT, RIGHT
//   meter.scopeFlipX   FLIP X   mirror the XY picture horizontally (default off)
//   meter.scopeFlipY   FLIP Y   mirror the XY picture vertically (default off)
#pragma once

#include "gui/core/ColumnSpec.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/mixer/MasterMeterView.h"

#include <span>
#include <string_view>

namespace gui::screens
{
struct MeterParam
{
    std::string_view key;
    ColumnSpec column;
    float defaultValue;
    bool session = false; // not kept in the settings file
    std::string_view same {}; // another key whose value this one is
};
std::span<const MeterParam> meterParams() noexcept;
const MeterParam* meterParam(std::string_view key) noexcept;
inline const ColumnSpec* meterColumn(std::string_view key) noexcept
{
    const auto* p = meterParam(key);
    return p != nullptr ? &p->column : nullptr;
}
// A meter.* value; the default when the host does not serve the key.
inline float meterValue(ScreenHost* host, std::string_view key) noexcept
{
    if (host != nullptr && host->values().spec(key) != nullptr)
        return host->values().get(key, 0);
    const auto* p = meterParam(key);
    return p != nullptr ? p->defaultValue : 0.0f;
}

// What the enum values mean.
float meterSpanCents(float index) noexcept;
float meterLockCents(float index) noexcept;
float meterBandHz(int column) noexcept; // zero-based log frequency axis
float meterDepthDb(float index) noexcept;
float meterTimeSeconds(float index) noexcept; // HISTORY
float meterRangeDb(float index) noexcept;     // RANGE: the span below 0 dBFS
float meterHoldSeconds(float index) noexcept; // PEAK HOLD; 0 = HOLD (until RESET)
float meterTrailSeconds(float index) noexcept; // TRAIL
inline constexpr float kZoomAuto = -1.0f;
float meterZoomDb(float index) noexcept;      // ZOOM; kZoomAuto = AUTO
// METER: what it picks, and the track (1-based; 0 = none).
struct MeterOutput
{
    MeterSignal signal = MeterSignal::MainOut;
    int track = 0;
};
MeterOutput meterOutput(float index) noexcept;
int meterSourceTap(float index) noexcept;     // SOURCE: the view's tap, 0 = PRE FILTER … 2 = OUTPUT
std::string_view meterSignalName(MeterSignal signal, int track) noexcept; // as the METER knob writes it
// OSCILLOSCOPE.
enum class ScopeMode
{
    Wave,
    Overlay,
    Phase,
    XY
};
bool scopePaired(float index) noexcept;           // INPUT 2 is not OFF
MeterOutput scopeSecond(float index) noexcept;    // what it picks then
ScopeMode scopeMode(float index) noexcept;        // VIEW
// 1 FRAME: one display refresh, about 17 ms on the unit's 59.5 Hz panel and 8.3 ms at 120 Hz. The oscilloscope
// page resolves it to the refresh it measured (ScopePace.h), so the last frame is gone before the next is shown.
inline constexpr float kScopeTrailFrame = 0.0f;
float scopeTrailSeconds(float index) noexcept;    // TRAIL, for the oscilloscope; kScopeTrailFrame = 1 FRAME
double scopeSeconds(float index) noexcept;        // TIME
float scopeGainDb(float index) noexcept;          // GAIN; kZoomAuto = AUTO
int scopeTrigger(float index) noexcept;           // TRIGGER: the trace, −1 = FREE
// A tap's name on the pages: PRE FILTER, POST FILTER, and the measured signal's own (OUTPUT, DRIFTNET, TRACK 3, EXT IN).
std::string_view meterSourceName(int tap, MeterSignal signal, int track) noexcept;
inline float meterCeilingDb(float tenths) noexcept { return tenths * 0.1f; }
} // namespace gui::screens
