#include "plugin/clap/OwnSequencer.h"

#include <algorithm>
#include <string_view>

namespace plugin::clap
{
namespace
{
char lower(char c) noexcept
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool reads(std::string_view text, std::string_view word) noexcept
{
    return std::ranges::equal(text, word, {}, lower);
}

bool readsPattern(std::string_view text) noexcept
{
    return reads(text, "sequence") || reads(text, "sequencer") || reads(text, "pattern");
}

bool inSequencer(std::string_view module) noexcept
{
    constexpr std::string_view kName = "sequencer";
    return module.size() >= kName.size() && reads(module.substr(module.size() - kName.size()), kName);
}
} // namespace

OwnSequencer ownSequencer(std::span<const ParamInfo> params, const ParamText& text)
{
    for (const auto& p : params)
    {
        if (! p.stepped() || p.readOnly() || p.maxValue - p.minValue != 1.0)
            continue;
        const auto low = text(p.id, p.minValue), high = text(p.id, p.maxValue);
        const bool module = inSequencer(p.module);
        const auto splits = [&](std::string_view pattern, std::string_view notes)
        {
            return (readsPattern(pattern) && reads(notes, "notes")) ||
                   (module && reads(pattern, "run") && reads(notes, "stop"));
        };
        if (splits(low, high))
            return {p.id, p.minValue, p.maxValue};
        if (splits(high, low))
            return {p.id, p.maxValue, p.minValue};
    }
    return {};
}

OwnSequencer ownSequencer(const Instance& plugin)
{
    return ownSequencer(plugin.params(), [&](clap_id id, double value) { return plugin.valueText(id, value); });
}
} // namespace plugin::clap
