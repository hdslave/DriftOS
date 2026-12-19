#pragma once

#include <algorithm>
#include <cctype>
#include <string_view>

namespace base
{
enum class FileOrder { AToZ, ZToA, Smallest, Largest, Sequence };
inline constexpr std::string_view kFileOrderLabels[] = {"A→Z", "Z→A", "SMALLEST", "LARGEST", "TIME"};
inline constexpr std::string_view kFileOrderChoices[] = {"NAME   A → Z", "NAME   Z → A", "SIZE   SMALLEST FIRST",
                                                        "SIZE   LARGEST FIRST", "TIME"};

inline FileOrder fileOrder(int index) noexcept
{
    return static_cast<FileOrder>(std::clamp(index, 0, static_cast<int>(FileOrder::Sequence)));
}

// Natural order without case, with a deterministic tie-break for case and leading zeros.
inline int compareNatural(std::string_view a, std::string_view b) noexcept
{
    std::size_t i = 0, j = 0;
    while (i < a.size() && j < b.size())
    {
        const auto ca = static_cast<unsigned char>(a[i]), cb = static_cast<unsigned char>(b[j]);
        if (std::isdigit(ca) && std::isdigit(cb))
        {
            std::size_t ie = i, je = j;
            while (ie < a.size() && a[ie] == '0')
                ++ie;
            while (je < b.size() && b[je] == '0')
                ++je;
            std::size_t ia = ie, jb = je;
            while (ia < a.size() && std::isdigit(static_cast<unsigned char>(a[ia])))
                ++ia;
            while (jb < b.size() && std::isdigit(static_cast<unsigned char>(b[jb])))
                ++jb;
            if (ia - ie != jb - je) // more significant digits = larger
                return ia - ie < jb - je ? -1 : 1;
            if (const int c = a.substr(ie, ia - ie).compare(b.substr(je, jb - je)); c != 0)
                return c;
            i = ia, j = jb;
            continue;
        }
        const int la = std::tolower(ca), lb = std::tolower(cb);
        if (la != lb)
            return la < lb ? -1 : 1;
        ++i, ++j;
    }
    if (i < a.size() || j < b.size())
        return i < a.size() ? 1 : -1;
    return a.compare(b); // equal without case / leading zeros: a stable, total order
}

} // namespace base
