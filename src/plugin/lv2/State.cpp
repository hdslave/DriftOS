#include "plugin/lv2/State.h"

#include <array>
#include <bit>
#include <cmath>
#include <string_view>

namespace plugin::lv2
{
namespace
{
constexpr std::string_view kMagic = "SP16lv2-2";
constexpr std::string_view kLegacyMagic = "SP16lv2-1";
constexpr std::uint32_t kMaxControls = 256;
constexpr std::uint32_t kMaxProperties = 512;
constexpr std::uint32_t kMaxUri = 4096;

bool writeAll(const clap_ostream_t& stream, const void* bytes, std::size_t size)
{
    auto* at = static_cast<const std::byte*>(bytes);
    while (size != 0)
    {
        const auto n = stream.write(&stream, at, size);
        if (n <= 0 || static_cast<std::uint64_t>(n) > size)
            return false;
        at += n;
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

bool writeNumber(const clap_ostream_t& stream, std::uint32_t n)
{
    const std::array<std::uint8_t, 4> bytes{static_cast<std::uint8_t>(n), static_cast<std::uint8_t>(n >> 8u),
                                            static_cast<std::uint8_t>(n >> 16u), static_cast<std::uint8_t>(n >> 24u)};
    return writeAll(stream, bytes.data(), bytes.size());
}

template <typename Buffer> bool writeBuffer(const clap_ostream_t& stream, const Buffer& data)
{
    return data.size() <= kStateBytes && writeNumber(stream, static_cast<std::uint32_t>(data.size())) &&
           writeAll(stream, data.data(), data.size());
}

class Reader
{
public:
    explicit Reader(const clap_istream_t& stream) : stream_(stream) {}
    bool read(void* out, std::size_t size)
    {
        if (size > remaining_)
            return false;
        remaining_ -= size;
        auto* at = static_cast<std::byte*>(out);
        while (size != 0)
        {
            const auto n = stream_.read(&stream_, at, size);
            if (n <= 0 || static_cast<std::uint64_t>(n) > size)
                return false;
            at += n;
            size -= static_cast<std::size_t>(n);
        }
        return true;
    }
    bool number(std::uint32_t& out)
    {
        std::array<std::uint8_t, 4> bytes{};
        if (! read(bytes.data(), bytes.size()))
            return false;
        out = static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8u) |
              (static_cast<std::uint32_t>(bytes[2]) << 16u) | (static_cast<std::uint32_t>(bytes[3]) << 24u);
        return true;
    }
    template <typename Buffer> bool buffer(Buffer& out, std::size_t maximum)
    {
        std::uint32_t size = 0;
        if (! number(size) || size > maximum || size > remaining_)
            return false;
        out.resize(size);
        return read(out.data(), size);
    }

private:
    const clap_istream_t& stream_;
    std::size_t remaining_ = kStateBytes;
};
} // namespace

bool writeState(const clap_ostream_t& stream, const State& state)
{
    if (state.controls.size() > kMaxControls || state.properties.size() > kMaxProperties ||
        ! writeAll(stream, kMagic.data(), kMagic.size()) ||
        ! writeNumber(stream, static_cast<std::uint32_t>(state.controls.size())))
        return false;
    for (const auto& [symbol, value] : state.controls)
        if (symbol.empty() || symbol.size() > kMaxUri || ! std::isfinite(value) ||
            ! writeBuffer(stream, symbol) || ! writeNumber(stream, std::bit_cast<std::uint32_t>(value)))
            return false;
    if (! writeNumber(stream, static_cast<std::uint32_t>(state.properties.size())))
        return false;
    for (const auto& [key, prop] : state.properties)
        if (! writeBuffer(stream, key) || ! writeBuffer(stream, prop.type) || ! writeBuffer(stream, prop.bytes))
            return false;
    return true;
}

bool readState(const clap_istream_t& stream, State& state)
{
    Reader reader(stream);
    std::array<char, kMagic.size()> magic{};
    std::uint32_t count = 0;
    if (! reader.read(magic.data(), magic.size()))
        return false;
    const std::string_view version(magic.data(), magic.size());
    if (version == kMagic)
    {
        if (! reader.number(count) || count > kMaxControls)
            return false;
        for (std::uint32_t i = 0; i < count; ++i)
        {
            std::string symbol;
            std::uint32_t bits = 0;
            if (! reader.buffer(symbol, kMaxUri) || symbol.empty() || symbol.find('\0') != std::string::npos ||
                ! reader.number(bits))
                return false;
            const float value = std::bit_cast<float>(bits);
            if (! std::isfinite(value) || ! state.controls.emplace(std::move(symbol), value).second)
                return false;
        }
    }
    else if (version != kLegacyMagic || ! reader.buffer(state.legacyControls, kStateBytes) ||
             state.legacyControls.empty())
        return false;

    if (! reader.number(count) || count > kMaxProperties)
        return false;
    for (std::uint32_t i = 0; i < count; ++i)
    {
        std::string key;
        StateProperty prop;
        if (! reader.buffer(key, kMaxUri) || key.empty() || key.find('\0') != std::string::npos ||
            ! reader.buffer(prop.type, kMaxUri) || prop.type.empty() || prop.type.find('\0') != std::string::npos ||
            ! reader.buffer(prop.bytes, kStateBytes) || prop.bytes.empty() ||
            ! state.properties.emplace(std::move(key), std::move(prop)).second)
            return false;
    }
    std::byte trailing{};
    return stream.read(&stream, &trailing, 1) == 0;
}
} // namespace plugin::lv2
