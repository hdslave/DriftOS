// A DECK track's song on its pages: the part around the playhead, which stands still in the middle while the song runs
// through it, with the song's beats, CUE and hot cues in it, and the whole song under it with its place.
//
// A finger on the upper part is a hand on the record: what it moves is heard, forth and back. With JOG on NUDGE it bends
// the song's speed instead (the player decides). On the whole song it shows where it would go, and its lift jumps there.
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
    enum class Grip : std::uint8_t
    {
        None,
        Rest, // on the song; it scratches once it has moved further than a tap wanders
        Hand,
        Aim // on the whole song
    };
    void press(const DeckView& v, float x, Grip grip); // Hand: it scratches at once
    void drag(const DeckView& v, float x, float y);
    bool lift(); // true: a tap
    void drop(); // the finger is gone without a lift: nothing jumps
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
        friend bool operator== (const Marks&, const Marks&) = default;
    };
    Marks marksOf(const DeckView& v) const noexcept { return {v.beat, v.downbeat, v.cue, v.hotCues, aim_}; }
    void hand(bool on);
    void marks(DrawList& dl, const UiContext& ctx, const DeckView& v) const;

    ScreenHost* host_;
    int width_, rows_;
    RectF near_, whole_;
    std::unique_ptr<DeckPicture> picture_; // from the first song on
    Marks drawn_ {};
    Grip grip_ = Grip::None;
    float fromX_ = 0, fromY_ = 0, aim_ = -1; // aim_: 0 … 1 of the whole song, below 0 none
};
} // namespace gui::screens
