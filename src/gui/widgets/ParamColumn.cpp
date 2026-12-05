#include "gui/widgets/ParamColumn.h"

#include "gui/core/Layout.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/LiveMarks.h"
#include "gui/widgets/MotionBadge.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
} // namespace

RectF ParamColumn::bounds() const noexcept
{
    return L::column(index_);
}

void ParamColumn::build(DrawList& dl, const UiContext& ctx) const
{
    draw(dl, ctx, index_, model_);
}

namespace
{
// Spread the readouts toward the first and last hardware encoders.
constexpr float firstReadout = 92, readoutPitch = 219;
float readoutX(int index0, bool classic) noexcept
{
    return classic ? firstReadout + readoutPitch * static_cast<float>(index0) : L::columnX(index0) + L::columnW / 2;
}
float readoutHalf(float cx) noexcept
{
    return std::min({L::columnW / 2, cx, L::canvasW - cx});
}
} // namespace

RectF ParamColumn::motionBadge(int index0, const tokens::Palette& p, bool compactReadout) noexcept
{
    const bool classic = p.classic && ! p.hdslave;
    const float cx = readoutX(index0, classic);
    const float valueY = compactReadout || classic ? 711.0f : L::columnValueY;
    return MotionBadge::at(cx + readoutHalf(cx) - 6, valueY - MotionBadge::kH / 2);
}

