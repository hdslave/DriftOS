// eqCurve and filterCurve (screens/effects.md "Visual kinds"): log-frequency grid (100, 1K, 10K) and the magnitude
// response, 2 lpx with a 12 % fill. 256 points, evaluated only when the model changes (≤ 0.3 ms on the A9).
//   eqCurve (2 BAND EQ; CHANNEL EQ draws up to 5 bands): 0 dB line, the combined response of the model's bands,
//     numbered handles ① ② … (Ø 24) at each band's frequency / gain.
//   filterCurve (FILTER, AUTO WAH): TYPE / SLOPE / RESONANCE / GAIN / MIX response, a 1 lpx text-2 cut-off line;
//     MULTI MODE FILTER's line carries the touch handle (a circle at the curve, FilterTouch.h); AUTO WAH's is
//     read only.
// The responses are the effects' own (EffectLaws.h).
#include "base/DynamicEq.h"
#include "gui/screens/effects/visuals/EffectLaws.h"
#include "gui/screens/effects/visuals/EqTouch.h"
#include "gui/screens/effects/visuals/FilterTouch.h"
#include "gui/screens/effects/visuals/VisualDraw.h"

#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <limits>

namespace gui::screens::fxvis
{
namespace
{
constexpr int kPoints = 256;

float frequencyAt(int i) noexcept
{
    return 20.0f * std::pow(10.0f, 3.0f * static_cast<float>(i) / (kPoints - 1));
}

// The points' warped frequencies (EffectLaws.h), once: they never change.
const std::array<float, kPoints>& warpedPoints() noexcept
{
    static const auto points = [] {
        std::array<float, kPoints> w {};
        for (int i = 0; i < kPoints; ++i)
            w[static_cast<std::size_t>(i)] = warped(frequencyAt(i));
        return w;
    }();
    return points;
}

// The point nearest to a band's centre stands on it, so that a narrow peak is drawn to its top.
int pointAt(float hz) noexcept
{
    return std::clamp(static_cast<int>(std::lround(std::log10(hz / 20.0f) / 3 * (kPoints - 1))), 0, kPoints - 1);
}

class ResponseBase : public FxVisual
{
public:
    explicit ResponseBase(RectF zone) : FxVisual(zone), curve_(kPoints) {}

protected:
    float x0() const noexcept { return zone_.x + 24; }
    float x1() const noexcept { return zone_.right() - 24; }
    mutable Polyline curve_;
    std::array<float, kPoints> xs_{}, ys_{};
};

// Squared magnitude of the same prewarped bell / shelf prototypes as the audio
// path. Multiply the four powers before converting the sum to dB once per column.
struct DynamicBand
{
    float centre = 1, damping = 1, a2 = 1, a = 1;
    int type = 2;

    DynamicBand(const VisualModel::EqBand& b, float db)
    {
        centre = warp(b.freqHz);
        damping = 1 / (b.q * b.q);
        type = b.type;
        a = std::pow(10.0f, db / 40);
        a2 = a * a;
    }
    static float warp(float hz)
    {
        const float cycles = hz / static_cast<float>(base::kEngineRate);
        return std::tan(3.14159265f * std::min(cycles, static_cast<float>(base::deq::kMaxCycles)));
    }
    float power(float f) const
    {
        if (a == 1)
            return 1;
        const float r = type == 1 ? centre / f : f / centre;
        const float u = type == 2 ? r * r : r * r * a;
        const float loss = u * damping;
        const float p = (1 - u) * (1 - u);
        return type == 2 ? (p + loss * a2) / (p + loss / a2)
                         : ((a2 - u) * (a2 - u) + loss * a2) / (p + loss);
    }
};

class EqCurve final : public ResponseBase
{
public:
    using ResponseBase::ResponseBase;
    std::string_view kind() const noexcept override { return "eqCurve"; }
    float zeroY() const noexcept { return eqZeroY(zone_); }
    static float clampDb(float db) noexcept { return std::clamp(db, -20.0f, 20.0f); }
    static int bands(const VisualModel& m) noexcept { return std::clamp(m.bandCount, 0, VisualModel::kMaxBands); }

