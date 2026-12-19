#pragma once

#include <cstdint>

namespace params
{
struct GenCellPreview
{
    int steps = 0;
    std::uint32_t hits = 0; // bit i marks a hit on pulse i
};

// The base rhythm at a seq.gen.cell index. EUCLID and RANDOM have no preset rhythm.
GenCellPreview genCellPreview(int cell) noexcept;
} // namespace params
