#include "gui/widgets/TrackTile.h"

#include "gui/core/TextScroll.h"
#include "gui/theme/Noir.h"

#include "gui/core/UiState.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Meter.h"
#include "gui/widgets/MotionBadge.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr float kPanelPixel = 1.6f; // canvas units per pixel on the SP-16
constexpr float kHomeInset = 8 * kPanelPixel;

float textW(const UiContext& ctx, TextStyleId s, std::string_view t)
{
    return ctx.measure ? ctx.measure(s, t) : 8.0f * static_cast<float>(t.size());
}

// Track settings and the unsaved-take badge use a fixed plate with a fitted caption.
float badge(DrawList& dl, const UiContext& ctx, float x, float y, std::string_view text, std::uint32_t fill,
            std::uint32_t ink, float w, bool large = false)
{
    const auto style =
        large ? fitStyle(ctx.measure, {TextStyleId::BodyStrong, TextStyleId::Label, TextStyleId::Caption}, text, w - 8)
              : fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, text, w - 8);
    dl.fill({x, y + 12, w, 28}, fill, ctx.palette.cloudPop ? 9 : tk::radiusXs);
    dl.text(x + w / 2, CapMid{y + 26}, Align::Centre, style, ink, text);
    return x + w + 6;
}

// One-shot reads left to right. The loop turns back at the left edge of the same badge.
void playbackBadge(DrawList& dl, RectF r, std::uint32_t fill, std::uint32_t ink, std::string_view mode)
{
    dl.fill(r, fill, 1);
    const float cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    if (mode == "→")
    {
        dl.fill({cx - 15, cy - 1.6f, 18, 3.2f}, ink);
        for (int i = 0; i < 5; ++i)
        {
            const float half = 6.0f - i;
            dl.fill({cx + 2, cy - half, (i + 1) * 2.4f, 2 * half}, ink);
        }
    }
    else if (mode == "⟲")
    {
        // An open return path with a rounded turn and an upward arrowhead.
        auto line = [&](float x1, float y1, float x2, float y2)
        { glyph::line(dl, cx + x1, cy + y1, cx + x2, cy + y2, 2.4f, ink); };
        line(-3, -5.5f, 5, -5.5f);
        line(5, -5.5f, 8.5f, -4);
        line(8.5f, -4, 10, -1);
        line(10, -1, 10, 1);
        line(10, 1, 8.5f, 4);
        line(8.5f, 4, 5, 5.5f);
        line(5, 5.5f, -6, 5.5f);
        line(-6, 5.5f, -9, 3);
        line(-9, 3, -9, -2);
        for (int i = 0; i < 4; ++i)
            dl.fill({cx - 10.0f - i, cy - 6.5f + i * 1.6f, 2.0f + 2 * i, 1.6f}, ink);
    }
    else if (! mode.empty())
        dl.text(cx, CapMid{cy}, Align::Centre, TextStyleId::ValueS, ink, mode);
}

std::uint32_t meterSegment(const tk::Palette& p, int segment, float db, bool muted)
{
    const float top = segment == TrackTile::kLevelSegments - 1 ? 0.0f
                      : segment == TrackTile::kLevelSegments - 2 ? Meter::kOrangeDb
                                                                  : -18.0f;
    return theme::withOpacity(Meter::trackLevelColour(p, std::min(db, top)), muted ? 0.4f : 1.0f);
}

// NOIR uses a horizontal ten-bar meter. Vary the stroke weights like a printed catalogue mark,
// keeping an even pitch so each division still represents 5 dB.
void noirHeader(DrawList& dl, RectF b, const TrackSummary& s, const tk::Palette& p, float db)
{
    if (! s.hasContent && ! s.missing)
        return;
    const float mid = b.y + 36;
    if (s.missing)
        glyph::draw(dl, glyph::Kind::Caution, b.right() - 44, mid - 14, 28, p.warn);
    else
    {
        constexpr float weights[TrackTile::kLevelSegments] = {2, 1, 3, 1, 2, 2, 1, 3, 1, 2};
        const int lit = TrackTile::levelSegments(db);
        for (int i = 0; i < TrackTile::kLevelSegments; ++i)
        {
            const float x = b.right() - 92 + i * 8;
            const auto ink = i < lit ? meterSegment(p, i, db, s.muted) : p.border;
            dl.fill({x, mid - 12, weights[i] * kPanelPixel, 24}, ink);
        }
    }
    // One-shot samples are the quiet default. Keep non-default playback modes, stretch and source types.
    const bool sample = s.typeBadge == "SMPL";
    if (sample && s.loopGlyph != "→")
        playbackBadge(dl, {b.x + 85, mid - 14, 32, 28}, 0, p.text2, s.loopGlyph);
    if (! sample || s.stretchBadge != "OFF")
        dl.text(b.right() - 104, CapMid{mid}, Align::Right, TextStyleId::Label, p.text2,
                sample ? s.stretchBadge : s.typeBadge);
}

