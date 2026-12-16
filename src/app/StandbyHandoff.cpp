// The boot menu's standby handoff (see StandbyHandoff.h).
#include "app/StandbyHandoff.h"

#include "base/Log.h"
#include "base/os/File.h"

#include <filesystem>
#include <utility>

namespace app
{
StandbyHandoff::StandbyHandoff(std::string receipt, std::string_view protocol)
    : receipt_(std::move(receipt)), offered_(! receipt_.empty() && std::filesystem::path(receipt_).is_absolute())
{
    if (! offered_)
        return;
    if (protocol == "2")
        mode_ = Mode::Panel;
    else if (protocol == "1")
        mode_ = Mode::Timer;
    else if (! protocol.empty())
        mode_ = Mode::Unsupported; // only a launcher without a protocol gets an empty legacy receipt
}

bool StandbyHandoff::savePanel(std::span<const std::uint8_t> frame) const
{
    // Both timer protocols require a complete SP-16 frame to be running before the app exits.
    if (! ready_ || ! keepTimer() || frame.size() != 128)
        return false;
    return ! preservePanel() || base::os::writeFileSynced(receipt_ + ".panel", std::as_bytes(frame)).ok();
}

base::Result<void> StandbyHandoff::prepare(const Persist& persist, bool byKey)
{
    ready_ = false;
    if (! offered_) // nothing would release the stick before the power goes
        return base::Result<void>::failure("Update Boot menu to enable safe power-off",
                                           std::string(kVariable) + " not set by the launcher");
    if (mode_ == Mode::Unsupported)
        return base::Result<void>::failure("Unsupported Boot menu power-off protocol", kKeepTimerVariable);
    if (persist)
        if (auto r = persist(); ! r)
            return r;
    std::string_view marker;
    if (preservePanel())
        marker = byKey ? "panel-power\n" : "panel-software\n";
    else if (keepTimer())
        marker = "keep-timer\n";
    ready_ = base::os::writeFileSynced(receipt_, std::as_bytes(std::span(marker))).ok();
    if (! ready_)
        return base::Result<void>::failure("Could not send the power-off request to Boot menu", receipt_);
    APP_LOG_INFO("app", "standby: storage checks complete, power-off receipt ready (%s)", receipt_.c_str());
    return {};
}
} // namespace app