    bool setModel(const VisualModel& m) override
    {
        bool changed = ! built_ || bands(m) != bands(model_) || m.outputGainDb != model_.outputGainDb ||
                       (m.dynamicBand < 0) != (model_.dynamicBand < 0) || m.rangeDb != model_.rangeDb;
        const bool moving = m.changeDb != model_.changeDb;
        for (int b = 0; b < bands(m); ++b)
        {
            const auto &n = m.band[static_cast<std::size_t>(b)], &o = model_.band[static_cast<std::size_t>(b)];
            changed |= n.type != o.type || n.freqHz != o.freqHz || n.gainDb != o.gainDb || n.q != o.q ||
                       n.enabled != o.enabled || n.passDb != o.passDb;
        }
        model_ = m;
        if (! changed && ! moving)
            return false;
        built_ = true;
        if (m.dynamicBand >= 0)
        {
            buildDynamic(changed);
            return true;
        }
        std::array<EqLaw, VisualModel::kMaxBands> laws {};
        int count = 0;
        for (int b = 0; b < bands(model_); ++b)
            if (const auto& band = model_.band[static_cast<std::size_t>(b)]; band.enabled)
                laws[static_cast<std::size_t>(count++)] = EqLaw(band);
        std::array<float, kPoints> at {}; // a point's band centre, 0 = its own frequency
        for (int b = 0; b < bands(model_); ++b)
            if (const auto& band = model_.band[static_cast<std::size_t>(b)]; band.enabled && band.freqHz >= 20)
                at[static_cast<std::size_t>(pointAt(band.freqHz))] = band.freqHz;
        for (int i = 0; i < kPoints; ++i)
        {
            const float own = at[static_cast<std::size_t>(i)], f = own > 0 ? own : frequencyAt(i);
            const float w = own > 0 ? warped(own) : warpedPoints()[static_cast<std::size_t>(i)];
            float power = 1;
            for (int b = 0; b < count; ++b)
                power *= laws[static_cast<std::size_t>(b)].power(w);
            const float db = model_.outputGainDb + 10 * std::log10(std::max(power, 1e-12f));
            xs_[static_cast<std::size_t>(i)] = logX(f, x0(), x1());
            ys_[static_cast<std::size_t>(i)] = zeroY() - clampDb(db) * eqDbScale(zone_);
        }
        curve_.build(xs_.data(), ys_.data(), kPoints, 2, zeroY());
        return true;
    }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const int nb = bands(model_);
        std::array<float, VisualModel::kMaxBands> hx{}, hy{};
        eqLayoutHandles(zone_, model_, hx, hy);
        const int drag = model_.dragBand >= 0 && model_.dragBand < nb ? model_.dragBand : -1;

        zoneBox(dl, p, zone_);
        if (model_.dynamicBand >= 0)
        {
            const float width = (x1() - x0()) / base::deq::kBins;
            for (int i = 0; i < base::deq::kBins; ++i)
            {
                const float h = model_.spectrum[i] * (zone_.h - 10);
                if (h > 0)
                    dl.fill({x0() + i * width, zone_.bottom() - 4 - h, width - 1, h},
                            theme::withOpacity(p.text2, 0.24f * model_.opacity));
            }
        }
        freqGrid(dl, p, x0(), x1(), zone_.y, zone_.bottom());
        if (model_.dynamicBand >= 0 && zone_.h > kZone.h)
            for (float db : {-12.0f, 12.0f})
            {
                const float y = zeroY() - db * eqDbScale(zone_);
                hline(dl, x0(), x1(), y, p.border);
                dl.text(x0() - 2, CapMid{y}, Align::Right, TextStyleId::Caption, p.text3, db > 0 ? "+12" : "-12");
            }
        hline(dl, x0(), x1(), zeroY(), p.borderStrong);
        dl.text(x0() - 4, CapMid{zeroY()}, Align::Right, TextStyleId::Caption, p.text3, "0");

