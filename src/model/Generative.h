// Clocked Euclidean rhythm for one track (SEQUENCE's GENERATE mode). The pattern is a Euclidean cell — hits spread
// across a span, then turned — and one of four related parts of that cell. A second clock, divided from the same
// transport, samples a chaos value (stepped, slewed, or kicked) that moves the hit count, the rotation and the
// velocity. Saved with the track. Defaults leave GENERATE off, so a project plays its steps as before.
#pragma once

#include "model/Unknown.h"

#include <cstdint>

namespace model
{
enum class GenPart : std::uint8_t
{
    Body,  // the cell itself
    Echo,  // the same cell, half a cycle later
    Ghost, // the rests of the body
    Half   // half the hits, same downbeat
};
enum class GenRoute : std::uint8_t
{
    Play, // the cell is the rhythm; a programmed step dresses the hit that lands on it
    Gate, // a programmed step plays only when the cell also hits it
    Add   // programmed steps always play; the cell fills the empty ones
};

struct GenerativeSettings
{
    bool enabled = false;
    int hits = 4;   // pulses in the cell, 0–32
    int length = 16; // steps in the cell, 1–32; 0 = the track's loop (or the pattern)
    int rotate = 0; // 0–31, steps the cell is turned
    GenPart part = GenPart::Body;
    int woggle = 40;  // 0–100, how far the chaos moves hits and rotation
    int rate = 3;     // 0–5: 1/16, 1/8, 1/4, 1 bar, 2 bars, 4 bars
    int smooth = 35;  // 0–100, slew between chaos samples (0 = a hard step)
    int disturb = 30; // 0–100, mix toward a second random kick
    int burst = 0;    // 0–100, retriggers on hits the generator itself adds
    GenRoute route = GenRoute::Play;
    int seed = 0; // 0 = one chaos stream shared by every track; 1–16 = a private stream
    Unknown unknown {};
    friend bool operator==(const GenerativeSettings&, const GenerativeSettings&) = default;
};
} // namespace model
