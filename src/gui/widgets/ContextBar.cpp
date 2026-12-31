#include "gui/widgets/ContextBar.h"

#include "gui/core/Layout.h"
#include "gui/theme/CloudPop.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Noir.h"
#include "gui/widgets/TrackTile.h"

#include <cstdio>
#include <iterator>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;

// Draw and hit-test the same keys in every theme.
struct HeaderLayout
{
    RectF project, tempo, scene, position, pressure {}, lfo {};
};

constexpr HeaderLayout headerLayout(const ContextBarModel& model) noexcept
{
    constexpr auto project = L::slotA;
    if (model.showSources)
    {
        const bool menu = model.kind == ContextBarKind::Menu && ! model.preset;
        const auto rect = [](float x, float w, float y = L::ctlY) { return RectF{x, y, w, L::ctlH}; };
        if (menu)
            return {project,       rect(152, 173), rect(330, 145), rect(475, 122, L::positionY),
                    rect(597, 70), rect(673, 70)};
        return {project,       rect(152, 195), rect(354, 169), rect(523, 138, L::positionY),
                rect(661, 74), rect(741, 74)};
    }
    if (model.kind != ContextBarKind::Menu || model.preset)
        return {project, L::slotB, L::slotC, L::slotD};
    HeaderLayout slots{project, L::menuTempo, L::menuScene, L::menuPosition};
    if (model.evenMenuKeys)
    {
        const float width = (slots.tempo.w + slots.scene.w) / 2;
        slots.scene.x = slots.scene.right() - width;
        slots.tempo.w = slots.scene.w = width;
    }
    return slots;
}

bool in(const RectF& r, float x, float y) noexcept
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

// Cloud Pop bakes the frosted faces in a single row, then tints each key for
// press and focus. The geometry also supplies the hit areas below.
void keyFace(DrawList& dl, const tk::Palette& p, RectF r, bool selected, bool pressed, bool source = false)
{
    const auto fill = source && selected ? p.accent : pressed ? p.surface3 : selected ? p.accentWeak : p.surface2;
    if (!p.cloudPop)
    {
        draw::controlFace(dl, p, r, fill, tk::radiusM, selected);
        return;
    }
    const auto tint = selected || pressed ? theme::withOpacity(fill, source && selected ? 1.0f : 0.82f)
                                          : theme::withOpacity(p.surface1, 0.16f);
    dl.fill(r, tint, theme::cloud::keyRadius(r));
}

void glassRow(DrawList& dl, const tk::Palette& p, const ContextBarModel& m, const HeaderLayout& slots, RectF counter)
{
    theme::cloud::Toolbar keys {slots.project, slots.tempo, slots.scene, counter, slots.pressure, slots.lfo};
    if (!m.preset && m.kind == ContextBarKind::Menu)
        for (int i = 0; i < L::menuCount; ++i)
            keys[static_cast<std::size_t>(6 + i)] = L::menuButton(i);
    else if (!m.preset && m.kind == ContextBarKind::TrackTypeBypass)
    {
        keys[6] = L::trackTypeBox; // lint-ok: first layout slot after the two source keys
        keys[7] = L::bypassBox;
    }
    else if (!m.preset && m.kind == ContextBarKind::TrackContext)
        keys[6] = L::slotE; // lint-ok: first layout slot after the two source keys
    theme::cloud::drawToolbar(dl, keys, p.onAccent);
    dl.fill(counter, theme::withOpacity(p.surface1, 0.26f), theme::cloud::keyRadius(counter));
}

