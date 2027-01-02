// ModuleCard (07-ui-design/screens/track-menu.md "Module slots"; 05-extensibility.md §3; UI-220…225, UID-650…666):
// one card of the TRACK MENU chain, 168 lpx tall at y 268, the row spanning x 32…1248 under the header's actions —
// seven 160 lpx cards 16 apart (compact, every chain today) or six 186 lpx cards 20 apart — with a title (`label`,
// centred at y + 22), a thumbnail filling the card under it (thumb(): 8 lpx inside its sides, from y + 42 to 10 lpx
// above its foot, the line TRACK MENU's device chain puts its devices on) and the states rest / focused (accent ring +
// corner triangle) / disabled
// (surface-1, text-3) / empty (a key's outline in border, nothing filled) / locked (8 lpx mod corner badge, UID-658) / bypassed
// (thumbnail at 40 % + BYPASS badge). Thumbnails: WaveformThumb (min/max columns), EnvelopeThumb (AHR), EffectIcon
// (⊘ for NONE), LfoThumb (two cycles), KeyboardThumb, MidiPortThumb, InstrumentThumb (the plug symbol in the track's
// colour; text-3 with no plug-in). Connectors: 2 lpx border-strong across the gap,
// level with the thumbnails' middle.
#pragma once

#include "gui/widgets/EnvelopeEditor.h"
#include "gui/widgets/WaveformEditor.h"
#include "gui/core/Widget.h"
#include "gui/core/Feeds.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace gui
{
struct IconMotion; // gui/widgets/EffectIcon.h

struct ModuleCardModel
{
    enum class State : std::uint8_t
    {
        Rest,
        Focused,
        Disabled,
        Empty
    };
    enum class Thumb : std::uint8_t
    {
        None,
        Wave,
        Envelope,
        Effect,
        Lfo,
        Keys,
        Port,
        Mixer,
        Instrument
    };
    int slot = 0;
    bool compact = false;
    std::string_view title{};
    // title[nameAt…] is a name ("FX1 : <effect>", "PLUGIN : <plug-in>"); 0 = none. When the title is wider than the
    // card, the part before it stays put and the name is shortened or scrolls in the room left, as a sample name does.
    std::size_t nameAt = 0;
    Thumb thumb = Thumb::None;
    std::string_view effect{}; // Thumb::Effect: the slot's effect id ("" / "none" = the ⊘ NONE glyph)
    const IconMotion* motion = nullptr; // Thumb::Effect: the icon's pose (ANIMATED FX ICONS); null = still
    bool vacant = false;                // Thumb::Instrument: no plug-in loaded (the plug symbol in text-3)
    State state = State::Rest;
    bool locked = false, bypassed = false, bypassable = false; // bypassable: BYPASS mode's warn outline
    std::uint32_t colour = 0;
    const WaveOverview* wave = nullptr; // Wave: START…END of the sample
    double waveFrom = 0, waveTo = 0;
    float playhead = -1;      // Wave: 0–1 of the thumbnail, < 0 none
    EnvelopeModel envelope{}; // Envelope
    std::array<int, 2> meterHalfDb {-120, -120}; // L/R in half dB, from -60 dBFS
    bool midiMixer = false;
    MidiMeter activity {};
    int port = 0;             // Port: CC page number
    // Where the card is drawn when not at its slot (w > 0): EXTERNAL MIDI puts CC1–CC4 in a row or in
    // 2 × 2 tiles beside the audio return's DEVICE CHAIN. A DECK track's MIXER and LFO stand in a slim row. A card shorter than kH is a
    // tile: its title at y + 16 and a smaller thumbnail, in which MIXER's meters lie on their side.
    RectF at {};
};

class ModuleCard
{
public:
    static constexpr float kY = 268, kW = 186, kH = 168;
    // A card's inner panel: kInset inside its sides, kThumbY under its top, kThumbH tall (10 lpx above its foot, room
    // for the device chain's scroll bar under its devices).
    static constexpr float kInset = 8, kThumbY = 42, kThumbH = kH - kThumbY - 10;
    static constexpr float gap(bool compact) noexcept { return compact ? 16 : 20; }
    static constexpr RectF rect(int slot, bool compact = false) noexcept
    {
        const float w = compact ? 160 : kW;
        return {32 + (w + gap(compact)) * static_cast<float>(slot), kY, w, kH};
    }
    static constexpr RectF thumb(RectF card) noexcept
    {
        if (card.h < kH) // a tile (ModuleCardModel::at)
            return {card.x + kInset, card.y + kTileThumbY, card.w - 2 * kInset, card.h - kTileThumbY - kInset};
        return {card.x + kInset, card.y + kThumbY, card.w - 2 * kInset, kThumbH};
    }
    static constexpr float kTileThumbY = 28;
    static void draw(DrawList&, const UiContext&, const ModuleCardModel&);
    // The card's title centred at y + 22; with `nameAt` (ModuleCardModel) a name too wide for it is shortened or
    // scrolls after its fixed caption.
    static void drawTitle(DrawList&, const UiContext&, RectF card, std::string_view title, std::size_t nameAt,
                          std::uint32_t ink);
    static void connector(DrawList&, const UiContext&, int slotLeft, bool compact = false);
    // 1 lpx dashed outline of `r`, dash 6 / gap 6 (SCENE MANAGER's markers).
    static void dashedRect(DrawList&, RectF r, std::uint32_t colour);
    // A solid outline just inside `r`, the weight of a key's own outline (draw::controlFace), with nothing filled:
    // BYPASS mode's warn outline and, through emptyPlace, the outline of an empty place.
    static void outline(DrawList&, const tokens::Palette&, RectF r, std::uint32_t colour, float radius);
    // An empty place where a device or a card can go: a key's outline with the panel showing through it, no fill and
    // no dashes (TRACK MENU's cards, SEQUENCE, MOTION and device chain; the Device Rack's rows). `strong`: the
    // border-strong ink of a device chain's places, beside devices outlined in their colour.
    static void emptyPlace(DrawList&, const UiContext&, RectF r, float radius, bool strong = false);
    // The same warning label on a bypassed panel and on a device in the chain.
    static void bypassBadge(DrawList&, const tokens::Palette&, RectF badge, bool compact);
    // A shortcut marker over a focus ring. Classic draws the corner as part of the ring itself.
    static void focusCorner(DrawList& dl, const tokens::Palette& p, RectF r)
    {
        if (! p.cloudPop && (! p.classic || p.driftos))
            cornerTriangle(dl, r, p.accent);
    }
    // The device cursor inside a chain also uses the triangle on its own.
    static void cornerTriangle(DrawList&, RectF r, std::uint32_t colour);
};
} // namespace gui
