// UI thread only. Deck retains the staged lamps and sends its own heartbeat and mute changes.
#pragma once

#include "hal/Input.h"

#include <array>
#include <utility>

namespace platform::imx6::io
{
class PanelLampCache
{
public:
    bool update(hal::Control control, hal::Rgb rgb, std::uint8_t level) noexcept
    {
        auto& old = lamps_[static_cast<std::size_t>(control)];
        if (old.level == level && old.rgb == rgb)
            return false;
        old = {rgb, level};
        dirty_ = true;
        return true;
    }

    void republish() noexcept { dirty_ = true; }
    bool takeChanges() noexcept { return std::exchange(dirty_, false); }

private:
    struct Lamp
    {
        hal::Rgb rgb;
        std::uint8_t level = 0;
    };
    std::array<Lamp, hal::kControlCount> lamps_ {};
    bool dirty_ = true;
};
} // namespace platform::imx6::io
