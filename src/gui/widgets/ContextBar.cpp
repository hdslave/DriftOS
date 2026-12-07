#include "gui/widgets/ContextBar.h"

#include "gui/core/Layout.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/TrackTile.h"

#include <cstdio>
#include <iterator>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;

// The touch regions and the painted faces share one layout: the token slots, or the SP-16 Classic header (larger keys
// in the stock display's places).
struct HeaderLayout
{
    RectF project, tempo, scene, position;
    float menuLeft, menuPitch;
    RectF menu(int i) const
    {
        return {menuLeft + menuPitch * static_cast<float>(i), project.y, L::menuButtonW, project.h};
    }
    // Slot E's boxes (the track's, the PRESET card, TRACK TYPE and BYPASS) at the keys' top and height.
    constexpr RectF wide() const { return {L::slotE.x, project.y, L::slotE.w, project.h}; }
    constexpr RectF trackType() const { return {L::trackTypeBox.x, project.y, L::trackTypeBox.w, project.h}; }
    constexpr RectF bypass() const { return {L::bypassBox.x, project.y, L::bypassBox.w, project.h}; }
    constexpr RectF presetNext() const
    {
        const auto r = wide();
        return {r.x + r.w - 8 - 48, r.y + 8, 48, r.h - 16};
    }
    constexpr RectF presetPrev() const
    {
        const auto r = presetNext();
        return {r.x - 8 - 48, r.y, r.w, r.h};
    }
    // The card's key: 64 wide, as tall as ‹ ›, 8 lpx from ‹ as ‹ is from ›; touched over the card's height.
    constexpr RectF presetKey() const
    {
        const auto r = presetPrev();
        return {r.x - 8 - 64, r.y, 64, r.h};
    }
    constexpr RectF presetKeyHit() const
    {
        const auto k = presetKey();
        const auto r = wide();
        return {k.x - 6, r.y, k.w + 12, r.h}; // 6 lpx short of ‹
    }
};

constexpr HeaderLayout normalHeader {L::slotA, L::slotB, L::slotC, L::slotD, L::menuX0, L::menuPitch};
constexpr HeaderLayout menuHeader {L::slotA, L::slotB, L::menuScene, L::menuPosition, L::menuX0, L::menuPitch};
constexpr HeaderLayout classicHeader {
    {29, 58, 113, 78}, {152, 58, 236, 78}, {398, 58, 236, 78}, {644, 58, 161, 78}, 806, 114};
constexpr HeaderLayout classicMenuHeader {
    {29, 58, 113, 78}, {152, 58, 228, 78}, {390, 58, 192, 78}, {592, 58, 151, 78}, 752, L::menuPitch};
// The Classic header over a body that keeps the 16 lpx margin (every screen but ScreenSpec::classicLayout's): slot A
// reaches that margin, so the header and the body share a left edge. Its right edge and the other keys stay.
constexpr HeaderLayout atMargin(HeaderLayout h) noexcept
{
    h.project = {L::slotA.x, h.project.y, h.project.x + h.project.w - L::slotA.x, h.project.h};
    return h;
}
constexpr HeaderLayout classicMarginHeader = atMargin(classicHeader),
                       classicMarginMenuHeader = atMargin(classicMenuHeader);

const HeaderLayout& headerLayout(const ContextBarModel& model, bool classic) noexcept
{
    const bool menu = model.kind == ContextBarKind::Menu && ! model.preset;
    if (classic && model.classicLayout)
        return menu ? classicMenuHeader : classicHeader;
    if (classic)
        return menu ? classicMarginMenuHeader : classicMarginHeader;
    return menu ? menuHeader : normalHeader;
}

bool in(const RectF& r, float x, float y) noexcept
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

std::uint32_t itemFill(const tk::Palette& p, bool selected, bool pressed)
{
    return pressed ? p.surface3 : (selected ? p.accentWeak : p.surface2);
}

void selectedBar(DrawList& dl, const tk::Palette& p, const RectF& r)
{
    dl.fill({r.x + tk::space[4], r.y, r.w - 2 * tk::space[4], 3}, p.accent, 1); // 2–3 lpx accent top bar
}