// The SP-16 Classic pad header: joined strips of the stock display (number, type, stretch, loop) in the track's
// saturated colour, a muted pad's at half strength; the level as short strips along the bottom edge. TRACK SETTING
// shares HOME's number chip and numerals; its following strips hold the pad settings.
void classicHeader(DrawList& dl, const UiContext& ctx, RectF r, const TrackTileModel& m, const TrackSummary& s,
                   std::uint32_t colour, std::string_view number)
{
    const auto& p = ctx.palette;
    const auto strip = s.muted ? theme::withOpacity(colour, 0.50f) : colour;
    const bool setting = m.variant == TrackTileModel::Variant::Setting;
    const auto snapToPixel = [](float position) { return std::round(position / kPanelPixel) * kPanelPixel; };
    const RectF chip{snapToPixel(r.x) + kHomeInset, snapToPixel(r.y) + 9 * kPanelPixel, 18 * kPanelPixel,
                     17 * kPanelPixel};
    dl.fill(chip, strip, 1);
    dl.text(chip.x + chip.w / 2, CapMid{chip.y + chip.h / 2}, Align::Centre, TextStyleId::BodyStrong, p.onAccent, number);
    if (setting)
    {
        float x = chip.right() + 2;
        auto segment = [&](std::string_view label, float width, std::uint32_t fill)
        {
            dl.fill({x, chip.y, width, chip.h}, fill, 1);
            const auto style = fitStyle(ctx.measure, {TextStyleId::BodyStrong, TextStyleId::Label, TextStyleId::Caption},
                                        label, width - 12);
            dl.text(x + width / 2, CapMid{chip.y + chip.h / 2}, Align::Centre, style, p.onAccent, label);
            x += width + 2;
        };
        segment(m.velBadge, 67, p.text2);
        segment(m.chokeBadge, 81, p.text2);
        segment(m.colourBadge, 57, strip); // 7 canvas wider restores the right end of the strip after the number chip
        return;
    }
    float x = chip.right() + kPanelPixel;
    auto homeLabel = [&](std::string_view label, std::uint32_t fill)
    {
        constexpr float width = 44 * kPanelPixel;
        // Leave the period and neighbouring strokes distinct in the five-character stretch modes.
        const auto style = fitStyle(ctx.measure, {TextStyleId::ValueS, TextStyleId::BodyStrong, TextStyleId::Body},
                                    label, width - 6 * kPanelPixel);
        dl.fill({x, chip.y, width, chip.h}, fill, 1);
        dl.text(x + width / 2, CapMid{chip.y + chip.h / 2}, Align::Centre, style, p.onAccent, label);
        x += width + kPanelPixel;
    };
    homeLabel(s.typeBadge, strip);
    if (s.typeBadge == "SMPL")
    {
        const bool stretchOn = s.stretchBadge != "OFF" && ! s.stretchBadge.empty();
        const auto off = s.muted ? theme::withOpacity(p.borderStrong, 0.5f) : p.borderStrong;
        homeLabel(s.stretchBadge, stretchOn ? strip : off);
        playbackBadge(dl, {x, chip.y, r.right() - kHomeInset - x, chip.h}, strip, p.onAccent, s.loopGlyph);
    }
    if (s.missing)
        glyph::draw(dl, glyph::Kind::Caution, r.right() - 31, r.bottom() - 30, 18, p.warn);
    const int level = TrackTile::levelSegments(m.levelDb);
    for (int i = 0; i < level; ++i)
        dl.fill({r.x + kHomeInset + 8 * kPanelPixel * i, r.bottom() - 7 * kPanelPixel,
                 7 * kPanelPixel, 2 * kPanelPixel}, meterSegment(p, i, m.levelDb, s.muted));
}
} // namespace

