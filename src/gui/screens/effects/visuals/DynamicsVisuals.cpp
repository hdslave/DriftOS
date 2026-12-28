// meters and duckEnvelope (screens/effects.md "Visual kinds", UID-834). Both read the slot's live telemetry
// (FxMeterView) once per frame through the model; the static parts are cached, the live parts (bars,
// the envelope dot, the chip flash) are a few rectangles.
//   meters (COMPRESSOR, LIMITER): transfer curve and grid beside stereo input and output levels, all on one scale in
//     dB, −52 … 0 dBFS (THRESHOLD's range), so the input bar reaches the marker where the effect starts to work.
//     Reduction (of the wet signal) reads from the right. The bars rise at once and fall 20 dB in 300 ms, as the
//     mixer's.
//   duckEnvelope (DUCKER): SOURCE TRIGGER caption + 40 × 40 chip in the source track colour whose frame flashes
//     on every source trigger; graph x 248–1232 with the gain-reduction axis 0 / 50 / 100, the duck shape (ATTACK,
//     CURVE, RELEASE, CURVE, DEPTH) 2 lpx in the slot ink and a `playhead` dot riding the live envelope.
#include "gui/screens/effects/visuals/EffectLaws.h"
#include "gui/screens/effects/visuals/VisualDraw.h"
#include "gui/core/Feeds.h"
#include "gui/core/UiState.h"

#include <array>
#include <memory>
#include <cmath>
#include <cstdio>

namespace gui::screens::fxvis
{
namespace
{
class Meters final : public FxVisual
{
public:
    static constexpr int kPoints = 65;
    explicit Meters(RectF zone) : FxVisual(zone), transfer_(kPoints), diagonal_(kPoints) {}
    std::string_view kind() const noexcept override { return "meters"; }
    float gx0() const noexcept { return zone_.x + 16; }
    float gy0() const noexcept { return zone_.y + 12; }
    float graphWidth() const noexcept { return zone_.w * 0.4f; }
    float graphHeight() const noexcept { return zone_.h - 24; }

    bool setModel(const VisualModel& m) override
    {
        const bool changed =
            ! built_ || m.threshold != model_.threshold || m.ratio != model_.ratio || m.kneeDb != model_.kneeDb ||
            m.makeupDb != model_.makeupDb || m.mix != model_.mix;
        model_ = m;
        if (! changed)
            return false;
        built_ = true;
        const float threshold = (std::clamp(model_.threshold, 0.0f, 1.0f) - 1) * kDynamicsRangeDb;
        for (int i = 0; i < kPoints; ++i)
        {
            const float in = static_cast<float>(i) / (kPoints - 1), inDb = (in - 1) * kDynamicsRangeDb;
            const float wet = dynamicsDb(inDb, threshold, model_.ratio, model_.kneeDb) + model_.makeupDb;
            const float out = scale(inDb + mixedDb(wet - inDb, model_.mix));
            xs_[static_cast<std::size_t>(i)] = gx0() + in * graphWidth();
            ys_[static_cast<std::size_t>(i)] = gy0() + (1 - out) * graphHeight();
            dx_[static_cast<std::size_t>(i)] = xs_[static_cast<std::size_t>(i)];
            dy_[static_cast<std::size_t>(i)] = gy0() + (1 - in) * graphHeight();
        }
        transfer_.build(xs_.data(), ys_.data(), kPoints, 2, NAN);
        diagonal_.build(dx_.data(), dy_.data(), kPoints, 1, NAN);
        return true;
    }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        zoneBox(dl, p, zone_);
        const float right = gx0() + graphWidth();
        dl.fill({gx0(), gy0(), graphWidth(), graphHeight()}, p.surface1, 4);
        for (int i = 1; i < 4; ++i)
        {
            const float at = static_cast<float>(i) / 4;
            vline(dl, gx0() + graphWidth() * at, gy0(), gy0() + graphHeight(), p.border);
            hline(dl, gx0(), right, gy0() + graphHeight() * at, p.border);
        }
        diagonal_.emit(dl, p.borderStrong, 0);
        transfer_.emit(dl, ink(model_, p), 0);
        dl.text(gx0() + 12, gy0() + 16, Align::Left, TextStyleId::Caption, p.text2, "TRANSFER");

