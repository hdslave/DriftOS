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
    // ns / 1000 for a time that is not negative: a 32-bit division by a constant while it fits 32 bits (4.29 s),
    // which the compiler turns into a multiplication. A 64-bit division is a library routine on the unit, and this
    // runs on the thread it measures.
    static constexpr std::uint64_t microseconds(std::int64_t ns) noexcept
    {
        if (ns <= 0)
            return 0;
        if (ns <= 0xffffffffLL)
            return static_cast<std::uint32_t>(ns) / 1000u;
        return static_cast<std::uint64_t>(ns) / 1000u;
    }

    void add(std::int64_t ns) noexcept
    {
        const auto us = microseconds(ns);
        const std::uint64_t last = bins_.size() - 1;
        // us / kBinUs held to the last bin: the same, by a 32-bit division where the time is short of it.
        const auto bin = static_cast<std::size_t>(
            us < last * kBinUs ? static_cast<std::uint32_t>(us) / static_cast<std::uint32_t>(kBinUs) : last);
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
