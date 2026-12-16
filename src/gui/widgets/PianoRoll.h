// PianoRoll (ported from opensp's v0.5 roll, src/gui/widgets/PianoRoll, AGPL-3.0-only): the SEQUENCE screen's
// piano roll of a note track — the whole pattern always in view, zoom and pan on the pitch axis only.
//
//   panel (the host sets it; the SEQUENCE roll body uses {16, 152, 1248, 300}): ruler + keys + grid + velocity lane
//   (rulerH = 22, laneH = 40, keys 64 wide); the whole pattern always in view.
//
// Interaction (implemented by the SEQUENCE body; the widget exposes the geometry):
//   drag in the note field        pan the pitches (topNote += dy / rowH)
//   drag on the keys' strip       zoom the pitches about the finger ("press and up/down regulates")
//   tap in the note field         select the tapped note (empty tap: add the step's note at that pitch)
//   tap on the keys' strip        refit the pitch view to the notes
//   double-tap a note             remove it
// No time zoom: the playhead (playFraction) always stays on screen.
//
// DriftOS notes are step-anchored (engine/midi_rt/MidiOutGen.cpp pitchesOf): each note sounds on one step's trigger,
// so a note's identity is its (step, slot), stable across re-sorts.
#pragma once

#include "gui/core/Widget.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>

namespace gui
{
// One sounding note of the view (the app gathers them from the pattern's steps; ticks, 120 = one step).
struct RollNote
{
    std::uint8_t note = 60;      // 0–127
    std::uint8_t velocity = 100; // 1–127
    int start = 0;               // ticks from the pattern's start
    int length = 120;            // ticks, ≥ 1
    int step = 0;                // the 0-based pattern step it sounds on
    int slot = 0;                // the chord slot 0–3 (0 = the root)
};

struct PianoRollModel
{
    int lengthSteps = 16;               // the pattern's length in steps (the roll spans it)
    std::span<const RollNote> notes {}; // sounding in the view (all of the pattern; the roll spans it all)
    std::uint32_t colour = 0;           // the track colour
    bool muted = false;                 // notes at 40 %
    float playFraction = -1;            // 0–1 across the view while playing; negative = none
    // The pitch view (the body owns it across frames): the pitch at the grid's top edge and a row's height. The
    // defaults are the view of a roll with nothing to fit (no notes yet).
    static constexpr float kDefaultTop = 76.0f, kDefaultRowH = 11.0f;
    float topNote = kDefaultTop; // the pitch of the grid's top edge (B4-ish at the default zoom)
    float rowH = kDefaultRowH;   // a row's height in lpx (the default view: 22 rows)
    float fitRowH = 8.0f;        // the fitted height (the host computes it from the notes' range)
    int selected = -1;           // index into notes, −1 = none (the selection ring + the bottom row)
    // The panel on the canvas (the host sets it before drawing).
    RectF panel {16, 152, 1248, 300};
    static constexpr float kRulerH = 22, kGap = 4, kLaneH = 40, kKeyW = 64;
    static constexpr float kMaxRowH = 28.0f; // the zoom-in limit: one semitone = 28 lpx
    RectF inner() const noexcept { return {panel.x + 16, panel.y + 6, panel.w - 32, panel.h - 12}; }
    RectF gridRect() const noexcept
    {
        const auto in = inner();
        return {in.x + kKeyW, in.y + kRulerH + kGap, in.w - kKeyW, in.h - kRulerH - kLaneH - 2 * kGap};
    }
    RectF laneRect() const noexcept
    {
        const auto g = gridRect();
        return {g.x, g.y + g.h + kGap, g.w, kLaneH};
    }
    RectF keysRect() const noexcept { return {inner().x, gridRect().y, kKeyW, gridRect().h}; }
    float noteY(float note) const noexcept { return gridRect().y + (topNote - note) * rowH; }
    float xOfTick(int tick) const noexcept
    {
        const auto g = gridRect();
        const float span = static_cast<float>(std::max(1, lengthSteps)) * 120.0f;
        return g.x + g.w * static_cast<float>(tick) / span;
    }
    int tickAt(float x) const noexcept
    {
        const auto g = gridRect();
        if (x < g.x)
            return 0;
        const float span = static_cast<float>(std::max(1, lengthSteps)) * 120.0f;
        return static_cast<int>((x - g.x) / g.w * span);
    }
    // The pitch under a grid point, −1 outside. Rows hang below their pitch line (the bars, the keys' strip and
    // the shading all draw that way), so the band [noteY(p), noteY(p) + rowH) reads as p. (Differs from opensp's
    // noteAt, which reads the band above the line: a tap on a bar hit the row a semitone above it.)
    int noteAt(float x, float y) const noexcept
    {
        const auto g = gridRect();
        if (x < g.x || y < g.y || y >= g.y + g.h)
            return -1;
        return static_cast<int>(std::floor(topNote - (y - g.y) / rowH - 1e-6f)) + 1;
    }
    // The note of the view under a point (the tap's selection; the topmost of overlapping bars), −1 = none.
    int pick(float x, float y) const noexcept;
    // The notes sharing the picked note's pitch row (chords).
    void rowOf(int index, int* first, int* count) const noexcept;
};

class PianoRoll final : public Widget
{
public:
    explicit PianoRoll(const PianoRollModel* model = nullptr) noexcept : model_(model) {}
    RectF bounds() const noexcept override { return model_ != nullptr ? model_->panel : RectF {16, 152, 1248, 300}; }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (model_ != nullptr)
            draw(dl, ctx, *model_);
    }
    static void draw(DrawList&, const UiContext&, const PianoRollModel&);

private:
    const PianoRollModel* model_;
};
} // namespace gui
