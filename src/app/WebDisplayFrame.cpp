#include "app/WebDisplayFrame.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>

namespace app::web
{
namespace
{
// glReadPixels writes 5:6:5 halfwords in native order; the wire and the page read them little-endian.
static_assert(std::endian::native == std::endian::little);

using Layout = gui::FrameCapture::Layout;

std::uint32_t expand565(unsigned v) noexcept
{
    const unsigned r = v >> 11 & 31, g = v >> 5 & 63, b = v & 31;
    return (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
}

// 0x00RRGGBB of the capture's pixel (x, y), y counted from the top.
template <Layout L>
std::uint32_t pixel(const gui::FrameCapture& in, int x, int y) noexcept
{
    const auto w = static_cast<std::size_t>(in.width);
    if constexpr (L == Layout::Xrgb8888)
        return in.words[static_cast<std::size_t>(y) * w + static_cast<std::size_t>(x)] & 0xFFFFFFu;
    const auto at = static_cast<std::size_t>(in.height - 1 - y) * w + static_cast<std::size_t>(x);
    if constexpr (L == Layout::Rgba8888BottomUp)
    {
        const auto* p = in.bytes() + at * 4;
        return static_cast<std::uint32_t>(p[0]) << 16 | static_cast<std::uint32_t>(p[1]) << 8 | p[2];
    }
    else
    {
        const auto* p = in.bytes() + at * 2;
        return expand565(static_cast<unsigned>(p[0]) | static_cast<unsigned>(p[1]) << 8);
    }
}

void nativeBand(const gui::FrameCapture& in, std::size_t first, std::uint8_t* out)
{
    for (std::size_t r = 0; r < kTile; ++r)
    {
        const auto y = first + r;
        const auto flipped = (kHeight - 1 - y) * kWidth;
        if (in.layout == Layout::Rgb565BottomUp)
        {
            std::memcpy(out + r * kWidth * 2, in.bytes() + flipped * 2, kWidth * 2);
            continue;
        }
        const bool desktop = in.layout == Layout::Xrgb8888;
        const auto* src = in.words.data() + (desktop ? y * kWidth : flipped);
        auto* dst = out + r * kWidth * 4;
        for (std::size_t x = 0; x < kWidth; ++x)
        {
            const auto v = src[x];
            const auto rgba = (desktop ? (v & 255u) << 16 | (v & 0xFF00u) | ((v >> 16) & 255u) : v) |
                              0xFF000000u;
            std::memcpy(dst + x * 4, &rgba, sizeof rgba);
        }
    }
}

// Larger or letterboxed desktop windows: crop to the centred 5:3 canvas and sample the nearest pixels.
template <Layout L>
void sampleBand(const gui::FrameCapture& in, const std::array<int, kWidth>& columns, int cropH, int first,
                std::uint8_t* out)
{
    for (int y = first; y < first + kTile; ++y)
    {
        const int sy = (in.height - cropH) / 2 + static_cast<int>(std::int64_t{y} * cropH / kHeight);
        for (const int sx : columns)
        {
            const auto v = pixel<L>(in, sx, sy);
            *out++ = static_cast<std::uint8_t>(v >> 16);
            *out++ = static_cast<std::uint8_t>(v >> 8);
            *out++ = static_cast<std::uint8_t>(v);
            *out++ = 255;
        }
    }
}

// Fixed strides let the compiler inline the short row comparisons and copies.
template <Wire wire>
int writeBand(int ty, const std::uint8_t* next, const std::uint8_t* base, std::vector<std::uint8_t>& out,
              std::uint8_t* store)
{
    constexpr auto bpp = static_cast<std::size_t>(bytesPerPixel(wire));
    constexpr std::size_t row = kWidth * bpp, tileRow = kTile * bpp, tileBytes = kTile * tileRow;
    if (base != nullptr && std::memcmp(next, base, kTile * row) == 0)
        return 0;
    int count = 0;
    for (int tx = 0; tx < kTilesX; ++tx)
    {
        const auto origin = static_cast<std::size_t>(tx) * tileRow;
        bool changed = base == nullptr;
        for (std::size_t r = 0; ! changed && r < kTile; ++r)
            changed = std::memcmp(next + origin + r * row, base + origin + r * row, tileRow) != 0;
        if (! changed)
            continue;
        const int i = ty * kTilesX + tx;
        out[static_cast<std::size_t>(i / 8)] |= static_cast<std::uint8_t>(1u << (i % 8));
        const auto at = out.size();
        out.resize(at + tileBytes);
        for (std::size_t r = 0; r < kTile; ++r)
        {
            const auto offset = origin + r * row;
            std::memcpy(out.data() + at + r * tileRow, next + offset, tileRow);
            if (store)
                std::memcpy(store + offset, next + offset, tileRow);
        }
        ++count;
    }
    return count;
}

int appendBand(Wire wire, int ty, const std::uint8_t* next, const std::uint8_t* base,
               std::vector<std::uint8_t>& out, std::uint8_t* store = nullptr)
{
    return wire == Wire::Rgb565 ? writeBand<Wire::Rgb565>(ty, next, base, out, store)
                                : writeBand<Wire::Rgba>(ty, next, base, out, store);
}
} // namespace

int FrameEncoder::update(const gui::FrameCapture& in, bool delta)
{
    const int w = in.width, h = in.height;
    if (w < 1 || h < 1)
        return -1;
    const auto pixels = static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h);
    if (in.words.size() < (in.layout == Layout::Rgb565BottomUp ? (pixels + 1) / 2 : pixels))
        return -1;
    const bool native = w == kWidth && h == kHeight;
    const auto format = native && in.layout == Layout::Rgb565BottomUp ? Wire::Rgb565 : Wire::Rgba;
    const bool compare = delta && wire_ == format && image_.size() == imageBytes(format);
    const bool partial = compare && native && in.changed.size() == static_cast<std::size_t>(kTilesY);
    std::array<int, kWidth> columns;
    int cropH = h;
    if (! native)
    {
        const auto cropW = static_cast<int>(std::min<std::int64_t>(w, std::int64_t{h} * kWidth / kHeight));
        cropH = static_cast<int>(std::min<std::int64_t>(h, std::int64_t{w} * kHeight / kWidth));
        if (cropW < 1 || cropH < 1)
            return -1;
        for (int x = 0; x < kWidth; ++x)
            columns[static_cast<std::size_t>(x)] = (w - cropW) / 2 + static_cast<int>(std::int64_t{x} * cropW / kWidth);
    }
    wire_ = format;
    image_.resize(imageBytes(wire_));
    tiles_.reserve(kMaskBytes + image_.size());
    tiles_.assign(kMaskBytes, 0);
    const auto bytes = image_.size() / kTilesY;
    if (compare)
        band_.resize(bytes);
    int count = 0;
    for (int ty = 0; ty < kTilesY; ++ty)
    {
        const auto index = static_cast<std::size_t>(ty);
        if (partial && ! in.changed[index])
            continue;
        auto* stored = image_.data() + index * bytes;
        auto* next = compare ? band_.data() : stored;
        if (native)
            nativeBand(in, index * kTile, next);
        else if (in.layout == Layout::Xrgb8888)
            sampleBand<Layout::Xrgb8888>(in, columns, cropH, ty * kTile, next);
        else if (in.layout == Layout::Rgba8888BottomUp)
            sampleBand<Layout::Rgba8888BottomUp>(in, columns, cropH, ty * kTile, next);
        else
            sampleBand<Layout::Rgb565BottomUp>(in, columns, cropH, ty * kTile, next);
        auto* base = compare ? stored : nullptr;
        count += appendBand(wire_, ty, next, base, tiles_, base);
    }
    return count;
}

void FrameEncoder::whole()
{
    if (! image_.empty())
        encodeTiles(wire_, image_.data(), nullptr, tiles_);
}

int encodeTiles(Wire wire, const std::uint8_t* next, const std::uint8_t* base, std::vector<std::uint8_t>& out)
{
    const auto bytes = imageBytes(wire) / kTilesY;
    out.reserve(kMaskBytes + imageBytes(wire));
    out.assign(kMaskBytes, 0);
    int count = 0;
    for (int ty = 0; ty < kTilesY; ++ty)
    {
        const auto offset = static_cast<std::size_t>(ty) * bytes;
        count += appendBand(wire, ty, next + offset, base ? base + offset : nullptr, out);
    }
    return count;
}

bool applyTiles(Wire wire, const std::uint8_t* tiles, std::size_t size, std::vector<std::uint8_t>& image)
{
    const auto bpp = static_cast<std::size_t>(bytesPerPixel(wire));
    const std::size_t row = kWidth * bpp, tileRow = kTile * bpp, tileBytes = kTile * tileRow;
    const auto marked = [tiles](int i) { return (tiles[i / 8] >> (i % 8) & 1) != 0; };
    if (size < kMaskBytes)
        return false;
    std::size_t count = 0;
    for (int i = 0; i < kTiles; ++i)
        count += marked(i) ? 1 : 0;
    if (size != kMaskBytes + count * tileBytes)
        return false;
    image.resize(imageBytes(wire));
    const auto* source = tiles + kMaskBytes;
    for (int i = 0; i < kTiles; ++i)
        if (marked(i))
        {
            const std::size_t origin = static_cast<std::size_t>(i / kTilesX) * kTile * row +
                                       static_cast<std::size_t>(i % kTilesX) * tileRow;
            for (std::size_t r = 0; r < kTile; ++r, source += tileRow)
                std::memcpy(image.data() + origin + r * row, source, tileRow);
        }
    return true;
}
} // namespace app::web
