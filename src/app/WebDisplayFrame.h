// Web Display frames: the screen as the viewer receives it.
//
// A capture (gui::FrameCapture, in the renderer's own layout) becomes an 800 x 480 wire image, top row first: 5:6:5
// little-endian halfwords when the capture is a 16-bit window of that size (the unit's LCD, so nothing is lost), else
// R, G, B, 255 bytes. The viewer is sent tiles: a mask of kTiles bits (tile i = row i / kTilesX, column i % kTilesX,
// bit i % 8 of byte i / 8), then each marked tile's kTile rows, in tile order. A frame sent against the viewer's last
// frame carries only the tiles that differ from it; a whole frame marks every tile.
#pragma once

#include "gui/render/Renderer.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace app::web
{
inline constexpr int kWidth = 800, kHeight = 480, kTile = 16;
inline constexpr int kTilesX = kWidth / kTile, kTilesY = kHeight / kTile, kTiles = kTilesX * kTilesY;
inline constexpr std::size_t kMaskBytes = (kTiles + 7) / 8;
static_assert(kWidth % kTile == 0 && kHeight % kTile == 0);
static_assert(gui::FrameCapture::kBand == kTile); // a capture's band of the unit's screen is one row of tiles

enum class Wire : std::uint8_t
{
    Rgb565,
    Rgba
};

constexpr int bytesPerPixel(Wire wire) noexcept
{
    return wire == Wire::Rgb565 ? 2 : 4;
}
constexpr std::size_t imageBytes(Wire wire) noexcept
{
    return static_cast<std::size_t>(kWidth) * kHeight * static_cast<std::size_t>(bytesPerPixel(wire));
}

// The worker holds one wire image. Only one capture can be pending, so it can advance that image as it
// compares each band. On a missed reply re-encode the current image whole before taking another capture.
class FrameEncoder
{
public:
    // Returns the tile count, or -1 for a malformed capture. With delta, the previous image has been sent.
    int update(const gui::FrameCapture& in, bool delta);
    void whole();
    Wire wire() const noexcept { return wire_; }
    const std::vector<std::uint8_t>& image() const noexcept { return image_; }
    std::span<std::uint8_t> tiles() noexcept { return tiles_; }

private:
    Wire wire_ = Wire::Rgba;
    std::vector<std::uint8_t> image_, tiles_, band_;
};

// Writes the mask and the tiles of next that differ from base (every tile when base is null).
int encodeTiles(Wire wire, const std::uint8_t* next, const std::uint8_t* base, std::vector<std::uint8_t>& out);

// The viewer's side, as the page does it (tests): applies tiles to a wire image. False when the size does not match
// the mask.
bool applyTiles(Wire wire, const std::uint8_t* tiles, std::size_t size, std::vector<std::uint8_t>& image);
} // namespace app::web
