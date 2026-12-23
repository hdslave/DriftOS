#include "gui/screens/mixer/MasterMeterParams.h"

#include "base/Limits.h"
#include "gui/screens/mixer/AnalysisView.h"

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
constexpr std::string_view kFieldViews[] = {"FIELD", "GONIOMETER"};
constexpr std::string_view kAnalysisChannels[] = {"STEREO", "LEFT", "RIGHT"};
constexpr std::string_view kTunerViews[] = {"NEEDLE", "STROBE"};
constexpr std::string_view kSpans[] = {"50 ct", "25 ct", "10 ct", "5 ct"};
constexpr float kSpanCents[] = {50, 25, 10, 5};
constexpr std::string_view kLocks[] = {"0.1 ct", "0.5 ct", "1 ct", "2 ct", "5 ct"};
constexpr float kLockCents[] = {0.1f, 0.5f, 1, 2, 5};
constexpr std::string_view kDepths[] = {"48 dB", "72 dB", "96 dB", "120 dB"};
constexpr float kDepthDb[] = {48, 72, 96, 120};
constexpr std::string_view kScopeViews[] = {"WAVE", "OVERLAY", "PHASE", "XY"};
constexpr std::string_view kScopeTrails[] = {"1 FRAME", "20 MS",  "40 MS", "80 MS",
                                            "120 MS",  "200 MS", "0.5 S", "1 S", "2 S"};
constexpr float kScopeTrailSeconds[] = {kScopeTrailFrame, 0.02f, 0.04f, 0.08f, 0.12f, 0.2f, 0.5f, 1.0f, 2.0f};
static_assert(std::size(kScopeTrails) == std::size(kScopeTrailSeconds));
constexpr std::string_view kScopeTimes[] = {"5 MS", "10 MS", "20 MS", "50 MS", "100 MS", "200 MS", "500 MS", "1 S"};
constexpr float kScopeMs[] = {5, 10, 20, 50, 100, 200, 500, 1000};
constexpr std::string_view kScopeGains[] = {"AUTO",   "0 dB",   "+6 dB",  "+12 dB",
                                            "+18 dB", "+24 dB", "+30 dB", "+36 dB"};
constexpr float kScopeGainDb[] = {kZoomAuto, 0, 6, 12, 18, 24, 30, 36};
constexpr std::string_view kScopeTriggers[] = {"INPUT 1", "INPUT 2", "FREE"};
constexpr std::string_view kScopeChannels[] = {"L + R", "LEFT", "RIGHT"};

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
constexpr int kMeterTracks = base::kTracks, kExtIn = 2 + kMeterTracks; // METER: MAIN OUT, DRIFTNET, the tracks, EXT IN
constexpr std::string_view kTrackNames[] = {"TRACK 1",  "TRACK 2",  "TRACK 3",  "TRACK 4",  "TRACK 5",  "TRACK 6",
                                            "TRACK 7",  "TRACK 8",  "TRACK 9",  "TRACK 10", "TRACK 11", "TRACK 12",
                                            "TRACK 13", "TRACK 14", "TRACK 15", "TRACK 16"};
