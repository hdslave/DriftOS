// States as Foundry and Palette write them, for the tests of the files that they name.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace filestates
{
inline constexpr const char* kFoundry = "com.hdslave.foundry";
inline constexpr const char* kPalette = "io.github.hdslave.palette";

inline void number(std::string& out, std::uint64_t value, int bytes)
{
    for (int i = 0; i < bytes; ++i)
        out += static_cast<char>(value >> (8 * i) & 0xFF);
}

// `waves`: the drum and the name of its WAV. None: the settings end before them.
inline std::string foundry(const std::vector<std::pair<int, std::string>>& waves, std::uint32_t version = 1)
{
    std::string out = "FNDY";
    number(out, version, 4);
    number(out, 2, 4);
    for (int i = 0; i < 2; ++i)
        number(out, 0x3F80'0000'0000'0007u + static_cast<unsigned>(i), 8);
    if (waves.empty())
        return out;
    out += "WAVE";
    number(out, 1, 4);
    number(out, waves.size(), 4);
    for (const auto& [drum, name] : waves)
    {
        number(out, static_cast<std::uint64_t>(drum), 2);
        number(out, name.size(), 2);
        out += name;
    }
    return out;
}

inline std::string palette(const std::string& name, const char* tag = "PL")
{
    std::string out;
    number(out, 5, 1);
    number(out, 3, 2);
    for (int i = 0; i < 3; ++i)
    {
        number(out, static_cast<std::uint64_t>(i), 4);
        number(out, 0x3FF0'0000'0000'0000u, 8);
    }
    out += tag;
    number(out, 0x0305, 2); // the program
    out += "abc";           // the colours
    number(out, name.size(), 2);
    return out + name;
}

inline std::span<const std::byte> bytes(std::string_view text)
{
    return std::as_bytes(std::span(text.data(), text.size()));
}
inline std::string text(std::span<const std::byte> bytes)
{
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}
} // namespace filestates
