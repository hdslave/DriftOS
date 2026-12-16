// MASTER METER's knobs (screens `mixer.meter` and `mixer.image`): the meter.* preferences the GUI declares here
// (labels, ranges, formats) and the app serves and keeps in the settings file (app/views/frame/MasterMeterViews.cpp):
//
//   meter.target   TARGET      the loudness to aim for, −30 … −5 LUFS (1 LU steps; default −14)
//   meter.ceiling  TP CEILING  the highest true peak allowed, −6.0 … 0.0 dBTP in tenths (value ×10; default −1.0)
//   meter.time     HISTORY     the graph's width: 10 S, 30 S, 1 MIN, 2 MIN, 5 MIN (default 1 MIN)
//   meter.range    RANGE       the level meters' span below 0 dBFS: 60, 48, 36, 24 dB (default 60; less is finer)
//   meter.hold     PEAK HOLD   how long the held peak and the clip lamp stay: 1 S, 2 S, 5 S, 10 S, HOLD (until RESET)
//   meter.measure  MEASURE     when INTEGRATED, the range and the maxima grow: ALWAYS or PLAYING (the sequencer runs)
// STEREO IMAGE's own (it shares PEAK HOLD, for the field's outline, and MEASURE):
//   meter.source   SOURCE      the point of the master it looks at: OUTPUT, POST FILTER, PRE FILTER (default OUTPUT)
//   meter.field    RANGE       the stereo field's span below its edge at −10 dBFS: 60, 48, 36, 24 dB (default 36)
//   meter.zoom     ZOOM        the vectorscope's gain: AUTO (follows the peaks), 0, +6, +12, +18, +24 dB
//   meter.trail    TRAIL       how long the vectorscope's points glow: 0.2 S, 0.5 S, 1 S, 2 S (default 0.5 S)
#pragma once

#include "gui/core/ColumnSpec.h"
#include "gui/core/ScreenHost.h"

#include <span>
#include <string_view>

namespace gui::screens
{
struct MeterParam
{
    std::string_view key;
    ColumnSpec column;
    float defaultValue;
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
float meterTimeSeconds(float index) noexcept; // HISTORY
float meterRangeDb(float index) noexcept;     // RANGE: the span below 0 dBFS
float meterHoldSeconds(float index) noexcept; // PEAK HOLD; 0 = HOLD (until RESET)
float meterTrailSeconds(float index) noexcept; // TRAIL
inline constexpr float kZoomAuto = -1.0f;
float meterZoomDb(float index) noexcept;      // ZOOM; kZoomAuto = AUTO
int meterSourceTap(float index) noexcept;     // SOURCE: the view's tap, 0 = PRE FILTER … 2 = OUTPUT
std::string_view meterSourceName(int tap) noexcept;
inline float meterCeilingDb(float tenths) noexcept { return tenths * 0.1f; }
} // namespace gui::screens
