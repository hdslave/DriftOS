// RingView (07-ui-design/screens/sampling.md "LIVE SAMPLING", UID-786; SMP-020…026): the live sampler's ring buffer in
// the editor area 328, 152, 856 × 360 (LIVE SAMPLING: a strip of that width under its track tiles, setRect) — the last
// 6 bars of the input as min/max columns (3 lpx pitch, `text-2`) up to a 2 lpx `playhead` NOW line at 75 %, the next 2
// bars to its right, bar lines in `play` 35 % labelled −6 … −1, NOW, +1; the pending take region (`rec` 12 % with a
// dashed 1.5 lpx `rec` outline and its length caption) where the engine will record it: from its next PATTERN QUANTIZE
// boundary (RETRO: the REC LENGTH that ends there, with a RETRO tag), filling with the take's waveform in the track
// colour while it records; a countdown / state chip right of NOW.
//
// Incremental (RingView ≤ 1.0 ms): update() reads only the ring frames written since the last
// call (≤ kChunk per read into a fixed scratch) and folds them into per-column min/max buckets kept in a circular
// cache keyed by the absolute column index (frame / framesPerColumn); build() emits the cached columns. A tempo change
// rebuilds the cache from the ring once. No allocation after construction.
#pragma once

#include "base/rt/CaptureHub.h"
#include "gui/core/Widget.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace gui
{
// The live sampler's state the RingView draws, refreshed by its screen every frame (per-block values published by
// the CaptureHub status and the engine's playhead).
struct LiveSamplingFeed
{
    const base::capture::CaptureRing* ring = nullptr; // null = no ring yet (empty view)
    std::int64_t sourceStart = 0; // earlier ring frames belong to another SOURCE
    double sampleRate = 44100;
    double bpm = 120;       // the tempo the bars run at (SamplingView::bpm: a followed source's; bar = 4 beats)
    double ppq = 0;         // transport position in quarter notes at the ring's head (< 0: the count-in)
    bool playing = false;   // stopped: the view is frozen; at the top the chip reads STARTS (RETRO: ENDS) WITH PLAY
    int state = 0;          // base::capture::LiveState
    std::int64_t takeStart = -1, takeLength = 0; // ring frames of the take window (Recording … Looping; a RETRO
                                                 // window may begin before the ring: start < 0); length 0 = none
    bool nextCompleted = false;
    std::int64_t nextAt = -1, nextLength = 0; // the engine's next take (CaptureStatus liveNextAt / liveNextLength):
                                              // its boundary (ring frame) and REC LENGTH in frames; 0 = none
    float nextBars = 0, takeBars = 0; // … its length in bars (liveNextBars), and the recording take's (liveBars)
    bool retro = false;     // RETRO (live.retro): the pending take is the REC LENGTH that ends at nextAt
    std::uint32_t colour = 0; // the target track's colour
};

class RingView
{
public:
    static constexpr RectF kRect {328, 152, 856, 360};
    // The view's place: kRect's columns (x, width) at another height (LIVE SAMPLING's strip under its track tiles);
    // the bar labels, the waveform, the take region, the RETRO tag and the chip keep their distances from the edges.
    void setRect(float y, float h) noexcept { rect_ = {kRect.x, y, kRect.w, h}; }
    RectF rect() const noexcept { return rect_; }
    static constexpr int kColumns = 280, kPast = 210; // 8 bars over 840 lpx at a 3 lpx pitch; NOW at 75 %
    static constexpr int kChunk = 2048;

    void setFeed(const LiveSamplingFeed& f) noexcept { feed_ = f; }
    const LiveSamplingFeed& feed() const noexcept { return feed_; }
    // Folds the frames written since the last call into the column cache (call once per frame, before build).
    void update() noexcept;
    void build(DrawList&, const UiContext&) const;
    void reset() noexcept;

    double framesPerColumn() const noexcept;
    // The ring frame the NOW line stands for (the head), and the x of a ring frame.
    std::int64_t nowFrame() const noexcept { return now_; }
    float xOf(std::int64_t frame) const noexcept;
    // Column cache access (tests, benches): the max |x| of the column holding `frame` (−1 = not cached).
    float peakAt(std::int64_t frame) const noexcept;
    int columnsBuilt() const noexcept { return built_; } // columns folded by the last update()

private:
    struct Column
    {
        std::int64_t index = -1;
        float lo = 0, hi = 0;
        float power = 0;      // the summed per-frame mean square (WAVEFORM STYLE TWO TONE's loudness band)
        std::int32_t frames = 0; // the frames folded into the column
    };
    Column& column(std::int64_t index) noexcept { return cache_[static_cast<std::size_t>(index % kCache)]; }
    const Column* find(std::int64_t index) const noexcept;
    void fold(std::int64_t from, std::int64_t to) noexcept;
    static constexpr int kCache = 512;

    LiveSamplingFeed feed_ {};
    RectF rect_ = kRect;
    std::array<Column, kCache> cache_ {};
    std::array<float, kChunk> l_ {}, r_ {};
    std::int64_t now_ = 0, done_ = -1; // done_: frames folded up to (exclusive)
    std::int64_t next_ = -1; // the pending take's boundary against now_: as far ahead as the engine's is of the head
    std::int64_t sourceStart_ = 0;
    double fpc_ = 0;
    int built_ = 0;
};
} // namespace gui
