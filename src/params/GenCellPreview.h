#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace params
{
struct GenCellPreview
{
    int steps = 0;
    std::uint32_t hits = 0; // bit i marks a hit on pulse i
};

// The base rhythm at a seq.gen.cell index. EUCLID and RANDOM have no preset rhythm.
GenCellPreview genCellPreview(int cell) noexcept;

// The rhythm library as pages of seq.gen.cell indices, one page per region of the world.
std::span<const std::string_view> genRegions() noexcept;
std::span<const std::uint8_t> genRegionCells(int region) noexcept;
int genCellRegion(int cell) noexcept;
// The cell `detents` further through all pages, stopping at the ends.
int genCellTurn(int cell, int detents) noexcept;
} // namespace params
