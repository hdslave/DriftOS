// Frame diagnostics (audio_diagnostics=1): what the GUI's frames cost on the UI thread and what they hand the GPU,
// summed up in the shutdown summary as "gui" lines beside the "dsp" ones (GuiHost::reportFrameStats).
//
// Where frames follow the display (app/FramePacer.h), "frame present" and "frame total" hold the GPU's work and the
// wait for the refresh too; the loop's own line at the end says how long that wait is on average.
//
// GuiHost makes one FrameStats when diagnostics are on and feeds it one FrameSample per drawn frame. Fixed memory: no
// allocation or log line per frame. With diagnostics on, frame() reads the clock once per tick and twice more when it
// draws; with them off there is no FrameStats and frame() reads no clock for it. UI thread only.
#pragma once

#include "gui/render/Renderer.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace app
{
// Frame times: 100 µs bins; times from 51.1 ms on share the last bin (the exact maximum is kept).
class FrameHistogram
{
public:
    static constexpr std::uint32_t kBinUs = 100;
    static constexpr std::size_t kBins = 512;

    void add(std::int64_t ns) noexcept;
    // The upper edge of the bin that holds the permille-th time (never above the maximum); 0 when empty.
    std::uint64_t percentileUs(unsigned permille) const noexcept;
    std::uint64_t count() const noexcept { return count_; }
    std::uint64_t maxUs() const noexcept { return max_; }

private:
    std::array<std::uint32_t, kBins> bins_ {};
    std::uint64_t count_ = 0, max_ = 0;
};

// One drawn frame, as GuiHost::frame measured it.
struct FrameSample
{
    std::int64_t intervalNs = -1; // since the previous frame's start when the tick before this one drew too; -1: none
    std::int64_t buildNs = 0;     // frame() up to the renderer: the engine feeds, the UI state, the shell's DrawList
    std::int64_t totalNs = 0;     // the whole frame(), renderer, present and its waits included
    long screenPixels = 0;        // the renderer's surface (partial against full frames)
};

class FrameStats
{
public:
    // A frame is late when it starts more than 1.5 display periods after the frame before it: on a vsynced surface a
    // skipped refresh shows as about 2 periods, so a 2.0 limit would split those on scheduling jitter.
    explicit FrameStats(double refreshHz = 60.0) noexcept;

    void add(const FrameSample& sample, const gui::FrameTiming& timing) noexcept;

    // The summary, one log line per entry (no category: GuiHost logs them as "gui"). Empty when nothing was drawn.
    std::vector<std::string> summary(std::string_view renderer) const;

    std::int64_t periodNs() const noexcept { return periodNs_; }
    std::uint64_t drawn() const noexcept { return drawn_; }
    std::uint64_t unchanged() const noexcept { return unchanged_; } // drawn, but the renderer found nothing to redraw
    std::uint64_t partial() const noexcept { return partial_; }
    std::uint64_t full() const noexcept { return full_; }
    std::uint64_t unknown() const noexcept { return unknown_; } // the renderer gave no redraw area (a failed frame)
    std::uint64_t late() const noexcept { return late_; }
    std::uint64_t skippedRefreshes() const noexcept { return skipped_; } // display refreshes the late frames missed
    std::uint64_t textureFrames() const noexcept { return textureFrames_; } // frames that uploaded texture pixels
    std::uint64_t textureBytes() const noexcept { return textureBytes_; }
    std::uint64_t textureBytesMax() const noexcept { return textureBytesMax_; }
    std::uint64_t textureAllocs() const noexcept { return textureAllocs_; }
    std::uint64_t vertexBytes() const noexcept { return vertexBytes_; }
    std::uint64_t vertexBytesMax() const noexcept { return vertexBytesMax_; }
    const FrameHistogram& interval() const noexcept { return interval_; }
    const FrameHistogram& build() const noexcept { return build_; }
    const FrameHistogram& raster() const noexcept { return raster_; }
    const FrameHistogram& present() const noexcept { return present_; } // frames that redrew something (or unknown)
    const FrameHistogram& total() const noexcept { return total_; }

private:
    std::int64_t periodNs_, lateNs_;
    std::uint64_t drawn_ = 0, unchanged_ = 0, partial_ = 0, full_ = 0, unknown_ = 0, late_ = 0, skipped_ = 0;
    std::uint64_t textureFrames_ = 0, textureBytes_ = 0, textureBytesMax_ = 0, textureAllocs_ = 0;
    std::uint64_t vertexBytes_ = 0, vertexBytesMax_ = 0;
    FrameHistogram interval_, build_, raster_, present_, total_;
};
} // namespace app
