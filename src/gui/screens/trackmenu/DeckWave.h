// A DECK track's song on its pages: the part around the playhead, which stands still in the middle while the song runs
// through it, with the song's beats, CUE and hot cues in it, and the whole song under it with its place.
//
// A finger on the upper part is a hand on the record: what it moves is heard, forth and back. With JOG on NUDGE it bends
// the song's speed instead (the player decides). On the whole song it shows where it would go, and its lift jumps there.
//
// A tap is none of that, however it wanders on the resistive glass: the song plays on under it, and on the whole song it
// goes to where the finger came down.
#pragma once

#include "gui/core/ScreenHost.h"
#include "gui/core/Widget.h"
#include "gui/screens/trackmenu/DeckPicture.h"
#include "gui/screens/trackmenu/DeckView.h"

#include <cstdint>
#include <memory>

namespace gui::screens
{
class DeckWave
{
public:
    static constexpr float kPixel = 1.6f; // lpx of one of the SP-16's: the picture lies on its pixels
    static constexpr float height(int near) noexcept
    {
        return static_cast<float>(near + DeckPicture::kGap + DeckPicture::kWhole) * kPixel;
    }
    // Its upper left corner in lpx, its width and the rows of its upper part in pixels.
    DeckWave(ScreenHost* host, float x, float y, int width, int near) noexcept;

    RectF nearArea() const noexcept { return near_; }
    RectF wholeArea() const noexcept { return whole_; }
    RectF wholeHit() const noexcept { return {whole_.x - 8, whole_.y - 8, whole_.w + 16, whole_.h + 12}; }

    // --- a finger, from its touch-down to its lift ---
    static constexpr double kHoldMs = 160; // a finger that is still down has not tapped (WaveTouch's too)
    static constexpr float kSetOff = 26;   // lpx, 16 of the panel's pixels: of 86 taps on a unit 4 went further
    static constexpr float kSettle = 12;   // lpx a finger that lies there may still drift

    enum class Grip : std::uint8_t
    {
        None,
        Rest,  // on the song; it scratches once it has moved further than a tap wanders
        Touch, // … or already after kSetOff, or when it has lain there for kHoldMs: a page where a tap does nothing
        Hand,
        Aim // on the whole song
    };
    void press(const DeckView& v, float x, float y, Grip grip, double nowMs);
    void drag(const DeckView& v, float x, float y, double nowMs);
    void tick(double nowMs); // each frame: Touch becomes Hand
    bool lift();             // true: a tap
    void drop();             // the finger is gone without a lift: nothing jumps
    Grip grip() const noexcept { return grip_; }
    double seconds(const DeckView& v) const noexcept; // the place shown: the finger's on the whole song, else the song's

    void draw(DrawList& dl, const UiContext& ctx, const DeckView& v, std::uint32_t colour);
    bool dirty(const DeckView& v, double nowMs) const noexcept;

private:
    // What the marks show; another one draws the frame again.
    struct Marks
    {
        double beat = 0, downbeat = 0, cue = 0;
        std::array<double, base::kPads> hotCues {};
        float aim = -1;
        base::DeckLoop<double> loop {};
        friend bool operator== (const Marks&, const Marks&) = default;
    };
    Marks marksOf(const DeckView& v) const noexcept { return {v.beat, v.downbeat, v.cue, v.hotCues, aim_, v.loop}; }
    void hand(bool on);
    void take(float x, bool settled);
    float aimAt(float x) const noexcept;
    void marks(DrawList& dl, const UiContext& ctx, const DeckView& v) const;
    void loop(DrawList& dl, const UiContext& ctx, const DeckView& v, std::uint32_t ground) const;

    ScreenHost* host_;
    int width_, rows_;
    RectF near_, whole_;
    std::unique_ptr<DeckPicture> picture_; // from the first song on
    Marks drawn_ {};
    Grip grip_ = Grip::None;
    double downMs_ = 0;
    float fromX_ = 0, fromY_ = 0, x_ = 0; // where it came down, or took the song; where it is
    bool settled_ = false;                // it has moved on from there: every step counts
    float aim_ = -1;                      // 0 … 1 of the whole song, below 0 none
};
} // namespace gui::screens
