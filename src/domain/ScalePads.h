// The SCALE pads played last, for the steps they go on (Performer: a pad and then a step key, a step key held and a
// pad), and the steps held at a pad hit as the shell reports them.
#pragma once

#include "base/Limits.h"
#include "base/StepMask.h"
#include "domain/StepEdits.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace domain
{
// Pads (0–15) in the order they were hit; a pad hit again moves to the end.
class PlayedPads
{
public:
    // The pads still held stay with the one hit now (a chord); the others are forgotten.
    void hit(int pad) noexcept
    {
        keep(down_);
        down_ |= bit(pad);
        add(pad);
    }
    void release(int pad) noexcept { down_ &= ~bit(pad); }
    void add(int pad) noexcept
    {
        keep(~bit(pad));
        pads_[count_++] = pad;
    }
    void clear() noexcept { *this = {}; }
    std::span<const int> pads() const noexcept { return {pads_.data(), count_}; }

private:
    static constexpr std::uint32_t bit(int pad) noexcept { return 1u << (pad & (base::kPads - 1)); }
    void keep(std::uint32_t mask) noexcept
    {
        std::size_t n = 0;
        for (std::size_t i = 0; i < count_; ++i)
            if ((mask & bit(pads_[i])) != 0)
                pads_[n++] = pads_[i];
        count_ = n;
    }
    std::array<int, base::kPads> pads_ {};
    std::size_t count_ = 0;
    std::uint32_t down_ = 0;
};

// The steps held when a pad is hit. `entered`: those the hold itself set. `hold` counts the holds, from the first step
// pressed to the last one let go: the pads hit during one add up to a chord.
struct HeldSteps
{
    TrackPattern at;
    base::StepMask steps, entered;
    std::uint32_t hold = 0;
};
} // namespace domain
