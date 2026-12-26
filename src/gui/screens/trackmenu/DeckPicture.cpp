#include "gui/screens/trackmenu/DeckPicture.h"

#include "gui/screens/mixer/GlowPicture.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

namespace gui::screens
{
DeckPicture::DeckPicture(int width, int near)
    : width_(width), near_(near), pixels_(static_cast<std::size_t>(width) * static_cast<std::size_t>(near)),
      wholePixels_(static_cast<std::size_t>(width) * static_cast<std::size_t>(kWhole)),
      drawn_(static_cast<std::size_t>(width), kNever), drawnWhole_(static_cast<std::size_t>(width), kNever)
{
    // Splitting the sound leaves the lows less than the whole had, and what lies in front is kept lower, so that as a
    // rule all three show.
    constexpr float gains[] = {1.4f, 0.85f, 0.6f};
    for (std::size_t band = 0; band < heights_.size(); ++band)
        for (std::size_t v = 0; v < heights_[band].size(); ++v)
            heights_[band][v] = static_cast<std::uint8_t>(
                std::min(255.0f, static_cast<float>(v) * gains[band] + 0.5f));
    // Serials that no other picture ever has, each one more than the last: a renderer keeps both between frames.
    const auto w = static_cast<std::uint16_t>(width);
    const auto serials = [] { return nextPictureSerial() << 32; };
    nearImage_ = {pixels_.data(), w, static_cast<std::uint16_t>(near), w, serials(), {}, true};
    wholeImage_ = {wholePixels_.data(), w, static_cast<std::uint16_t>(kWhole), w, serials(), {}, true};
}

void DeckPicture::update(const DeckView& v, const UiContext& ctx, const Inks& inks)
{
    const bool afresh = ! std::exchange(painted_, true) || inks != inks_;
    if (afresh)
    {
        inks_ = inks;
        std::ranges::fill(drawn_, kNever);
        std::ranges::fill(drawnWhole_, kNever);
    }
    if (const auto n = paintNear(v.wave, follow(v, ctx) - playhead()); n > 0)
    {
        ++nearImage_.serial;
        nearImage_.dirty = std::span<const ImageRect>(changed_.data(), afresh ? 0 : n); // none: all of it
    }
    if (afresh || another(v) || (v.wave.known != known_ && ctx.nowMs - wholeMs_ >= kWholeMs) || v.wave.known < known_)
    {
        columns_ = v.wave.columns;
        count_ = v.wave.count;
        known_ = v.wave.known;
        wholeMs_ = ctx.nowMs;
        if (paintWhole(v.wave))
            ++wholeImage_.serial;
    }
}

std::int64_t DeckPicture::columnAt(const DeckView& v, double seconds) noexcept
{
    return static_cast<std::int64_t>(std::floor(seconds * v.wave.perSecond));
}

// The column under the playhead. The audio thread says so a block at a time, and a frame falls anywhere into one: taken
// as it is, the picture would move by one, two or three pixels in turn. So while the song runs the picture goes at its
// speed from one refresh of the display to the next, and only leans toward the place that is told. And it keeps the step
// it took last while that is right to seven tenths of a pixel: near two pixels a refresh, the usual speed, rounding alone
// would give one and three in turn for a while.
std::int64_t DeckPicture::follow(const DeckView& v, const UiContext& ctx) noexcept
{
    constexpr double kLean = 0.03, kKeep = 0.7, kFarSeconds = 0.12, kLongMs = 250;
    const double ms = ctx.refreshMs > 0 ? ctx.refreshMs : ctx.nowMs, gone = ms - std::exchange(atMs_, ms);
    const double told = v.seconds * v.wave.perSecond;
    const bool run = runs(v);
    if (std::exchange(ran_, run) && run && gone >= 0 && gone < kLongMs)
    {
        const double next = at_ + gone * 0.001 * v.wave.perSecond * (v.speed + v.bend), off = told - next;
        if (std::abs(off) < kFarSeconds * v.wave.perSecond)
        {
            at_ = std::max(at_, next + kLean * off);
            if (gone > 0 && std::abs(at_ - static_cast<double>(column_ + step_) - 0.5) > kKeep)
                step_ = static_cast<std::int64_t>(std::floor(at_)) - column_;
            return column_ += gone > 0 ? step_ : 0;
        }
    }
    at_ = told;
    step_ = 0;
    return column_ = static_cast<std::int64_t>(std::floor(at_));
}

// The columns from `first` on. A column's place in the ring is its number modulo the width.
std::size_t DeckPicture::paintNear(const DeckView::Wave& w, std::int64_t first)
{
    constexpr int kNext = 4; // columns: changes nearer to each other are one part
    const auto left = first % width_;
    const auto turn = static_cast<int>(left < 0 ? left + width_ : left);
    nearImage_.turn = static_cast<std::uint16_t>(turn);
    std::size_t n = 0;
    int from = 0, to = 0; // the part being collected
    const auto part = [&] {
        if (to > from)
            changed_[n++] = {static_cast<std::uint16_t>(from), 0, static_cast<std::uint16_t>(to - from),
                             static_cast<std::uint16_t>(near_)};
    };
    for (int at = 0; at < width_; ++at)
    {
        const auto c = first - turn + at + (at < turn ? width_ : 0);
        const auto word = c < 0 || c >= w.count ? kOutside : w.columns[c].load(std::memory_order_relaxed);
        auto& shown = drawn_[static_cast<std::size_t>(at)];
        if (shown == word)
            continue;
        shown = word;
        paint(pixels_.data() + at, near_, true, word);
        if (at > to + kNext && n + 1 < changed_.size())
        {
            part();
            from = at;
        }
        else if (to == 0)
            from = at;
        to = at + 1;
    }
    part();
    return n;
}

bool DeckPicture::paintWhole(const DeckView::Wave& w)
{
    bool changed = false;
    for (int x = 0; x < width_; ++x)
    {
        // The song's columns here, one or two: the higher of each part.
        constexpr int all = DeckView::Wave::kWhole;
        const int from = x * all / width_, to = std::max(from + 1, (x + 1) * all / width_);
        std::uint32_t word = 0;
        for (int c = from; w.whole != nullptr && c < to; ++c)
        {
            const auto next = w.whole[c].load(std::memory_order_relaxed);
            for (const auto part : {0xFF000000u, 0x00FF0000u, 0x0000FF00u, 0x000000FFu})
                word = std::max(word & part, next & part) | (word & ~part);
        }
        if (std::exchange(drawnWhole_[static_cast<std::size_t>(x)], word) == word)
            continue;
        paint(wholePixels_.data() + x, kWhole, false, word);
        changed = true;
    }
    return changed;
}

// One column: from the middle both ways, or up from the foot. A part of the song that is not known yet is a thin line,
// and so is silence.
void DeckPicture::paint(std::uint32_t* top, int rows, bool fromMiddle, std::uint32_t word) const noexcept
{
    const int room = fromMiddle ? rows / 2 : rows;
    const auto height = [&](std::size_t band) {
        return word == kOutside ? 0 : (heights_[band][word >> (8 * band) & 255u] * room + 127) / 255; // lint-ok: bits
    };
    const int high = height(2), mid = height(1), low = std::max(height(0), word == kOutside ? 0 : 1);
    for (int y = 0; y < rows; ++y, top += width_)
    {
        const int away = ! fromMiddle ? rows - 1 - y : y < room ? room - 1 - y : y - room;
        *top = away < high ? inks_.high : away < mid ? inks_.mid : away < low ? inks_.low : inks_.ground;
    }
}
} // namespace gui::screens