        const float x = right + 92, width = zone_.right() - 24 - x;
        const float fall = 20 * static_cast<float>(std::clamp(ctx.nowMs - shownMs_, 0.0, 1000.0)) / 300;
        shownMs_ = ctx.nowMs;
        const auto stereo = [&](float y, std::string_view label, const std::array<float, 2>& levels,
                                std::array<float, 2>& shown) {
            dl.text(x - 16, y, Align::Right, TextStyleId::Label, p.text2, label);
            float top = y - 11;
            for (std::size_t c = 0; c < levels.size(); ++c)
            {
                dl.fill({x, top, width, 9}, p.surface3, 2);
                shown[c] = std::max(toDb(levels[c]), shown[c] - fall);
                const float w = scale(shown[c]) * width;
                if (w > 0.5f)
                    dl.fill({x, top, w, 9}, p.meterLow, 2);
                top += 13;
            }
        };
        const float mid = zone_.y + zone_.h / 2;
        stereo(mid - 46, "IN", model_.in, shownIn_);
        const float threshold = x + width * std::clamp(model_.threshold, 0.0f, 1.0f);
        vline(dl, threshold, mid - 62, mid - 30, p.text1, 3);
        dl.text(x - 16, mid, Align::Right, TextStyleId::Label, p.text2, "GR");
        dl.fill({x, mid - 6, width, 12}, p.surface3, 2);
        const float gr = std::clamp(model_.gainReduction, 0.0f, 1.0f) * width;
        if (gr > 0.5f)
            dl.fill({x + width - gr, mid - 6, gr, 12}, p.text2, 2);
        stereo(mid + 46, "OUT", model_.out, shownOut_);
    }
    bool dirty(double) const override // the bars on their way down are drawn to the end
    {
        const auto lit = [](const std::array<float, 2>& db) { return std::max(db[0], db[1]) > -kDynamicsRangeDb; };
        return model_.playing || lit(shownIn_) || lit(shownOut_) || model_.gainReduction > 1e-3f;
    }

private:
    static float scale(float db) noexcept { return std::clamp(1 + db / kDynamicsRangeDb, 0.0f, 1.0f); }
    mutable std::array<float, 2> shownIn_ {-120.0f, -120.0f}, shownOut_ {-120.0f, -120.0f}; // dBFS
    mutable double shownMs_ = 0;
    bool built_ = false;
    Polyline transfer_, diagonal_;
    std::array<float, kPoints> xs_{}, ys_{}, dx_{}, dy_{};
};

class DuckEnvelope final : public FxVisual
{
public:
    static constexpr int kPoints = 161;
    explicit DuckEnvelope(RectF zone) : FxVisual(zone), shape_(kPoints) {}
    std::string_view kind() const noexcept override { return "duckEnvelope"; }
    float gx0() const noexcept { return 248; }
    float gx1() const noexcept { return 1232; }
    float gy0() const noexcept { return zone_.y + 20; }
    float gy1() const noexcept { return zone_.bottom() - 20; }

    bool setModel(const VisualModel& m) override
    {
        const bool changed = ! built_ || m.attackFraction != model_.attackFraction ||
                             m.releaseFraction != model_.releaseFraction || m.attackCurve != model_.attackCurve ||
                             m.releaseCurve != model_.releaseCurve || m.duckDepth != model_.duckDepth;
        model_ = m;
        if (! changed)
            return false;
        built_ = true;
        const DuckPoints points(zone_, model_);
        const float floor = points.floor;
        ax_ = points.attack;
        rx_ = points.release;
        floor_ = floor;
        int n = 0;
        auto add = [&](float x, float y)
        {
            xs_[static_cast<std::size_t>(n)] = x;
            ys_[static_cast<std::size_t>(n)] = y;
            ++n;
        };
        add(gx0(), gy0());
        add(kDuckStart, gy0());
        constexpr int kSeg = 70;
        for (int i = 1; i <= kSeg; ++i)
        {
            const float t = static_cast<float>(i) / kSeg;
            add(kDuckStart + (ax_ - kDuckStart) * t, gy0() + (floor - gy0()) * duckShape(t, model_.attackCurve));
        }
        for (int i = 1; i <= kSeg; ++i)
        {
            const float t = static_cast<float>(i) / kSeg;
            add(ax_ + (rx_ - ax_) * t, floor + (gy0() - floor) * duckShape(t, model_.releaseCurve));
        }
        add(gx1(), gy0());
        shape_.build(xs_.data(), ys_.data(), n, 2, NAN);
        return true;
    }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        zoneBox(dl, p, zone_);
        const auto src = model_.sourceColour != 0 ? model_.sourceColour : ink(model_, p);
        // The SOURCE selector already names the track. This lamp only shows trigger activity.
        const float mid = zone_.y + zone_.h / 2 + 12;
        dl.text(120, mid - 40, Align::Centre, TextStyleId::Caption, p.text2, "SOURCE TRIGGER");
        dl.fill({100, mid - 20, 40, 40}, src, 6);
        dl.stroke({96, mid - 24, 48, 48}, model_.sourceFlash ? p.text1 : src, model_.sourceFlash ? 4 : 2, 6);
        const auto pulse = model_.sourceFlash ? p.text1 : p.bg;
        dl.fill({107, mid + 5, 9, 3}, pulse);
        dl.fill({114, mid - 8, 3, 16}, pulse);
        dl.fill({114, mid - 8, 12, 3}, pulse);
        dl.fill({123, mid - 8, 3, 16}, pulse);
        dl.fill({124, mid + 5, 9, 3}, pulse);
        static constexpr std::string_view marks[] = {"0", "50", "100"};
        for (int v = 0; v < 3; ++v)
        {
            const float y = gy0() + (gy1() - gy0()) * 0.5f * static_cast<float>(v);
            hline(dl, gx0(), gx1(), y, p.border);
            dl.text(gx0() - 8, CapMid{y}, Align::Right, TextStyleId::Caption, p.text3, marks[v]);
        }
        shape_.emit(dl, ink(model_, p), 0);
        // Keep the release bend clear when there is no moving playhead.
        if (! model_.playing)
            return;
        const float depth = std::max(model_.duckDepth, 0.01f);
        const float env = std::clamp(model_.envelope / depth, 0.0f, 1.0f);
        const float x = ax_ + (rx_ - ax_) * std::clamp(duckPhase(1 - env, model_.releaseCurve), 0.0f, 1.0f);
        const float y = gy0() + (floor_ - gy0()) * env;
        dl.fill({x - 5, y - 5, 10, 10}, p.playhead, 5);
    }
    bool dirty(double) const override { return model_.playing; }

private:
    bool built_ = false;
    float ax_ = 0, rx_ = 0, floor_ = 0;
    Polyline shape_;
    std::array<float, kPoints> xs_{}, ys_{};
};
} // namespace

std::unique_ptr<FxVisual> makeMeters(RectF zone)
{
    return std::make_unique<Meters>(zone);
}

std::unique_ptr<FxVisual> makeDuckEnvelope(RectF zone)
{
    return std::make_unique<DuckEnvelope>(zone);
}
} // namespace gui::screens::fxvis
