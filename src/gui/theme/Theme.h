// The active theme: generated token constants (tools/gen/gen_theme.py <- resources/design/tokens.json and the app's
// palettes in resources/design/app-tokens.json) plus the THEME choice and the motion helpers. Components reference
// token names only (UID-050, UID-230); no colour, size or duration is written in a component. DARK is the spec's palette
// (UID-051, UID-017); LIGHT, DRIFTOS, SP-16 CLASSIC and NOIR use the app's palettes. The choice reaches every widget through
// UiContext::palette, whose flags select the face, typography and artwork for each skin. Ported from
// v1 ui/theme/Theme.h.
#pragma once

#include "base/Limits.h"
#include "base/TrackPalette.h"
#include "gui/ThemeTokens.h"
#include "gui/render/DrawList.h"
#include "gui/theme/Skin.h"

#include <algorithm>
#include <cstdint>

namespace gui::theme
{
namespace tk = ::gui::tokens;

inline const tk::Palette& palette(bool dark = true) noexcept
{
    return dark ? tk::dark : tk::lightContrast;
}

inline const tk::Palette& palette(Skin skin) noexcept
{
    switch (skin)
    {
    case Skin::Light:
        return tk::lightContrast;
    case Skin::DriftOS:
        return tk::driftos;
    case Skin::Classic:
        return tk::classic;
    case Skin::Noir:
        return tk::noir;
    default:
        return tk::dark;
    }
}

// LIGHT uses dark lettering on pastel track plates, and white on their dark (empty) variants.
inline std::uint32_t trackLabelInk(const tk::Palette& p, bool dim = false) noexcept
{
    return (dim != p.outlined) ? p.text1 : p.onAccent;
}

inline const tk::TextStyle& textStyle(TextStyleId id) noexcept
{
    static constexpr const tk::TextStyle* styles[] = {&tk::caption,    &tk::label,  &tk::body,
                                                      &tk::bodyStrong, &tk::title,  &tk::valueS,
                                                      &tk::value,      &tk::valueL, &tk::display};
    return *styles[static_cast<int>(baseTextStyle(id))];
}

// Track palette (UID-056): base colour, or the dim variant for "has content but inactive" / empty chips.
inline std::uint32_t trackColour(int track1Based, bool dim = false) noexcept
{
    const int i = track1Based - 1;
    const auto& t = tk::track[i >= 0 && i < base::kTracks ? i : ((i % base::kTracks) + base::kTracks) % base::kTracks];
    return dim ? t.dim : t.base;
}

// The track colour as the palette draws it: token colours (above) in DARK and LIGHT, independent of geometry;
// in SP-16 CLASSIC saturated strips for the same sixteen pad assignments, DRIFTOS's own sixteen inks in its skin. In
// pad order, each dim variant at half brightness; the alpha follows the palette's (a faded screen).
//
// NOIR shows track numbers in silver and graphite. The stored pad assignments and physical LEDs keep their hues.
// The other skins keep PAD COLOR's order (RED, VERMILION, ORANGE … ROSE, Columns.cpp), which the pads' LEDs show too
// (surface/LampRules.h): colour n is the same named colour in every theme and on the LEDs, at one shared hue
// (base/TrackPalette.h kTrackHues, tokens.json color.track.n.hue), only its lightness and chroma differ. The tokens
// are within 3° of it (sRGB's gamut), DRIFTOS's pastel inks (OKLCH lightness 0.76–0.86, near 0.80, chroma up to 0.16
// where sRGB allows) within 0.5°, and CLASSIC's strips (generated, tools/gen/gen_track_palette.py) within 0.5°.
inline std::uint32_t trackColour(const tk::Palette& p, int track1Based, bool dim = false) noexcept
{
    if (p.noir)
        return dim ? p.border : p.text2;
    if (! p.customTrackColours)
        return trackColour(track1Based, dim);
    static constexpr std::uint32_t driftosColours[] = {0xff8b7f, 0xff8d65, 0xff9440, 0xfea92f, 0xedb417, 0xd6bf1f,
                                                       0xa6cf51, 0x66da85, 0x04e1b1, 0x03edf7, 0x62b9fe, 0x96acff,
                                                       0xb89eff, 0xeb9afd, 0xfe8acf, 0xff869c};
    const auto i = static_cast<std::size_t>((track1Based - 1) & (base::kTracks - 1));
    const auto c = p.driftos ? driftosColours[i] : base::kClassicTrackColours[i];
    return (p.bg & 0xff000000u) | (dim ? ((c >> 1) & 0x007f7f7fu) : c);
}

// A track's marker beside other content (chips, frames, a ducker's source): the skin ink in DRIFTOS and NOIR, the token
// colour in every other skin (SP-16 Classic too: only its strips are saturated).
inline std::uint32_t trackIndicator(const tk::Palette& p, int track1Based, bool dim = false) noexcept
{
    return p.driftos || p.noir ? trackColour(p, track1Based, dim) : trackColour(track1Based, dim);
}

// The panel's RGB LEDs (requested: "different colors for each pad"): the 16 pastel track colours wash out to
// near-white on the LEDs, so a lamp in track colour n (base or dim) shows LED colour n instead: the same hue as every
// theme's colour n, fully saturated (base/TrackPalette.h, made from SP-16 CLASSIC's strip as light). Any other colour
// passes unchanged.
inline constexpr const auto& kLedColours = base::kTrackLedColours;
inline std::uint32_t ledColour(std::uint32_t rgb) noexcept
{
    rgb &= 0x00FFFFFFu;
    for (int k = 0; k < base::kTracks; ++k)
        if (rgb == (tk::track[k].base & 0x00FFFFFFu) || rgb == (tk::track[k].dim & 0x00FFFFFFu))
            return kLedColours[k];
    return rgb;
}

// Scene n defaults to track colour n (tokens.json color.scene, UID-057).
inline std::uint32_t sceneColour(int scene1Based) noexcept
{
    return trackColour(scene1Based);
}

// Colour with its alpha multiplied by `opacity` (0..1).
inline std::uint32_t withOpacity(std::uint32_t argb, float opacity) noexcept
{
    const auto a = static_cast<std::uint32_t>(static_cast<float>(argb >> 24) * std::clamp(opacity, 0.0f, 1.0f) + 0.5f);
    return (a << 24) | (argb & 0x00FFFFFFu);
}

// Straight mix of two opaque colours: a*(1-f) + b*f.
inline std::uint32_t mix(std::uint32_t a, std::uint32_t b, float f) noexcept
{
    auto ch = [&](int shift)
    {
        const float x = static_cast<float>((a >> shift) & 255u), y = static_cast<float>((b >> shift) & 255u);
        return static_cast<std::uint32_t>(x + (y - x) * f + 0.5f) << shift;
    };
    return 0xFF000000u | ch(16) | ch(8) | ch(0);
}

// A step with p-locks (requested: "slightly different colour, to see that it is modified"): the track colour
// lightened 45 % towards white — on the screen's step grid and the step keys (where it is no longer an exact track
// colour, so the LEDs show this pastel tint instead of the saturated ledColour of a plain step).
inline std::uint32_t lockedTint(std::uint32_t rgb) noexcept
{
    return mix(rgb, 0xFFFFFFFFu, 0.45f) & 0x00FFFFFFu;
}

// The palette with every colour's alpha multiplied by `opacity`: popups and screens fade in and out by building with a
// faded copy (the DrawList has no layer opacity). Cheap: 21 words.
inline tk::Palette faded(const tk::Palette& p, float opacity) noexcept
{
    tk::Palette out = p;
    for (auto* c :
         {&out.bg,    &out.surface1, &out.surface2, &out.surface3, &out.overlay,    &out.border,   &out.borderStrong,
          &out.text1, &out.text2,    &out.text3,    &out.accent,   &out.accentWeak, &out.onAccent, &out.mod,
          &out.play,  &out.rec,      &out.warn,     &out.playhead, &out.meterLow,   &out.meterMid, &out.meterHigh})
        *c = withOpacity(*c, opacity);
    return out;
}

// The tokens' standard curve cubic-bezier(x1, y1, x2, y2) (tokens.json motion.*.easing) evaluated at t in 0..1.
inline float ease(float t) noexcept
{
    if (t <= 0.0f)
        return 0.0f;
    if (t >= 1.0f)
        return 1.0f;
    const float x1 = tk::motionEase[0], y1 = tk::motionEase[1], x2 = tk::motionEase[2], y2 = tk::motionEase[3];
    auto bez = [](float a, float b, float u)
    { return 3 * a * u * (1 - u) * (1 - u) + 3 * b * u * u * (1 - u) + u * u * u; };
    float lo = 0, hi = 1, u = t; // x(u) is monotonic: bisection, 16 steps is below 1e-4
    for (int i = 0; i < 16; ++i) // lint-ok: bisection steps
    {
        u = 0.5f * (lo + hi);
        (bez(x1, x2, u) < t ? lo : hi) = u;
    }
    return bez(y1, y2, u);
}

// Progress 0..1 of an animation of `durationMs` that started at `startMs` (1 when the duration is 0: reduce motion,
// UID-066, or an interrupted animation, UID-065).
inline float progress(double nowMs, double startMs, double durationMs) noexcept
{
    if (durationMs <= 0)
        return 1.0f;
    return static_cast<float>(std::clamp((nowMs - startMs) / durationMs, 0.0, 1.0));
}

// 50 % duty blink of the given period (motion.blink-slow / blink-fast): true in the "on" half.
inline bool blinkOn(double nowMs, int periodMs) noexcept
{
    if (periodMs <= 0)
        return true;
    const auto phase = static_cast<long long>(nowMs < 0 ? 0 : nowMs) % periodMs;
    return phase < periodMs / 2;
}
} // namespace gui::theme
