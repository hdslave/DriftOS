#pragma once

#include <string>
#include <string_view>

namespace gui
{
// Display branding for legacy descriptors and saved project names. Plug-in IDs remain the lookup keys.
inline constexpr std::string_view kFonicPlugin = "io.github.minitonic.minitonic";

inline std::string_view pluginName(std::string_view id, std::string_view name) noexcept
{
    if (id == kFonicPlugin)
        return "Fonic";
    if (name.starts_with("hdslave ") && name.size() > 8)
        name.remove_prefix(8);
    return name.empty() ? id : name;
}

inline std::string_view pluginCredit(std::string_view id, std::string_view vendor) noexcept
{
    return id == kFonicPlugin ? std::string_view("hdslave x nicokaniak") : vendor;
}

inline std::string pluginLabel(std::string_view id, std::string_view name, std::string_view vendor)
{
    std::string label(pluginName(id, name));
    const auto credit = pluginCredit(id, vendor);
    if (! credit.empty())
        label.append(credit == "hdslave" || id == kFonicPlugin ? " * " : " \xC2\xB7 ").append(credit);
    return label;
}
} // namespace gui
