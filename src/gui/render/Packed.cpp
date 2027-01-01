#include "gui/render/Packed.h"

#include "zlib.h"

#include <bit>

namespace gui
{
namespace
{
static_assert(std::endian::native == std::endian::little, "the length and the pixels are little-endian words");

constexpr std::size_t kLength = 4, kMost = 64u << 20;

// The length the first word tells, 0 when it cannot be right.
std::size_t lengthOf(std::span<const unsigned char> packed) noexcept
{
    if (packed.size() <= kLength)
        return 0;
    const std::size_t n = packed[0] | std::size_t {packed[1]} << 8 | std::size_t {packed[2]} << 16 |
                          std::size_t {packed[3]} << 24;
    return n <= kMost ? n : 0;
}

bool inflateInto(void* out, std::size_t bytes, std::span<const unsigned char> packed)
{
    auto length = static_cast<uLongf>(bytes);
    return uncompress(static_cast<Bytef*>(out), &length, packed.data() + kLength,
                      static_cast<uLong>(packed.size() - kLength)) == Z_OK &&
           length == bytes;
}
} // namespace

std::vector<unsigned char> unpack(std::span<const unsigned char> packed)
{
    std::vector<unsigned char> out(lengthOf(packed));
    if (out.empty() || ! inflateInto(out.data(), out.size(), packed))
        return {};
    return out;
}

std::vector<std::uint32_t> unpackPicture(std::span<const unsigned char> packed, std::size_t pixels)
{
    if (pixels == 0 || lengthOf(packed) != pixels * sizeof(std::uint32_t))
        return {};
    std::vector<std::uint32_t> out(pixels);
    if (! inflateInto(out.data(), pixels * sizeof(std::uint32_t), packed))
        return {};
    // Each word holds four differences. They are added side by side, and no carry crosses into the next byte.
    std::uint32_t sum = 0;
    for (auto& word : out)
        word = sum = ((sum & 0x7f7f7f7fu) + (word & 0x7f7f7f7fu)) ^ ((sum ^ word) & 0x80808080u);
    return out;
}
} // namespace gui
