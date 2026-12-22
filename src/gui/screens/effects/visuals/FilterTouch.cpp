#include "gui/screens/effects/visuals/FilterTouch.h"

#include "gui/core/ScreenHost.h"
#include "gui/screens/effects/visuals/EffectLaws.h"
#include "gui/screens/effects/visuals/VisualDraw.h"

#include <algorithm>
#include <cmath>

namespace gui::screens::fxvis
{
namespace
{
constexpr float kPlotInsetX = 24.0f;
}

float filterFrequencyAt(int i) noexcept
{
    return 20.0f * std::pow(10.0f, 3.0f * static_cast<float>(i) / (kFilterPoints - 1));
}

int filterPointAt(float hz) noexcept
{
    return std::clamp(static_cast<int>(std::lround(std::log10(std::max(hz, 20.0f) / 20.0f) / 3 * (kFilterPoints - 1))),
                      0, kFilterPoints - 1);
}

float filterFrequencyFrom01(float v) noexcept
{
    return 20.0f * std::pow(1000.0f, std::clamp(v, 0.0f, 1.0f));
}

float filter01FromFrequency(float hz) noexcept
{
    return std::clamp(std::log10(std::max(hz, 20.0f) / 20.0f) / 3.0f, 0.0f, 1.0f);
}

float filterQFrom01(float v) noexcept
{
    return kFilterQMin + (kFilterQMax - kFilterQMin) * std::clamp(v, 0.0f, 1.0f);
}

float filter01FromQ(float q) noexcept
{
    return std::clamp((q - kFilterQMin) / (kFilterQMax - kFilterQMin), 0.0f, 1.0f);
}

float filterPlotPerDb(RectF zone, const VisualModel& m) noexcept
{
    const FilterLaw law(m);
    const float cutoff = std::max(m.cutoffHz, 20.0f);
    const int peak = filterPointAt(cutoff);
    float highest = 0;
    for (int i = 0; i < kFilterPoints; ++i)
    {
        const float f = i == peak ? cutoff : filterFrequencyAt(i);
        highest = std::max(highest, law.db(warped(f)));
    }
    return std::min(kFilterPerDb, (filterZeroY(zone) - zone.y - 4) / std::max(highest, 1.0f));
}

FilterHandlePos filterHandlePos(RectF zone, const VisualModel& m) noexcept
{
    FilterHandlePos p {};
    if (m.filterType >= 3)
        return p;
    const float hz = std::clamp(m.cutoffHz, 20.0f, 20000.0f);
    const float db = FilterLaw(m).db(warped(hz));
    const float scale = filterPlotPerDb(zone, m);
    p.x = logX(hz, zone.x + kPlotInsetX, zone.right() - kPlotInsetX);
    p.y = std::clamp(filterZeroY(zone) - db * scale, zone.y + 4, filterFloorY(zone));
    return p;
}

bool filterHitLine(RectF zone, const VisualModel& m, float x, float y) noexcept
{
    if (m.filterType >= 3 || ! std::isfinite(x) || ! std::isfinite(y))
        return false;
    if (x < zone.x - 16 || x > zone.right() + 16 || y < zone.y - 12 || y > zone.bottom() + 12)
        return false;
    const float hx = logX(std::clamp(m.cutoffHz, 20.0f, 20000.0f), zone.x + kPlotInsetX,
                          zone.right() - kPlotInsetX);
    return std::fabs(x - hx) <= kFilterHitHalfWidth;
}

void FilterDrag::start(RectF zone, const VisualModel& hitModel, base::FxSlot curSlot, int curScene, int curPattern,
                       int curTrack, std::string_view curEffect, base::StepMask curHeldSteps,
                       std::uint32_t curPopupSerial, std::string_view cKey, std::string_view qKeyView, float cutoff01,
                       float q01, float x, float y) noexcept
{
    end();
    if (curEffect != "filter" || cKey.empty() || qKeyView.empty() || ! std::isfinite(cutoff01) ||
        ! std::isfinite(q01) || ! std::isfinite(x) || ! std::isfinite(y))
        return;
    slot = curSlot;
    scene = curScene;
    pattern = curPattern;
    track = curTrack;
    effect = "filter";
    heldSteps = curHeldSteps;
    gesture = ParamSource::nextGesture();
    popupSerial = curPopupSerial;
    cutoffKey.set(cKey);
    qKey.set(qKeyView);
    const float hz = filterFrequencyFrom01(cutoff01);
    const float tx = logX(hz, zone.x + kPlotInsetX, zone.right() - kPlotInsetX);
    grabDx = x - tx;
    startY = y;
    startQ = filterQFrom01(q01);
    perDb = hitModel.filterType < 3 ? filterPlotPerDb(zone, hitModel) : kFilterPerDb;
    if (! std::isfinite(perDb) || perDb <= 0)
        perDb = kFilterPerDb;
}

void FilterDrag::valuesAt(RectF zone, float x, float y, float curCutoff01, float curQ01, float& outCutoff01,
                          float& outQ01) const noexcept
{
    outCutoff01 = curCutoff01;
    outQ01 = curQ01;
    if (! active())
        return;
    const float x0 = zone.x + kPlotInsetX, x1 = zone.right() - kPlotInsetX;
    const float norm = x1 > x0 ? (x - grabDx - x0) / (x1 - x0) : curCutoff01;
    const float c = std::clamp(norm, 0.0f, 1.0f);
    outCutoff01 = std::clamp(static_cast<float>(std::lround(c * kFilterCutoffSteps)) / kFilterCutoffSteps, 0.0f, 1.0f);
    const float dy = y - startY;
    const float q = std::clamp(startQ * std::pow(10.0f, -dy / (20.0f * perDb)), kFilterQMin, kFilterQMax);
    const float q01 = filter01FromQ(q);
    outQ01 = std::clamp(static_cast<float>(std::lround(q01 * kFilterQSteps)) / kFilterQSteps, 0.0f, 1.0f);
}
} // namespace gui::screens::fxvis
