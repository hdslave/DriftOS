#include "gui/screens/effects/visuals/EqTouch.h"

#include "base/Limits.h"
#include "gui/core/ScreenHost.h"

#include <algorithm>
#include <cmath>

namespace gui::screens::fxvis
{
namespace
{
constexpr int kMaxRelaxIters = 64;
constexpr float kHitMarginX = 16.0f;
constexpr float kHitMarginY = 12.0f;

struct ChannelLogConsts
{
    double log1000 = std::log(1000.0);
    double invLog1000 = 1.0 / log1000;
    double log30 = std::log(30.0);
    double log16 = std::log(16.0);
    double log100 = std::log(100.0);
    double log20 = std::log(20.0);
    double log25Over20 = std::log(25.0 / 20.0);
    double log100Over20 = std::log(100.0 / 20.0);
    double log1000Over20 = std::log(1000.0 / 20.0);
    double kL30 = log30 * invLog1000;
    double kL16 = log16 * invLog1000;
    double kL100 = log100 * invLog1000;
    double kL20 = log20 * invLog1000;
    double kO25 = log25Over20 * invLog1000;
    double kO100 = log100Over20 * invLog1000;
    double kO1000 = log1000Over20 * invLog1000;
};

const ChannelLogConsts& logConsts() noexcept
{
    static const ChannelLogConsts c; // rt-ok: message-thread constant table
    return c;
}

std::string_view canonicalEffect(std::string_view effect) noexcept
{
    if (effect == "eq2")
        return "eq2";
    if (effect == "dynamiceq")
        return "dynamiceq";
    if (effect == "parameq")
        return "parameq";
    if (effect == "channeleq")
        return "channeleq";
    return {};
}
} // namespace

void eqPos(RectF zone, float freqNorm, float totalDb, float& x, float& y) noexcept
{
    const float x0 = eqPlotX0(zone), x1 = eqPlotX1(zone);
    x = x0 + freqNorm * (x1 - x0);
    y = eqZeroY(zone) - totalDb * eqDbScale(zone);
}

void eqFromPos(RectF zone, float x, float y, float& freqNorm, float& totalDb) noexcept
{
    const float x0 = eqPlotX0(zone), x1 = eqPlotX1(zone);
    freqNorm = x1 > x0 ? (x - x0) / (x1 - x0) : 0.0f;
    totalDb = (eqZeroY(zone) - y) / eqDbScale(zone);
}

void eqLayoutHandles(RectF zone, const VisualModel& m, std::array<float, VisualModel::kMaxBands>& hx,
                     std::array<float, VisualModel::kMaxBands>& hy) noexcept
{
    float xlo = eqPlotX0(zone), xhi = eqPlotX1(zone);
    if (xlo > xhi)
        xlo = xhi = zone.x + zone.w * 0.5f;
    float ylo = zone.y + kEqPadY, yhi = zone.y + zone.h - kEqPadY;
    if (ylo > yhi)
        ylo = yhi = eqZeroY(zone);
    const float outDb = std::isfinite(m.outputGainDb) ? m.outputGainDb : 0.0f;
    const int n = std::clamp(m.bandCount, 0, VisualModel::kMaxBands);
    for (int i = 0; i < n; ++i)
    {
        const auto& b = m.band[static_cast<std::size_t>(i)];
        const float fn = std::isfinite(b.freqNorm) ? b.freqNorm : 0.0f;
        const float gd = b.hasGain && std::isfinite(b.gainDb) ? b.gainDb : 0.0f;
        float x = 0.0f, y = 0.0f;
        eqPos(zone, fn, gd + outDb, x, y);
        hx[static_cast<std::size_t>(i)] = std::clamp(x, xlo, xhi);
        hy[static_cast<std::size_t>(i)] = std::clamp(y, ylo, yhi);
    }
    // Separate coinciding bands horizontally at rest in deterministic order so each handle stays visible and grabbable.
    // Disable while dragging so movement past another band stays strictly 1:1.
    if (m.dragBand < 0 && n > 1)
    {
        std::array<int, VisualModel::kMaxBands> ord{};
        for (int i = 0; i < n; ++i)
            ord[static_cast<std::size_t>(i)] = i;
        for (int i = 0; i < n; ++i)
            for (int j = i + 1; j < n; ++j)
            {
                const int oi = ord[static_cast<std::size_t>(i)], oj = ord[static_cast<std::size_t>(j)];
                const float xi = hx[static_cast<std::size_t>(oi)], xj = hx[static_cast<std::size_t>(oj)];
                if (xj < xi || (xj == xi && oj < oi))
                    std::swap(ord[static_cast<std::size_t>(i)], ord[static_cast<std::size_t>(j)]);
            }
        for (int it = 0; it < kMaxRelaxIters; ++it)
        {
            bool moved = false;
            for (int i = 0; i < n; ++i)
                for (int j = i + 1; j < n; ++j)
                {
                    const auto a = static_cast<std::size_t>(ord[static_cast<std::size_t>(i)]);
                    const auto b = static_cast<std::size_t>(ord[static_cast<std::size_t>(j)]);
                    const float dx = hx[b] - hx[a], dy = hy[b] - hy[a];
                    if (dx < kEqMinSep - 1e-3f && std::fabs(dy) < kEqMinSep)
                    {
                        const float need = (kEqMinSep - dx) * 0.5f;
                        float aa = hx[a] - need, bb = hx[b] + need;
                        if (aa < xlo)
                        {
                            bb += xlo - aa;
                            aa = xlo;
                        }
                        if (bb > xhi)
                        {
                            aa -= bb - xhi;
                            bb = xhi;
                        }
                        hx[a] = std::clamp(aa, xlo, xhi);
                        hx[b] = std::clamp(bb, xlo, xhi);
                        moved = true;
                    }
                }
            if (! moved)
                break;
        }
    }
}

int eqHitHandle(RectF zone, const VisualModel& m, float x, float y) noexcept
{
    const int n = std::clamp(m.bandCount, 0, VisualModel::kMaxBands);
    if (n <= 0 || ! std::isfinite(x) || ! std::isfinite(y))
        return -1;
    if (x < zone.x - kHitMarginX || x > zone.right() + kHitMarginX || y < zone.y - kHitMarginY ||
        y > zone.bottom() + kHitMarginY)
        return -1;
    std::array<float, VisualModel::kMaxBands> hx{}, hy{};
    eqLayoutHandles(zone, m, hx, hy);
    int best = -1;
    const float maxD2 = kEqHitRadius * kEqHitRadius;
    float bestD2 = maxD2;
    for (int i = 0; i < n; ++i)
    {
        const float dx = x - hx[static_cast<std::size_t>(i)];
        const float dy = y - hy[static_cast<std::size_t>(i)];
        const float d2 = dx * dx + dy * dy;
        if (best < 0 ? d2 <= maxD2 : d2 < bestD2)
        {
            bestD2 = d2;
            best = i;
        }
    }
    return best;
}

int eqBandCount(std::string_view effect) noexcept
{
    if (effect == "eq2")
        return 2;
    if (effect == "parameq" || effect == "dynamiceq")
        return 4;
    if (effect == "channeleq")
        return 5;
    return 0;
}

EqBandColumns eqBandColumns(std::string_view effect, int band) noexcept
{
    if (band < 0 || band >= eqBandCount(effect))
        return {};
    if (effect == "eq2")
        return {band * 3 + 1, band * 3 + 2, -1}; // B1 Q/Freq/Gain, B2 Q/Freq/Gain
    if (effect == "dynamiceq")
        return {base::deq::index(band, base::deq::Frequency), base::deq::index(band, base::deq::Gain), -1};
    if (effect == "parameq")
        return {band * 3, band * 3 + 1, -1}; // B1-B2 main (0..5), B3-B4 SHIFT (6..11)
    if (effect == "channeleq")
    {
        // Main (0..5): LO CUT (0), LOW GAIN (1), MID FREQ (2), MID GAIN (3), HI GAIN (4), OUTPUT (5)
        // SHIFT (6..9): HI CUT (6), LO FREQ (7), MID Q (8), HI FREQ (9)
        constexpr int kShift = base::kKnobs;
        constexpr EqBandColumns kMap[5] = {
            {0, -1, 5},          // LC
            {kShift + 1, 1, 5},  // L
            {2, 3, 5},           // M
            {kShift + 3, 4, 5},  // H
            {kShift + 0, -1, 5}, // HC
        };
        return kMap[band];
    }
    return {};
}

bool eqBandHasGain(std::string_view effect, int band, const std::array<int, 4>& options) noexcept
{
    if (band < 0 || band >= eqBandCount(effect))
        return false;
    if (effect == "eq2")
    {
        // UI option order (fx/knobs/eq2.cpp): 0 HPF, 1 LPF, 2 PEAK, 3 HI-SHELF, 4 LO-SHELF; -1 = unset (defaults peak).
        const int o = options[static_cast<std::size_t>(band)];
        return o < 0 || o >= 2;
    }
    return eqBandColumns(effect, band).gain >= 0;
}

std::string_view eqBandTag(std::string_view effect, int band) noexcept
{
    if (band < 0 || band >= eqBandCount(effect))
        return {};
    if (effect == "channeleq")
    {
        static constexpr std::string_view kTags[5] = {"LC", "L", "M", "H", "HC"};
        return kTags[band];
    }
    static constexpr std::string_view kNums[4] = {"1", "2", "3", "4"};
    return kNums[band];
}

std::string_view eqBandPrefix(std::string_view effect, int band) noexcept
{
    if (band < 0 || band >= eqBandCount(effect))
        return {};
    if (effect == "channeleq")
    {
        static constexpr std::string_view kPfx[5] = {"LC", "LO", "MID", "HI", "HC"};
        return kPfx[band];
    }
    static constexpr std::string_view kPfx[4] = {"B1", "B2", "B3", "B4"};
    return kPfx[band];
}

float eqFreqToNorm(std::string_view effect, int band, float value01) noexcept
{
    const float v = std::clamp(value01, 0.0f, 1.0f);
    if (effect != "channeleq")
        return v;
    const auto& c = logConsts();
    const double s = static_cast<double>(v) * 100.0;
    switch (band)
    {
    case 0: // LO CUT: step 0 = OFF (one step below 20 Hz), 1..100 = 20..600 Hz
        return static_cast<float>(((s - 1.0) / 99.0) * c.kL30);
    case 1: // LO FREQ: 0..100 = 25..400 Hz
        return static_cast<float>(c.kO25 + (s / 100.0) * c.kL16);
    case 2: // MID FREQ: 0..100 = 100..10000 Hz
        return static_cast<float>(c.kO100 + (s / 100.0) * c.kL100);
    case 3: // HI FREQ: 0..100 = 1000..16000 Hz
        return static_cast<float>(c.kO1000 + (s / 100.0) * c.kL16);
    case 4: // HI CUT: 0..99 = 1000..20000 Hz, 100 = OFF (one step above 20 kHz)
        return static_cast<float>(c.kO1000 + (s / 99.0) * c.kL20);
    default:
        return 0.0f;
    }
}

float eqFreqFromNorm(std::string_view effect, int band, float norm, float fallback01) noexcept
{
    if (std::isnan(norm))
        return fallback01;
    if (effect != "channeleq")
    {
        const double s = std::clamp(static_cast<double>(norm), 0.0, 1.0) * 1000.0;
        const int step = std::clamp(static_cast<int>(std::lround(s)), 0, 1000);
        return static_cast<float>(step) / 1000.0f;
    }
    const auto& c = logConsts();
    const double logRatio = static_cast<double>(norm) * c.log1000;
    double sf = 0.0;
    switch (band)
    {
    case 0:
        sf = 1.0 + (logRatio / c.log30) * 99.0;
        break;
    case 1:
        sf = ((logRatio - c.log25Over20) / c.log16) * 100.0;
        break;
    case 2:
        sf = ((logRatio - c.log100Over20) / c.log100) * 100.0;
        break;
    case 3:
        sf = ((logRatio - c.log1000Over20) / c.log16) * 100.0;
        break;
    case 4:
        sf = ((logRatio - c.log1000Over20) / c.log20) * 99.0;
        break;
    default:
        return fallback01;
    }
    sf = std::clamp(sf, -1.0, 101.0);
    const int step = std::clamp(static_cast<int>(std::lround(sf)), 0, 100);
    return static_cast<float>(step) / 100.0f;
}

float eqGainDb(std::string_view effect, int /*band*/, float value01) noexcept
{
    const float v = std::clamp(value01, 0.0f, 1.0f);
    if (effect == "eq2")
        return v * 45.0f - 30.0f;
    return -15.0f + 30.0f * v;
}

float eqGainFromDb(std::string_view effect, int /*band*/, float totalDb, float outDb, float fallback01) noexcept
{
    if (std::isnan(totalDb) || ! std::isfinite(outDb))
        return fallback01;
    if (effect == "eq2")
    {
        const double cl = std::clamp(static_cast<double>(totalDb), -31.0, 16.0);
        const int db = std::clamp(static_cast<int>(std::lround(cl)), -30, 15);
        return static_cast<float>(db + 30) / 45.0f;
    }
    const double raw = (static_cast<double>(totalDb) - static_cast<double>(outDb)) * 10.0;
    const double cl = std::clamp(raw, -151.0, 151.0);
    const int tenths = std::clamp(static_cast<int>(std::lround(cl)), -150, 150);
    return static_cast<float>(tenths + 150) / 300.0f;
}

float eqOutputGainDb(std::string_view effect, float outputVal01) noexcept
{
    if (effect != "channeleq")
        return 0.0f;
    return -15.0f + 30.0f * std::clamp(outputVal01, 0.0f, 1.0f);
}

void EqDrag::start(RectF zone, int hitBand, base::FxSlot curSlot, int curScene, int curPattern, int curTrack,
                   std::string_view curEffect, base::StepMask curHeldSteps, std::uint32_t curPopupSerial, bool bandGain,
                   std::string_view fKey, std::string_view gKey, std::string_view oKey, float freqVal01,
                   float gainVal01, float outDb, float x, float y) noexcept
{
    end();
    const auto canon = canonicalEffect(curEffect);
    if (canon.empty() || hitBand < 0 || hitBand >= eqBandCount(canon) || fKey.empty() ||
        ! std::isfinite(freqVal01) || ! std::isfinite(gainVal01) || ! std::isfinite(outDb) || ! std::isfinite(x) ||
        ! std::isfinite(y))
        return;
    band = hitBand;
    slot = curSlot;
    scene = curScene;
    pattern = curPattern;
    track = curTrack;
    effect = canon;
    heldSteps = curHeldSteps;
    gesture = ParamSource::nextGesture();
    popupSerial = curPopupSerial;
    hasGain = bandGain && ! gKey.empty();
    freqKey.set(fKey);
    gainKey.set(hasGain ? gKey : std::string_view{});
    outputKey.set(oKey);
    const float fn = eqFreqToNorm(canon, hitBand, freqVal01);
    const float db = (hasGain ? eqGainDb(canon, hitBand, gainVal01) : 0.0f) + outDb;
    float tx = 0.0f, ty = 0.0f;
    eqPos(zone, fn, db, tx, ty);
    grabDx = x - tx;
    grabDy = y - ty;
}

void EqDrag::valuesAt(RectF zone, float x, float y, float outDb, float curFreq01, float curGain01, float& outFreq01,
                      float& outGain01) const noexcept
{
    outFreq01 = curFreq01;
    outGain01 = curGain01;
    if (! active())
        return;
    float fn = 0.0f, totalDb = 0.0f;
    eqFromPos(zone, x - grabDx, y - grabDy, fn, totalDb);
    outFreq01 = eqFreqFromNorm(effect, band, fn, curFreq01);
    if (hasGain)
        outGain01 = eqGainFromDb(effect, band, totalDb, outDb, curGain01);
}
} // namespace gui::screens::fxvis
