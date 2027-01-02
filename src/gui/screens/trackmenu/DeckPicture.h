// The song of a DECK track as one picture, pixel by pixel of the SP-16's panel: the part around the playhead, which
// stands still in the middle while the song runs through it, and below it the whole song. Lows, mids and highs lie over
// each other in three shades, the highs in front.
//
// Every column of the song has its own pixels, so its height never flickers on the way. The upper picture is a ring
// (Image::turn): a column keeps its place in memory as the image scrolls by fractions of a pixel. Only new peaks and
// the occasional duplicate at the seam need an upload.
#pragma once

#include "gui/core/Widget.h"
#include "gui/render/DrawList.h"
#include "gui/screens/trackmenu/DeckView.h"

#include <array>
#include <cstdint>
#include <vector>

namespace gui::screens
{
class DeckPicture
{
public:
    static constexpr int kGap = 6, kWhole = 26; // pixels: between the two parts, and the whole song's rows
    struct Inks
    {
        std::uint32_t ground = 0, low = 0, mid = 0, high = 0;
        friend bool operator== (const Inks&, const Inks&) = default;
    };

    DeckPicture(int width, int near, bool overview = true); // in pixels, `near` rows of the part around the playhead; allocates
    DeckPicture(const DeckPicture&) = delete; // the image points into it
    DeckPicture& operator= (const DeckPicture&) = delete;

    // A common span in beats puts songs of different recorded tempos on the same horizontal scale.
    // Zero (single player) and songs without a grid keep the native peak resolution.
    void update(const DeckView& v, const UiContext& ctx, const Inks& inks, int beats = 0);
    double pixelsPerSecond() const noexcept { return rate_; }
    // Whether a frame now would show something else.
    bool dirty(const DeckView& v, double nowMs) const noexcept
    {
        return runs(v) || ran_ || another(v) || columnAt(v.seconds) != column_ ||
               (v.wave.known != known_ && nowMs - wholeMs_ >= kWholeMs);
    }
    const Image& near() const noexcept { return nearImage_; }
    const Image& whole() const noexcept { return wholeImage_; }
    // The pixel at which a place of the song is in the part around the playhead now; outside 0 … width it is not in it.
    double pixelOf(double seconds) const noexcept
    {
        return static_cast<double>(columnAt(seconds) - column_ + playhead()) - static_cast<double>(nearImage_.offset());
    }
    int playhead() const noexcept { return width_ / 2; }

private:
    static constexpr double kWholeMs = 250; // how often the whole song's strip is brought up to date
    // By itself: a hand on the song moves it as told.
    static bool runs(const DeckView& v) noexcept { return v.playing && ! v.waiting && ! v.held; }
    bool another(const DeckView& v) const noexcept { return v.wave.columns != columns_ || v.wave.count != count_; } // song
    std::int64_t columnAt(double seconds) const noexcept;
    std::uint32_t peak(const DeckView::Wave& wave, std::int64_t pixel) const noexcept;
    static constexpr std::uint32_t kNever = 0xFFFFFFFFu, kOutside = 0xFE000000u; // of drawn_, no column's word
    static constexpr int kParts = 4; // of the ring that a frame uploads, at most: more go together

    std::int64_t follow(const DeckView& v, const UiContext& ctx) noexcept;
    std::size_t paintNear(const DeckView::Wave& w, std::int64_t first, int entering); // how many of changed_ it filled
    bool paintWhole(const DeckView::Wave& w);
    void paint(std::uint32_t* top, int rows, bool fromMiddle, std::uint32_t word) const noexcept;

    int width_, near_;
    std::vector<std::uint32_t> pixels_, wholePixels_, drawn_, drawnWhole_; // drawn: the word each column shows
    std::array<std::array<std::uint8_t, 256>, 3> heights_ {}; // of low, mid and high, in 1/255 of the room
    std::array<ImageRect, static_cast<std::size_t>(kParts)> changed_ {};
    Image nearImage_ {}, wholeImage_ {};
    Inks inks_ {};
    bool painted_ = false;
    const DeckView::Wave::Word* columns_ = nullptr; // of the song it shows; compared only
    std::int64_t count_ = 0;
    std::int64_t known_ = -1;            // how many columns the whole song's strip shows
    std::int64_t column_ = 0; // under the playhead
    double rate_ = 0, stepSize_ = 1; // pixels per second, source peak columns per pixel
    double at_ = 0, atMs_ = 0, wholeMs_ = -1e9, lastSeconds_ = 0;
    bool ran_ = false;
    int missing_ = 0; // incomplete columns in the ring, including the seam copy
};
} // namespace gui::screens