RectF TrackTile::motionBadge(RectF b, const tokens::Palette& p, const TrackSummary& s)
{
    const bool classic = p.classic && ! p.driftos; // the Classic geometry: no mini level on the right
    if (p.noir)
        return MotionBadge::at(b.right() - 16, b.y + 83 - MotionBadge::kH / 2);
    if (p.cloudPop)
        return MotionBadge::at(b.right() - 36, b.y + 73 - MotionBadge::kH / 2);
    const float right = classic ? b.right() - kHomeInset - (s.missing ? 28.0f : 0.0f) : b.x + b.w - 20 - 8;
    return MotionBadge::at(right, b.y + (b.h + 40) / 2 - MotionBadge::kH / 2);
}

void TrackTile::drawPlaybackGlyph(DrawList& dl, RectF r, std::uint32_t ink, std::string_view glyph)
{
    playbackBadge(dl, r, 0, ink, glyph);
}

int TrackTile::levelSegments(float db) noexcept
{
    return db <= -48 ? 0 : std::min(kLevelSegments, 1 + static_cast<int>((db + 48.0f) / 5.0f));
}

std::string_view TrackTile::middleTruncate(std::string_view name, float maxW, TextStyleId style,
                                           const TextMeasure& measure, char* out, std::size_t n, float tracking)
{
    if (maxW <= 0)
        return {};
    if (name.empty() || ! measure || spacedTextWidth(measure, style, name, tracking) <= maxW)
        return name;
    // Keep head and tail halves, drop characters from the middle until it fits (UTF-8 safe on code point bounds).
    std::size_t keep = n < 4 ? 0 : std::min(name.size(), n - 3);
    while (keep > 2)
    {
        --keep;
        std::size_t head = (keep + 1) / 2, tail = keep - head;
        while (head > 0 && (static_cast<unsigned char>(name[head]) & 0xC0) == 0x80)
            --head;
        std::size_t from = name.size() - tail;
        while (from < name.size() && (static_cast<unsigned char>(name[from]) & 0xC0) == 0x80)
            ++from;
        std::memcpy(out, name.data(), head);
        std::memcpy(out + head, "\xE2\x80\xA6", 3);
        std::memcpy(out + head + 3, name.data() + from, name.size() - from);
        const std::string_view v{out, head + 3 + name.size() - from};
        if (spacedTextWidth(measure, style, v, tracking) <= maxW)
            return v;
    }
    std::size_t firstEnd = 0;
    nextCodepoint(name, firstEnd);
    const auto first = name.substr(0, firstEnd);
    return measure(style, first) <= maxW ? first : std::string_view{};
}

void TrackTile::drawName(DrawList& dl, const UiContext& ctx, float x, float y, float width, TextStyleId style,
                         std::uint32_t ink, std::string_view name, float tracking)
{
    if (width <= 0 || name.empty())
        return;
    if (ctx.scrollNames) // SCROLL NAMES: clipped to its room and scrolled, in every theme
    {
        const float advance = ctx.measure ? spacedTextWidth(ctx.measure, style, name, tracking) : textW(ctx, style, name);
        const float distance = advance - width;
        const int travel = distance > 0 ? static_cast<int>(std::ceil(distance * ctx.textScale)) : 0;
        const bool marquee = travel > 0 && ctx.trackTextWakeStep != nullptr;
        int scrollPixels = 0;
        if (! ctx.sharedTextScroll && travel > 0 && (marquee || ctx.trackTextStep != 0))
        {
            const auto scroll = textScrollPosition(ctx.trackTextStep, ctx.trackTextHoldSteps, travel);
            scrollPixels = scroll.pixels;
            if (marquee)
                *ctx.trackTextWakeStep = std::min(*ctx.trackTextWakeStep, scroll.nextChange);
        }
        dl.text(x, y, Align::Left, style, ink, name, tracking, {x, x + width}, scrollPixels, marquee,
                ctx.sharedTextScroll ? travel : 0);
        return;
    }
    char buf[96];
    const auto fitted = middleTruncate(name, width, style, ctx.measure, buf, sizeof buf, tracking);
    dl.text(x, y, Align::Left, style, ink, fitted, tracking, {x, x + width});
}

