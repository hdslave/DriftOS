// The OUTPUT button: where a track plays, as a small control that opens the OUTPUT picker (OUTPUT SETTING's rail).
// A track plays on the unit's outputs (its OUT ASSIGN) or, with USB OUT set (track.directOut), on the external
// interface's channels 1–8 — one or the other (the engine's direct outputs, which the app patches onto the interface).
//
//   tall (h ≥ 56, a rail item)   OUTPUT                ˅      the caption, the chevron
//                                [USB] USB 3-4                the side's tag (INT / USB), the destination
// USB OUT the running interface cannot play (none running, or fewer channels): the warn colour with ⚠ — the track
// then plays on its OUT ASSIGN. Disabled = 45 %; focused = the focus ring (the rotary's rail focus).
#pragma once

#include "gui/core/Widget.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"

#include <cstdio>
#include <string_view>

namespace gui::popups
{
// track.directOut (model::DirectOut): 0 OFF, 1 USB 1-2 … 4 USB 7-8, 5 USB 1 … 12 USB 8.
inline constexpr int kUsbOutputOff = 0, kUsbOutputMax = 12;

// The interface channels a USB OUT value uses (1-based); false for OFF.
inline bool usbOutputChannels(int usb, int& first, int& last) noexcept
{
    if (usb >= 1 && usb <= 4)
    {
        first = 2 * usb - 1;
        last = first + 1;
        return true;
    }
    if (usb >= 5 && usb <= kUsbOutputMax)
    {
        first = last = usb - 4;
        return true;
    }
    return false;
}
// "USB 3-4" / "USB 5" ("" for OFF).
inline std::string_view usbOutputText(int usb, char* buf, std::size_t size) noexcept
{
    int first = 0, last = 0;
    if (! usbOutputChannels(usb, first, last))
        return {};
    const int n =
        first == last ? std::snprintf(buf, size, "USB %d", first) : std::snprintf(buf, size, "USB %d-%d", first, last);
    return {buf, static_cast<std::size_t>(n < 0 ? 0 : n)};
}
// The strip badge's short form: "USB3-4" / "USB5" ("" for OFF).
inline std::string_view usbOutputShort(int usb, char* buf, std::size_t size) noexcept
{
    int first = 0, last = 0;
    if (! usbOutputChannels(usb, first, last))
        return {};
    const int n =
        first == last ? std::snprintf(buf, size, "USB%d", first) : std::snprintf(buf, size, "USB%d-%d", first, last);
    return {buf, static_cast<std::size_t>(n < 0 ? 0 : n)};
}
inline int usbOutputCount(const InputSourcesView* view) noexcept
{
    return view != nullptr && view->state == InputSourcesView::State::Running ? view->usbOutputs : 0;
}

// The running interface plays these channels (else the track plays on its OUT ASSIGN).
inline bool usbOutputPresent(const InputSourcesView* v, int usb) noexcept
{
    int first = 0, last = 0;
    return usbOutputChannels(usb, first, last) && last <= usbOutputCount(v);
}

struct OutputButtonModel
{
    std::string_view internal = "--"; // the OUT ASSIGN label ("OUT3-4", "5", "--")
    int usb = kUsbOutputOff;          // track.directOut
    bool present = true;              // usbOutputPresent (USB OUT only)
    bool enabled = true;
    bool focused = false;
};

inline void drawOutputButton(DrawList& dl, const UiContext& ctx, const RectF& r, const OutputButtonModel& m)
{
    namespace tk = ::gui::tokens;
    const auto& p = ctx.palette;
    const auto measure = [&](TextStyleId s, std::string_view t)
    { return ctx.measure ? ctx.measure(s, t) : 8.0f * static_cast<float>(t.size()); };
    const auto dim = [&](std::uint32_t c) { return m.enabled ? c : theme::withOpacity(c, 0.45f); };
    char value[24];
    const bool usb = m.usb != kUsbOutputOff;
    const std::string_view text = usb ? usbOutputText(m.usb, value, sizeof value) : m.internal;
    const bool warn = usb && ! m.present;
    const std::string_view tag = usb ? "USB" : "INT";
    const float tagW = measure(TextStyleId::Caption, tag) + 12;

    dl.fill(r, p.surface2, tk::radiusS);
    dl.stroke(r, warn ? p.warn : p.borderStrong, 1, tk::radiusS);
    const float x0 = r.x + 12;
    const bool tall = r.h >= 56;
    const float cy = tall ? r.y + r.h - 24 : r.y + r.h / 2;
    if (tall)
    {
        dl.text(x0, r.y + 20, Align::Left, TextStyleId::Caption, dim(p.text2), "OUTPUT");
        glyph::draw(dl, glyph::Kind::ChevronDown, r.right() - 26, r.y + 12, tk::sizeIconS, dim(p.text2));
    }
    float x = x0;
    dl.fill({x, cy - 8, tagW, 16}, usb ? p.accentWeak : p.surface3, tk::radiusXs);
    dl.text(x + tagW / 2, cy, Align::Centre, TextStyleId::Caption, dim(usb ? p.accent : p.text2), tag);
    x += tagW + 8;
    if (warn)
    {
        glyph::draw(dl, glyph::Kind::Caution, x, cy - 8, tk::sizeIconS, dim(p.warn));
        x += 22;
    }
    dl.text(x, cy, Align::Left, TextStyleId::BodyStrong, dim(warn ? p.warn : p.text1), text);
    if (! tall)
        glyph::draw(dl, glyph::Kind::ChevronDown, r.right() - 24, cy - 8, tk::sizeIconS, dim(p.text2));
    if (m.focused)
        draw::focusRing(dl, p, r, tk::radiusS);
}
} // namespace gui::popups