        if (drag >= 0)
        {
            const auto d = static_cast<std::size_t>(drag);
            vline(dl, hx[d], zone_.y + 4, zone_.bottom() - 4, ink(model_, p, 0.42f));
            if (model_.band[d].hasGain)
                hline(dl, x0(), x1(), hy[d], ink(model_, p, 0.30f));
        }

        if (model_.dynamicBand >= 0)
        {
            for (int b = 0; b < base::deq::kBands; ++b)
            {
                if (model_.rangeDb[b] == 0)
                    continue;
                const auto c = theme::trackIndicator(p, kBandColours[b]);
                const auto colour = theme::withOpacity(c, (model_.dynamicBand == b ? 0.34f : 0.17f) * model_.opacity);
                for (int i = 0; i < kPoints - 1; ++i)
                {
                    const float y = rest_[i], limit = limits_[b][i];
                    if (std::abs(limit - y) > 0.65f)
                        dl.fill({xs_[i], std::min(y, limit), xs_[i + 1] - xs_[i], std::abs(limit - y)}, colour);
                }
            }
            for (int i = 0; i < kPoints - 2; i += 2)
                dl.fill({xs_[i], rest_[i], 5, 1.6f}, theme::withOpacity(p.text2, 0.7f * model_.opacity));
            curve_.emit(dl, theme::withOpacity(p.text1, model_.opacity), 0);
        }
        else
            curve_.emit(dl, ink(model_, p), ink(model_, p, 0.12f));

        static constexpr std::string_view numbers[VisualModel::kMaxBands] = {"1", "2", "3", "4", "5"};
        auto drawHandle = [&](int b, bool hot)
        {
            const auto idx = static_cast<std::size_t>(b);
            const auto& band = model_.band[idx];
            const float cx = hx[idx], cy = hy[idx];
            const float r = kEqHandleRadius;
            const bool lit = hot || band.active;
            const float fillAlpha = (hot ? 0.96f : (lit ? 0.92f : 0.80f)) * model_.opacity;
            dl.fill({cx - r, cy - r, 2 * r, 2 * r}, theme::withOpacity(lit ? p.surface3 : p.surface2, fillAlpha), r);
            const auto edge = model_.dynamicBand >= 0
                ? theme::withOpacity(theme::trackIndicator(p, kBandColours[b]), (band.enabled ? 1.0f : 0.35f) * model_.opacity)
                : ink(model_, p, lit ? 1.0f : 0.55f);
            dl.stroke({cx - r, cy - r, 2 * r, 2 * r}, edge, model_.dynamicBand == b ? 4 : 2, r);
            if (hot)
            {
                const float hr = kEqHotRadius;
                dl.stroke({cx - hr, cy - hr, 2 * hr, 2 * hr}, theme::withOpacity(p.text1, model_.opacity), 2, hr);
            }
            const std::string_view label = band.tag.empty() ? numbers[idx] : band.tag;
            dl.text(cx, CapMid{cy}, Align::Centre, TextStyleId::Caption,
                    theme::withOpacity(lit ? p.text1 : p.text2, model_.opacity), label);
        };