// The smaller (later in TextStyleId's order of sizes) of two styles: several texts drawn in one size take the one
// in which they all fit.
TextStyleId smaller(TextStyleId a, TextStyleId b) noexcept
{
    return theme::textStyle(a).size <= theme::textStyle(b).size ? a : b;
}

// A header key's two lines in each geometry: the caption's and the value's middle below the key's top, and the
// value's well (Classic geometry: w = 0 in the token one, which has none) inset from the half key.
struct KeyRows
{
    float captionMid, valueMid;
    float wellInset, wellTop, wellH;
};
constexpr KeyRows tokenRows{18.5f, 49.0f, 0, 0, 0};     // the mockups' two lines (y + 20, y + 52 by their x-height)
constexpr KeyRows stockRows{17.0f, 49.5f, 6, 32, 35};   // the stock display's black well
constexpr KeyRows hdslaveRows{18.0f, 51.5f, 8, 34, 35}; // a recessed well under the caption
constexpr const KeyRows& keyRows(const tk::Palette& p) noexcept
{
    return p.hdslave ? hdslaveRows : (p.classic ? stockRows : tokenRows);
}

// The type of the header's captions and of its readouts: one size for all of them, the largest in which every one
// fits its half key (the caption) or its well (the readout).
struct HeaderType
{
    TextStyleId caption, value;
};

struct SplitText
{
    std::string_view capA, valA, capB, valB;
};

HeaderType headerType(const tk::Palette& p, const TextMeasure& m, const HeaderLayout& slots, const SplitText& tempo,
                      const SplitText& scene)
{
    const bool stock = p.classic && ! p.hdslave;
    const auto& rows = keyRows(p);
    const auto caption = [&](std::string_view text, float room)
    {
        return p.classic ? fitStyle(m, {TextStyleId::BodyStrong, TextStyleId::Label}, text, room)
                         : fitStyle(m, {TextStyleId::Label, TextStyleId::Caption}, text, room);
    };
    const auto value = [&](std::string_view text, float room)
    {
        return stock ? fitStyle(m, {TextStyleId::Value, TextStyleId::ValueS}, text, room)
                     : fitStyle(m, {TextStyleId::ValueL, TextStyleId::Value}, text, room);
    };
    // A caption keeps 6 lpx to the key's edge and to the divider; a readout 6 lpx to its well's sides.
    const float tempoHalf = slots.tempo.w / 2, sceneHalf = slots.scene.w / 2, wells = 2 * rows.wellInset + 12;
    HeaderType t{caption(tempo.capA, tempoHalf - 12), value(tempo.valA, tempoHalf - wells)};
    t.caption = smaller(t.caption, caption(tempo.capB, tempoHalf - 12));
    t.value = smaller(t.value, value(tempo.valB, tempoHalf - wells));
    for (const auto text : {scene.capA, scene.capB})
        t.caption = smaller(t.caption, caption(text, sceneHalf - 12));
    for (const auto text : {scene.valA, scene.valB})
        t.value = smaller(t.value, value(text, sceneHalf - wells));
    return t;
}

void splitItem(DrawList& dl, const UiContext& ctx, const RectF& r, const SplitText& text, HeaderType type,
               bool selected, bool dim, int pressedHalf)
{
    const auto& p = ctx.palette;
    draw::controlFace(dl, p, r, itemFill(p, selected, pressedHalf >= 0), tk::radiusM, selected);
    if (selected)
        selectedBar(dl, p, r);
    draw::vline(dl, r.x + r.w / 2, r.y + 12, r.y + 60, p.hdslave ? p.border : p.borderStrong);
    const auto cap = dim ? p.text3 : p.text2, val = dim ? p.text3 : p.text1;
    const auto& rows = keyRows(p);
    for (int i = 0; i < 2; ++i)
    {
        const float cx = r.x + r.w / 4 + r.w / 2 * static_cast<float>(i);
        if (rows.wellH > 0) // HDSLAVE: surface-1, square; the stock display's: bg
            dl.fill({cx - r.w / 4 + rows.wellInset, r.y + rows.wellTop, r.w / 2 - 2 * rows.wellInset, rows.wellH},
                    p.hdslave ? p.surface1 : p.bg, p.hdslave ? 0 : 2);
        const auto caption = i == 0 ? text.capA : text.capB;
        dl.text(cx, CapMid{r.y + rows.captionMid}, Align::Centre, type.caption, cap, caption,
                labelSpacing(ctx.measure, type.caption, caption, r.w / 2 - 12).tracking);
        dl.text(cx, CapMid{r.y + rows.valueMid}, Align::Centre, type.value, val, i == 0 ? text.valA : text.valB);
    }
}

