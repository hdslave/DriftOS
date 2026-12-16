#include "gui/screens/mixer/MasterMeterParams.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <iterator>

namespace gui::screens
{
namespace
{
using Kind = ColumnSpec::Kind;

constexpr std::string_view kTimes[] = {"10 S", "30 S", "1 MIN", "2 MIN", "5 MIN"};
constexpr float kTimeSeconds[] = {10, 30, 60, 120, 300};
constexpr std::string_view kRanges[] = {"60 dB", "48 dB", "36 dB", "24 dB"};
constexpr float kRangeDb[] = {60, 48, 36, 24};
constexpr std::string_view kHolds[] = {"1 S", "2 S", "5 S", "10 S", "HOLD"};
constexpr float kHoldSeconds[] = {1, 2, 5, 10, 0};
constexpr std::string_view kMeasure[] = {"ALWAYS", "PLAYING"};
constexpr std::string_view kSources[] = {"OUTPUT", "POST FILTER", "PRE FILTER"};
constexpr float kSourceTap[] = {2, 1, 0};
constexpr std::string_view kZooms[] = {"AUTO", "0 dB", "+6 dB", "+12 dB", "+18 dB", "+24 dB"};
constexpr float kZoomDb[] = {kZoomAuto, 0, 6, 12, 18, 24};
constexpr std::string_view kTrails[] = {"0.2 S", "0.5 S", "1 S", "2 S"};
constexpr float kTrailSeconds[] = {0.2f, 0.5f, 1.0f, 2.0f};

std::size_t sz(int n) noexcept
{
    return static_cast<std::size_t>(n > 0 ? n : 0);
}
template <std::size_t N> int formatLabel(const std::string_view (&labels)[N], float v, char* buf, int n) noexcept
{
    const long k = std::lround(v);
    if (k < 0 || k >= static_cast<long>(N))
        return std::snprintf(buf, sz(n), "%s", "");
    const auto l = labels[static_cast<std::size_t>(k)];
    return std::snprintf(buf, sz(n), "%.*s", static_cast<int>(l.size()), l.data());
}
// One formatter per list: some screens format without the column's ctx (XfaderScreen passes nullptr).
int formatTime(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kTimes, v, buf, n);
}
int formatRange(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kRanges, v, buf, n);
}
int formatHold(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kHolds, v, buf, n);
}
int formatMeasure(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kMeasure, v, buf, n);
}
int formatSource(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kSources, v, buf, n);
}
int formatZoom(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kZooms, v, buf, n);
}
int formatTrail(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kTrails, v, buf, n);
}
// "−14 LUFS" (a true minus sign, as the page writes it).
int formatTarget(const void*, float v, char* buf, int n) noexcept
{
    const long l = std::lround(v);
    return l < 0 ? std::snprintf(buf, sz(n), "\xE2\x88\x92%ld LUFS", -l) : std::snprintf(buf, sz(n), "%ld LUFS", l);
}
int formatCeiling(const void*, float v, char* buf, int n) noexcept
{
    const long t = std::lround(v); // tenths of a dB
    if (t == 0)
        return std::snprintf(buf, sz(n), "0.0 dBTP");
    return std::snprintf(buf, sz(n), "\xE2\x88\x92%ld.%ld dBTP", -t / 10, -t % 10);
}

constexpr ColumnSpec enumColumn(std::string_view label, std::size_t count,
                                int (*format)(const void*, float, char*, int) noexcept) noexcept
{
    ColumnSpec c;
    c.label = label;
    c.kind = Kind::Enum;
    c.minValue = 0;
    c.maxValue = static_cast<float>(count - 1);
    c.format = format;
    return c;
}
constexpr ColumnSpec intColumn(std::string_view label, float lo, float hi,
                               int (*format)(const void*, float, char*, int) noexcept) noexcept
{
    ColumnSpec c;
    c.label = label;
    c.kind = Kind::Integer;
    c.minValue = lo;
    c.maxValue = hi;
    c.coarseStep = 1;
    c.fineStep = 1;
    c.format = format;
    return c;
}

const MeterParam kParams[] = {
    {"meter.target", intColumn("TARGET", -30, -5, &formatTarget), -14},
    {"meter.ceiling", intColumn("TP CEILING", -60, 0, &formatCeiling), -10},
    {"meter.time", enumColumn("HISTORY", std::size(kTimes), &formatTime), 2},
    {"meter.range", enumColumn("RANGE", std::size(kRanges), &formatRange), 0},
    {"meter.hold", enumColumn("PEAK HOLD", std::size(kHolds), &formatHold), 1},
    {"meter.measure", enumColumn("MEASURE", std::size(kMeasure), &formatMeasure), 0},
    {"meter.source", enumColumn("SOURCE", std::size(kSources), &formatSource), 0},
    {"meter.field", enumColumn("RANGE", std::size(kRanges), &formatRange), 2},
    {"meter.zoom", enumColumn("ZOOM", std::size(kZooms), &formatZoom), 0},
    {"meter.trail", enumColumn("TRAIL", std::size(kTrails), &formatTrail), 1},
};

template <std::size_t N> float pick(const float (&table)[N], float index) noexcept
{
    const long i = std::lround(index);
    return table[static_cast<std::size_t>(i < 0 ? 0 : (i >= static_cast<long>(N) ? static_cast<long>(N) - 1 : i))];
}
} // namespace

std::span<const MeterParam> meterParams() noexcept
{
    return kParams;
}
const MeterParam* meterParam(std::string_view key) noexcept
{
    for (const auto& p : kParams)
        if (p.key == key)
            return &p;
    return nullptr;
}
float meterTimeSeconds(float index) noexcept
{
    return pick(kTimeSeconds, index);
}
float meterRangeDb(float index) noexcept
{
    return pick(kRangeDb, index);
}
float meterHoldSeconds(float index) noexcept
{
    return pick(kHoldSeconds, index);
}
float meterTrailSeconds(float index) noexcept
{
    return pick(kTrailSeconds, index);
}
float meterZoomDb(float index) noexcept
{
    return pick(kZoomDb, index);
}
int meterSourceTap(float index) noexcept
{
    return static_cast<int>(pick(kSourceTap, index));
}
std::string_view meterSourceName(int tap) noexcept
{
    return kSources[static_cast<std::size_t>(std::clamp(2 - tap, 0, 2))];
}
} // namespace gui::screens
