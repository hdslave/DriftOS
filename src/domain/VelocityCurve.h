// Pad velocity curves (UTILITY › PAD CURVE `pads.velocityCurve`, PAD VELOCITY `pads.velocity`; v1
// ui/input/pads/VelocityCurve, spec PAD-002, UI-114): the reference's list HARD 3, HARD 2, HARD 1, LINEAR (default),
// SOFT 1, SOFT 2, SOFT 3, plus freesp16's FIXED (every hit at the fixed velocity).
//
// Shape (own-design, the same law as v1's io::PadCurve): x = raw / 127, HARD n = x^(1 + n/2), SOFT n = x^(1 / (1 + n/2)),
// rounded, at least 1 for a hit; LINEAR is the identity. PAD VELOCITY OFF plays every hit at full velocity (127), as
// the stock unit does. raw ≤ 0 is no hit (0). Pure; any thread.
#pragma once

#include <cstdint>

namespace domain
{
enum class VelocityCurve : std::uint8_t { Hard3, Hard2, Hard1, Linear, Soft1, Soft2, Soft3, Fixed };

struct PadFeel
{
    VelocityCurve curve = VelocityCurve::Linear;
    int fixed = 100;           // FIXED's velocity 1–127
    bool velocityOn = true;    // PAD VELOCITY: OFF = every hit at 127
};

int applyVelocityCurve(int raw, VelocityCurve curve, int fixed) noexcept;
int padVelocity(int raw, const PadFeel& feel) noexcept;

// The static stages of the aftertouch feel (UTILITY › PADS › AFTERTOUCH FEEL, model/AftertouchLaw.h), on the pad's
// pressure 0–127 as the surface reports it: THRESHOLD (the bottom `threshold` units are ignored, the rest spread
// over 0–127), SENSITIVITY (gain n / 8, clamped at 127), then CURVE (the velocity curves' law). A pressure that stays
// above 0 stays at least 1 (the pad is still pressed); 0 stays 0. The defaults are the identity. MIDI pressure from a
// keyboard is not shaped (the keyboard has its own feel). Pure; any thread.
struct PressureFeel
{
    int sensitivity = 8;                         // 1–16, 8 = as played
    VelocityCurve curve = VelocityCurve::Linear; // HARD 3 … SOFT 3 (FIXED is treated as LINEAR)
    int threshold = 0;                           // 0–64 pressure units, 0 = OFF
    friend bool operator== (const PressureFeel&, const PressureFeel&) = default;
};

int shapePressure(int raw, const PressureFeel& feel) noexcept;
} // namespace domain
