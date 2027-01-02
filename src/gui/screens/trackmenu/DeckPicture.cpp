#include "gui/screens/trackmenu/DeckPicture.h"

#include "gui/screens/mixer/GlowPicture.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

namespace gui::screens
{
DeckPicture::DeckPicture(int width, int near, bool overview)
    : width_(width), near_(near), pixels_(static_cast<std::size_t>(width + 2) * static_cast<std::size_t>(near)),
      wholePixels_(overview ? static_cast<std::size_t>(width) * kWhole : 0u),
      drawn_(static_cast<std::size_t>(width + 2), kNever), drawnWhole_(overview ? static_cast<std::size_t>(width) : 0u, kNever)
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
    const auto stride = static_cast<std::uint16_t>(width + 2);
    nearImage_ = {pixels_.data(), stride, static_cast<std::uint16_t>(near), stride, serials(), {}, true, 0, 0};
    wholeImage_ = {wholePixels_.data(), w, static_cast<std::uint16_t>(kWhole), w, serials(), {}, true};
}

void DeckPicture::update(const DeckView& v, const UiContext& ctx, const Inks& inks, int beats)
{
    const auto rate = beats > 0 && v.beat > 0 ? width_ / (v.beat * beats) : v.wave.perSecond;
    const auto stepSize = rate > 0 ? v.wave.perSecond / rate : 1;
    const bool changed = another(v) || v.wave.known < known_;
    const bool rescaled = rate != rate_ || stepSize != stepSize_;
    if (changed || rescaled)
        ran_ = false; // no smoothing across a song change, zoom or the first grid arriving
    rate_ = rate;
    stepSize_ = stepSize;
    const bool afresh = ! std::exchange(painted_, true) || inks != inks_;
    if (afresh)
    {
        inks_ = inks;
        missing_ = 0;
        std::ranges::fill(drawn_, kNever);
        std::ranges::fill(drawnWhole_, kNever);
    }
    const auto last = column_;
    const auto first = follow(v, ctx) - playhead();
    // During a scan the decoder only fills gaps. Once the scan is complete any further change
    // to its count invalidates the cache, as do a different song, scale or palette.
    const int ring = width_ + 1;
    const auto moved = column_ - last;
    const bool reuse = ! afresh && ! changed && ! rescaled && (known_ < count_ || v.wave.known == known_);
    const int entering = reuse && moved >= 0 && moved < ring ? static_cast<int>(moved) : ring;
    if (const auto n = paintNear(v.wave, first, entering); n > 0)
    {
        ++nearImage_.serial;
        nearImage_.dirty = std::span<const ImageRect>(changed_.data(), afresh ? 0 : n); // none: all of it
    }
    if (afresh || changed || (v.wave.known != known_ && ctx.nowMs - wholeMs_ >= kWholeMs))
    {
        columns_ = v.wave.columns;
        count_ = v.wave.count;
        known_ = v.wave.known;
        wholeMs_ = ctx.nowMs;
        if (! wholePixels_.empty() && paintWhole(v.wave))
            ++wholeImage_.serial;
    }
}

std::int64_t DeckPicture::columnAt(double seconds) const noexcept
{
    return static_cast<std::int64_t>(std::floor(seconds * rate_));
}

// Follow the display clock between audio blocks. At 59.5 Hz even normal speed is slightly over two
// columns per refresh. Carry that fraction to the texture sampler and the beat marks together.
std::int64_t DeckPicture::follow(const DeckView& v, const UiContext& ctx) noexcept
{
    constexpr double kLean = 0.03, kFarSeconds = 0.12, kLongMs = 250;
    const double ms = ctx.refreshMs > 0 ? ctx.refreshMs : ctx.nowMs, gone = ms - std::exchange(atMs_, ms);
    const double told = v.seconds * rate_;
    const bool run = runs(v);
    // Even a loop shorter than the seek threshold must snap back at its wrap.
    const bool wrapped = std::exchange(lastSeconds_, v.seconds) > v.seconds && v.loop.active;
    double position = told;
    if (std::exchange(ran_, run) && run && ! wrapped && gone >= 0 && gone < kLongMs)
    {
        const double next = at_ + gone * 0.001 * rate_ * (v.speed + v.bend), off = told - next;
        if (std::abs(off) < kFarSeconds * rate_)
            position = gone > 0 ? std::max(at_, next + kLean * off) : at_;
    }
    at_ = position;
    const double whole = std::floor(at_);
    nearImage_.phase = run ? static_cast<std::int16_t>((at_ - whole) * 256) : 0;
    return column_ = static_cast<std::int64_t>(whole);
}