// A label badge (surface-3, radius 4, 26 tall) right-aligned to `right`; returns its left edge.
float badgeLeft(DrawList& dl, const tk::Palette& p, const TextMeasure& m, float right, float y, std::string_view text,
                std::uint32_t ink, bool glyph)
{
    const float w = glyph ? 28.0f : (m ? m(TextStyleId::Label, text) : 9.0f * static_cast<float>(text.size())) + 16;
    const float x = right - w;
    dl.fill({x, y, w, 26}, p.surface3, tk::radiusXs);
    dl.text(x + w / 2, CapMid{y + 13}, Align::Centre, TextStyleId::Label, ink, text);
    return x;
}
// A ‹ or › step button of the PRESET card (surface-3, a 2.5 lpx chevron).
void stepButton(DrawList& dl, const tk::Palette& p, const RectF& r, bool next, bool pressed)
{
    dl.fill(r, pressed ? p.surface1 : p.surface3, tk::radiusS);
    const float cx = r.x + r.w / 2, cy = r.y + r.h / 2, d = next ? 1.0f : -1.0f;
    glyph::line(dl, cx - 4 * d, cy - 9, cx + 5 * d, cy, 3, p.text1);
    glyph::line(dl, cx + 5 * d, cy, cx - 4 * d, cy + 9, 3, p.text1);
}

void presetCard(DrawList& dl, const UiContext& ctx, const ContextBarModel& c, const HeaderLayout& slots)
{
    const auto& p = ctx.palette;
    const auto& m = ctx.measure;
    const auto r = slots.wide();
    const float mid = r.y + r.h / 2; // the chip stands centred; the caption and the name about the middle
    const bool trackChip = c.presetChip.empty();
    const auto colour = trackChip ? theme::trackColour(c.track) : p.borderStrong;
    dl.fill(r, c.pressed == ContextBar::PresetCard ? p.surface3 : p.surface2, tk::radiusM);
    dl.stroke(r, p.outlined ? p.borderStrong : colour, tk::borderTrackFrame, tk::radiusM);
    // The chip 40 × 40 at x + 16: the track's, or the bus's (neutral).
    dl.fill({r.x + 16, mid - 20, 40, 40}, trackChip ? colour : p.surface3, tk::radiusXs);
    char number[8];
    std::snprintf(number, sizeof number, "%d", c.track);
    if (trackChip)
        dl.text(r.x + 36, CapMid{mid}, Align::Centre, TextStyleId::Title, theme::trackLabelInk(p), number);
    else
        dl.text(r.x + 36, CapMid{mid}, Align::Centre, TextStyleId::Caption, p.text1, c.presetChip);
    const auto prev = slots.presetPrev(), next = slots.presetNext();
    stepButton(dl, p, prev, false, c.pressed == ContextBar::PresetPrev);
    stepButton(dl, p, next, true, c.pressed == ContextBar::PresetNext);
    const float x = r.x + 72, right = prev.x - 12;
    // The key takes the origin badge's place, as tall as ‹ › and faced as they are; the caption and the name end
    // before it.
    float textRight = right;
    if (! c.presetKey.empty())
    {
        const auto k = slots.presetKey();
        dl.fill(k, c.pressed == ContextBar::PresetKey ? p.surface1 : p.surface3, tk::radiusS);
        dl.text(k.x + k.w / 2, CapMid{k.y + k.h / 2}, Align::Centre,
                fitStyle(m, {TextStyleId::Label, TextStyleId::Caption}, c.presetKey, k.w - 12), p.text1, c.presetKey);
        textRight = k.x - 8;
    }
    float captionRight = textRight;
    if (c.presetKey.empty() && ! c.presetOrigin.empty() && ! c.presetNone)
        captionRight = badgeLeft(dl, p, m, right, mid - 28, c.presetOrigin, p.text2, false) - 8;
    // The caption stops before the badge or the key: a long one drops its "PRESET · " (the target alone, "SH-1
    // TEMPLATE"), takes the smaller style, then scrolls in its room (SCROLL NAMES) or is cut in the middle.
    std::string_view caption = c.presetCaption;
    const float captionW = captionRight - x;
    if (m && m(TextStyleId::Caption, caption) > captionW)
        if (const auto dot = caption.find("\xC2\xB7 "); dot != std::string_view::npos)
            caption.remove_prefix(dot + 3);
    const auto captionStyle = fitStyle(m, {TextStyleId::Label, TextStyleId::Caption}, caption, captionW);
    TrackTile::drawName(dl, ctx, x, mid - 15, captionW, captionStyle, p.text2, caption);
    // The name, with the modified mark after it in warn.
    const float starW = c.presetModified ? 20.0f : 0.0f;
    char buf[160];
    const auto name =
        TrackTile::middleTruncate(c.presetName, textRight - x - starW, TextStyleId::Title, m, buf, sizeof buf);
    dl.text(x, mid + 14, Align::Left, TextStyleId::Title, c.presetNone ? p.text3 : p.text1, name);
    if (c.presetModified)
    {
        const float w = m ? m(TextStyleId::Title, name) : 12.0f * static_cast<float>(name.size());
        dl.text(x + w + 5, mid + 14, Align::Left, TextStyleId::Title, p.warn, "*");
    }
}
} // namespace

