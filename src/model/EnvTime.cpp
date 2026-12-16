#include "model/EnvTime.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <limits>

namespace model::ampenv
{
namespace
{
// Quarter-note lengths of the 16 sync steps (ENV-003, our list).
constexpr double kSyncBeats[kSyncSteps] = {
    1.0 / 16, 1.0 / 8, 1.0 / 6, 1.0 / 4, 1.0 / 3, 3.0 / 8, 1.0 / 2, 2.0 / 3,
    3.0 / 4,  1.0,     3.0 / 2, 2.0,     3.0,     4.0,     8.0,     16.0,
};
constexpr const char* kSyncLabels[kSyncSteps] = {
    "1/64", "1/32", "1/16T", "1/16", "1/8T", "1/16D", "1/8",   "1/4T",
    "1/8D", "1/4",  "1/4D",  "1/2",  "1/2D", "1 BAR", "2 BAR", "4 BAR",
};
// Timing fitted to stock audio measurements with generated tones.
struct TimingPoint { int index, milliseconds; };
constexpr TimingPoint kStockTiming[] = {
    {0, 0}, {20, 125}, {30, 250}, {60, 1000}, {92, 2000}, {96, 2250}, {110, 4000}, {126, 8000},
};

// Attack diverges from hold/release above 96. Stock's synced ATTACK readout (1/16 steps at 120 BPM, 2026-12-15):
// 18.5 at 97, 19 at 98, one step more per index to 32 at 111, two more per index to 64 at 127.
constexpr TimingPoint kStockAttackTail[] = {{96, 2250}, {98, 2375}, {111, 4000}, {127, 8000}};

template <std::size_t N> double secondsAt(const TimingPoint (&points)[N], int index) noexcept
{
    for (std::size_t k = 1; k < N; ++k)
    {
        const auto [a, x] = points[k - 1];
        const auto [b, y] = points[k];
        if (index <= b)
            return (x + static_cast<double>((index - a) * (y - x)) / (b - a)) / 1000.0;
    }
    return points[N - 1].milliseconds / 1000.0;
}
} // namespace

std::uint8_t clampIndex(EnvStage s, float value) noexcept
{
    const float top = hasInfinity(s) ? static_cast<float>(kInfinityIndex) : static_cast<float>(kMaxFiniteIndex);
    if (! (value > 0.0f)) // also NaN
        return 0;
    const float r = std::floor(value + 0.5f);
    return static_cast<std::uint8_t>(r > top ? top : r);
}

int syncStep(std::uint8_t index) noexcept
{
    const int i = index > kMaxFiniteIndex ? kMaxFiniteIndex : index;
    return i * kSyncSteps / 128;
}

double syncBeats(int step) noexcept
{
    return kSyncBeats[step < 0 ? 0 : (step >= kSyncSteps ? kSyncSteps - 1 : step)];
}

const char* syncLabel(int step) noexcept
{
    return kSyncLabels[step < 0 ? 0 : (step >= kSyncSteps ? kSyncSteps - 1 : step)];
}

double envSecondsExact(EnvStage s, std::uint8_t index, bool sync, double bpm, bool stockTiming) noexcept
{
    if (isInfinite(s, index))
        return std::numeric_limits<double>::infinity();
    if (stockTiming)
    {
        const double seconds = s == EnvStage::Attack && index > kStockAttackTail[0].index
                                   ? secondsAt(kStockAttackTail, index)
                                   : secondsAt(kStockTiming, index);
        return seconds * (sync ? 120.0 / std::clamp(bpm, 20.0, 999.0) : 1.0);
    }
    if (index > kMaxFiniteIndex)
        index = kMaxFiniteIndex;
    if (sync)
    {
        const double b = bpm < 20.0 ? 20.0 : (bpm > 999.0 ? 999.0 : bpm);
        return syncBeats(syncStep(index)) * 60.0 / b;
    }
    if (index == 0)
        return 0.0;
    const auto r = stageRange(s);
    return r.minSeconds * std::pow(r.maxSeconds / r.minSeconds, static_cast<double>(index) / kMaxFiniteIndex);
}

float envSeconds(EnvStage s, std::uint8_t index, bool sync, double bpm, bool stockTiming) noexcept
{
    return static_cast<float>(envSecondsExact(s, index, sync, bpm, stockTiming));
}

namespace
{
double storedScale(EnvStage s) noexcept { return hasInfinity(s) ? 128.0 : 127.0; }
} // namespace

double storedFromIndex(EnvStage s, std::uint8_t index) noexcept
{
    if (index >= kInfinityIndex)
        return 1.0; // attack: 127 / 127; hold / release: INFINITY
    return static_cast<double>(index) / storedScale(s);
}

std::uint8_t indexFromStored(EnvStage s, double v) noexcept
{
    if (! (v > 0.0)) // also NaN
        return 0;
    if (v >= 1.0)
        return hasInfinity(s) ? kInfinityIndex : kMaxFiniteIndex;
    const double r = std::floor(v * storedScale(s) + 0.5);
    return static_cast<std::uint8_t>(r > kMaxFiniteIndex ? kMaxFiniteIndex : r);
}

float velocityGain(int index) noexcept
{
    // Calibrated at Drive zero with generated tones. Index 127 is unity, as with the envelope bypassed.
    constexpr float kAt1 = 0.00316228f;
    constexpr float kAt8 = kAt1 + 7 * 0.001f;
    constexpr float kAt14 = kAt8 + 6 * 0.003f;
    constexpr float kAt19 = kAt14 + 5 * 0.006f;
    if (index <= 0)
        return 0.0f;
    if (index <= 8)
        return kAt1 + static_cast<float>(index - 1) * 0.001f;
    if (index <= 14)
        return kAt8 + static_cast<float>(index - 8) * 0.003f;
    if (index <= 19)
        return kAt14 + static_cast<float>(index - 14) * 0.006f;
    return kAt19 + (1.0f - kAt19) * (static_cast<float>(std::min(index, 127) - 19) / 108.0f);
}

double decaySeconds(int index) noexcept
{
    return index <= 0 ? 0.0 : 0.01 * std::pow(1000.0, (std::min(index, 127) - 1) / 126.0);
}

int formatEnvTime(EnvStage s, std::uint8_t index, bool sync, char* buf, int bufSize, bool stockTiming,
                  double bpm) noexcept
{
    const auto n = static_cast<std::size_t>(bufSize > 0 ? bufSize : 0);
    if (isInfinite(s, index))
        return std::snprintf(buf, n, "INF");
    if (sync && ! stockTiming)
        return std::snprintf(buf, n, "%s", syncLabel(syncStep(index)));
    if (sync) // stock-timing SYNC: its length in 1/16 steps, as stock shows it ("0.05" … "16" = a bar … "64")
    {
        const double steps = envSecondsExact(s, index, false, 120.0, true) * 8.0; // a step is 0.125 s at 120 BPM
        int len = std::snprintf(buf, n, "%.2f", steps);
        if (len <= 0 || static_cast<std::size_t>(len) >= n)
            return len;
        while (len > 0 && buf[len - 1] == '0')
            buf[--len] = '\0';
        if (len > 0 && buf[len - 1] == '.')
            buf[--len] = '\0';
        return len;
    }
    const double t = envSecondsExact(s, index, sync, bpm, stockTiming);
    if (t < 0.01)
        return t == 0.0 ? std::snprintf(buf, n, "0 ms") : std::snprintf(buf, n, "%.1f ms", t * 1000.0);
    if (t < 1.0)
        return std::snprintf(buf, n, "%.0f ms", t * 1000.0);
    if (t < 10.0)
        return std::snprintf(buf, n, "%.2f s", t);
    return std::snprintf(buf, n, "%.1f s", t);
}
} // namespace model::ampenv