// Combine peaks in a pixel without losing a short transient between grid lines. The indices
// are absolute song positions so the ring keeps identical pixels as it scrolls.
std::uint32_t DeckPicture::peak(const DeckView::Wave& w, std::int64_t pixel) const noexcept
{
    if (pixel < 0 || ! w.columns || stepSize_ <= 0)
        return kOutside;
    if (stepSize_ == 1)
        return pixel >= w.count ? kOutside : w.columns[pixel].load(std::memory_order_relaxed);
    const auto first = static_cast<std::int64_t>(static_cast<double>(pixel) * stepSize_);
    if (first >= w.count)
        return kOutside;
    const auto end = std::min(w.count, static_cast<std::int64_t>(static_cast<double>(pixel + 1) * stepSize_));
    auto word = w.columns[first].load(std::memory_order_relaxed);
    auto complete = word;
    for (auto i = first + 1; i < end; ++i)
    {
        const auto next = w.columns[i].load(std::memory_order_relaxed);
        complete &= next;
        for (const auto part : {0x00FF0000u, 0x0000FF00u, 0x000000FFu})
            word = std::max(word & part, next & part) | (word & ~part);
    }
    // Keep the peaks already available, but only mark the pixel complete after every source peak arrived.
    return (word & 0x00FFFFFFu) | (complete & 0xFF000000u);
}

// One column ahead at the right edge, then a duplicate of the ring's first texel for the seam.
std::size_t DeckPicture::paintNear(const DeckView::Wave& w, std::int64_t first, int entering)
{
    constexpr int kNext = 4; // columns: changes nearer to each other are one part
    const int ring = width_ + 1;
    const auto left = first % ring;
    const auto turn = static_cast<int>(left < 0 ? left + ring : left);
    nearImage_.turn = static_cast<std::uint16_t>(turn);
    if (entering == 0 && missing_ == 0)
        return 0;
    std::size_t n = 0;
    int from = 0, to = 0; // the part being collected
    const auto part = [&] {
        if (to > from)
            changed_[n++] = {static_cast<std::uint16_t>(from), 0, static_cast<std::uint16_t>(to - from),
                             static_cast<std::uint16_t>(near_)};
    };
    constexpr std::uint32_t kKnown = 0x01000000u; // top byte clear until every contributing peak is known
    const auto put = [&](int at, std::uint32_t word) {
        auto& shown = drawn_[static_cast<std::size_t>(at)];
        if (shown == word)
            return;
        missing_ += (word < kKnown) - (shown < kKnown);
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
    };
    // Work in texture order so adjacent uploads stay together. Each side of the seam holds
    // retained columns followed by new ones. Only incomplete pixels need their peaks combined again.
    const auto scan = [&](int begin, int end, std::int64_t base, int incoming) {
        const int split = std::clamp(incoming, begin, end);
        if (missing_ != 0)
            for (int at = begin; at < split; ++at)
                if (drawn_[static_cast<std::size_t>(at)] < kKnown)
                    put(at, peak(w, base + at));
        for (int at = split; at < end; ++at)
            put(at, peak(w, base + at));
    };
    scan(0, turn, first - turn + ring, turn - entering);
    scan(turn, ring, first - turn, turn + ring - entering);
    put(ring, drawn_[0]);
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
    const int stride = fromMiddle ? nearImage_.stride : wholeImage_.stride;
    for (int y = 0; y < rows; ++y, top += stride)
    {
        const int away = ! fromMiddle ? rows - 1 - y : y < room ? room - 1 - y : y - room;
        *top = away < high ? inks_.high : away < mid ? inks_.mid : away < low ? inks_.low : inks_.ground;
    }
}
} // namespace gui::screens
