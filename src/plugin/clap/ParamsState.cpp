#include "plugin/clap/ParamsState.h"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <system_error>

namespace plugin::clap
{
namespace
{
struct Reader
{
    std::string_view s;
    std::size_t at = 0;
    void space() noexcept
    {
        while (at < s.size() && (s[at] == ' ' || s[at] == '\t' || s[at] == '\n' || s[at] == '\r'))
            ++at;
    }
    bool take(char c) noexcept
    {
        space();
        if (at >= s.size() || s[at] != c)
            return false;
        ++at;
        return true;
    }
    std::string_view number() noexcept
    {
        space();
        const std::size_t from = at;
        const auto digit = [&] { return at < s.size() && s[at] >= '0' && s[at] <= '9'; };
        const auto digits = [&] {
            const auto first = at;
            while (digit())
                ++at;
            return first != at;
        };
        if (at < s.size() && s[at] == '-')
            ++at;
        if (! digit())
            return {};
        if (s[at] == '0')
            ++at;
        else
            digits();
        if (at < s.size() && s[at] == '.')
        {
            ++at;
            if (! digits())
                return {};
        }
        if (at < s.size() && (s[at] == 'e' || s[at] == 'E'))
        {
            ++at;
            if (at < s.size() && (s[at] == '+' || s[at] == '-'))
                ++at;
            if (! digits())
                return {};
        }
        return s.substr(from, at - from);
    }
};

struct Decimal
{
    explicit Decimal(std::string_view number)
    {
        negative = number.front() == '-';
        if (negative)
            number.remove_prefix(1);
        const auto exponentAt = number.find_first_of("eE");
        coefficient = number.substr(0, exponentAt);
        const auto point = coefficient.find('.');
        wholeDigits = static_cast<std::int64_t>(point == std::string_view::npos ? coefficient.size() : point);
        if (exponentAt != std::string_view::npos)
        {
            auto exponentText = number.substr(exponentAt + 1);
            if (exponentText.front() == '+')
                exponentText.remove_prefix(1);
            int exponent = 0;
            if (std::from_chars(exponentText.data(), exponentText.data() + exponentText.size(), exponent).ec !=
                std::errc())
                exponent = exponentText.front() == '-' ? std::numeric_limits<int>::min() : std::numeric_limits<int>::max();
            wholeDigits += exponent;
        }
    }

    bool hasFraction() const
    {
        std::int64_t position = 0;
        for (const char c : coefficient)
            if (c != '.' && position++ >= wholeDigits && c != '0')
                return true;
        return false;
    }

    std::string_view coefficient;
    std::int64_t wholeDigits = 0;
    bool negative = false;
};
} // namespace

std::string encodeParamsState(std::span<const ParamValue> values)
{
    std::string out(kParamsStatePrefix);
    out += '[';
    bool first = true;
    for (const auto& p : values)
    {
        if (! std::isfinite(p.value))
            continue;
        if (! first)
            out += ", ";
        first = false;
        out += '[';
        out += std::to_string(p.id);
        out += ", ";
        char number[64];
        const auto end = std::to_chars(number, number + sizeof number, p.value, std::chars_format::general,
                                       std::numeric_limits<double>::max_digits10).ptr;
        out.append(number, end);
        out += ']';
    }
    out += ']';
    return out;
}

bool isParamsState(std::span<const std::byte> bytes) noexcept
{
    return bytes.size() >= kParamsStatePrefix.size() &&
           std::memcmp(bytes.data(), kParamsStatePrefix.data(), kParamsStatePrefix.size()) == 0;
}

bool decodeParamsState(std::string_view text, std::vector<ParamValue>& out)
{
    out.clear();
    if (text.substr(0, kParamsStatePrefix.size()) != kParamsStatePrefix)
        return false;
    Reader r = {text.substr(kParamsStatePrefix.size())};
    const auto fail = [&out]
    {
        out.clear();
        return false;
    };
    if (! r.take('['))
        return fail();
    if (! r.take(']'))
        for (;;)
        {
            if (! r.take('['))
                return fail();
            const auto idText = r.number();
            if (idText.empty() || ! r.take(','))
                return fail();
            const auto valueText = r.number();
            if (valueText.empty() || ! r.take(']'))
                return fail();
            double id = 0.0, value = 0.0;
            if (std::from_chars(valueText.data(), valueText.data() + valueText.size(), value).ec != std::errc())
            {
                // The JSON grammar was already checked. A number outside the double range can still be clamped.
                const Decimal decimal(valueText);
                std::int64_t leadingZeros = 0;
                for (const char c : decimal.coefficient)
                {
                    if (c != '0' && c != '.')
                        break;
                    leadingZeros += c == '0';
                }
                value = decimal.wholeDigits <= leadingZeros ? 0.0 : std::numeric_limits<double>::max();
                if (decimal.negative)
                    value = -value;
            }
            if (std::from_chars(idText.data(), idText.data() + idText.size(), id).ec == std::errc() &&
                id >= 0.0 && id <= static_cast<double>(UINT32_MAX) && ! Decimal(idText).hasFraction())
                out.push_back({static_cast<clap_id>(id), value});
            if (r.take(']'))
                break;
            if (! r.take(','))
                return fail();
        }
    r.space();
    return r.at == r.s.size() ? true : fail();
}
} // namespace plugin::clap
