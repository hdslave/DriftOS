#pragma once

#include <cstddef>
#include <string_view>

namespace plugin::clap
{
// Consume a JSON number at the current position and return its spelling. The caller checks the following delimiter.
inline std::string_view jsonNumber(std::string_view text, std::size_t& pos) noexcept
{
    const auto from = pos;
    const auto digit = [&] { return pos < text.size() && text[pos] >= '0' && text[pos] <= '9'; };
    const auto digits = [&] {
        const auto first = pos;
        while (digit())
            ++pos;
        return first != pos;
    };
    if (pos < text.size() && text[pos] == '-')
        ++pos;
    if (! digit())
        return {};
    if (text[pos] == '0')
        ++pos;
    else
        digits();
    if (pos < text.size() && text[pos] == '.')
    {
        ++pos;
        if (! digits())
            return {};
    }
    if (pos < text.size() && (text[pos] == 'e' || text[pos] == 'E'))
    {
        ++pos;
        if (pos < text.size() && (text[pos] == '+' || text[pos] == '-'))
            ++pos;
        if (! digits())
            return {};
    }
    return text.substr(from, pos - from);
}
} // namespace plugin::clap