        for (int b = 0; b < nb; ++b)
            if (b != drag)
                drawHandle(b, false);
        if (drag >= 0)
        {
            drawHandle(drag, true);
            if (model_.dragReadout[0] != '\0')
            {
                const void* nul = std::memchr(model_.dragReadout.data(), '\0', model_.dragReadout.size());
                const std::size_t len =
                    nul != nullptr ? static_cast<std::size_t>(static_cast<const char*>(nul) - model_.dragReadout.data())
                                   : model_.dragReadout.size();
                const std::string_view text(model_.dragReadout.data(), len);
                const float tw =
                    ctx.measure ? ctx.measure(TextStyleId::Caption, text) : static_cast<float>(text.size()) * 8.5f;
                const float pw = std::clamp(tw + 20.0f, 96.0f, 260.0f), ph = 24.0f;
                const float rx =
                    hx[static_cast<std::size_t>(drag)] < (x0() + x1()) * 0.5f ? x1() - pw - 6.0f : x0() + 6.0f;
                const float ry = zone_.y + 6.0f;
                dl.fill({rx, ry, pw, ph}, theme::withOpacity(p.surface1, 0.92f * model_.opacity), 6.0f);
                dl.stroke({rx, ry, pw, ph}, theme::withOpacity(p.borderStrong, model_.opacity), 1.0f, 6.0f);
                dl.text(rx + pw * 0.5f, CapMid{ry + ph * 0.5f}, Align::Centre, TextStyleId::Caption,
                        theme::withOpacity(p.text1, model_.opacity), text);
            }
        }
    }

private:
    float yFor(float power) const noexcept
    {
        return zeroY() - clampDb(10.0f * std::log10(power)) * eqDbScale(zone_);
    }
    using Row = std::array<float, kPoints>;
    void buildDynamic(bool rebuildStatic)
    {
        if (! ready_)
        {
            for (int i = 0; i < kPoints; ++i)
            {
                xs_[i] = x0() + (x1() - x0()) * i / (kPoints - 1);
                warped_[i] = DynamicBand::warp(frequencyAt(i));
            }
            ready_ = true;
        }
        // Only the live curve changes with the envelope. Keep the resting
        // curve and all four range boundaries between parameter edits.
        if (rebuildStatic)
        {
            Row basePower{};
            basePower.fill(1);
            for (int b = 0; b < base::deq::kBands; ++b)
            {
                const auto& band = model_.band[b];
                if (! band.enabled)
                    continue;
                const DynamicBand rest(band, band.gainDb), limit(band, band.gainDb + model_.rangeDb[b]);
                for (int i = 0; i < kPoints; ++i)
                {
                    const float f = warped_[i], p = rest.power(f);
                    basePower[i] *= p;
                    if (model_.rangeDb[b] != 0)
                        limits_[b][i] = limit.power(f) / p;
                }
            }
            for (int i = 0; i < kPoints; ++i)
            {
                rest_[i] = yFor(basePower[i]);
                for (int b = 0; b < base::deq::kBands; ++b)
                    if (model_.rangeDb[b] != 0)
                        limits_[b][i] = yFor(basePower[i] * limits_[b][i]);
            }
        }
        Row livePower{};
        livePower.fill(1);
        for (int b = 0; b < base::deq::kBands; ++b)
        {
            const auto& band = model_.band[b];
            const float db = band.gainDb + model_.changeDb[b];
            if (! band.enabled || db == 0)
                continue;
            const DynamicBand live(band, db);
            for (int i = 0; i < kPoints; ++i)
                livePower[i] *= live.power(warped_[i]);
        }
        for (int i = 0; i < kPoints; ++i)
            ys_[i] = yFor(livePower[i]);
        curve_.build(xs_.data(), ys_.data(), kPoints, 2.8f, std::numeric_limits<float>::quiet_NaN());
    }

    bool built_ = false, ready_ = false;
    Row rest_{}, warped_{};
    std::array<Row, base::deq::kBands> limits_{};
};

class FilterCurve final : public ResponseBase
{
public:
    using ResponseBase::ResponseBase;
    std::string_view kind() const noexcept override { return "filterCurve"; }
    // 0 dB, with room for +24 dB over it at 2.5 lpx a dB; a higher peak (GAIN and RESONANCE reach +35 dB) draws the
    // whole curve finer, so that its top is never cut.
    float zeroY() const noexcept { return filterZeroY(zone_); }
    float floorY() const noexcept { return filterFloorY(zone_); }