RectF ContextBar::presetNextRect(bool classic) noexcept
{
    return (classic ? classicHeader : normalHeader).presetNext();
}

RectF ContextBar::presetPrevRect(bool classic) noexcept
{
    return (classic ? classicHeader : normalHeader).presetPrev();
}

RectF ContextBar::presetKeyRect(bool classic) noexcept
{
    return (classic ? classicHeader : normalHeader).presetKey();
}

RectF ContextBar::presetKeyHit(bool classic) noexcept
{
    return (classic ? classicHeader : normalHeader).presetKeyHit();
}

RectF ContextBar::bounds() const noexcept
{
    return L::contextBar;
}

void ContextBar::build(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const auto& m = model_;
    const auto& slots = headerLayout(m, p.classic);
    if (! p.hdslave) // HDSLAVE: the keys stand on the backdrop
        dl.fill(L::contextBar, p.classic ? p.bg : p.surface1);
    if (! p.classic)
        draw::hline(dl, 0, L::canvasW, L::contextY + L::contextH, p.border);

    // Slot A: PROJECT or BACK, centred in the Classic geometry.
    draw::controlFace(dl, p, slots.project, m.pressed == SlotA ? p.surface3 : p.surface2, tk::radiusM);
    if (p.classic)
        glyph::draw(dl, m.back ? glyph::Kind::Back : glyph::Kind::Project,
                    slots.project.x + (slots.project.w - tk::sizeIcon) / 2,
                    slots.project.y + (slots.project.h - tk::sizeIcon) / 2, tk::sizeIcon, p.text1);
    else if (m.back)
        glyph::draw(dl, glyph::Kind::Back, slots.project.x + 38, slots.project.y + 16, tk::sizeIcon, p.text1);
    else
        glyph::draw(dl, glyph::Kind::Project, slots.project.x + 40, slots.project.y + 22, tk::sizeIcon, p.text1);

    const SplitText tempo{"BPM", m.bpm, "QUANTIZE", m.quantize}, scene{"SCENE", m.scene, "PATTERN", m.pattern};
    const auto type = headerType(p, ctx.measure, slots, tempo, scene);
    splitItem(dl, ctx, slots.tempo, tempo, type, false, false, m.pressed == Bpm || m.pressed == Quantize ? 0 : -1);
    splitItem(dl, ctx, slots.scene, scene, type, m.sceneSelected, m.sceneDimmed,
              m.pressed == Scene || m.pressed == Pattern ? 0 : -1);
    // BAR:BEAT:STEP: no key, its two lines on the keys' rows and one axis, the readout no larger than theirs.
    const auto& rows = keyRows(p);
    const float readoutCx = slots.position.x + slots.position.w / 2, readoutW = slots.position.w;
    dl.text(readoutCx, CapMid{slots.position.y + rows.captionMid}, Align::Centre,
            p.classic ? fitStyle(ctx.measure, {TextStyleId::Body, TextStyleId::Label, TextStyleId::Caption},
                                 "BAR:BEAT:STEP", readoutW)
                      : fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, "BAR:BEAT:STEP", readoutW),
            p.text2, "BAR:BEAT:STEP");
    const auto positionStyle =
        smaller(type.value, fitStyle(ctx.measure, {TextStyleId::ValueL, TextStyleId::Value, TextStyleId::ValueS},
                                     m.position, readoutW));
    dl.text(readoutCx, CapMid{slots.position.y + rows.valueMid}, Align::Centre, positionStyle,
            m.playing ? p.play : p.text1, m.position);

    if (m.preset)
    {
        presetCard(dl, ctx, m, slots);
        return;
    }
    switch (m.kind)
    {
    case ContextBarKind::Menu:
    {
        static constexpr std::string_view captions[] = {"TRACKS", "MIXER", "XY FX", "ARRANGER", "UTILITY"};
        static constexpr glyph::Kind icons[] = {glyph::Kind::Tracks, glyph::Kind::Mixer, glyph::Kind::XyPad,
                                                glyph::Kind::Arranger, glyph::Kind::Utility};
        static_assert(std::size(captions) == L::menuCount);
        for (int i = 0; i < L::menuCount; ++i)
        {
            const auto r = slots.menu(i);
            const bool sel = m.menuSelected == i;
            draw::controlFace(dl, p, r, itemFill(p, sel, m.pressed == Menu0 + i), tk::radiusM, sel);
            if (p.classic) // the stock header: icons only, ARRANGER a note on a staff, UTILITY a gear
            {
                if (p.hdslave && sel)
                    draw::focusRing(dl, p, r, 0);
                const auto icon = i == 3 ? glyph::Kind::Score : (i == 4 ? glyph::Kind::Gear : icons[i]);
                glyph::draw(dl, icon, r.x + (r.w - 34) / 2, r.y + (r.h - 34) / 2, 34, sel ? p.accent : p.text1);
                continue;
            }
            if (sel)
                selectedBar(dl, p, r);
            glyph::draw(dl, icons[i], r.x + (r.w - tk::sizeIcon) / 2, r.y + 12, tk::sizeIcon,
                        sel ? p.accent : p.text1);
            const auto style = fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, captions[i], r.w - 8);
            dl.text(r.x + r.w / 2, CapMid{r.y + 53}, Align::Centre, style, sel ? p.accent : p.text1, captions[i],
                    labelSpacing(ctx.measure, style, captions[i], r.w - 8).tracking);
        }
        break;
    }
    case ContextBarKind::TrackContext:
    {
        // One line about the box's middle: the chip, the name and the badges.
        const auto r = slots.wide();
        const float mid = r.y + r.h / 2;
        const auto colour = theme::trackIndicator(p, m.track);
        dl.fill(r, m.pressed == TrackBox ? p.surface3 : p.surface2, tk::radiusM);
        dl.stroke(r, p.outlined ? p.borderStrong : colour, tk::borderTrackFrame, tk::radiusM);
        // TrackChip 40 × 40 at x + 16.
        dl.fill({r.x + 16, mid - 20, 40, 40}, colour, tk::radiusXs);
        char number[4];
        std::snprintf(number, sizeof number, "%d", m.track);
        dl.text(r.x + 36, CapMid{mid}, Align::Centre, TextStyleId::Title, theme::trackLabelInk(p), number);
        float nameX = r.x + 72;
        if (m.missing) // ⚠ before the name (popups-and-feedback.md "Missing-sample warning")
        {
            glyph::draw(dl, glyph::Kind::Caution, nameX, mid - 8, tk::sizeIconS, p.warn);
            nameX += 24;
        }
        float right = r.x + r.w - 16;
        if (! m.loopGlyph.empty())
            right = badgeLeft(dl, p, ctx.measure, right, mid - 13, m.loopGlyph, colour, true) - 6;
        if (! m.stretchBadge.empty())
            right = badgeLeft(dl, p, ctx.measure, right, mid - 13, m.stretchBadge, p.text2, false) - 6;
        if (! m.typeBadge.empty())
            right = badgeLeft(dl, p, ctx.measure, right, mid - 13, m.typeBadge, p.text2, false) - 6;
        const auto name = m.trackName.empty() ? std::string_view("No sample") : m.trackName;
        TrackTile::drawName(dl, ctx, nameX, mid, right - 8 - nameX, TextStyleId::Title,
                            m.trackName.empty() ? p.text3 : p.text1, name);
        break;
    }
    case ContextBarKind::TrackTypeBypass:
    {
        // TRACK TYPE: a key like the header's, its caption and its value on their rows (the Classic geometry's value
        // in the same well).
        const auto t = slots.trackType();
        draw::controlFace(dl, p, t, m.pressed == TrackType ? p.surface3 : p.surface2, tk::radiusM);
        if (rows.wellH > 0)
            dl.fill({t.x + rows.wellInset, t.y + rows.wellTop, t.w - 2 * rows.wellInset, rows.wellH},
                    p.hdslave ? p.surface1 : p.bg, p.hdslave ? 0 : 2);
        dl.text(t.x + t.w / 2, CapMid{t.y + rows.captionMid}, Align::Centre, type.caption, p.text2, "TRACK TYPE");
        dl.text(t.x + t.w / 2, CapMid{t.y + rows.valueMid}, Align::Centre,
                smaller(type.value, fitStyle(ctx.measure, {TextStyleId::Value, TextStyleId::ValueS}, m.trackType,
                                             t.w - 2 * rows.wellInset - 12)),
                p.text1, m.trackType);
        // BYPASS: a Toggle-styled item, warn LED bar when active (a bypassed track is a caution state).
        const auto b = slots.bypass();
        draw::controlFace(dl, p, b, m.pressed == Bypass ? p.surface3 : p.surface2, tk::radiusS);
        dl.fill({b.x + 16, b.y + 8, b.w - 32, 4}, m.bypass ? p.warn : p.borderStrong, 2);
        dl.text(b.x + b.w / 2, CapMid{b.y + b.h / 2 + 6}, Align::Centre, TextStyleId::Label, p.text1, "BYPASS");
        break;
    }
    case ContextBarKind::None:
        break;
    }
}

