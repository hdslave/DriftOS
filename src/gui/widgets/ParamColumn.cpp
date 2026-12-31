#include "gui/widgets/ParamColumn.h"

#include "gui/core/Layout.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Noir.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/LiveMarks.h"
#include "gui/widgets/MotionBadge.h"
#include "gui/widgets/NoirNumber.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;

// Only the built-in strip vocabulary changes case. Preserve acronyms, mapped names and plug-in text.
std::string_view cloudLabel(std::string_view text)
{
    static constexpr struct
    {
        std::string_view original, label;
    } captions[] = {{"VOLUME", "Volume"}, {"PAN", "Pan"}, {"PITCH", "Pitch"}, {"TIME STRETCH", "Time stretch"},
                    {"LOOP", "Loop"}, {"TRIGGER MODE", "Trigger mode"}, {"ON", "On"}, {"OFF", "Off"},
                    {"ONE SHOT", "One shot"}, {"GATE", "Gate"}, {"SEND AMOUNT", "Send amount"},
                    {"HEADPHONES", "Headphones"}, {"MASTER", "Master"}, {"OFFSET", "Offset"},
                    {"RETRIGGER CNT", "Retrigger cnt"}, {"RETRIGGER SPD", "Retrigger spd"},
                    {"SHIFT", "Shift"}, {"SHIFT AREA", "Shift area"}, {"TRANSPOSE", "Transpose"},
                    {"VELOCITY", "Velocity"}, {"CHOKE", "Choke"}, {"PAD COLOR", "Pad color"},
                    {"MOTION REC", "Motion rec"}, {"MUTE MODE", "Mute mode"}, {"STOP SOUND", "Stop sound"},
                    {"START", "Start"}, {"LOOP START", "Loop start"}, {"LENGTH", "Length"}};
    for (const auto& entry : captions)
        if (entry.original == text)
            return entry.label;
    return text;
}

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

float ParamColumn::readoutCentre(int index0, const tokens::Palette&) noexcept
{
    return L::columnCentre(index0);
}

RectF ParamColumn::motionBadge(int index0, const tokens::Palette&) noexcept
{
    return MotionBadge::at(L::column(index0).right() - 6, L::columnValueY - MotionBadge::kH / 2);
}

