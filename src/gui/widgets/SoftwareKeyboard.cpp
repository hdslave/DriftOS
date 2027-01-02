#include "gui/widgets/SoftwareKeyboard.h"

#include "gui/core/Layout.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Button.h"

#include <array>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;

constexpr std::string_view kRow0 = "qwertyuiop", kRow1 = "asdfghjkl", kRow2 = "zxcvbnm";
constexpr std::string_view kRow0Upper = "QWERTYUIOP", kRow1Upper = "ASDFGHJKL", kRow2Upper = "ZXCVBNM";
constexpr std::string_view kDigits = "1234567890", kSymbols = "()&@#+,'!";
constexpr std::string_view kRow2Tail = "-_.";

struct Slot
{
    int row, col;
    float width;
};
// Index → (row, column, width). Row 0: 10 + ⌫ · row 1: 9 + DONE · row 2: ⇧ + 7 + 3 · row 3: 123 SPACE ← →.
constexpr float kBottomWidths[] = {160, 704, 160, 160};

constexpr Slot slotOf(int i) noexcept
{
    if (i < 11)
        return {0, i, 104};
    if (i < 21)
        return {1, i - 11, i == 20 ? 216.0f : 104.0f};
    if (i < 32)
        return {2, i - 21, 104};
    return {3, i - 32, kBottomWidths[i - 32]};
}
constexpr auto kKeyRects = [] {
    std::array<float, 4> widths {};
    for (int i = 0; i < SoftwareKeyboard::kKeyCount; ++i)
    {
        const auto s = slotOf(i);
        widths[static_cast<std::size_t>(s.row)] += s.width + L::keyGap;
    }
    for (float& width : widths)
        width = (L::canvasW - width + L::keyGap) / 2;
    std::array<RectF, SoftwareKeyboard::kKeyCount> rects {};
    for (int i = 0; i < SoftwareKeyboard::kKeyCount; ++i)
    {
        const auto s = slotOf(i);
        auto& x = widths[static_cast<std::size_t>(s.row)];
        rects[static_cast<std::size_t>(i)] = {x, L::keyRow0 + L::keyRowPitch * static_cast<float>(s.row), s.width, L::keyH};
        x += s.width + L::keyGap;
    }
    return rects;
}();
} // namespace

RectF SoftwareKeyboard::bounds() const noexcept
{
    return L::keyboard;
}

SoftwareKeyboard::Key SoftwareKeyboard::key(int i) const noexcept
{
    Key k;
    if (i < 0 || i >= kKeyCount)
        return k;
    const auto s = slotOf(i);
    k.rect = kKeyRects[static_cast<std::size_t>(i)];
    auto one = [](std::string_view row, int c) { return row.substr(static_cast<std::size_t>(c), 1); };
    switch (s.row)
    {
    case 0:
        if (s.col == 10)
            k.kind = KeyKind::Backspace;
        else
            k.text = digits ? one(kDigits, s.col) : one(shift ? kRow0Upper : kRow0, s.col);
        break;
    case 1:
        if (s.col == 9)
            k.kind = KeyKind::Done;
        else
            k.text = digits ? one(kSymbols, s.col) : one(shift ? kRow1Upper : kRow1, s.col);
        break;
    case 2:
        if (s.col == 0)
            k.kind = KeyKind::Shift;
        else if (s.col <= 7)
            k.text = one(shift ? kRow2Upper : kRow2, s.col - 1);
        else
            k.text = one(digits && searchFields ? "-_:" : kRow2Tail, s.col - 8);
        break;
    default:
    {
        static constexpr KeyKind row3[] = {KeyKind::Layer, KeyKind::Space, KeyKind::Left, KeyKind::Right};
        k.kind = row3[s.col];
        if (k.kind == KeyKind::Space)
            k.text = " ";
        break;
    }
    }
    return k;
}

int SoftwareKeyboard::keyAt(float x, float y) const noexcept
{
    for (int i = 0; i < kKeyCount; ++i)
    {
        const auto r = kKeyRects[static_cast<std::size_t>(i)];
        // Hit areas extend into the 8 lpx gaps so every point of a row hits a key.
        if (x >= r.x - L::keyGap / 2 && x < r.x + r.w + L::keyGap / 2 && y >= r.y - L::keyGap / 2 &&
            y < r.y + r.h + L::keyGap / 2)
            return i;
    }
    return -1;
}

std::string_view SoftwareKeyboard::press(int i) noexcept
{
    const auto k = key(i);
    switch (k.kind)
    {
    case KeyKind::Shift:
        shift = ! shift;
        return {};
    case KeyKind::Layer:
        digits = ! digits;
        return {};
    case KeyKind::Char:
    case KeyKind::Space:
        return k.text;
    default:
        return {};
    }
}

int SoftwareKeyboard::highlightedKey(double nowMs) const noexcept
{
    return nowMs - pressedAtMs < tk::motionFastMs ? pressedKey : -1;
}

void SoftwareKeyboard::build(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    dl.fill(L::keyboard, p.surface1);
    draw::hline(dl, 0, L::canvasW, L::keyboard.y, p.border);
    const int highlighted = highlightedKey(ctx.nowMs);
    for (int i = 0; i < kKeyCount; ++i)
    {
        const auto k = key(i);
        const auto& r = k.rect;
        const bool pressed = highlighted == i;
        const float cx = r.x + r.w / 2, cy = r.y + 27;
        if (k.kind == KeyKind::Done)
        {
            Button::draw(dl, ctx, r, {doneLabel, ButtonStyle::Primary, ! doneEnabled, pressed, false});
            continue;
        }
        const bool special = k.kind != KeyKind::Char;
        dl.fill(r, pressed ? p.borderStrong : (special ? p.surface3 : p.surface2), tk::radiusS);
        const float g = tk::sizeIcon;
        switch (k.kind)
        {
        case KeyKind::Char:
            dl.text(cx, cy, Align::Centre, TextStyleId::Title, p.text1, k.text);
            break;
        case KeyKind::Backspace:
            glyph::draw(dl, glyph::Kind::Backspace, cx - g / 2, cy - g / 2, g, p.text2);
            break;
        case KeyKind::Shift:
            glyph::draw(dl, glyph::Kind::Shift, cx - g / 2, cy - g / 2, g, shift ? p.accent : p.text2);
            break;
        case KeyKind::Left:
            glyph::draw(dl, glyph::Kind::ArrowLeft, cx - g / 2, cy - g / 2, g, p.text2);
            break;
        case KeyKind::Right:
            glyph::draw(dl, glyph::Kind::ArrowRight, cx - g / 2, cy - g / 2, g, p.text2);
            break;
        case KeyKind::Layer:
            dl.text(cx, CapMid{cy}, Align::Centre, TextStyleId::Label, p.text2, digits ? "ABC" : "123");
            break;
        case KeyKind::Space:
            dl.text(cx, CapMid{cy}, Align::Centre, TextStyleId::Label, p.text2, "SPACE");
            break;
        case KeyKind::Done:
            break;
        }
    }
}
} // namespace gui