void TrackTile::draw(DrawList& dl, const UiContext& ctx, RectF b, const TrackTileModel& m)
{
    const bool reverse = ctx.palette.noir && (m.selected || m.focused);
    const auto p = reverse ? noir::paper(ctx.palette) : ctx.palette;
    static const TrackSummary kEmpty{};
    const auto& s = m.summary != nullptr ? *m.summary : kEmpty;
    const int colourIndex = m.colour > 0 ? m.colour : m.track;
    const auto colour = theme::trackColour(p, colourIndex);
    const bool setting = m.variant == TrackTileModel::Variant::Setting;
    const bool stock = p.classic && ! p.driftos;
    const bool stockHome = stock && ! setting;
    const float tileRadius = p.cloudPop ? theme::cloudPadRadius : tk::radiusM;

    if (p.noir)
    {
        const bool vacant = ! s.hasContent && ! s.missing && ! setting;
        dl.fill(b, reverse || (! vacant && ! s.muted) ? p.surface2 : p.bg);
        if (vacant && ! reverse && s.name.empty() && m.loading < 0)
        {
            // One registration cross locates the empty pad without drawing a box around it.
            const float x = b.x + b.w / 2, y = b.y + b.h / 2;
            dl.fill({x - 8, y - 0.8f, 16, 1.6f}, p.borderStrong);
            dl.fill({x - 0.8f, y - 8, 1.6f, 16}, p.borderStrong);
        }
    }
    else if (p.cloudPop)
    {
        // Light frost only when there is no name, warning, take, meter or setting to read over the sky.
        const bool lightFrost = ! setting && ! s.hasContent && ! s.missing && s.name.empty() &&
                                s.pluginName.empty() && m.takeBadge.empty() && ! s.unsavedTake && s.motion == 0 &&
                                m.loading < 0;
        const bool selected = m.selected || m.focused;
        const auto face = selected     ? theme::withOpacity(p.accentWeak, theme::cloudPadOpacity(m.track, true))
                          : s.muted    ? p.surface3
                          : lightFrost ? theme::withOpacity(p.surface1, 0.05f)
                                       : theme::withOpacity(p.surface1, theme::cloudPadOpacity(m.track, false));
        dl.fill(b, face, tileRadius);
        theme::drawCloudPadRim(dl, b, p.onAccent, false);
        if (lightFrost && ! selected && ! s.muted)
            dl.fill({b.x + 13, b.y + 11, 110, 38}, theme::withOpacity(p.surface1, 0.86f), 18);
    }
    else if (p.driftos && ! s.hasContent) // let the backdrop through
    {
        dl.fill(b, theme::withOpacity(p.surface1, s.muted ? 0.4f : 0.76f), tk::radiusM);
        dl.stroke({b.x + 0.8f, b.y + 0.8f, b.w - 1.6f, b.h - 1.6f}, p.border, 1.6f, tk::radiusM - 0.8f);
    }
    else
        draw::controlFace(dl, p, b, s.muted && ! stockHome ? theme::withOpacity(p.surface2, 0.4f) : p.surface2,
                          tk::radiusM);
    if (p.driftos && (m.selected || m.focused))
        theme::drawSelectionInk(dl, b, s.muted ? theme::withOpacity(p.bg, 0.4f) : p.bg);
    if (m.flash > 0) // hit: fill flashes to the track colour at 30 % and decays (motion.pad-flash)
        dl.fill(b, theme::withOpacity(colour, 0.3f * std::min(1.0f, m.flash)), p.noir ? 0 : (stock ? 2 : tileRadius));
    // Keep the whole-pad image in the backdrop so a long name can scroll independently.
    if (p.cloudPop && (m.selected || m.focused))
        theme::drawCloudPadRim(dl, b, p.accent, true);
    if (s.soloed)
    {
        const float inset = p.cloudPop ? tileRadius : 8;
        dl.fill({b.x + inset, b.y + 4, b.w - 2 * inset, 2}, p.warn, 1);
    }

    char number[4];
    std::snprintf(number, sizeof number, p.noir ? "%02d" : "%d", m.track);
    const RectF plate = p.cloudPop && ! setting ? RectF{b.x + 19, b.y + 16, 32, 28}
                                                : RectF{b.x + 16, b.y + 12, 32, 28};
    if (p.noir)
    {
        const bool large = s.hasContent || s.missing || reverse;
        const auto ink = s.hasContent || reverse ? p.text1 : p.text3;
        // The side bearings on the two numeral sizes differ. Align their ink with the name below.
        noir::trackNumber(dl, b.x + (large ? 48 : 28), b.y + (large || setting ? 36 : 24), number, ink, s.muted,
                          large);
    }
    else if (! stock)
    {
        const float radius = p.cloudPop ? plate.h / 2 : tk::radiusS;
        const bool dim = p.cloudPop && s.muted;
        if (s.hasContent)
            dl.fill(plate, dim ? theme::trackColour(p, colourIndex, true) : colour, radius);
        else
            dl.stroke(plate, theme::trackIndicator(p, colourIndex, true), 1.6f, radius);
        if (dim)
            dl.fill({plate.x, plate.bottom() + 3, plate.w, 3}, p.text1, 1.5f);
        dl.text(plate.x + plate.w / 2, CapMid{plate.y + plate.h / 2}, Align::Centre, TextStyleId::BodyStrong,
                s.hasContent ? theme::trackLabelInk(p, dim) : p.text1, number);
    }

    // The mini level: a vertical bar of 10 segments along the right edge (lit from the bottom), so the header badges
    // and the name keep the tile's width.
    const float meterX = b.right() - (p.cloudPop ? 24 : 20);
    if (stock)
        classicHeader(dl, ctx, b, m, s, colour, number);
    else if (setting && p.noir)
    {
        // Keep the assignment visible on every track. Print the two settings without badge boxes.
        const float x = b.right() - 78;
        const bool twoLines = reverse || m.chokeBadge != "CHOKE --";
        dl.text(x, CapMid{b.y + (twoLines ? 25 : 36)}, Align::Right, TextStyleId::Label, p.text2, m.velBadge);
        if (twoLines)
            dl.text(x, CapMid{b.y + 47}, Align::Right, TextStyleId::Label, p.text2, m.chokeBadge);
        if (reverse)
        {
            const auto swatch = theme::withOpacity(theme::trackColour(colourIndex), (p.bg >> 24) / 255.0f);
            dl.fill({x + 12, b.y + 15, 50, 42}, swatch);
        }
        dl.text(x + 37, CapMid{b.y + 36}, Align::Centre, TextStyleId::ValueS, reverse ? p.text1 : p.text3,
                m.colourBadge);
    }
    else if (setting)
    {
        const auto ink = s.hasContent ? p.text2 : p.text3;
        float x = badge(dl, ctx, b.x + 54, b.y, m.velBadge, p.surface1, ink, p.cloudPop ? 66 : 72, true);
        x = badge(dl, ctx, x, b.y, m.chokeBadge, p.surface1, ink, p.cloudPop ? 76 : 80, true);
        badge(dl, ctx, x, b.y, m.colourBadge, colour, theme::trackLabelInk(p), p.cloudPop ? 46 : 48, true);
    }
    else if (p.noir)
        noirHeader(dl, b, s, p, m.levelDb);
    else
    {
        const auto modeInk = p.cloudPop ? p.text2 : p.outlined ? theme::trackColour(p, colourIndex, true) : colour;
        const float mid = plate.y + plate.h / 2;
        const float typeX = plate.right() + 10;
        dl.text(typeX, CapMid{mid}, Align::Left, TextStyleId::BodyStrong, s.hasContent ? modeInk : p.text3,
                s.hasContent ? s.typeBadge : "SMPL");
        if (s.hasContent && s.typeBadge == "SMPL")
        {
            const float split = typeX + 58;
            draw::vline(dl, split, mid - 9, mid + 9, p.borderStrong);
            dl.text(split + 10, CapMid{mid}, Align::Left, TextStyleId::Body,
                    s.stretchBadge == "OFF" ? p.text3 : p.text2,
                    p.cloudPop && s.stretchBadge == "OFF" ? "Off" : s.stretchBadge);
            const float iconX = meterX - (s.missing ? 62 : 50);
            playbackBadge(dl, {iconX, plate.y, 36, plate.h}, 0, modeInk, s.loopGlyph);
        }
        if (s.missing)
            glyph::draw(dl, glyph::Kind::Caution, meterX - tk::sizeIconS - 2, mid - tk::sizeIconS / 2,
                        tk::sizeIconS, p.warn);
    }
    if (! stock && ! setting && ! p.noir && s.hasContent)
    {
        const int segs = levelSegments(m.levelDb);
        // At panel size each glass meter segment occupies four rows followed by a one-pixel gap.
        const float segGap = p.cloudPop ? kPanelPixel : 2;
        const float inset = p.cloudPop ? 9 * kPanelPixel : 12;
        const float segH = p.cloudPop ? 4 * kPanelPixel
                                    : (b.h - 2 * inset - segGap * (kLevelSegments - 1)) / kLevelSegments;
        const auto unlit = p.cloudPop ? theme::withOpacity(p.border, 0.33f) : p.surface3;
        for (int k = 0; k < kLevelSegments; ++k)
            dl.fill({meterX, b.bottom() - inset - segH - (segH + segGap) * static_cast<float>(k), 8, segH},
                    k < segs ? meterSegment(p, k, m.levelDb, s.muted) : unlit, p.cloudPop ? 2.4f : 1);
    }

    const auto name = ! setting && ! s.pluginName.empty() ? s.pluginName : s.name;
    if (m.loading >= 0) // UI-410: a 4 lpx accent progress bar instead of the name
    {
        const float inset = stockHome ? kHomeInset : 16;
        const float w = b.w - 2 * inset;
        dl.fill({b.x + inset, b.y + 68, w, 4}, p.surface3, 2);
        dl.fill({b.x + inset, b.y + 68, std::max(4.0f, w * std::min(1.0f, m.loading)), 4}, p.accent, 2);
    }
    else if (! name.empty() || ! m.takeBadge.empty())
    {
        // sampling.md "Take ready (unsaved)": an UNSAVED TAKE badge at the right of the name row until it is saved. A
        // take on its way shows there first, also on an empty track.
        const bool sample = stockHome && s.typeBadge == "SMPL";
        const float inset = stockHome ? kHomeInset : p.cloudPop ? 19 : (stock ? 12 : 16);
        const float nameX = b.x + inset;
        const float right = stock ? b.right() - inset - (s.missing ? 28.0f : 0.0f)
                                  : (setting || p.noir ? b.right() - 16 : meterX - (p.cloudPop ? 12 : 8));
        float nameW = right - nameX - (s.motion != 0 && ! setting ? MotionBadge::kW + 8 : 0.0f); // the M badge's room
        const bool coming = ! m.takeBadge.empty();
        if (coming || s.unsavedTake)
        {
            const auto take = coming ? m.takeBadge : std::string_view("UNSAVED TAKE");
            const float w = textW(ctx, TextStyleId::Caption, take) + 16;
            badge(dl, ctx, nameX + nameW - w, b.y + (p.noir ? 57 : (sample ? 50 : 45)), take, p.surface1,
                  coming ? p.rec : p.warn, w);
            nameW -= w + 8;
        }
        const bool largeName = p.driftos || sample ||
                               (stockHome && (s.typeBadge == "PLUG" || s.typeBadge == "DECK"));
        const auto style = largeName ? TextStyleId::Value : TextStyleId::Title;
        // Put the two cap heights on the same upper guide in the name row.
        const float nameMid = p.noir ? 83 : p.cloudPop ? 73 : (b.h + 40) / 2;
        const float nameY = setting && ! p.noir && ! p.cloudPop
                                ? 72
                                : nameMid + capMidAboveCentre(style) - (stockHome && ! largeName ? 2 * kPanelPixel : 0);
        const auto ink = s.missing || ! s.hasContent || (p.noir && s.muted) ? p.text3 : p.text1;
        const float tracking = p.cloudPop ? 0.32f : 0.0f;
        if (setting || m.selected || ! ctx.scrollNames)
            drawName(dl, ctx, nameX, b.y + nameY, nameW, style, ink, name, tracking);
        else if (nameW > 0)
            dl.text(nameX, b.y + nameY, Align::Left, style, ink, name, tracking, {nameX, nameX + nameW});
    }

    if (s.motion != 0 && ! setting && m.loading < 0) // MOTION RECORD's M badge at the right end of the name row
        MotionBadge::draw(dl, {p, ctx.measure, ctx.nowMs, ctx.focus}, motionBadge(b, p, s),
                          static_cast<MotionMark>(s.motion));

    if ((m.selected || m.focused) && ! p.cloudPop)
        draw::focusRing(dl, ctx.palette, b, tileRadius);
}
} // namespace gui