void ParamColumn::draw(DrawList& dl, const UiContext& ctx, int index0, const ParamColumnModel& c, noir::Number* number)
{
    if (number && (! c.spec || c.disabled || c.inactive || c.readOnly || c.spec->kind == ColumnSpec::Kind::Bool ||
                   c.spec->kind == ColumnSpec::Kind::Enum))
    {
        number->reset();
        number = nullptr;
    }
    if (c.spec == nullptr)
        return; // empty: nothing drawn (UID-003 keeps the column's place, UID-311 keeps the strip)
    const auto& p = ctx.palette;
    const auto& s = *c.spec;
    const float cx = readoutCentre(index0, p);
    constexpr float halfRoom = L::columnW / 2;
    const bool grey = c.disabled || c.inactive;
    if (c.locked) // 1.5 lpx mod outline inset 4 lpx
        dl.stroke({cx - halfRoom + 4, L::columnTop + 3, 2 * halfRoom - 8, L::columnH - 6}, p.mod, 1.5f, tk::radiusS);

    const bool fineFlag = c.fine && ! c.disabled;
    const float fineWidth = fineFlag && ctx.measure ? ctx.measure(TextStyleId::Caption, "FINE") + 6 : 0;
    const bool showLock = c.locked || c.pinned;
    const float captionInset = std::max(24.0f, 8 + fineWidth + (showLock ? 24.0f : 0.0f));
    const float captionRoom = 2 * (halfRoom - captionInset);
    const auto caption = p.cloudPop && ! c.mappedName ? cloudLabel(s.label) : s.label;
    // The caption as large as its room allows, a size at a time before it is shortened (every theme).
    auto captionStyle = c.mappedName
                            ? TextStyleId::BodyStrong
                            : fitStyle(ctx.measure, {TextStyleId::BodyStrong, TextStyleId::Label, TextStyleId::Caption},
                                       caption, captionRoom);
    if (p.noir && ! c.mappedName && captionStyle == TextStyleId::BodyStrong)
        captionStyle = TextStyleId::Label;
    const bool scrollCaption = c.mappedName && ctx.scrollNames &&
                               spacedTextWidth(ctx.measure, captionStyle, s.label) > captionRoom;
    char labelBuf[96];
    const auto label = scrollCaption ? s.label
        : TrackTile::middleTruncate(caption, captionRoom, captionStyle, ctx.measure, labelBuf, sizeof labelBuf);
    const float spacing = c.mappedName ? 0 : noir::tracking(ctx, captionStyle, label, captionRoom);
    const float labelWidth = scrollCaption ? captionRoom : spacedTextWidth(ctx.measure, captionStyle, label, spacing);
    const float captionY = L::columnCaptionY + (p.noir ? 1.6f : 0.0f);
    // Discrete choices show their value alone, without a value track.
    const bool choice = s.kind == ColumnSpec::Kind::Bool || s.kind == ColumnSpec::Kind::Enum || c.stepped;
    const auto captionInk = c.compactReadout && choice ? p.text3
                            : s.lockable               ? p.mod
                            : c.compactReadout         ? p.text2
                                                       : p.text1;
    const auto labelInk = c.disabled || (c.inactive && ! c.mappedName) ? p.text3 : captionInk;
    if (scrollCaption)
        TrackTile::drawName(dl, ctx, cx - captionRoom / 2, captionY + capMidAboveCentre(captionStyle), captionRoom,
                            captionStyle, labelInk, label);
    else
        dl.text(cx, CapMid{captionY}, Align::Centre, captionStyle, labelInk, label, spacing);
    if (showLock)
        glyph::draw(dl, glyph::Kind::Lock, cx + labelWidth / 2 + 6, captionY - 6, 12, p.mod);
    if (fineFlag)
        dl.text(cx + halfRoom - 8, CapMid{captionY}, Align::Right, TextStyleId::Caption, p.accent, "FINE");

    char buf[64]; // includes the full value text supplied by the plug-in host
    const int len = c.valueText.empty()
                        ? std::clamp(s.formatValue(c.value, buf, sizeof buf), 0, static_cast<int>(sizeof buf) - 1)
                        : 0;
    auto value = c.valueText.empty() ? std::string_view(buf, static_cast<std::size_t>(len)) : c.valueText;
    if (p.cloudPop && ! c.mappedName && c.valueText.empty() && choice)
        value = cloudLabel(value);
    // An M badge takes the value row's right end: the value keeps clear of it on both sides.
    const float badgeRoom = c.motion != 0 ? 2 * (MotionBadge::kW + 6) : 0.0f;
    const float room = 2 * halfRoom - 16.0f - badgeRoom;
    // The compact readout (value, then value-s) between the caption and the encoder scale, in every theme.
    const auto valueStyle = fitStyle(ctx.measure, {TextStyleId::Value, TextStyleId::ValueS}, value, room);
    const auto valueInk = c.locked ? p.mod : (grey ? p.text3 : p.text1);
    if (ctx.scrollNames && ctx.measure && ctx.measure(valueStyle, value) > room)
    {
        if (number)
            number->reset();
        constexpr auto scrollStyle = TextStyleId::Value;
        TrackTile::drawName(dl, ctx, cx - room / 2, L::columnValueY + capMidAboveCentre(scrollStyle), room,
                            scrollStyle, valueInk, value);
    }
    else
    {
        char valueBuf[96];
        const auto readout = ctx.scrollNames ? value
                                             : TrackTile::middleTruncate(value, room, valueStyle, ctx.measure, valueBuf,
                                                                         sizeof valueBuf);
        if (number)
            number->centred(dl, ctx, cx, CapMid{L::columnValueY}, valueStyle, valueInk, readout, readout == value);
        else
            dl.text(cx, CapMid{L::columnValueY}, Align::Centre, valueStyle, valueInk, readout);
    }
    if (c.motion != 0)
        MotionBadge::draw(dl, ctx, motionBadge(index0, p), static_cast<MotionMark>(c.motion));
    if (c.touched)
        dl.fill({cx - 40, L::columnUnderlineY, 80, 2}, p.accent, 1);
    if (! c.subReadout.empty())
    {
        char subBuf[96];
        const auto sub = TrackTile::middleTruncate(c.subReadout, 2 * halfRoom - 16, TextStyleId::Caption,
                                                   ctx.measure, subBuf, sizeof subBuf);
        dl.text(cx, CapMid{L::columnSubY - (p.cloudPop ? 4.0f : 0.0f)}, Align::Centre, TextStyleId::Caption, p.text2, sub);
    }
    if (c.readOnly)
        return;

    // Value track 115.2 × 2 (72 panel pixels) centred under the readout.
    constexpr float tw = 115.2f;
    const float tx = cx - tw / 2;
    const float ty = (c.subReadout.empty() ? L::columnTrackY : L::columnTrackTightY) - (p.cloudPop ? 4.0f : 0.0f);
    if (choice)
        return;
    // A calibrated scale and a round index distinguish the setting from the live mark's vertical line.
    if (! p.noir && ! p.cloudPop)
        for (int i = 0; i <= 8; ++i)
        {
            const float x = tx + tw * static_cast<float>(i) / 8;
            const float h = i % 4 == 0 ? 8.0f : 5.0f;
            dl.fill({x - 0.8f, ty + 1 - h / 2, 1.6f, h}, p.borderStrong);
        }
    if (p.cloudPop)
    {
        // Three calibration marks on a pale rail make the live mark easy to pick out.
        dl.fill({tx - 1, ty - 1, tw + 2, 4}, theme::withOpacity(p.border, 0.36f), 2);
        for (float x : {tx, cx, tx + tw})
            dl.fill({x - 1, ty - 3, 2, 8}, theme::withOpacity(p.borderStrong, 0.66f), 1);
    }
    else
        dl.fill({tx, ty, tw, 2}, p.border, 1);
    const float t = s.normalised(c.value);
    const auto ink = grey ? p.text3 : p.cloudPop ? p.accent : p.text2;
    if (s.bipolar)
    {
        const float a = std::min(cx, tx + tw * t), b = std::max(cx, tx + tw * t);
        dl.fill({a, ty, std::max(2.0f, b - a), 2}, ink, 1);
        dl.fill({cx - 1, ty - 4, 2, 10}, ink); // 2 × 8 centre tick (mock: 2 × 10 from y 735)
    }
    else
        dl.fill({tx, ty, std::max(2.0f, tw * t), 2}, ink, 1);
    if (p.noir)
        dl.fill({tx + tw * t - 2, ty - 4, 4, 10}, grey ? p.text3 : p.text1);
    else if (p.cloudPop)
    {
        dl.fill({tx + tw * t - 6, ty - 5, 12, 12}, ink, 6);
        dl.fill({tx + tw * t - 3, ty - 2, 6, 6}, p.onAccent, 3);
    }
    else
        dl.fill({tx + tw * t - 4, ty - 3, 8, 8}, grey ? p.text3 : p.text1, 4);
    if (c.hasLive)
        live::trackMark(dl, p, tx, tw, ty, t, s.normalised(c.live), grey); // gui/widgets/LiveMarks.h
}
float ColumnSpec::step(float v, int detents, bool fine) const noexcept
{
    if (stepFor != nullptr)
        return stepFor(v, detents);
    const float s = fine ? fineStep : (coarseFor != nullptr ? coarseFor(ctx, v) : coarseStep);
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
