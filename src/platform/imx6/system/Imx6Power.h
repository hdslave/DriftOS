// The unit's power (plan §13.1): the hardware mute is the panel frame's HardMute bit; the dimmed screen of the screen
// saver is the backlight. The standby itself is the boot menu's: the app saves, mutes the outputs and exits with the
// handoff (app/StandbyHandoff.h); the launcher unmounts the stick, then sends the panel the standby bit that its
// microcontroller takes as the answer to the POWER request.
#pragma once

#include "hal/System.h"

namespace platform::imx6
{
namespace io
{
class PanelLink;
}
class Imx6Display;

class Imx6Power final : public hal::Power
{
public:
    Imx6Power(io::PanelLink* panel, Imx6Display* display) : panel_(panel), display_(display) {}
    void muteOutputs(bool on) noexcept override;
    void setScreenDimmed(bool on) override;

private:
    io::PanelLink* panel_; // null: no panel link (panel=0)
    Imx6Display* display_;
};
} // namespace platform::imx6
