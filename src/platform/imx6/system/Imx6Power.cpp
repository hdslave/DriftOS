// The unit's power (see Imx6Power.h).
#include "platform/imx6/system/Imx6Power.h"

#include "platform/imx6/display/Imx6Display.h"
#include "platform/imx6/io/PanelLink.h"

namespace platform::imx6
{
void Imx6Power::muteOutputs(bool on) noexcept
{
    if (panel_ != nullptr)
        panel_->hardMute(on);
}

void Imx6Power::setScreenDimmed(bool on)
{
    if (display_ != nullptr)
        display_->setDimmed(on);
}
} // namespace platform::imx6
