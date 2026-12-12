#include "gui/widgets/TrackTile.h"

#include "gui/core/TextScroll.h"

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

// A header badge 28 tall at y + 12, its text in Label (Caption when Label overflows); w = 0 sizes it to the text + 16
// (+ 12 on the DRIFTOS panel). `large`: DRIFTOS sets the text one size up (Body Strong) when it fits. Returns the
// next x.
float badge(DrawList& dl, const UiContext& ctx, float x, float y, std::string_view text, std::uint32_t fill,
            std::uint32_t ink, float w, bool large = false)
{
    const bool big = large && ctx.palette.driftos;
    const auto style =
        w > 0 ? (big ? fitStyle(ctx.measure, {TextStyleId::BodyStrong, TextStyleId::Label, TextStyleId::Caption}, text,
                                w - 8)
                     : fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, text, w - 8))
              : TextStyleId::Label;
    if (w <= 0)
        w = textW(ctx, style, text) + (ctx.palette.driftos ? 12 : 16);
    dl.fill({x, y + 12, w, 28}, fill, tk::radiusXs);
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

// The SP-16 Classic pad header: joined strips of the stock display (number, type, stretch, loop) in the track's
// saturated colour, a muted pad's at half strength; the level as short strips along the bottom edge.
void classicHeader(DrawList& dl, const UiContext& ctx, RectF r, const TrackTileModel& m, const TrackSummary& s,
                   std::uint32_t colour, std::string_view number)
{
    const auto& p = ctx.palette;
    const auto strip = s.muted ? theme::withOpacity(colour, 0.50f) : colour;
    const bool setting = m.variant == TrackTileModel::Variant::Setting;
    const RectF chip{r.x + (setting ? 12 : kHomeInset), r.y + (setting ? 14 : 9 * kPanelPixel),
                     setting ? 36 : 18 * kPanelPixel, setting ? 28 : 17 * kPanelPixel};
    dl.fill(chip, strip, 1);
    draw::classicTrackNumber(dl, chip, p.onAccent, number, setting);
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
        segment(m.colourBadge, 50, strip);
        return;
    }
    float x = chip.right() + 4 * kPanelPixel;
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
    const float right = classic ? b.right() - kHomeInset - (s.missing ? 28.0f : 0.0f) : b.x + b.w - 20 - 8;
    return MotionBadge::at(right, b.y + (b.h + 40) / 2 - MotionBadge::kH / 2);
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
    const auto& p = ctx.palette;
    static const TrackSummary kEmpty{};
    const auto& s = m.summary != nullptr ? *m.summary : kEmpty;
    const int colourIndex = m.colour > 0 ? m.colour : m.track;
    const auto colour = theme::trackColour(p, colourIndex);
    const bool setting = m.variant == TrackTileModel::Variant::Setting;
    const bool stock = p.classic && ! p.driftos;
    const bool stockHome = stock && ! setting;

    // DRIFTOS: an empty pad's face lets the backdrop through; a selected or focused pad carries the selection print.
    if (p.driftos && ! s.hasContent)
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
        dl.fill(b, theme::withOpacity(colour, 0.3f * std::min(1.0f, m.flash)), stock ? 2 : tk::radiusM);
    if (s.soloed)
        dl.fill({b.x + 8, b.y + (p.driftos ? 4 : 0), b.w - 16, 2}, p.warn, 1);

    char number[4];
    std::snprintf(number, sizeof number, "%d", m.track);
    const RectF plate {b.x + (p.driftos ? 16.0f : 12.0f), b.y + 12, p.driftos ? 32.0f : 36.0f, 28};
    if (! stock)
    {
        const auto tint = s.hasContent ? colour : theme::trackIndicator(p, colourIndex, true);
        if (p.driftos && ! s.hasContent)
            dl.stroke(plate, tint, 1.6f, tk::radiusS);
        else
            dl.fill(plate, tint, p.driftos ? tk::radiusS : tk::radiusXs);
        dl.text(plate.x + plate.w / 2, CapMid{plate.y + plate.h / 2}, Align::Centre,
                p.driftos ? TextStyleId::BodyStrong : TextStyleId::Label, theme::trackLabelInk(p, ! s.hasContent), number);
    }

    // The mini level: a vertical bar of 10 segments along the right edge (lit from the bottom), so the header badges
    // and the name keep the tile's width.
    const float meterX = b.x + b.w - 20;
    if (stock)
        classicHeader(dl, ctx, b, m, s, colour, number);
    else if (setting)
    {
        const auto ink = s.hasContent ? p.text2 : p.text3;
        float x = badge(dl, ctx, b.x + 54, b.y, m.velBadge, p.surface1, ink, 72, true);
        x = badge(dl, ctx, x, b.y, m.chokeBadge, p.surface1, ink, 80, true);
        badge(dl, ctx, x, b.y, m.colourBadge, colour, theme::trackLabelInk(p), 48, true);
    }
    else if (p.driftos)
    {
        // Print the mode directly on the pad. The number is the only filled label.
        const float mid = plate.y + plate.h / 2;
        const float typeX = plate.right() + 10;
        dl.text(typeX, CapMid{mid}, Align::Left, TextStyleId::BodyStrong, s.hasContent ? colour : p.text3,
                s.hasContent ? s.typeBadge : "SMPL");
        if (s.hasContent && s.typeBadge == "SMPL")
        {
            const float split = typeX + 58;
            draw::vline(dl, split, mid - 9, mid + 9, p.borderStrong);
            dl.text(split + 10, CapMid{mid}, Align::Left, TextStyleId::Body,
                    s.stretchBadge == "OFF" ? p.text3 : p.text2, s.stretchBadge);
            const float iconX = meterX - (s.missing ? 62 : 50);
            playbackBadge(dl, {iconX, plate.y, 36, plate.h}, 0, colour, s.loopGlyph);
        }
        if (s.missing)
            glyph::draw(dl, glyph::Kind::Caution, meterX - tk::sizeIconS - 2, mid - tk::sizeIconS / 2,
                        tk::sizeIconS, p.warn);
    }
    else if (! s.hasContent)
        badge(dl, ctx, b.x + 54, b.y, "SMPL", p.surface1, p.text3, 0);
    else
    {
        float x = badge(dl, ctx, b.x + 54, b.y, s.typeBadge, p.surface3, p.text1, 0);
        if (s.typeBadge == "SMPL")
        {
            x = badge(dl, ctx, x, b.y, s.stretchBadge, p.surface1, p.text2, 0);
            const auto loopInk = p.outlined ? theme::trackColour(p, colourIndex, true) : colour;
            x = badge(dl, ctx, x, b.y, s.loopGlyph, p.surface1, loopInk, 32);
        }
        if (s.missing && x + tk::sizeIconS <= meterX - 4) // UID-504
            glyph::draw(dl, glyph::Kind::Caution, x, b.y + 18, tk::sizeIconS, p.warn);
    }
    if (! stock && ! setting && s.hasContent)
    {
        const int segs = levelSegments(m.levelDb);
        constexpr float segGap = 2;
        const float segH = (b.h - 24 - segGap * (kLevelSegments - 1)) / kLevelSegments;
        for (int k = 0; k < kLevelSegments; ++k)
            dl.fill({meterX, b.y + b.h - 12 - segH - (segH + segGap) * static_cast<float>(k), 8, segH},
                    k < segs ? meterSegment(p, k, m.levelDb, s.muted) : p.surface3, 1);
    }

    const auto name = ! setting && ! s.pluginName.empty() ? s.pluginName : s.name;
    if (m.loading >= 0) // UI-410: a 4 lpx accent progress bar instead of the name
    {
        const float inset = stockHome ? kHomeInset : 16;
        const float w = b.w - 2 * inset;
        dl.fill({b.x + inset, b.y + 68, w, 4}, p.surface3, 2);
        dl.fill({b.x + inset, b.y + 68, std::max(4.0f, w * std::min(1.0f, m.loading)), 4}, p.accent, 2);
    }
    else if (! name.empty())
    {
        // sampling.md "Take ready (unsaved)": an UNSAVED TAKE badge at the right of the name row until it is saved.
        const bool sample = stockHome && s.typeBadge == "SMPL";
        const float inset = stockHome ? kHomeInset : (stock ? 12 : 16);
        const float nameX = b.x + inset;
        const float right = stock ? b.right() - inset - (s.missing ? 28.0f : 0.0f)
                                  : (setting ? b.right() - 16 : meterX - 8);
        float nameW = right - nameX - (s.motion != 0 && ! setting ? MotionBadge::kW + 8 : 0.0f); // the M badge's room
        if (s.unsavedTake)
        {
            constexpr std::string_view kUnsaved = "UNSAVED TAKE";
            const float w = textW(ctx, TextStyleId::Caption, kUnsaved) + 16;
            badge(dl, ctx, nameX + nameW - w, b.y + (sample ? 50 : 45), kUnsaved, p.surface1, p.warn, w);
            nameW -= w + 8;
        }
        const auto style = sample ? TextStyleId::Value : TextStyleId::Title;
        // Put the two cap heights on the same upper guide in the name row.
        const float nameY = setting ? 72 : (b.h + 40) / 2 + capMidAboveCentre(style)
                                                   - (stockHome && ! sample ? 2 * kPanelPixel : 0);
        const auto ink = s.missing || ! s.hasContent ? p.text3 : p.text1;
        if (setting || m.selected || ! ctx.scrollNames)
            drawName(dl, ctx, nameX, b.y + nameY, nameW, style, ink, name);
        else if (nameW > 0)
            dl.text(nameX, b.y + nameY, Align::Left, style, ink, name, 0, {nameX, nameX + nameW});
    }

    if (s.motion != 0 && ! setting && m.loading < 0) // MOTION RECORD's M badge at the right end of the name row
        MotionBadge::draw(dl, ctx, motionBadge(b, p, s), static_cast<MotionMark>(s.motion));

    // One thin outline inside the tile (1 device px at x0.625, as on MIXER): the track colour when
    // selected, else the accent when the rotary's focus is on it — no second ring outside the tile. The Classic
    // geometry draws its cursor instead.
    if (p.classic && (m.selected || m.focused))
        draw::focusRing(dl, p, b, tk::radiusM);
    else if (m.selected || m.focused)
        dl.stroke({b.x + 0.8f, b.y + 0.8f, b.w - 1.6f, b.h - 1.6f},
                  m.selected ? theme::trackColour(p, colourIndex, p.outlined) : p.accent, 1.6f, tk::radiusM);
}
} // namespace gui
