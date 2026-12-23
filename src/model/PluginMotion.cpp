#include "model/PluginMotion.h"

#include "base/Limits.h"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace model::pluginmotion
{
namespace
{
constexpr std::string_view kPrefix = "plugin:";

template <typename T>
bool number(std::string_view text, T& out) noexcept
{
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
    return error == std::errc {} && end == text.data() + text.size();
}
} // namespace

std::optional<std::uint32_t> Address::id() const noexcept
{
    std::uint32_t value = 0;
    if (parameter.empty() || ! number(parameter, value))
        return std::nullopt;
    return value;
}

bool isKey(std::string_view key) noexcept { return key.starts_with(kPrefix); }

std::string key(int insert, std::string_view plugin, std::string_view parameter)
{
    std::string out(kPrefix);
    out += std::to_string(insert);
    out += ':';
    out += plugin;
    out += ':';
    out += parameter;
    return out;
}

std::string key(int insert, std::string_view plugin, std::uint32_t parameter)
{
    return key(insert, plugin, std::to_string(parameter));
}

std::optional<Address> parse(std::string_view key) noexcept
{
    if (! isKey(key))
        return std::nullopt;
    key.remove_prefix(kPrefix.size());
    const auto first = key.find(':'), last = key.rfind(':');
    Address a;
    if (first == std::string_view::npos || last <= first || ! number(key.substr(0, first), a.insert) || a.insert < -1 ||
        a.insert >= base::kInsertsPerTrack)
        return std::nullopt;
    a.plugin = key.substr(first + 1, last - first - 1);
    a.parameter = key.substr(last + 1);
    if (a.plugin.empty() || a.parameter.empty())
        return std::nullopt;
    return a;
}

double Target::clamp(double value) const noexcept
{
    value = std::clamp(value, low, std::max(low, high));
    return stepped ? std::round(value) : value;
}

void describe(MotionLane& lane, const Target& target)
{
    lane.device = target.device;
    lane.name = target.name;
    lane.low = target.low;
    lane.high = target.high;
    lane.stepped = target.stepped;
}

Target targetOf(const MotionLane& lane)
{
    return {lane.param, lane.device, lane.name, lane.low, lane.high, lane.stepped};
}
} // namespace model::pluginmotion
