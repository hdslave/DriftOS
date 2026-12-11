#include "app/FrameStats.h"

#include "base/rt/TimingHistogram.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace app
{
void FrameHistogram::add(std::int64_t ns) noexcept
{
    const auto us = base::rt::TimingHistogram::microseconds(ns);
    constexpr std::uint64_t last = kBins - 1;
    const auto bin = static_cast<std::size_t>(us < last * kBinUs ? static_cast<std::uint32_t>(us) / kBinUs : last);
    ++bins_[bin];
    ++count_;
    max_ = std::max(max_, us);
}

std::uint64_t FrameHistogram::percentileUs(unsigned permille) const noexcept
{
    if (count_ == 0)
        return 0;
    const auto target = (count_ * permille + 999u) / 1000u;
    std::uint64_t seen = 0;
    for (std::size_t i = 0; i + 1 < bins_.size(); ++i)
    {
        seen += bins_[i];
        if (seen >= target)
            return std::min<std::uint64_t>(max_, (i + 1) * kBinUs - 1);
    }
    return max_; // the last bin: everything longer
}

FrameStats::FrameStats(double refreshHz) noexcept
    : periodNs_(static_cast<std::int64_t>(std::llround(1e9 / (refreshHz > 1.0 ? refreshHz : 60.0)))),
      lateNs_(periodNs_ + periodNs_ / 2)
{
}

void FrameStats::add(const FrameSample& s, const gui::FrameTiming& t) noexcept
{
    ++drawn_;
    if (t.damagedPixels == 0)
        ++unchanged_;
    else if (t.damagedPixels > 0 && t.damagedPixels < s.screenPixels)
        ++partial_;
    else if (t.damagedPixels > 0)
        ++full_;
    else
        ++unknown_;
    if (s.intervalNs >= 0)
    {
        interval_.add(s.intervalNs);
        if (s.intervalNs > lateNs_)
        {
            ++late_;
            skipped_ += static_cast<std::uint64_t>((s.intervalNs + periodNs_ / 2) / periodNs_ - 1);
        }
    }
    build_.add(s.buildNs);
    raster_.add(static_cast<std::int64_t>(t.rasterMs * 1e6));
    if (t.damagedPixels != 0) // an unchanged frame presents nothing: its 0 would hide the wait for the display
        present_.add(static_cast<std::int64_t>(t.presentMs * 1e6));
    total_.add(s.totalNs);
    if (t.textureBytes != 0)
        ++textureFrames_;
    textureBytes_ += t.textureBytes;
    textureBytesMax_ = std::max<std::uint64_t>(textureBytesMax_, t.textureBytes);
    textureAllocs_ += static_cast<std::uint64_t>(std::max(t.textureAllocs, 0));
    vertexBytes_ += t.vertexBytes;
    vertexBytesMax_ = std::max<std::uint64_t>(vertexBytesMax_, t.vertexBytes);
}

std::vector<std::string> FrameStats::summary(std::string_view renderer) const
{
    std::vector<std::string> lines;
    if (drawn_ == 0)
        return lines;
    using ull = unsigned long long;
    char line[256];
    std::snprintf(line, sizeof line,
                  "frames: renderer=%.*s drawn=%llu unchanged=%llu partial=%llu full=%llu unknown=%llu "
                  "late=%llu skipped_refreshes=%llu period_us=%llu",
                  static_cast<int>(renderer.size()), renderer.data(), static_cast<ull>(drawn_),
                  static_cast<ull>(unchanged_), static_cast<ull>(partial_), static_cast<ull>(full_),
                  static_cast<ull>(unknown_), static_cast<ull>(late_), static_cast<ull>(skipped_),
                  static_cast<ull>(periodNs_ / 1000));
    lines.emplace_back(line);
    const auto times = [&](const char* stage, const FrameHistogram& h)
    {
        std::snprintf(line, sizeof line, "%s: n=%llu p50_us=%llu p99_us=%llu p999_us=%llu max_us=%llu", stage,
                      static_cast<ull>(h.count()), static_cast<ull>(h.percentileUs(500)),
                      static_cast<ull>(h.percentileUs(990)), static_cast<ull>(h.percentileUs(999)),
                      static_cast<ull>(h.maxUs()));
        lines.emplace_back(line);
    };
    times("frame interval", interval_);
    times("frame build", build_);
    times("frame raster", raster_);
    times("frame present", present_);
    times("frame total", total_);
    std::snprintf(line, sizeof line,
                  "frame upload: texture_frames=%llu texture_bytes_mean=%llu texture_bytes_max=%llu "
                  "texture_allocs=%llu vertex_bytes_mean=%llu vertex_bytes_max=%llu",
                  static_cast<ull>(textureFrames_),
                  static_cast<ull>(textureFrames_ != 0 ? textureBytes_ / textureFrames_ : 0), // per uploading frame
                  static_cast<ull>(textureBytesMax_), static_cast<ull>(textureAllocs_),
                  static_cast<ull>(vertexBytes_ / drawn_), static_cast<ull>(vertexBytesMax_));
    lines.emplace_back(line);
    return lines;
}
} // namespace app