    bool setModel(const VisualModel& m) override
    {
        const bool changed = ! built_ || m.filterType != model_.filterType || m.slopeDb != model_.slopeDb ||
                             m.cutoffHz != model_.cutoffHz || m.filterGainDb != model_.filterGainDb ||
                             m.resonance != model_.resonance || m.mix != model_.mix || m.wah != model_.wah ||
                             m.wetHighPassHz != model_.wetHighPassHz;
        model_ = m;
        if (! changed)
            return false;
        built_ = true;
        const FilterLaw law(model_);
        const float cutoff = std::max(model_.cutoffHz, 20.0f);
        const int peak = filterPointAt(cutoff);
        float highest = 0;
        for (int i = 0; i < kFilterPoints; ++i)
        {
            const float f = i == peak ? cutoff : filterFrequencyAt(i);
            xs_[static_cast<std::size_t>(i)] = logX(f, x0(), x1());
            const float db = law.db(i == peak ? warped(f) : warpedPoints()[static_cast<std::size_t>(i)]);
            ys_[static_cast<std::size_t>(i)] = db;
            highest = std::max(highest, db);
        }
        perDb_ = std::min(kFilterPerDb, (zeroY() - zone_.y - 4) / std::max(highest, 1.0f));
        for (auto& y : ys_)
            y = std::clamp(zeroY() - y * perDb_, zone_.y + 4, floorY());
        curve_.build(xs_.data(), ys_.data(), kFilterPoints, 2, floorY());
        if (model_.filterType < 3)
        {
            const float hz = std::clamp(model_.cutoffHz, 20.0f, 20000.0f);
            handleX_ = logX(hz, x0(), x1());
            handleY_ = std::clamp(zeroY() - law.db(warped(hz)) * perDb_, zone_.y + 4, floorY());
        }
        return true;
    }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        zoneBox(dl, p, zone_);
        freqGrid(dl, p, x0(), x1(), zone_.y, zone_.bottom());
        curve_.emit(dl, ink(model_, p), ink(model_, p, 0.12f));
        if (model_.filterType < 3)
        {
            const float hx = handleX_, hy = handleY_;
            vline(dl, hx, zone_.y + 8, zone_.bottom() - 8, theme::withOpacity(p.text2, model_.opacity));
            if (! model_.wah)
            {
                const bool hot = model_.filterDrag;
                const float r = hot ? kFilterHotRadius : kFilterHandleRadius;
                dl.fill({hx - r, hy - r, 2 * r, 2 * r},
                        theme::withOpacity(hot ? p.surface3 : p.surface2, (hot ? 0.96f : 0.88f) * model_.opacity), r);
                dl.stroke({hx - r, hy - r, 2 * r, 2 * r}, ink(model_, p, hot ? 1.0f : 0.80f), hot ? 3 : 2, r);
                dl.fill({hx - 3, hy - 3, 6, 6}, theme::withOpacity(p.text1, model_.opacity), 3);
                if (hot && model_.dragReadout[0] != '\0')
                {
                    const void* nul = std::memchr(model_.dragReadout.data(), '\0', model_.dragReadout.size());
                    const std::size_t len =
                        nul != nullptr ? static_cast<std::size_t>(static_cast<const char*>(nul) -
                                                                 model_.dragReadout.data())
                                       : model_.dragReadout.size();
                    const std::string_view text(model_.dragReadout.data(), len);
                    const float tw = ctx.measure ? ctx.measure(TextStyleId::Caption, text)
                                                 : static_cast<float>(text.size()) * 8.5f;
                    const float pw = std::clamp(tw + 20.0f, 96.0f, 260.0f), ph = 24.0f;
                    const float rx = hx < (x0() + x1()) * 0.5f ? x1() - pw - 6.0f : x0() + 6.0f;
                    const float ry = zone_.y + 6.0f;
                    dl.fill({rx, ry, pw, ph}, theme::withOpacity(p.surface1, 0.92f * model_.opacity), 6.0f);
                    dl.stroke({rx, ry, pw, ph}, theme::withOpacity(p.borderStrong, model_.opacity), 1.0f, 6.0f);
                    dl.text(rx + pw * 0.5f, CapMid{ry + ph * 0.5f}, Align::Centre, TextStyleId::Caption,
                            theme::withOpacity(p.text1, model_.opacity), text);
                }
            }
        }
    }

private:
    bool built_ = false;
    float perDb_ = kFilterPerDb;
    float handleX_ = 0, handleY_ = 0;
};
} // namespace

std::unique_ptr<FxVisual> makeEqCurve(RectF zone)
{
    return std::make_unique<EqCurve>(zone);
}

std::unique_ptr<FxVisual> makeFilterCurve(RectF zone)
{
    return std::make_unique<FilterCurve>(zone);
}
} // namespace gui::screens::fxvis
