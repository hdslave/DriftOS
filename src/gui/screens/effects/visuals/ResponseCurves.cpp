// eqCurve and filterCurve (screens/effects.md "Visual kinds"): log-frequency grid (100, 1K, 10K) and the magnitude
// response, 2 lpx with a 12 % fill. 256 points, evaluated only when the model changes (≤ 0.3 ms on the A9).
//   eqCurve (2 BAND EQ; CHANNEL EQ draws up to 5 bands): 0 dB line, the combined response of the model's bands,
//     numbered handles ① ② … (Ø 24) at each band's frequency / gain.
//   filterCurve (FILTER): TYPE / SLOPE / RESONANCE / GAIN response, a 1 lpx text-2 cut-off line.
// The responses are display approximations (analogue prototypes), not the effect's exact transfer function.
#include "gui/screens/effects/visuals/EqTouch.h"
#include "gui/screens/effects/visuals/VisualDraw.h"

#include <array>
#include <cmath>
#include <cstring>
#include <memory>

namespace gui::screens::fxvis
{
namespace
{
constexpr int kPoints = 256;

float frequencyAt(int i) noexcept
{
    return 20.0f * std::pow(10.0f, 3.0f * static_cast<float>(i) / (kPoints - 1));
}

// Second-order magnitude (dB) of a low/high/band-pass prototype at ratio r = f / fc.
float poleDb(int type, float r, float q) noexcept
{
    const float qq = std::max(q, 0.2f), a = 1 - r * r, b = r / qq;
    const float den = std::sqrt(a * a + b * b);
    float h = 1;
    if (type == 0)
        h = 1 / den; // low-pass
    else if (type == 1)
        h = r * r / den; // high-pass
    else
        h = b / den; // band-pass
    return 20 * std::log10(std::max(h, 1e-5f));
}

float eqBandDb(const VisualModel::EqBand& b, float f) noexcept
{
    const float r = f / std::max(b.freqHz, 1.0f);
    switch (b.type)
    {
    case 0: // low shelf
        return b.gainDb / (1 + r * r);
    case 1: // high shelf
        return b.gainDb * r * r / (1 + r * r);
    case 2: // peaking: a bell over log frequency, narrower with Q
    {
        const float o = std::log2(r) * std::max(b.q, 0.1f) * 1.4f;
        return b.gainDb / (1 + o * o);
    }
    case 3: // low-pass
        return poleDb(0, r, b.q);
    default: // high-pass
        return poleDb(1, r, b.q);
    }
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
        bool changed = ! built_ || bands(m) != bands(model_) || m.outputGainDb != model_.outputGainDb;
        for (int b = 0; b < bands(m); ++b)
        {
            const auto &n = m.band[static_cast<std::size_t>(b)], &o = model_.band[static_cast<std::size_t>(b)];
            changed |= n.type != o.type || n.freqHz != o.freqHz || n.gainDb != o.gainDb || n.q != o.q ||
                       n.enabled != o.enabled;
        }
        model_ = m;
        if (! changed)
            return false;
        built_ = true;
        for (int i = 0; i < kPoints; ++i)
        {
            const float f = frequencyAt(i);
            float db = model_.outputGainDb;
            for (int b = 0; b < bands(model_); ++b)
            {
                const auto& band = model_.band[static_cast<std::size_t>(b)];
                if (band.enabled)
                    db += eqBandDb(band, f);
            }
            xs_[static_cast<std::size_t>(i)] = logX(f, x0(), x1());
            ys_[static_cast<std::size_t>(i)] = zeroY() - clampDb(db) * kEqDbScale;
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
        freqGrid(dl, p, x0(), x1(), zone_.y, zone_.bottom());
        hline(dl, x0(), x1(), zeroY(), p.borderStrong);
        dl.text(x0() - 4, CapMid{zeroY()}, Align::Right, TextStyleId::Caption, p.text3, "0");

        if (drag >= 0)
        {
            const auto d = static_cast<std::size_t>(drag);
            vline(dl, hx[d], zone_.y + 4, zone_.bottom() - 4, ink(model_, p, 0.42f));
            if (model_.band[d].hasGain)
                hline(dl, x0(), x1(), hy[d], ink(model_, p, 0.30f));
        }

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
            dl.stroke({cx - r, cy - r, 2 * r, 2 * r}, ink(model_, p, lit ? 1.0f : 0.55f), 2, r);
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
    bool built_ = false;
};

class FilterCurve final : public ResponseBase
{
public:
    using ResponseBase::ResponseBase;
    std::string_view kind() const noexcept override { return "filterCurve"; }
    float topY() const noexcept { return zone_.y + 40; } // 0 dB
    float floorY() const noexcept { return zone_.bottom() - 8; }

    bool setModel(const VisualModel& m) override
    {
        const bool changed = ! built_ || m.filterType != model_.filterType || m.slopeDb != model_.slopeDb ||
                             m.cutoffHz != model_.cutoffHz || m.filterGainDb != model_.filterGainDb ||
                             m.resonance != model_.resonance;
        model_ = m;
        if (! changed)
            return false;
        built_ = true;
        const float fc = std::max(model_.cutoffHz, 1.0f);
        for (int i = 0; i < kPoints; ++i)
        {
            const float f = frequencyAt(i);
            float db = 0;
            if (model_.filterType < 3)
            {
                db = poleDb(model_.filterType, f / fc, model_.resonance);
                if (model_.slopeDb >= 24)
                    db *= 2;
            }
            db = std::max(-30.0f, db + model_.filterGainDb);
            xs_[static_cast<std::size_t>(i)] = logX(f, x0(), x1());
            ys_[static_cast<std::size_t>(i)] = std::clamp(topY() - db * 3.2f, zone_.y + 4, floorY());
        }
        curve_.build(xs_.data(), ys_.data(), kPoints, 2, floorY());
        return true;
    }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        zoneBox(dl, p, zone_);
        freqGrid(dl, p, x0(), x1(), zone_.y, zone_.bottom());
        curve_.emit(dl, ink(model_, p), ink(model_, p, 0.12f));
        if (model_.filterType < 3)
            vline(dl, logX(model_.cutoffHz, x0(), x1()), zone_.y + 8, zone_.bottom() - 8,
                  theme::withOpacity(p.text2, model_.opacity));
    }

private:
    bool built_ = false;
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
