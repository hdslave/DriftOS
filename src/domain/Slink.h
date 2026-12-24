// EXPORT TO PIANO ROLL: the line Slink's own sequencer plays (a port of the TB-3PO random acid sequencer), written into
// a PLUGIN track's steps so that Slink in Mode: Notes plays it again (from mtslp's DriftOS fork; the notes are worked
// out here from what Slink sounds, on this sequencer's step model).
//
//   Clock    the clock after a reset plays step 2, as the original applet does. Slink's bar resets count from the top
//            of the pattern. Its swing moves every odd clock; the project's SWING is taken out again, so the line keeps
//            Slink's own timing.
//   Gate     a step sounds when its gate is on or the step before slides into it, for Gate's share of its clock.
//   Slide    a sliding step holds until the next note has begun, which Slink then glides to without a new attack.
//            Slink's TB-3PO slide moves down only: a step reached by an upward slide stays on the note before. A slide
//            that ends on the note already sounding makes that note longer.
//            A slide out of a silent step starts at that step's pitch: a very short note there, right before.
//   Accent   velocity 127, the others below Slink's Accent From.
//   Fit      each note takes the step nearest to it, with an OFF SET. Where notes come faster than the track's steps a
//            step holds several, each with its own start. Two of the same pitch need a step each: with none left the
//            export says so and changes nothing.
// Message thread only.
#pragma once

#include <array>
#include <string_view>

namespace model
{
struct Pattern;
struct Track;
} // namespace model

namespace domain::slink
{
inline constexpr int kMaxSteps = 32, kDivisions = 10;

struct Step
{
    int pitch = 0; // the MIDI key that plays it in Mode: Notes
    bool gate = false, accent = false, slide = false;
};
struct Score
{
    std::array<Step, kMaxSteps> steps {};
    int count = 16;
    int division = 5;     // Clock Div: 1/2, 1/4, 1/4T, 1/8, 1/8T, 1/16 …
    int resetBars = 0;    // 0 = the line runs on
    double gate = 0.5;    // a share of the clock
    double swing = 0.5;   // the odd clock's place in its pair
    bool upSlidesHold = false; // Slide: TB-3PO
    int accentFrom = 100; // the velocity Mode: Notes accents from
};
struct Options
{
    bool merge = false; // keep the steps already used
    bool once = false;  // one pass of the line, else it fills the track's loop
    bool accents = true, slides = true, swing = true;
};
struct Report
{
    std::string_view error {}; // not empty: nothing usable was written
    int written = 0, replaced = 0, skipped = 0;
    bool cut = false; // the line does not come out even with the loop, so it starts again earlier than in Slink
};

int midiPitch(std::string_view name) noexcept; // "C#2" = 37 (C-1 = 0), −1 = not a key

// Writes the line over `track`'s loop of a copy of the pattern (`length`: the steps that play). ownTranspose: the
// plug-in adds the track's TRANSPOSE itself. Drop the copy when the report has an error.
Report print(model::Pattern&, const model::Track&, int track, int length, int projectSwing, bool ownTranspose,
             const Score&, const Options&);
} // namespace domain::slink
