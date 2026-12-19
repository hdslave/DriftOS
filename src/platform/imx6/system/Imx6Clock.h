#pragma once

#include "hal/Clock.h"

namespace platform::imx6
{
// The RTC may keep running while the sampler is restarted with the unit powered.
class Imx6Clock final : public hal::Clock
{
public:
    Imx6Clock() noexcept;
    std::int64_t monotonicNs() const noexcept override { return system_.monotonicNs(); }
    std::int64_t wallNs() const noexcept override { return system_.wallNs(); }
    bool wallTrusted() const noexcept override { return system_.wallTrusted(); }
    bool canSetWall() const noexcept override { return true; }
    bool setWallNs(std::int64_t ns, bool fromNetwork) noexcept override;
    void sleepUntilNs(std::int64_t deadline) noexcept override { system_.sleepUntilNs(deadline); }

private:
    hal::SystemClock system_ {true};
};
} // namespace platform::imx6
