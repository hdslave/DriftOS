// The boot menu's standby handoff (see StandbyHandoff.h).
#include "app/StandbyHandoff.h"

#include "base/Log.h"

#include <filesystem>
#include <fstream>
#include <utility>

namespace app
{
StandbyHandoff::StandbyHandoff(std::string receipt)
    : receipt_(std::move(receipt)), offered_(! receipt_.empty() && std::filesystem::path(receipt_).is_absolute())
{
}

base::Result<void> StandbyHandoff::prepare(const Persist& persist)
{
    ready_ = false;
    if (! offered_) // nothing would release the stick before the power goes
        return base::Result<void>::failure("Update Boot menu to enable safe power-off",
                                           std::string(kVariable) + " not set by the launcher");
    if (persist)
        if (auto r = persist(); ! r)
            return r;
    {
        std::ofstream out(receipt_, std::ios::binary | std::ios::trunc); // an empty file: its existence is the message
        ready_ = out.is_open() && out.flush();
    }
    if (! ready_)
        return base::Result<void>::failure("Could not send the power-off request to Boot menu", receipt_);
    APP_LOG_INFO("app", "standby: everything written and checked; the boot menu switches the unit off (%s)",
                 receipt_.c_str());
    return {};
}
} // namespace app