static_assert(std::size(kTrackNames) == base::kTracks);
int formatOutput(const void*, float v, char* buf, int n) noexcept
{
    const auto o = meterOutput(v);
    const auto l = meterSignalName(o.signal, o.track);
    return std::snprintf(buf, sz(n), "%.*s", static_cast<int>(l.size()), l.data());
}
int formatSecond(const void* ctx, float v, char* buf, int n) noexcept
{
    return scopePaired(v) ? formatOutput(ctx, v - 1, buf, n) : std::snprintf(buf, sz(n), "OFF");
}
int formatView(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kScopeViews, v, buf, n);
}
int formatScopeTime(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kScopeTimes, v, buf, n);
}
int formatGain(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kScopeGains, v, buf, n);
}
int formatTrigger(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kScopeTriggers, v, buf, n);
}
int formatFlip(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, sz(n), "%s", v >= 0.5f ? "ON" : "OFF");
}
int formatChannel(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kScopeChannels, v, buf, n);
}
int formatFieldView(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kFieldViews, v, buf, n);
}
int formatAnalysisChannel(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kAnalysisChannels, v, buf, n);
}
int formatReference(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, sz(n), "%ld Hz", std::lround(v));
}
int formatTunerView(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kTunerViews, v, buf, n);
}
int formatSpan(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kSpans, v, buf, n);
}
int formatLock(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kLocks, v, buf, n);
}
int formatCursor(const void*, float v, char* buf, int n) noexcept
{
    const auto column = static_cast<int>(std::lround(v)) - 1;
    if (column < 0)
        return std::snprintf(buf, sz(n), "PEAK");
    return std::snprintf(buf, sz(n), "%.1f Hz", static_cast<double>(meterBandHz(column)));
}
int formatDepth(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kDepths, v, buf, n);
}
int formatSource(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kSources, v, buf, n);
}
int formatZoom(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kZooms, v, buf, n);
}
int formatScopeTrail(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kScopeTrails, v, buf, n);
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
    {"meter.output", enumColumn("METER", kExtIn + 1, &formatOutput), 0, true},
    {"meter.source", enumColumn("SOURCE", std::size(kSources), &formatSource), 0},
    {"meter.field", enumColumn("RANGE", std::size(kRanges), &formatRange), 2},
    {"meter.zoom", enumColumn("ZOOM", std::size(kZooms), &formatZoom), 0},
    {"meter.trail", enumColumn("TRAIL", std::size(kTrails), &formatTrail), 1},
    {"meter.fieldView", enumColumn("VIEW", std::size(kFieldViews), &formatFieldView), 0},
    {"meter.analysisChannel", enumColumn("CHANNEL", std::size(kAnalysisChannels), &formatAnalysisChannel), 0},
    {"meter.reference", intColumn("A4", 400, 480, &formatReference), 440},
    {"meter.tunerView", enumColumn("VIEW", std::size(kTunerViews), &formatTunerView), 0},
    {"meter.span", enumColumn("SPAN", std::size(kSpans), &formatSpan), 0},
    {"meter.lock", enumColumn("LOCK", std::size(kLocks), &formatLock), 2},
    {"meter.cursor", intColumn("CURSOR", 0, AnalysisView::kPoints, &formatCursor), 0, true},
    {"meter.depth", enumColumn("RANGE", std::size(kDepths), &formatDepth), 2},
    {"meter.scope1", enumColumn("INPUT 1", kExtIn + 1, &formatOutput), 0, true, "meter.output"},
    {"meter.scope2", enumColumn("INPUT 2", kExtIn + 2, &formatSecond), 0, true},
    {"meter.scopeView", enumColumn("VIEW", std::size(kScopeViews), &formatView), 0},
    {"meter.scopeTime", enumColumn("TIME", std::size(kScopeTimes), &formatScopeTime), 2},
    {"meter.scopeGain", enumColumn("GAIN", std::size(kScopeGains), &formatGain), 0},
    {"meter.scopeTrail", enumColumn("TRAIL", std::size(kScopeTrails), &formatScopeTrail), 3},
    {"meter.scopeTrigger", enumColumn("TRIGGER", std::size(kScopeTriggers), &formatTrigger), 0},
    {"meter.scopeChannel", enumColumn("CHANNEL", std::size(kScopeChannels), &formatChannel), 0},
    {"meter.scopeFlipX", {.label = "FLIP X", .kind = Kind::Bool, .format = &formatFlip}, 0},
    {"meter.scopeFlipY", {.label = "FLIP Y", .kind = Kind::Bool, .format = &formatFlip}, 0},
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
float meterSpanCents(float index) noexcept
{
    return pick(kSpanCents, index);
}
float meterLockCents(float index) noexcept
{
    return pick(kLockCents, index);
}
float meterBandHz(int column) noexcept
{
    using V = AnalysisView;
    return V::kLowHz * std::pow(V::kHighHz / V::kLowHz, static_cast<float>(column) / (V::kPoints - 1));
}
float meterDepthDb(float index) noexcept
{
    return pick(kDepthDb, index);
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
MeterOutput meterOutput(float index) noexcept
{
    const int i = std::clamp(static_cast<int>(std::lround(index)), 0, kExtIn);
    if (i < 2)
        return {i == 0 ? MeterSignal::MainOut : MeterSignal::DriftNet, 0};
    return i == kExtIn ? MeterOutput {MeterSignal::ExtIn, 0} : MeterOutput {MeterSignal::Track, i - 1};
}
bool scopePaired(float index) noexcept
{
    return index >= 0.5f;
}
MeterOutput scopeSecond(float index) noexcept
{
    return meterOutput(index - 1);
}
ScopeMode scopeMode(float index) noexcept
{
    return static_cast<ScopeMode>(std::clamp(std::lround(index), 0L, static_cast<long>(ScopeMode::XY)));
}
float scopeTrailSeconds(float index) noexcept
{
    return pick(kScopeTrailSeconds, index);
}
double scopeSeconds(float index) noexcept
{
    return static_cast<double>(pick(kScopeMs, index)) * 0.001;
}
float scopeGainDb(float index) noexcept
{
    return pick(kScopeGainDb, index);
}
int scopeTrigger(float index) noexcept
{
    const long i = std::lround(index);
    return i == 0 ? 0 : i == 1 ? 1 : -1;
}
std::string_view meterSignalName(MeterSignal signal, int track) noexcept
{
    return signal == MeterSignal::MainOut ? "MAIN OUT"
           : signal == MeterSignal::ExtIn ? "EXT IN 1-2"
                                          : meterSourceName(2, signal, track);
}
std::string_view meterSourceName(int tap, MeterSignal signal, int track) noexcept
{
    if (tap < 2 || signal == MeterSignal::MainOut)
        return kSources[static_cast<std::size_t>(std::clamp(2 - tap, 0, 2))];
    if (signal == MeterSignal::Track)
        return kTrackNames[static_cast<std::size_t>(std::clamp(track - 1, 0, kMeterTracks - 1))];
    return signal == MeterSignal::DriftNet ? "DRIFTNET" : "EXT IN";
}
} // namespace gui::screens