void ParamColumn::draw(DrawList& dl, const UiContext& ctx, int index0, const ParamColumnModel& c)
{
    if (c.spec == nullptr)
        return; // empty: nothing drawn (UID-003 keeps the column's place, UID-311 keeps the strip)
    const auto& p = ctx.palette;
    const auto& s = *c.spec;
    const bool classic = p.classic && ! p.hdslave;
    const float x = L::columnX(index0);
    const float cx = readoutX(index0, classic);
    const float halfRoom = readoutHalf(cx);
    const bool grey = c.disabled || c.inactive;
    if (c.locked) // 1.5 lpx mod outline inset 4 lpx
        dl.stroke({cx - halfRoom + 4, L::stripY + 28, 2 * halfRoom - 8, 108}, p.mod, 1.5f, tk::radiusS);

    // Caption in Label, Caption when it would reach the mod dot / lock glyph room or the FINE flag. The Classic
    // geometry sets it in Body a little lower and marks a lockable parameter by the mod ink instead of the dot; HDSLAVE
    // sets it as large as the column allows (controlLabelStyle).
    const bool fineFlag = c.fine && ! c.disabled;
    const float captionRoom = 2 * halfRoom - (fineFlag ? 2 * 48.0f : 2 * 24.0f);
    // HDSLAVE beside the FINE flag: the largest size that stays clear of it (TRIGGER MODE ran under the flag).
    const auto captionStyle =
        p.hdslave && fineFlag
            ? fitStyle(ctx.measure, {TextStyleId::ValueS, TextStyleId::Body, TextStyleId::Label, TextStyleId::Caption},
                       s.label, captionRoom)
        : p.hdslave ? controlLabelStyle(ctx, s.label, L::columnW - (c.locked ? 40.0f : 0.0f))
        : p.classic
            ? fitStyle(ctx.measure, {TextStyleId::Body, TextStyleId::Label, TextStyleId::Caption}, s.label, captionRoom)
            : fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, s.label, captionRoom);
    const float captionY = c.compactReadout || classic ? 674.0f : p.hdslave ? 668.0f : L::columnCaptionY;
    char labelBuf[96];
    const auto label =
        classic ? TrackTile::middleTruncate(s.label, captionRoom, captionStyle, ctx.measure, labelBuf, sizeof labelBuf)
                : s.label;
    const float captionW = ctx.measure ? ctx.measure(captionStyle, label) : 0;
    if (s.lockable && ! p.classic) // 6 lpx mod dot before the caption (UID-014, UID-165)
        dl.fill({cx - captionW / 2 - 13, L::columnCaptionY - 3, 6, 6}, p.mod, 3);
    const auto captionInk = p.classic && s.lockable ? p.mod : (c.compactReadout ? p.text2 : p.text1);
    dl.text(cx, captionY, Align::Centre, captionStyle, grey ? p.text3 : captionInk, label);
    if (c.locked) // 12 lpx lock glyph after the caption
        glyph::draw(dl, glyph::Kind::Lock, cx + captionW / 2 + 10, captionY - 5.5f,
                    12, p.mod);
    if (fineFlag) // on the caption's line
        dl.text(cx + halfRoom - 8, captionY, Align::Right, TextStyleId::Caption, p.accent, "FINE");

    char buf[32];
    const int len = c.valueText.empty()
                        ? std::clamp(s.formatValue(c.value, buf, sizeof buf), 0, static_cast<int>(sizeof buf) - 1)
                        : 0;
    const auto value = c.valueText.empty() ? std::string_view(buf, static_cast<std::size_t>(len)) : c.valueText;
    // An M badge takes the value row's right end: the value keeps clear of it on both sides.
    const float badgeRoom = c.motion != 0 ? 2 * (MotionBadge::kW + 6) : 0.0f;
    const float room = 2 * halfRoom - (p.hdslave ? 2 * tk::space[3] : 16.0f) - badgeRoom;
    const bool compactValue = c.compactReadout || classic;
    const auto valueStyle =
        compactValue
            ? fitStyle(ctx.measure, {TextStyleId::Value, TextStyleId::ValueS}, value, room)
            : fitStyle(ctx.measure, {TextStyleId::ValueL, TextStyleId::Value, TextStyleId::ValueS}, value, room);
    char valueBuf[96];
    const auto readout =
        classic ? TrackTile::middleTruncate(value, room, valueStyle, ctx.measure, valueBuf, sizeof valueBuf) : value;
    dl.text(cx, compactValue ? 711.0f : L::columnValueY, Align::Centre, valueStyle,
            c.locked ? p.mod : (grey ? p.text3 : p.text1), readout);
    if (c.motion != 0)
        MotionBadge::draw(dl, ctx, motionBadge(index0, p, c.compactReadout), static_cast<MotionMark>(c.motion));
    if (c.touched)
        dl.fill({cx - 40, classic ? 724.0f : L::columnUnderlineY, 80, 2}, p.accent, 1);
    if (! c.subReadout.empty())
        dl.text(cx, L::columnSubY, Align::Centre, TextStyleId::Caption, p.text2, c.subReadout);
    if (c.readOnly)
        return;

    // Value track 128 × 2 at x + 40 … x + 168.
    const float tw = classic ? 115.2f : 128.0f;
    const float tx = cx - tw / 2, ty = compactValue ? 729.0f : L::columnTrackY;
    if (s.kind == ColumnSpec::Kind::Bool || (p.classic && (s.kind == ColumnSpec::Kind::Enum || c.stepped)))
        return; // the Classic geometry shows a choice by its value alone
    dl.fill({tx, ty, tw, 2}, p.borderStrong, 1);
    if (s.kind == ColumnSpec::Kind::Enum || c.stepped)
    {
        dl.text(x + 36, ty + 1, Align::Centre, TextStyleId::Body, p.text3, "\xE2\x80\xB9");  // ‹
        dl.text(x + 172, ty + 1, Align::Centre, TextStyleId::Body, p.text3, "\xE2\x80\xBA"); // ›
        return;
    }
    const float t = s.normalised(c.value);
    const auto ink = grey ? p.text3 : p.text2;
    if (s.bipolar)
    {
        const float a = std::min(cx, tx + tw * t), b = std::max(cx, tx + tw * t);
        dl.fill({a, ty, std::max(2.0f, b - a), 2}, ink, 1);
        dl.fill({cx - 1, ty - 4, 2, 10}, ink); // 2 × 8 centre tick (mock: 2 × 10 from y 735)
    }
    else
        dl.fill({tx, ty, std::max(2.0f, tw * t), 2}, ink, 1);
    if (c.hasLive)
        live::trackMark(dl, p, tx, tw, ty, t, s.normalised(c.live), grey); // gui/widgets/LiveMarks.h
}
float ColumnSpec::step(float v, int detents, bool fine) const noexcept
{
    const float s = fine ? fineStep : coarseStep;
    if (unsetOrigin >= 0.0f && v < 0.0f)
        v = unsetOrigin;
    float next = clamp(v + s * static_cast<float>(detents));
    if (unsetOrigin >= 0.0f)
        next = std::max(0.0f, next);
    if (kind != Kind::Continuous)
        return std::round(next);
    if (next == minValue || next == maxValue)
        return next;
    const auto exact = [](float f) {
        const double d = std::round(static_cast<double>(f) * 1e6) / 1e6;
        return static_cast<float>(d) == f ? d : static_cast<double>(f);
    };
    const float grid = std::min(fineStep, coarseStep) > 0 ? std::min(fineStep, coarseStep) : s;
    if (grid > 0)
    {
        const double g = exact(grid), lo = exact(minValue);
        const double q = (static_cast<double>(next) - lo) / g, k = std::round(q);
        if (std::fabs(q - k) < 0.01)
            next = clamp(static_cast<float>(lo + k * g));
    }
    return next;
}

int ColumnSpec::formatValue(float v, char* buf, int size) const noexcept
{
    if (format != nullptr)
        return format(ctx, v, buf, size);
    return std::snprintf(buf, static_cast<std::size_t>(size), "%g", static_cast<double>(v));
}
} // namespace gui