ContextBar::Item ContextBar::hit(float x, float y, bool classic) const noexcept
{
    const auto& slots = headerLayout(model_, classic);
    if (in(slots.project, x, y))
        return SlotA;
    if (in(slots.tempo, x, y))
        return x < slots.tempo.x + slots.tempo.w / 2 ? Bpm : Quantize;
    if (in(slots.scene, x, y))
        return x < slots.scene.x + slots.scene.w / 2 ? Scene : Pattern;
    if (in(slots.position, x, y))
        return Position;
    if (model_.preset)
    {
        if (in(slots.presetPrev(), x, y))
            return PresetPrev;
        if (in(slots.presetNext(), x, y))
            return PresetNext;
        if (! model_.presetKey.empty() && in(slots.presetKeyHit(), x, y))
            return PresetKey;
        return in(slots.wide(), x, y) ? PresetCard : None;
    }
    switch (model_.kind)
    {
    case ContextBarKind::Menu:
        for (int i = 0; i < L::menuCount; ++i)
            if (in(slots.menu(i), x, y))
                return static_cast<Item>(Menu0 + i);
        break;
    case ContextBarKind::TrackContext:
        if (in(slots.wide(), x, y))
            return TrackBox;
        break;
    case ContextBarKind::TrackTypeBypass:
        if (in(slots.trackType(), x, y))
            return TrackType;
        if (in(slots.bypass(), x, y))
            return Bypass;
        break;
    case ContextBarKind::None:
        break;
    }
    return None;
}
} // namespace gui
