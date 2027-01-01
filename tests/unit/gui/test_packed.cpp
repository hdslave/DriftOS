// The packed artwork inside the program (gui/render/Packed.h, tools/gen/pack_asset.py).
#include "gui/render/Packed.h"

#include "zlib.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace
{
std::vector<unsigned char> packed(const std::vector<unsigned char>& bytes)
{
    auto length = compressBound(static_cast<uLong>(bytes.size()));
    std::vector<unsigned char> out(4 + length);
    REQUIRE(compress2(out.data() + 4, &length, bytes.data(), static_cast<uLong>(bytes.size()), 9) == Z_OK);
    out.resize(4 + length);
    for (std::size_t i = 0; i < 4; ++i)
        out[i] = static_cast<unsigned char>(bytes.size() >> (8 * i));
    return out;
}

// As the tool does it: each byte but the first four less the one four before it.
std::vector<unsigned char> differences(const std::vector<std::uint32_t>& pixels)
{
    std::vector<unsigned char> bytes(pixels.size() * 4);
    std::memcpy(bytes.data(), pixels.data(), bytes.size());
    for (std::size_t i = bytes.size(); i-- > 4;)
        bytes[i] = static_cast<unsigned char>(bytes[i] - bytes[i - 4]);
    return bytes;
}
} // namespace

TEST_CASE("packed artwork: the bytes come back", "[gui][packed]")
{
    std::vector<unsigned char> bytes(70001);
    std::uint32_t x = 1;
    for (std::size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = static_cast<unsigned char>(i % 1000 < 700 ? 0 : (x = x * 1664525u + 1013904223u) >> 24);
    const auto p = packed(bytes);
    CHECK(p.size() < bytes.size());
    CHECK(gui::unpack(p) == bytes);
}

TEST_CASE("packed artwork: a picture's channels wrap by themselves", "[gui][packed]")
{
    // Every step a channel can take, beside channels that stay, rise and fall.
    std::vector<std::uint32_t> pixels {0xff000000u, 0x00ffffffu, 0xff000000u, 0x80808080u, 0x7f7f7f7fu, 0x01ff01ffu};
    for (std::uint32_t a = 0; a < 256; a += 5)
        for (std::uint32_t b = 0; b < 256; ++b)
            pixels.push_back((a << 24) | (b << 16) | ((255 - b) << 8) | ((a * b) & 255u));
    const auto p = packed(differences(pixels));
    CHECK(gui::unpackPicture(p, pixels.size()) == pixels);
    CHECK(gui::unpackPicture(p, pixels.size() - 1).empty()); // another size than the program expects
    CHECK(gui::unpackPicture(p, pixels.size() + 1).empty());
}

TEST_CASE("packed artwork: damage gives nothing", "[gui][packed]")
{
    const std::vector<unsigned char> bytes(4096, 7);
    const auto good = packed(bytes);
    REQUIRE(gui::unpack(good) == bytes);
    const std::span all {good};
    for (const std::size_t n : {std::size_t {0}, std::size_t {3}, std::size_t {4}, std::size_t {5}, good.size() - 1})
    {
        CHECK(gui::unpack(all.first(n)).empty());
        CHECK(gui::unpackPicture(all.first(n), bytes.size() / 4).empty());
    }
    auto bad = good;
    bad[good.size() - 1] ^= 1; // the checksum
    CHECK(gui::unpack(bad).empty());
    for (const unsigned char length : {0x00, 0x08, 0x20}) // other lengths than the stream holds
    {
        bad = good;
        bad[1] = length;
        CHECK(gui::unpack(bad).empty());
    }
    bad = good;
    bad[3] = 0xff; // a length that no picture has: refused before memory is taken for it
    CHECK(gui::unpack(bad).empty());
}
