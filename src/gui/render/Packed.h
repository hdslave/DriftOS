// What the program carries inside (the glyph atlas, the themes' backdrops) is packed by tools/gen/pack_asset.py: every
// start reads the whole program from the stick. Unpacking takes the unit some tens of milliseconds for each, so the start
// does it on a worker, before the first picture needs them (app/Bootstrap.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace gui
{
// What was packed. Empty when the bytes are damaged.
std::vector<unsigned char> unpack(std::span<const unsigned char> packed);
// A picture of `pixels` words 0xAARRGGBB (--picture). Empty when the bytes are damaged or hold another number of pixels.
std::vector<std::uint32_t> unpackPicture(std::span<const unsigned char> packed, std::size_t pixels);
} // namespace gui
