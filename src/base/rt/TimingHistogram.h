// Single-writer, fixed-memory timings. Read or reset after the audio thread has stopped.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace base::rt
{
class TimingHistogram
{
public:
    void add(std::int64_t ns) noexcept
    {
        const auto us = static_cast<std::uint64_t>(std::max<std::int64_t>(ns, 0)) / 1000u;
        const auto bin = static_cast<std::size_t>(std::min<std::uint64_t>(us / kBinUs, bins_.size() - 1));
        ++bins_[bin];
        ++count_;
        max_ = std::max(max_, us);
    }

    std::uint64_t percentileUs(unsigned permille) const noexcept
    {
        if (count_ == 0)
            return 0;
        const auto target = (count_ * permille + 999u) / 1000u;
        std::uint64_t seen = 0;
        for (std::size_t i = 0; i + 1 < bins_.size(); ++i)
        {
            seen += bins_[i];
            if (seen >= target)
                return std::min(max_, (i + 1) * kBinUs - 1);
        }
        return max_; // Upper bound for the overflow bin.
    }

    std::uint64_t count() const noexcept { return count_; }
    std::uint64_t maxUs() const noexcept { return max_; }

private:
    static constexpr std::uint64_t kBinUs = 25;
    std::array<std::uint32_t, 512> bins_ {};
    std::uint64_t count_ = 0, max_ = 0;
};
} // namespace base::rt
