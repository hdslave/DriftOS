// The launcher's standby handoff (see StandbyHandoff.h).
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

StandbyHandoff::Request StandbyHandoff::takeRequest(bool busy, bool powerOn, std::uint64_t diskActivity,
                                                    double nowMs) noexcept
{
    if (! requested_)
        return Request::None;
    if (byKey_ && busy)
    {
        if (powerOn)
        {
            requested_ = byKey_ = waiting_ = false;
            return Request::None;
        }
        if (! std::exchange(waiting_, true))
        {
            startedMs_ = activeMs_ = nowMs;
            activity_ = diskActivity;
        }
        else if (diskActivity != activity_)
        {
            activeMs_ = nowMs;
            activity_ = diskActivity;
        }
        if (nowMs - activeMs_ < kQuietMs && nowMs - startedMs_ < kMostMs)
            return Request::None;
    }
    requested_ = waiting_ = false;
    return std::exchange(byKey_, false) ? Request::Power : Request::Software;
}

base::Result<void> StandbyHandoff::prepare(const Persist& persist, bool byKey)
{
    ready_ = alone_ = false;
    power_ = byKey;
    if (persist)
        if (auto r = persist(); ! r)
            return r;
    if (offered())
    {
        std::string_view marker;
        if (preservePanel())
            marker = byKey ? "panel-power\n" : "panel-software\n";
        else if (keepTimer())
            marker = "keep-timer\n";
        ready_ = base::os::writeFileSynced(receipt_, std::as_bytes(std::span(marker))).ok();
    }
    alone_ = ! ready_;
    if (ready_)
        APP_LOG_INFO("app", "standby: storage checks complete, power-off receipt ready (%s)", receipt_.c_str());
    else
        APP_LOG_WARN("app", "standby: no launcher takes the power-off (%s '%s'), switching off without it", kVariable,
                     receipt_.c_str());
    return {};
}

bool StandbyHandoff::handOver(std::span<const std::uint8_t> frame)
{
    // Both timer protocols require a complete SP-16 frame to be running before the app exits.
    const auto panel = receipt_ + ".panel";
    if (ready_ && keepTimer() && frame.size() == 128 &&
        (! preservePanel() || base::os::writeFileSynced(panel, std::as_bytes(frame)).ok()))
        return true;
    std::error_code ec;
    if (ready_ && power_)
        (void) base::os::writeFileSynced(receipt_ + ".power", {});
    if (ready_ && ! base::os::writeFileSynced(receipt_, {}).ok())
        std::filesystem::remove(receipt_, ec); // the exit status is left
    return false;
}
} // namespace app
