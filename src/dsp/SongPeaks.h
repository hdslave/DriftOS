// The picture of a whole song: how loud its lows, mids and highs are, about kPerSecond columns a second, and the whole
// of it once more in kOverview columns. One thread fills it in, in any order and while the song plays
// (services/decks/SongScan); any other thread may read it meanwhile, and finds a column empty until it is known.
//
// The memory is allocated once, by the constructor (a worker thread): 4 bytes a column, 170 KB for five minutes.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace dsp
{
class SongPeaks
{
public:
    static constexpr int kPerSecond = 120;
    static constexpr int kOverview = 756; // the pixels of the song's strip on the SP-16's panel (DeckPicture.h)
    static constexpr std::int64_t kMaxColumns = 1 << 20; // lint-ok: 4 MB, two hours and a half. Longer: wider columns

    struct Bands
    {
        std::uint8_t low = 0, mid = 0, high = 0; // peaks, 255 = full scale
        friend bool operator== (const Bands&, const Bands&) = default;
    };
    // A column as it is stored: 0x01HHMMLL, 0 while it is not known.
    static constexpr std::uint32_t kKnown = 1u << 24;
    static constexpr std::uint32_t pack(Bands b) noexcept
    {
        return kKnown | std::uint32_t {b.high} << 16 | std::uint32_t {b.mid} << 8 | b.low;
    }
    using Word = std::atomic<std::uint32_t>;
    static_assert(Word::is_always_lock_free);

    SongPeaks(std::int64_t frames, std::int64_t framesPerColumn)
        : framesPerColumn_(std::max<std::int64_t>(1, framesPerColumn)),
          count_(std::max<std::int64_t>(0, (frames + framesPerColumn_ - 1) / framesPerColumn_)),
          partsPerColumn_(static_cast<double>(kOverview) / static_cast<double>(std::max<std::int64_t>(1, count_))),
          columns_(std::make_unique<Word[]>(static_cast<std::size_t>(count_))) // rt-ok: worker thread
    {
    }
    SongPeaks(const SongPeaks&) = delete;
    SongPeaks& operator= (const SongPeaks&) = delete;

    std::int64_t framesPerColumn() const noexcept { return framesPerColumn_; }
    std::int64_t count() const noexcept { return count_; }
    const Word* columns() const noexcept { return columns_.get(); }
    const Word* overview() const noexcept { return overview_.data(); }
    std::int64_t known() const noexcept { return known_.load(std::memory_order_acquire); }
    bool knows(std::int64_t column) const noexcept
    {
        return column >= 0 && column < count_ && at(column).load(std::memory_order_relaxed) != 0;
    }

    // The writer's thread. A column that is known stays as it is.
    void set(std::int64_t column, Bands bands) noexcept
    {
        if (column < 0 || column >= count_ || knows(column))
            return;
        at(column).store(pack(bands), std::memory_order_relaxed);
        // The part of the overview it lies in; a short song's columns are wider than one of those.
        const auto placeOf = [this](std::int64_t c) {
            return c >= count_ ? kOverview : static_cast<int>(static_cast<double>(static_cast<int>(c)) * partsPerColumn_);
        };
        const int first = placeOf(column), last = std::max(first + 1, placeOf(column + 1));
        for (int i = first; i < last; ++i)
        {
            auto& sum = sums_[static_cast<std::size_t>(i)];
            ++sum.columns;
            sum.low += bands.low;
            sum.mid += bands.mid;
            sum.high += bands.high;
            const auto mean = [per = 1.0f / static_cast<float>(sum.columns)](std::uint32_t v) {
                return static_cast<std::uint8_t>(static_cast<float>(v) * per + 0.5f);
            };
            overview_[static_cast<std::size_t>(i)].store(pack({mean(sum.low), mean(sum.mid), mean(sum.high)}),
                                                         std::memory_order_relaxed);
        }
        known_.store(known_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
    }

private:
    struct Sum // of the columns in a part of the overview, which shows their mean: the most would be the same all over
    {
        std::uint32_t columns = 0, low = 0, mid = 0, high = 0;
    };
    Word& at(std::int64_t column) const noexcept { return columns_[static_cast<std::size_t>(column)]; }

    const std::int64_t framesPerColumn_, count_;
    const double partsPerColumn_;
    const std::unique_ptr<Word[]> columns_;
    std::array<Word, kOverview> overview_ {};
    std::atomic<std::int64_t> known_ {0};
    std::array<Sum, kOverview> sums_ {}; // the writer's
};
} // namespace dsp
