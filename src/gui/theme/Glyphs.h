// Line glyphs and icons of the Sixteen icon family (07-ui-design/components/visuals.md "Icons", UID-018: 2 lpx stroke,
// rounded, drawn on a 24 lpx grid), built from the DrawList's rounded rectangles: a diagonal stroke is a run of small
// squares one lpx apart (exact at every scale ≥ 0.5 because neighbours overlap), circles are fully rounded rects.
// Used for the glyphs the glyph atlas does not carry (✕ ✓ ⌄ ⌫ ⏎ ⇧ ← lock, info/caution/error) and for the frame icons
// (PROJECT, BACK, TRACKS, MIXER, ARRANGER, UTILITY), UTILITY's category tiles (PLAYBACK … DISPLAY) and the SP-16
// Classic header's note on a staff and gear. Coordinates are canvas lpx; colours are palette tokens.
#pragma once

#include "gui/render/DrawList.h"

#include <cstdint>

namespace gui::glyph
{
enum class Kind : std::uint8_t
{
    Close,       // ✕ (title bands)
    Check,       // ✓ (current value)
    ChevronDown, // ⌄ (OptionSelector)
    Backspace,   // ⌫
    Return,      // ⏎ / ↵
    Shift,       // ⇧
    ArrowLeft,   // ←
    ArrowRight,  // →
    Lock,        // padlock, 12 lpx (UID-166)
    Info,        // message glyphs (popups-and-feedback.md), 24 grid
    Caution,
    Error,
    Usb,
    Plug,
    Project, // context bar slot A icons (frame.md ContextItem)
    Back,
    Tracks, // menu button icons
    TrackSetting, // grid with a pencil while tracks can be swapped
    Mixer,
    Arranger,
    Utility,
    Play, // UTILITY category tiles (SettingsHub.cpp), 24 grid
    Sync,
    Midi,
    Pads,
    Speaker,
    Display,
    Score, // the Classic header's ARRANGER and UTILITY keys: a note on a staff (the staff runs past the grid), a gear
    Gear,
    History, // UNDO / REDO: a clock whose rim is an arrow back
    Edit, // pencil: an editable name (TRACK MENU's name row)
    XyPad, // XY FX (freesp16): a pad with its crosshair and the finger
    Dice   // a die face: GENERATE's HITS CAN CHANGE indicator
};

// A straight stroke of `width` lpx from (x1, y1) to (x2, y2) with round caps.
void line(DrawList&, float x1, float y1, float x2, float y2, float width, std::uint32_t argb);

// Draws `kind` with its 24-grid origin at (x, y), scaled so the grid is `size` lpx wide.
void draw(DrawList&, Kind kind, float x, float y, float size, std::uint32_t argb);
} // namespace gui::glyph
