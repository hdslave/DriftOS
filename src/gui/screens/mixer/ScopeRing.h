// OSCILLOSCOPE's PHASE picture: an oscilloscope in X-Y, the first trace across and the second up, drawn by one beam
// that does not leave the screen. Two tones of one frequency make the figure their phase is read from: a line rising to
// the right in phase, a ring at 90°, a line falling to the right when they are opposite, ellipses between.
//
// The beam runs through the samples on the cubic curve between them, as bright a millimetre whether it is fast or slow,
// and glows for TRAIL (GlowPicture). Under it a square, its two axes, and the circle that a ring of both traces at
// AUTO's height covers. setup() allocates when the surface's scale changes; the rest does not.
#pragma once

#include "gui/screens/mixer/GlowPicture.h"
#include "gui/screens/mixer/ScopeView.h"

#include <cstdint>

namespace gui::screens
{
class ScopeRing
{
public:
    static constexpr float kSide = 416;     // canvas lpx
    static constexpr float kReach = 0.85f;  // AUTO: the peaks, of the way to the edge; the circle
    struct Inks
    {
        std::uint32_t face = 0, grid = 0, beam = 0;
        bool light = false; // a light panel
        bool operator== (const Inks&) const = default;
    };
    struct Peaks
    {
        float x = 0.0f, y = 0.0f;
    };

    void setup(const Inks& inks, float scale); // `scale`: surface pixels per lpx
    // The samples since the last call: the furthest either goes from zero (none: 0, and draw() has nothing to draw).
    Peaks take(const ScopeView& v) noexcept;
    // The beam through them at a gain an axis (linear, 1 = full scale at the edge), `seconds` after the last picture.
    void draw(const ScopeView& v, Peaks gain, float seconds, float trailSeconds) noexcept;
    void clear() noexcept { glow_.clear(); }
    bool fresh() const noexcept { return count_ > 0; }

    const Image& image() const noexcept { return glow_.image(); }
    bool glowing() const noexcept { return glow_.glowing(); }

private:
    static constexpr int kMostSamples = 4096; // after a stall: the newest
    static constexpr int kMostDots = 3500;    // a picture: of a fast signal its newest turns

    Inks inks_ {};
    float scale_ = 0.0f;
    GlowPicture glow_;
    std::uint64_t next_ = 0; // the first sample whose curve to the next has not been drawn
    int count_ = 0;          // … and how many there are, up to the last with two after it
};
} // namespace gui::screens
