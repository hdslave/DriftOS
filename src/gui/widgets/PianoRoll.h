// PianoRoll (ported from opensp's v0.5 roll, src/gui/widgets/PianoRoll, AGPL-3.0-only): the SEQUENCE screen's
// piano roll of a note track — the pattern or one bar, with pitch zoom and pan.
//
//   panel (the host sets it; the SEQUENCE roll body uses {16, 152, 1248, 300}): ruler + keys + grid + velocity lane
//   (rulerH = 22, laneH = 40, keys 64 wide).
//
// Interaction (implemented by the SEQUENCE body; the widget exposes the geometry):
//   drag in the note field        pan the pitches (topNote += dy / rowH)
//   drag on the keys' strip       zoom the pitches about the finger ("press and up/down regulates")
//   tap in the note field         select the tapped note (empty tap: add the step's note at that pitch)
//   tap on the keys' strip        refit the pitch view to the notes
//   double-tap a note             remove it
// The time window uses absolute pattern ticks, including the clipped tails of earlier notes.
//
// DriftOS notes are step-anchored (engine/midi_rt/MidiOutGen.cpp pitchesOf): each note sounds on one step's trigger,
// so a note's identity is its (step, slot), stable across re-sorts. Each can start later than its step's others; the
// notes come by step, each step's by their start.
#pragma once

#include "gui/core/Widget.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string_view>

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
    int slot = 0;                // the chord slot 0–7 (0 = the root)
    bool sharesStem(const RollNote& o) const noexcept { return step == o.step && start == o.start; }
};

// A key or pad being recorded that is still held: its note draws this length, not the stored gate.
struct RollHold
{
    int step = 0;   // the 0-based pattern step
    int length = 0; // ticks held so far
    int pitch = -1; // its note; −1 = the step's every note (a pad that played the track's chord)
};

struct PianoRollModel
{
    int firstStep = 0, lengthSteps = 16; // visible range within the pattern (zero-based)
    int editBar = 0;                    // the bar under the step keys (zero-based)
    std::span<const RollNote> notes {}; // entire pattern, including notes crossing the window edges
    std::uint32_t colour = 0;           // the track colour
    bool muted = false;                 // notes at 40 %
    float playFraction = -1;            // 0–1 across the view while playing; negative = none
    // The pitch view (the body owns it across frames): the pitch at the grid's top edge and a row's height. The
    // defaults are the view of a roll with nothing to fit (no notes yet).
    static constexpr float kDefaultTop = 71.0f, kDefaultRowH = 14.0f;
    static constexpr int kMinHoldTicks = 30; // a note being held is drawn a quarter step long at least
    std::span<const RollHold> held {};       // the notes being recorded now
    float topNote = kDefaultTop; // the pitch of the grid's top edge
    float rowH = kDefaultRowH;   // a row's height in lpx
    float fitRowH = 8.0f;        // the fitted height (the host computes it from the notes' range)
    int selected = -1;           // index into notes, −1 = none (the selection ring + the bottom row)
    bool wholeChord = false;     // … and every note of its step with it
    bool isSelected(const RollNote& n) const noexcept
    {
        if (selected < 0 || selected >= static_cast<int>(notes.size()))
            return false;
        const auto& s = notes[static_cast<std::size_t>(selected)];
        return n.step == s.step && (wholeChord || n.slot == s.slot);
    }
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
        return g.x + g.w * static_cast<float>(tick - firstStep * 120) / span;
    }
    // A step's velocity stem in the lane, drawn where its notes start; the lane shows the starts inside the view.
    bool stemShown(const RollNote& n) const noexcept
    {
        return n.start >= firstStep * 120 && n.start < (firstStep + lengthSteps) * 120;
    }
    RectF stemColumn(const RollNote& n) const noexcept
    {
        const auto lane = laneRect();
        const float w = std::min(8.0f, lane.w / static_cast<float>(std::max(1, lengthSteps)) * 0.5f);
        return {std::min(xOfTick(n.start), lane.right() - w), lane.y, w, lane.h};
    }
    int tickAt(float x) const noexcept
    {
        const auto g = gridRect();
        const float span = static_cast<float>(std::max(1, lengthSteps)) * 120.0f;
        return firstStep * 120 + static_cast<int>(std::clamp((x - g.x) / g.w, 0.0f, 1.0f) * span);
    }
    // The pitch under a grid point, −1 outside. Rows hang below their pitch line (the bars, the keys' strip and
    // the shading all draw that way), so the band [noteY(p), noteY(p) + rowH) reads as p. (Differs from opensp's
    // noteAt, which reads the band above the line: a tap on a bar hit the row a semitone above it.)
    int noteAt(float x, float y) const noexcept
    {
        const auto g = gridRect();
        if (x < g.x || x >= g.right() || y < g.y || y >= g.y + g.h)
            return -1;
        return static_cast<int>(std::ceil(topNote - (y - g.y) / rowH));
    }
    // The note of the view under a point (the tap's selection; the topmost of overlapping bars), −1 = none.
    int pick(float x, float y) const noexcept;
    // The note's drawn length: its stored gate, or the hold so far on a step being recorded.
    int displayLength(const RollNote& n) const noexcept;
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
    // The roll covers MIDI 0–127, including chord pitches above the root parameter's maximum.
    static std::string_view noteName(int note) noexcept;
    static void draw(DrawList&, const UiContext&, const PianoRollModel&);

private:
    const PianoRollModel* model_;
};
} // namespace gui