// The NOIR navigation strip uses an open field with a single inverted symbol for the current page.
void noirSymbol(DrawList& dl, const tk::Palette& p, RectF r, glyph::Kind icon, bool selected, bool pressed)
{
    const float x = r.x + r.w / 2, y = r.y + r.h / 2;
    const auto paper = selected ? (pressed ? p.text2 : p.text1) : (pressed ? p.surface3 : p.bg);
    const auto ink = selected ? p.bg : p.text1;
    dl.fill(r, paper);
    switch (icon)
    {
    case glyph::Kind::Project: // record in a sleeve
        dl.stroke({x - 18, y - 18, 36, 36}, ink, 2);
        dl.fill({x - 13, y - 13, 26, 26}, ink, 13);
        dl.fill({x - 4, y - 4, 8, 8}, paper, 4);
        break;
    case glyph::Kind::Mixer:
        for (int n : {-1, 0, 1})
        {
            const float axis = x + n * 12;
            dl.fill({axis - 1, y - 16, 2, 32}, ink);
            dl.fill({axis - 5, y + (n == 0 ? -8 : 5) - 3, 10, 6}, ink);
        }
        break;
    case glyph::Kind::XyPad:
        dl.stroke({x - 15, y - 15, 30, 30}, ink, 2);
        dl.fill({x + 4, y - 15, 2, 30}, ink);
        dl.fill({x - 15, y - 6, 30, 2}, ink);
        dl.fill({x + 0.5f, y - 9.5f, 9, 9}, ink, 4.5f);
        break;
    case glyph::Kind::Score: // staggered arrangement clips
        dl.fill({x - 16, y - 14, 22, 6}, ink);
        dl.fill({x - 4, y - 3, 20, 6}, ink);
        dl.fill({x - 16, y + 8, 12, 6}, ink);
        dl.fill({x, y + 8, 16, 6}, ink);
        break;
    case glyph::Kind::Gear:
        for (int d : {-1, 1})
            glyph::line(dl, x - 12, y - d * 12, x + 12, y + d * 12, 3, ink);
        dl.fill({x - 1.6f, y - 17, 3.2f, 34}, ink);
        dl.fill({x - 17, y - 1.6f, 34, 3.2f}, ink);
        dl.fill({x - 9, y - 9, 18, 18}, ink, 9);
        dl.fill({x - 5, y - 5, 10, 10}, paper, 5);
        break;
    default:
        glyph::draw(dl, icon, x - 17, y - 17, 34, ink);
        break;
    }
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

// Caption, readout and well measured from the key top.
struct KeyRows
{
    float captionMid, valueMid;
    float wellInset, wellTop, wellH;
};
constexpr KeyRows keyRows(const tk::Palette& p)
{
    return p.cloudPop ? KeyRows{21.2f, 53.1f, 8, 34, 35} : KeyRows{18.0f, 51.5f, 8, 34, 35};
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
    // Captions from body-strong in every theme (as the Classic geometry set them first), a size at a time.
    const auto caption = [&](std::string_view text, float room)
    { return fitStyle(m, {TextStyleId::BodyStrong, TextStyleId::Label, TextStyleId::Caption}, text, room); };
    const auto value = [&](std::string_view text, float room)
    {
        // A two-digit tempo must not enlarge the whole row when switching away from Classic.
        return p.noir ? fitStyle(m, {TextStyleId::ValueL, TextStyleId::Value}, text, room)
                      : fitStyle(m, {TextStyleId::Value, TextStyleId::ValueS}, text, room);
    };
    // A caption keeps 6 lpx to the key's edge and to the divider; a readout 6 lpx to its well's sides.
    const auto rows = keyRows(p);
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
               bool selected, bool dim, bool pressed, std::array<noir::Number, 2>& numbers, bool animate)
{
    const auto& p = ctx.palette;
    const auto rows = keyRows(p);
    if (p.noir)
        dl.fill(r, pressed || selected ? p.surface3 : p.bg);
    else
        keyFace(dl, p, r, selected, pressed);
    if (selected)
        selectedBar(dl, p, r);
    if (! p.noir)
        draw::vline(dl, r.x + r.w / 2, r.y + (p.cloudPop ? 16 : 12), r.y + (p.cloudPop ? 62 : 60),
                    p.cloudPop ? theme::withOpacity(p.border, 0.45f) : p.driftos ? p.border : p.borderStrong);
    const auto cap = dim ? p.text3 : p.text2, val = dim ? p.text3 : p.text1;
    for (int i = 0; i < 2; ++i)
    {
        const float cx = r.x + r.w / 4 + r.w / 2 * static_cast<float>(i);
        if (! draw::flatFaces(p) && ! p.cloudPop)
            dl.fill({cx - r.w / 4 + rows.wellInset, r.y + rows.wellTop, r.w / 2 - 2 * rows.wellInset, rows.wellH},
                    p.driftos ? p.surface1 : p.bg, tk::radiusXs);
        const auto caption = i == 0 ? text.capA : text.capB;
        const auto style = p.noir ? TextStyleId::Label : type.caption;
        dl.text(cx, CapMid{r.y + rows.captionMid}, Align::Centre, style, cap, caption,
                noir::tracking(ctx, style, caption, r.w / 2 - 12));
        numbers[static_cast<std::size_t>(i)].centred(dl, ctx, cx, CapMid{r.y + rows.valueMid}, type.value, val,
                                                      i == 0 ? text.valA : text.valB, animate);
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

void presetCard(DrawList& dl, const UiContext& ctx, const ContextBarModel& c)
{
    const auto& p = ctx.palette;
    const auto& m = ctx.measure;
    const auto r = L::slotE;
    const float mid = r.y + r.h / 2; // the chip stands centred; the caption and the name about the middle
    const bool trackChip = c.presetChip.empty();
    const auto colour = trackChip ? theme::trackIndicator(p, c.trackColour) : p.borderStrong;
    dl.fill(r, c.pressed == ContextBar::PresetCard ? p.surface3 : p.surface2, p.noir ? 0 : tk::radiusM);
    dl.stroke(r, p.outlined ? p.borderStrong : colour, tk::borderTrackFrame, p.noir ? 0 : tk::radiusM);
    // The chip 40 × 40 at x + 16: the track's, or the bus's (neutral).
    dl.fill({r.x + 16, mid - 20, 40, 40}, trackChip ? colour : p.surface3, tk::radiusXs);
    char number[8];
    std::snprintf(number, sizeof number, p.noir ? "%02d" : "%d", c.track);
    if (trackChip)
        dl.text(r.x + 36, CapMid{mid}, Align::Centre, TextStyleId::Title, theme::trackLabelInk(p), number);
    else
        dl.text(r.x + 36, CapMid{mid}, Align::Centre, TextStyleId::Caption, p.text1, c.presetChip);
    const auto prev = ContextBar::presetPrevRect(), next = ContextBar::presetNextRect();
    stepButton(dl, p, prev, false, c.pressed == ContextBar::PresetPrev);
    stepButton(dl, p, next, true, c.pressed == ContextBar::PresetNext);
    const float x = r.x + 72, right = prev.x - 12;
    // The key takes the origin badge's place, as tall as ‹ › and faced as they are; the caption and the name end
    // before it.
    float textRight = right;
    if (! c.presetKey.empty())
    {
        const auto k = ContextBar::presetKeyRect();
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

RectF ContextBar::presetNextRect() noexcept
{
    constexpr auto r = L::slotE;
    return {r.x + r.w - 8 - 48, r.y + 8, 48, r.h - 16};
}

RectF ContextBar::presetPrevRect() noexcept
{
    const auto r = presetNextRect();
    return {r.x - 8 - 48, r.y, 48, r.h};
}

RectF ContextBar::presetKeyRect() noexcept
{
    const auto r = presetPrevRect();
    constexpr float width = 88; // REPLACE, the longest one
    return {r.x - 8 - width, r.y, width, r.h};
}

RectF ContextBar::presetKeyHit() noexcept
{
    const auto k = presetKeyRect();
    return {k.x - 6, L::slotE.y, k.w + 12, L::slotE.h};
}

RectF ContextBar::bounds() const noexcept
{
    return L::contextBar;
}

void ContextBar::build(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const auto& m = model_;
    const auto slots = headerLayout(m);
    const auto rows = keyRows(p);
    // The counter's contents sit a little higher. Give its glass the same top and
    // bottom margins as its neighbours, including enough room below the bar marks.
    auto counter = slots.position;
    if (p.cloudPop)
    {
        const float inset = m.showSources ? 6.0f : 0.0f;
        counter.x += inset;
        counter.w -= 2 * inset;
        glassRow(dl, p, m, slots, {counter.x, L::ctlY, counter.w, L::ctlH});
    }
    else if (! p.driftos)
        dl.fill(L::contextBar, p.bg);

    const auto projectIcon = m.back ? glyph::Kind::Back : glyph::Kind::Project;
    if (p.noir)
        noirSymbol(dl, p, slots.project, projectIcon, false, m.pressed == SlotA);
    else
    {
        keyFace(dl, p, slots.project, false, m.pressed == SlotA);
        glyph::draw(dl, projectIcon, slots.project.x + (slots.project.w - tk::sizeIcon) / 2,
                    slots.project.y + (slots.project.h - tk::sizeIcon) / 2, tk::sizeIcon, p.text1);
    }

    const SplitText tempo{"BPM", m.bpm, p.cloudPop ? "Quantize" : "QUANTIZE", m.quantize};
    const SplitText scene{p.cloudPop ? "Scene" : "SCENE", m.scene, p.cloudPop ? "Pattern" : "PATTERN", m.pattern};
    const auto type = headerType(p, ctx.measure, slots, tempo, scene);
    splitItem(dl, ctx, slots.tempo, tempo, type, false, false, m.pressed == Bpm || m.pressed == Quantize, tempo_,
              m.animateNumbers);
    splitItem(dl, ctx, slots.scene, scene, type, m.sceneSelected, m.sceneDimmed,
              m.pressed == Scene || m.pressed == Pattern, scene_, m.animateNumbers);
    // BAR:BEAT:STEP: no key, its two lines on one axis, the readout no larger than the keys' and two pixels nearer its
    // caption, clear of the bars. NOIR shows the readout without its caption.
    const float readoutCx = counter.x + counter.w / 2;
    constexpr auto positionCaption = "BAR:BEAT:STEP";
    const float captionY = slots.position.y + rows.captionMid;
    if (! p.cloudPop && ! p.noir)
        dl.text(readoutCx, CapMid{captionY}, Align::Centre,
                fitStyle(ctx.measure, {TextStyleId::Body, TextStyleId::Label, TextStyleId::Caption}, positionCaption,
                         counter.w),
                p.text2, positionCaption);
    // The bubbles, digits and bar beads share one column. Keep the figures at
    // the same size when a wider track header replaces the Home header.
    const auto positionStyle = p.cloudPop ? TextStyleId::ValueS :
        smaller(type.value, fitStyle(ctx.measure, {TextStyleId::ValueL, TextStyleId::Value, TextStyleId::ValueS},
                                     m.position, counter.w));
    position_.centred(dl, ctx, readoutCx, CapMid{slots.position.y + rows.valueMid - L::positionReadoutUp},
                      positionStyle, m.playing ? p.play : p.text1, m.position, m.animateNumbers && m.playing,
                      noir::Glide::Position);
    BarCounter::build(dl, p, counter, m.bars, m.position);

    if (m.showSources)
    {
        const auto key = [&](RectF rect, Item item, int source, std::string_view name) {
            const bool on = m.activeSource == source;
            keyFace(dl, p, rect, on, m.pressed == item, true);
            dl.text(rect.x + rect.w / 2, CapMid{rect.y + rect.h / 2}, Align::Centre, TextStyleId::Label,
                    on ? p.onAccent : p.text1, name);
        };
        key(slots.pressure, PressureKey, 1, "AT");
        key(slots.lfo, LfoKey, 2, "LFO");
    }
    if (m.kind != ContextBarKind::TrackContext || m.preset)
        track_.reset();

    if (m.preset)
    {
        presetCard(dl, ctx, m);
        return;
    }
    switch (m.kind)
    {
    case ContextBarKind::Menu:
    {
        static constexpr glyph::Kind icons[] = {glyph::Kind::Tracks, glyph::Kind::Mixer, glyph::Kind::XyPad,
                                                glyph::Kind::Score, glyph::Kind::Gear};
        static_assert(std::size(icons) == L::menuCount);
        for (int i = 0; i < L::menuCount; ++i)
        {
            const auto r = L::menuButton(i);
            const bool sel = m.menuSelected == i;
            const auto icon = sel && icons[i] == glyph::Kind::Tracks          ? glyph::Kind::TrackSetting
                              : m.history && icons[i] == glyph::Kind::Gear ? glyph::Kind::History
                                                                             : icons[i];
            if (p.noir)
            {
                noirSymbol(dl, p, r, icon, sel, m.pressed == Menu0 + i);
                continue;
            }
            const float radius = p.cloudPop ? theme::cloud::keyRadius(r) : tk::radiusM;
            keyFace(dl, p, r, sel, m.pressed == Menu0 + i);
            if (sel)
                draw::focusRing(dl, p, r, radius);
            glyph::draw(dl, icon, r.x + (r.w - 34) / 2, r.y + (r.h - 34) / 2, 34, sel ? p.accent : p.text1);
        }
        break;
    }
    case ContextBarKind::TrackContext:
    {
        // One line about the box's middle: the chip, the name and the badges.
        const auto r = L::slotE;
        const float mid = r.y + r.h / 2;
        const auto colour = theme::trackIndicator(p, m.trackColour);
        if (p.cloudPop)
            keyFace(dl, p, r, false, m.pressed == TrackBox);
        else
            dl.fill(r, m.pressed == TrackBox ? p.surface3 : p.surface2, p.noir ? 0 : tk::radiusM);
        if (!p.noir && !p.cloudPop)
            dl.stroke(r, p.outlined ? p.borderStrong : colour, tk::borderTrackFrame, tk::radiusM);
        // TrackChip 40 × 40 at x + 16.
        if (! p.noir)
            dl.fill({r.x + 16, mid - 20, 40, 40}, colour, tk::radiusXs);
        char number[4];
        std::snprintf(number, sizeof number, p.noir ? "%02d" : "%d", m.track);
        track_.centred(dl, ctx, r.x + 36, CapMid{mid}, p.noir ? TextStyleId::ValueL : TextStyleId::Title,
                       p.noir ? p.text1 : theme::trackLabelInk(p), number, m.animateNumbers);
        float nameX = r.x + 72;
        if (m.missing) // ⚠ before the name (popups-and-feedback.md "Missing-sample warning")
        {
            glyph::draw(dl, glyph::Kind::Caution, nameX, mid - 8, tk::sizeIconS, p.warn);
            nameX += 24;
        }
        float right = r.x + r.w - 16;
        if (! m.loopGlyph.empty() && (! p.noir || m.loopGlyph != "→"))
            right = badgeLeft(dl, p, ctx.measure, right, mid - 13, m.loopGlyph, p.cloudPop ? p.text1 : colour, true) - 6;
        if (! m.stretchBadge.empty() && (! p.noir || m.stretchBadge != "OFF"))
            right = badgeLeft(dl, p, ctx.measure, right, mid - 13, m.stretchBadge, p.text2, false) - 6;
        if (! m.typeBadge.empty() && (! p.noir || m.typeBadge != "SMPL"))
            right = badgeLeft(dl, p, ctx.measure, right, mid - 13, m.typeBadge, p.text2, false) - 6;
        const std::string_view emptyName = m.typeBadge == "PLUG" ? "No plug-in" : m.typeBadge == "DECK" ? "No song" : "No sample";
        const auto name = m.trackName.empty() ? emptyName : m.trackName;
        TrackTile::drawName(dl, ctx, nameX, mid, right - 8 - nameX, TextStyleId::Title,
                            m.trackName.empty() ? p.text3 : p.text1, name);
        break;
    }
    case ContextBarKind::TrackTypeBypass:
    {
        // TRACK TYPE: use the same caption and readout rows as the other keys.
        const auto t = L::trackTypeBox;
        keyFace(dl, p, t, false, m.pressed == TrackType);
        if (!p.cloudPop)
            draw::readoutWell(dl, p, {t.x + rows.wellInset, t.y + rows.wellTop, t.w - 2 * rows.wellInset, rows.wellH});
        dl.text(t.x + t.w / 2, CapMid{t.y + rows.captionMid}, Align::Centre, type.caption, p.text2, "TRACK TYPE");
        dl.text(t.x + t.w / 2, CapMid{t.y + rows.valueMid}, Align::Centre,
                smaller(type.value, fitStyle(ctx.measure, {TextStyleId::Value, TextStyleId::ValueS}, m.trackType,
                                             t.w - 2 * rows.wellInset - 12)),
                p.text1, m.trackType);
        // BYPASS: a Toggle-styled item, warn LED bar when active (a bypassed track is a caution state).
        const auto b = L::bypassBox;
        if (p.cloudPop)
            keyFace(dl, p, b, false, m.pressed == Bypass);
        else
            draw::controlFace(dl, p, b, m.pressed == Bypass ? p.surface3 : p.surface2, tk::radiusS);
        dl.fill({b.x + 16, b.y + 8, b.w - 32, 4}, m.bypass ? p.warn : p.borderStrong, 2);
        dl.text(b.x + b.w / 2, CapMid{b.y + b.h / 2 + 6}, Align::Centre, TextStyleId::Label, p.text1, "BYPASS");
        break;
    }
    case ContextBarKind::None:
        break;
    }
}

bool ContextBar::dirty(double) const
{
    return model_.animateNumbers && (tempo_[0].dirty() || tempo_[1].dirty() || scene_[0].dirty() ||
                                     scene_[1].dirty() || position_.dirty() || track_.dirty());
}

ContextBar::Item ContextBar::hit(float x, float y) const noexcept
{
    const auto slots = headerLayout(model_);
    if (model_.showSources && in(slots.pressure, x, y))
        return PressureKey;
    if (model_.showSources && in(slots.lfo, x, y))
        return LfoKey;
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
        if (in(ContextBar::presetPrevRect(), x, y))
            return PresetPrev;
        if (in(ContextBar::presetNextRect(), x, y))
            return PresetNext;
        if (! model_.presetKey.empty() && in(ContextBar::presetKeyHit(), x, y))
            return PresetKey;
        return in(L::slotE, x, y) ? PresetCard : None;
    }
    switch (model_.kind)
    {
    case ContextBarKind::Menu:
        for (int i = 0; i < L::menuCount; ++i)
            if (in(L::menuButton(i), x, y))
                return static_cast<Item>(Menu0 + i);
        break;
    case ContextBarKind::TrackContext:
        if (in(L::slotE, x, y))
            return TrackBox;
        break;
    case ContextBarKind::TrackTypeBypass:
        if (in(L::trackTypeBox, x, y))
            return TrackType;
        if (in(L::bypassBox, x, y))
            return Bypass;
        break;
    case ContextBarKind::None:
        break;
    }
    return None;
}
} // namespace gui
