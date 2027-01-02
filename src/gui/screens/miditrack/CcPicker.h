// Both the MIDI XY pad and the original CC banks use this list. The pad reserves channel-mode CCs.
#pragma once

#include "gui/core/Popup.h"
#include "gui/widgets/CcCard.h"

#include <array>
#include <string>

namespace gui::screens
{
inline void fillCcPicker(ListRequest& req, int current, bool pad)
{
    // A ListItem borrows its label for the entire lifetime of the popup.
    static const auto labels = [] {
        std::array<std::string, 128> out;
        for (int cc = 0; cc < static_cast<int>(out.size()); ++cc)
        {
            std::string_view a, b;
            CcCard::nameOf(cc, a, b);
            auto& text = out[static_cast<std::size_t>(cc)];
            text = "CC " + std::to_string(cc);
            if (!a.empty())
                text.append("    ").append(a);
            if (!b.empty())
                text.append(" ").append(b);
        }
        return out;
    }();
    req.touchScroll = true;
    req.shiftStep = 10;
    const int end = pad ? 120 : static_cast<int>(labels.size());
    req.items.reserve(labels.size());
    if (pad)
        req.items.push_back({"OFF", {}, {}, -1});
    req.current = current + (pad ? 1 : 0);
    for (int cc = 0; cc < end; ++cc)
        req.items.push_back({labels[static_cast<std::size_t>(cc)], {}, {}, cc});
}
} // namespace gui::screens
