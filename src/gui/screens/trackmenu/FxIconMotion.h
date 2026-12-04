// ANIMATED FX ICONS (UTILITY › DISPLAY, ON by default): the TRACK MENU's FX cards move their effect's icon while the
// track plays or within half a second of it sounding, at the effect's own rate and depth; a bypassed effect's icon
// stays still and dimmed. Ported from tristantinus's SP-16 APP (its animated FX tiles, his own idea) as hdslaveOS's
// own motions on hdslaveOS's own drawings (gui/widgets/EffectIcon.h IconMotion): modulation effects sweep a light
// across, TREMOLO swells, AUTO PAN swings its source, delays light their repeats in turn, reverbs send rings out,
// dynamics squash or push with the track's level, curves glow with it, distortion jitters, a transient flashes.
//
// The rate and depth come from the effect page's own visual adapter (effects/visuals/VisualModel.h), so a knob turn,
// SYNC or the tempo changes the icon as it changes the page's curve. The TRACK MENU (TrackMenuScreen.cpp) steps the
// poses every 50 ms (≤ 20 a second; the frame diff redraws only the icon) and accumulates each slot's phase.
#pragma once

#include "gui/screens/effects/visuals/VisualModel.h"
#include "gui/widgets/EffectIcon.h"

#include <string_view>

namespace gui::screens
{
// What drives an icon's motion.
struct FxIconDrive
{
    float hz = 1;          // the effect's rate (LFO, echo repeats, rings), clamped to 0.05–4; 1 for effects without one
    float depth = 1;       // its depth 0–1 (LFO depth, feedback, tail, compression, duck depth)
    float threshold = 1;   // dynamics: where the level starts to squash (0–1 of the level)
    float releaseMs = 300; // the ducker's recovery
    float level = 0;       // the track's level 0–1 (−60 … 0 dBFS)
    double sinceHitMs = 1e9; // since the track's last hit (the ducker: its SOURCE track's)
};

// The rate and depth of an effect from its visual kind's model (the FX page's units) at `bpm`.
FxIconDrive fxIconDrive(std::string_view visual, const fxvis::VisualModel&, double bpm) noexcept;
// The pose of `icon` (an EffectIcon id) at `phase` (cycles of the drive's rate, accumulated by the caller).
IconMotion fxIconMotion(std::string_view icon, const FxIconDrive&, double phase, double nowMs) noexcept;
} // namespace gui::screens
