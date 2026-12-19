// The touch layer of the wave screens (PLAYBACK, CHOP on a track, SAMPLING/EDIT, CHOP on a file): one set of gestures,
// so a line, the view and the overview answer the finger the same way on each of them.
//
//   WaveTouch      the waveform. A touch near a line takes hold of it after kHoldMs or kSlop of travel, so a tap (which
//                  drifts 5–30 panel pixels on the resistive glass) never moves one. Held by waiting, the line stays
//                  where it is until the finger has gone kSettle further, and follows from there; let go before
//                  that, the touch was a slow tap; held by travel, it follows the finger from the touch point.
//                  SHIFT (`fine`) moves it at an eighth of the finger's speed.
//                  Elsewhere a sideways drag pans a zoomed view, and where the screen allows it a downward drag lifts
//                  the slice off the waveform (CHOP's pad row). A lift without any of these is a tap at the touch
//                  point, a second one nearby within kDoubleMs a double tap.
//   OverviewTouch  the overview strip: drag the window to move the view, drag one of its ends to zoom, tap to go there.
//   WaveView       the part of the sample on screen, with the zoom and pan steps the gestures use.
//   zeroNear / zeroNext / onZero   ZERO SNAP over the samples behind a WaveOverview (base/ZeroCrossing.h). Without
//                  samples (an overview of levels only) they leave the frame alone.
//   drawLoupe      the frames around a held line, one lpx a frame, with the zero line: what the finger covers.
// Plain values in, plain values out: no host, no allocation.
#pragma once

#include "gui/widgets/WaveformEditor.h"

#include <cstdint>
#include <span>

namespace gui
{
struct WaveView
{
    double zoomX = 1, zoomY = 1, centre = 0.5;

    void apply(WaveformModel& m) const noexcept
    {
        m.zoomX = zoomX;
        m.zoomY = zoomY;
        m.zoomCentre = centre;
    }
    static double maxZoom(std::int64_t frames, float plotW) noexcept; // one frame a lpx
    // The rotary and the zoom keys: in or out by `factor`, with `frame` in the middle of the screen; a negative `frame`
    // (no marker chosen) keeps what is in the middle now.
    void zoomOn(double factor, std::int64_t frame, std::int64_t frames, float plotW) noexcept;
    // Zooms by `factor` with `frame` staying where it is on the screen.
    void zoomAbout(double factor, double frame, std::int64_t frames, float plotW) noexcept;
    void show(double from, double to, std::int64_t frames, float plotW) noexcept; // the frames [from, to), a tenth spare
    void pan(float dx, float plotW) noexcept;                                     // the waveform follows the finger
    bool zoomed() const noexcept { return zoomX > 1.0; }
    void keepInside() noexcept;
};

class WaveTouch
{
public:
    static constexpr float kReach = 28;     // lpx either side of a line that take it
    static constexpr float kFlag = 56;      // … and over the flag it carries
    static constexpr float kSlop = 40;      // lpx a tap may drift
    static constexpr double kHoldMs = 160;  // a touch that rests this long on a line has it in hand
    static constexpr float kSettle = 12;    // lpx a rested finger may still drift before the line follows
    static constexpr double kDoubleMs = 400;
    static constexpr float kEdge = 32;      // lpx from the plot's ends where a carried line brings more in

    struct Line
    {
        int id = -1;
        float x = 0, reach = kReach; // a line with a flag reaches further on the flag's side
        bool takes(float at) const noexcept { return (at > x ? at - x : x - at) <= reach; }
    };
    enum class Act : std::uint8_t
    {
        None,
        Move,     // `line` is in hand: its x
        Release,  // `line` was let go
        Pan,      // the view moves by dx
        Lift,     // the slice under the touch point leaves the waveform: the finger's x, y
        Drop,     // … and was let go there
        Tap,      // at the touch point x, y
        DoubleTap // the same
    };
    struct Out
    {
        Act act = Act::None;
        int line = -1;
        float x = 0, y = 0, dx = 0;
    };

    void down(float x, float y, double nowMs, std::span<const Line> lines, bool pans, bool lifts) noexcept;
    Out drag(float x, float y, double nowMs, bool fine = false) noexcept; // fine: a held line at an eighth of the speed
    Out up(double nowMs) noexcept;
    void cancel() noexcept { state_ = State::Idle; }
    // Each frame: a resting touch takes its line when the hold time is up. True when it just did.
    bool tick(double nowMs) noexcept;

    bool idle() const noexcept { return state_ == State::Idle; }
    bool waiting() const noexcept { return state_ == State::Press && line_.id >= 0; } // a frame may complete the hold
    int held() const noexcept { return state_ == State::Line ? line_.id : -1; }
    float lineX() const noexcept { return lineX_; }
    // A line carried on towards the edge of the plot it is near (−1 left, 1 right), 0 = resting or moving inwards.
    int towardsEdge(RectF plot) const noexcept;
    bool lifted() const noexcept { return state_ == State::Lifted; }
    float x() const noexcept { return x_; }
    float y() const noexcept { return y_; }
    float downX() const noexcept { return downX_; }

private:
    enum class State : std::uint8_t { Idle, Press, Line, Pan, Lifted };
    State state_ = State::Idle;
    Line line_ {};
    float downX_ = 0, downY_ = 0, x_ = 0, y_ = 0, lineX_ = 0, tapX_ = 0, restX_ = 0;
    double downMs_ = 0, tapMs_ = -1e9;
    bool pans_ = false, lifts_ = false, moved_ = false; // moved_: the line in hand has left its place
};

class OverviewTouch
{
public:
    static constexpr float kEnd = 24; // lpx around an end of the window that take it
    bool down(RectF strip, float x, float y, WaveView& view) noexcept; // false: not on the strip
    void drag(float x, WaveView& view, std::int64_t frames, float plotW) noexcept;
    void up() noexcept { part_ = Part::None; }
    bool held() const noexcept { return part_ != Part::None; }

private:
    enum class Part : std::uint8_t { None, Window, Left, Right };
    Part part_ = Part::None;
    float x0_ = 0, w_ = 1;
    double grab_ = 0; // the finger's offset from the view's centre, or from the end in hand (0 … 1 of the sample)
};

std::int64_t zeroNear(const WaveOverview*, double rate, std::int64_t frame) noexcept;
std::int64_t zeroNext(const WaveOverview*, double rate, std::int64_t target, bool up) noexcept;
bool onZero(const WaveOverview*, std::int64_t frame) noexcept;

void drawLoupe(DrawList&, const UiContext&, RectF editor, const WaveformModel&, std::int64_t frame, float lineX);
} // namespace gui
