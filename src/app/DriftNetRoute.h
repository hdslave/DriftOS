// Control plane for Ethernet tracks. The audio thread only borrows the
// stable tap. A sleeping worker owns discovery, leases and sender lifetime.
#pragma once

#include "app/SettingsValues.h"
#include "app/DriftNet.h"
#include "base/os/Event.h"

#include <mutex>
#include <string>

namespace app::driftnet
{
class Route
{
public:
    Route(int period, const base::threads::ThreadMap& map, std::string nic, std::string tai, bool unit);
    ~Route();
    void frame(const SettingsValues& prefs, const std::optional<std::string>& launch);
    std::string status() const;
    engine::TrackTap tap;

private:
    void run();
    void report(std::string state);

    int period_;
    base::threads::ThreadMap map_;
    std::string nic_, tai_;
    bool unit_;
    Transport transport_ = Transport::DriftNet, requestedTransport_ = Transport::DriftNet;
    int mode_ = -2, buses_ = 0, stereo_ = 0;
    std::optional<std::string> launch_;
    std::uint64_t revision_ = ~std::uint64_t{0};
    mutable std::mutex mutex_; // never held over a network call or join
    int requestedBuses_ = 0, requestedStereo_ = 0;
    std::string request_, state_ = "OFF";
    std::int64_t startAfter_ = 0;
    std::atomic<bool> quit_{false};
    base::os::Event event_;
    base::os::Thread worker_;
};
} // namespace app::driftnet
