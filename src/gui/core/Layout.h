// Layout constants of 07-ui-design/03-layout-grid.md (UID-100…125) on the 1280 × 768 lpx canvas: the four fixed
// regions, the context-bar slots, the body templates, rails, the knob strip and the popup catalogue
// (screens/popups-and-feedback.md). Region heights and the rail width come from the size tokens; paddings from the
// spacing scale (UID-050). The header and pad grid align to the panel.
// Screen packages check their own rects with insideTemplate() in their tests.
#pragma once

#include "gui/core/ScreenSpec.h"
#include "gui/core/Touch.h"
#include "gui/render/DrawList.h"
#include "gui/theme/Theme.h"

#include <array>
#include <cstddef>

namespace gui::layout
{
namespace tk = ::gui::tokens;

inline constexpr float canvasW = tk::canvasWidth, canvasH = tk::canvasHeight;
inline constexpr float pad = tk::space[4]; // 16: region padding, gaps between tiles and rail items
inline constexpr float gap = tk::space[2]; // 8: gaps between context-bar slots and menu buttons

// The four regions (UID-001, UID-110).
inline constexpr float statusY = 0, statusH = tk::sizeStatusRow;               // 0–40
inline constexpr float contextY = statusH, contextH = tk::sizeContextBar;      // 40–136
inline constexpr float stripH = tk::sizeKnobStrip, stripY = canvasH - stripH;  // 648–768
inline constexpr float bodyY = contextY + contextH, bodyH = stripY - bodyY;    // 136–648
inline constexpr float contentTop = bodyY + pad, contentBottom = stripY - pad; // 152–632
inline constexpr RectF statusRow{0, statusY, canvasW, statusH};
inline constexpr RectF contextBar{0, contextY, canvasW, contextH};
inline constexpr RectF body{0, bodyY, canvasW, bodyH};
inline constexpr RectF knobStrip{0, stripY, canvasW, stripH};
inline constexpr RectF canvas{0, 0, canvasW, canvasH};

// Every title starts at the left edge of HOME's pad grid, independently of the wider key below.
inline constexpr float padGridX = 29;
inline constexpr float breadcrumbX = padGridX, breadcrumbMaxW = 560, statusCentreY = statusH / 2;
inline constexpr float notifyX0 = 320, notifyX1 = 880;
inline constexpr float indicatorsRight = canvasW - pad, indicatorPitch = 48;

// BACK and PROJECT extend to the body margin on every screen.
inline constexpr float ctlY = 58, ctlH = 78;
// BAR:BEAT:STEP is no key: its caption and bars stand two panel pixels above the keys' rows, its readout four.
inline constexpr float positionY = ctlY - 2 * 1.6f, positionReadoutUp = 2 * 1.6f;
inline constexpr RectF slotA{pad, ctlY, 142 - pad, ctlH};
inline constexpr RectF slotB{152, ctlY, 236, ctlH}, menuTempo{152, ctlY, 228, ctlH};
inline constexpr RectF slotC{398, ctlY, 236, ctlH}, menuScene{390, ctlY, 192, ctlH};
inline constexpr RectF slotD{644, positionY, 161, ctlH}, menuPosition{592, positionY, 151, ctlH};
inline constexpr RectF slotE{824, ctlY, 440, ctlH};
// Menu: TRACKS, MIXER, XY FX (freesp16), ARRANGER, UTILITY — five 96-wide buttons on 8 lpx gaps ending at the right margin:
// 752, 856, 960, 1064, 1168.
inline constexpr int menuCount = 5;
inline constexpr float menuButtonW = 96, menuPitch = menuButtonW + gap;
inline constexpr float menuX0 = slotE.x + slotE.w - menuCount * menuButtonW - (menuCount - 1) * gap;
inline constexpr RectF menuButton(int i) noexcept
{
    return {menuX0 + menuPitch * static_cast<float>(i), ctlY, menuButtonW, ctlH};
}
inline constexpr float pairW = 216; // TRACK TYPE + BYPASS
inline constexpr RectF trackTypeBox{slotE.x, ctlY, pairW, ctlH};
inline constexpr RectF bypassBox{slotE.x + pairW + gap, ctlY, pairW, ctlH};

// Body templates (03-layout-grid.md "Body layouts"). Empty rects (w = 0) mean the template has no such column.
struct BodyRects
{
    RectF rail{}, content{}, meter{}, meter2{};
};
inline constexpr float contentH = contentBottom - contentTop; // 480
inline constexpr float railNarrowW = 144; // the MIXER / OUTPUT SETTING rail (hardware feedback: room for the strips)
constexpr BodyRects bodyRects(BodyTemplate t) noexcept
{
    constexpr RectF rail{16, contentTop, 192, contentH};
    constexpr RectF meterR{1176, contentTop, 88, contentH};
    switch (t)
    {
    case BodyTemplate::Full:
        return {{}, {16, contentTop, 1248, contentH}, {}, {}};
    case BodyTemplate::ContentMeter:
        return {{}, {16, contentTop, 1144, contentH}, meterR, {}};
    case BodyTemplate::RailContent:
        return {rail, {224, contentTop, 1040, contentH}, {}, {}};
    case BodyTemplate::RailContentMeter:
        return {rail, {224, contentTop, 936, contentH}, meterR, {}};
    case BodyTemplate::RailContentMeters2: // MIXER / OUTPUT SETTING: a narrow rail and a bars-only bus pair (by request)
        return {{16, contentTop, railNarrowW, contentH}, {168, contentTop, 992, contentH}, {1168, contentTop, 48, contentH},
                {1216, contentTop, 48, contentH}};
    case BodyTemplate::RailMeterContent:
        return {rail, {328, contentTop, 936, contentH}, {224, contentTop, 88, contentH}, {}};
    case BodyTemplate::Grid:
        return {{}, {16, contentTop, 1248, contentH}, {}, {}};
    }
    return {};
}
constexpr bool hasRail(BodyTemplate t) noexcept
{
    return bodyRects(t).rail.w > 0;
}

// True when r lies inside the template's content box, rail or meter column (screen packages test their rects).
constexpr bool inside(const RectF& outer, const RectF& r) noexcept
{
    return outer.w > 0 && r.x >= outer.x && r.y >= outer.y && r.x + r.w <= outer.x + outer.w &&
           r.y + r.h <= outer.y + outer.h;
}
constexpr bool insideTemplate(BodyTemplate t, const RectF& r) noexcept
{
    const auto b = bodyRects(t);
    return inside(b.content, r) || inside(b.rail, r) || inside(b.meter, r) || inside(b.meter2, r);
}
constexpr bool onGrid(float v) noexcept
{
    return static_cast<float>(static_cast<int>(v / 4)) * 4 == v;
}
constexpr bool onGrid(const RectF& r) noexcept
{
    return onGrid(r.x) && onGrid(r.y) && onGrid(r.w) && onGrid(r.h);
}

// Rail: four 192 × 102 items at y 152, 270, 388, 506; compact rail: five 192 × 80 items at y 152 … 520 (12 gaps).
// A template's rail may be narrower (RailContentMeters2: railNarrowW); w is the template's rail width.
inline constexpr std::size_t railMax = 4, railCompactMax = 5;
inline constexpr float railW = tk::sizeRail, railItemH = 102, railCompactH = 80;
constexpr RectF railItem(int i, bool compact = false, float w = railW) noexcept
{
    return compact ? RectF{16, contentTop + (railCompactH + tk::space[3]) * static_cast<float>(i), w, railCompactH}
                   : RectF{16, contentTop + (railItemH + pad) * static_cast<float>(i), w, railItemH};
}

// The tab and six encoder columns share a 75-pixel strip on the native display.
inline constexpr float tabW = 248, tabTopW = 224, tabH = 24;
inline constexpr float columnX0 = pad, columnW = 208;
inline constexpr float columnTop = stripY + tabH, columnH = stripH - tabH;
inline constexpr float columnCaptionY = columnTop + 12, columnValueY = columnTop + 44;
inline constexpr float columnTrackY = columnTop + 73, columnTrackTightY = columnTop + 66, columnSubY = columnTop + 84;
inline constexpr float columnUnderlineY = columnValueY + 16, separatorY0 = columnTop + 4, separatorY1 = canvasH - 4;
constexpr float columnX(int n0) noexcept
{
    return columnX0 + columnW * static_cast<float>(n0);
}
// One grid for the encoder touch areas, their readouts and the controls above.
constexpr float columnCentre(int n0) noexcept
{
    return columnX(n0) + columnW / 2;
}
static_assert(columnX(6) == canvasW - pad);
constexpr RectF column(int n0) noexcept
{
    return {columnX(n0), columnTop, columnW, columnH};
}

// HOME and TRACK SETTING pads in hardware order, separated by six panel pixels.
constexpr RectF trackTile(int track1Based, bool classicHome = false) noexcept
{
    const int col = (track1Based - 1) % 4, row = 3 - (track1Based - 1) / 4;
    constexpr float px = touch::kToCanvas;
    // Classic Home adds two native pixels across the entire grid on each axis, centred with equal gutters.
    const float growth = classicHome ? 0.5f : 0.0f;
    const float x = 18 + 176 * col + (col - 2) * growth;
    const float y = 96 + 76 * row + (row - 2) * growth;
    // Convert both edges like an incoming touch, including the first pixel of the gutter.
    const float left = x * px, top = y * px;
    return {left, top, (x + 170 + growth) * px - left, (y + 70 + growth) * px - top};
}

// Popups (03-layout-grid.md "Popups and modals", popups-and-feedback.md "Catalogue").
inline constexpr float popupW = 640, popupTitleH = 48, rowH = tk::sizeHitMin, groupRowH = 36;
inline constexpr float pluginPopupW = 1040; // SELECT PLUGIN and SELECT EFFECT PLUGIN: name, vendor, what it is, version
inline constexpr int listVisibleRows = 8;
inline constexpr float popupMinY = 72;
constexpr float floor4(float v) noexcept
{
    return static_cast<float>(static_cast<int>(v / 4) * 4);
}
// Centred kinds (UID-901): x = (1280 − w) / 2, y = max(72, (768 − h) / 2), both rounded down to 4 lpx.
constexpr RectF centred(float w, float h) noexcept
{
    const float y = floor4((canvasH - h) / 2);
    return {floor4((canvasW - w) / 2), y < popupMinY ? popupMinY : y, w, h};
}
inline constexpr RectF gridPopup{48, 48, 1184, 672};
inline constexpr float gridTitleH = 56, gridCellW = 208, gridCellH = 152, gridCellGap = 24;
inline constexpr RectF modalPanel{88, 64, 1104, 640};
inline constexpr float modalTitleH = 56;
inline constexpr RectF dialog{208, 56, 864, 320};
inline constexpr float dialogTitleH = 56; // screens/project.md "SAVE AS" (the mockup's band)
inline constexpr RectF textField{256, 164, 768, 56};
inline constexpr RectF dialogHint{256, 236, 768, 20};
inline constexpr float dialogButtonY = 304, dialogButtonW = 240, dialogButtonH = 48;
constexpr RectF dialogButton(int i) noexcept
{
    return {256 + 264.0f * static_cast<float>(i), dialogButtonY, dialogButtonW, dialogButtonH};
}
inline constexpr RectF keyboard{0, 512, canvasW, 256};
inline constexpr float keyH = 52, keyGap = 8, keyRowPitch = 60, keyRow0 = 528;
inline constexpr float messageMinButtonW = 144, buttonH = 48;
inline constexpr float toastX = notifyX0, toastY = 2, toastH = 36, toastMaxW = 480;
inline constexpr float chipH = 28, chipY = 6;
inline constexpr float nestedOffset = tk::space[5]; // 24: a nested ListPopup sits 24 lpx lower and right
inline constexpr float popupRise = tk::space[2];    // 8: popup open "fade + 8 lpx rise"
} // namespace gui::layout
