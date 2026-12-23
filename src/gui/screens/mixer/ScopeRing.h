// OSCILLOSCOPE's PHASE picture: an oscilloscope in X-Y, the first trace across and the second up, drawn by one beam
// that does not leave the screen. Two tones of one frequency make the figure their phase is read from: a line rising to
// the right in phase, a ring at 90°, a line falling to the right when they are opposite, ellipses between.
//
// PHASE draws over axes and a reference circle, XY for oscilloscope art on a bare panel. Between samples both follow
// the signal's own way, and a drawn figure's corners stay sharp (ScopeCurve). Both fade over TRAIL. Only setup()
// allocates, on a change of size.
//
// XY's light is the time the beam spends, as on a tube: a figure's lines are bright, a jump from one to the next is
// hardly there, and a point where the beam rests is a dot. How fast is still full light follows from the speed it has
// half of the time, so that a high tone's ring is as bright as a slow drawing.
#pragma once

#include "gui/screens/mixer/GlowPicture.h"
#include "gui/screens/mixer/ScopeCurve.h"
#include "gui/screens/mixer/ScopeView.h"

#include <cstdint>

namespace gui::screens
{
class ScopeRing
{
public:
    static constexpr float kSide = 416;     // canvas lpx
    static constexpr float kArtSide = 480;  // full panel height in XY
    static constexpr float kReach = 0.85f;  // AUTO: the peaks, of the way to the edge; the circle
    struct Inks
    {
        std::uint32_t face = 0, grid = 0, beam = 0;
        bool light = false; // a light panel
        bool xy = false;
        bool operator== (const Inks&) const = default;
    };
    struct Peaks
    {
        float x = 0.0f, y = 0.0f;
    };

    void setup(const Inks& inks, float scale); // `scale`: surface pixels per lpx
    // The samples since the last call: the furthest either goes from zero (none: 0, and draw() has nothing to draw).
    Peaks take(const ScopeView& v, float trailSeconds = 2.0f) noexcept;
    // The beam through them at a gain an axis (linear, 1 = full scale at the edge), `seconds` after the last picture.
    void draw(const ScopeView& v, Peaks gain, float seconds, float trailSeconds) noexcept;
    void clear() noexcept { glow_.clear(); next_ = 0; count_ = 0; full_ = 0.0f; dense_ = false; }
    void mirror(bool x, bool y) noexcept { glow_.mirror(x, y); }
    bool fresh() const noexcept { return count_ > 0; }

    const Image& image() const noexcept { return glow_.image(); }
    bool glowing() const noexcept { return glow_.glowing(); }

private:
    static constexpr int kMostSamples = 4096; // after a stall: the newest
    // Pixels of line in a picture, in its sides, and a few for each line: of a fast signal the newest. XY has room for
    // all of a figure, one that fills the panel at 12 kHz too: in a picture that takes more than kDenseSides the lines
    // keep less close to the way from the next one on, and there are half as many.
    static constexpr int kMostArtSides = 640, kDenseSides = 240, kMostSides = 30;
    static constexpr int kRepeat = 16; // steps of a figure that is there already: so many at a time

    void drawGrid(std::uint32_t face) noexcept;
    int follow(const ScopeView&, Peaks gain, const GlowPicture::Beam&) noexcept; // gives what it took of those pixels
    template <class Draw> int turn(int step, int first, ScopeCurve::Way&, Draw) noexcept;
    float lightAt(int corner) const noexcept;
    bool repeats(int step) const noexcept;
    void drawPhase(const ScopeView&, Peaks gain, float trailSeconds) noexcept;
    void drawXY(const ScopeView&, Peaks gain, float seconds) noexcept;
    float usual(const ScopeView&, Peaks gain) const noexcept; // how fast XY's beam is half of the time, squared
    void load(const ScopeView&, Peaks gain, int from, int steps) noexcept; // into curve_, after the first fresh one

    Inks inks_ {};
    float scale_ = 0.0f;
    GlowPicture glow_;
    ScopeCurve curve_;
    std::uint64_t next_ = 0; // the first sample whose way to the next has not been drawn
    int count_ = 0;          // … and how many there are, up to the last with enough after it
    float full_ = 0.0f;      // XY: how many pixels a step still have all of the light; 0: not known yet
    bool dense_ = false;     // XY: the last picture was
};
} // namespace gui::screens
