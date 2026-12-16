// Ableton Link network session and application transport bridge. Message thread only. Link runs on every running, addressed
// IPv4 interface (Ethernet, and USB where the kernel has a network driver); status() reports its peers and routes
// (app/LinkStatus), logged when they change.
#pragma once

#include "app/LinkStatus.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace hal
{
class Network;
}

namespace app
{
class EngineHost;

class LinkSync
{
public:
    // `network`: the platform's (routes and the USB driver report); null = the system's interfaces, no USB facts.
    LinkSync(EngineHost&, double tempo, hal::Network* network = nullptr);
    ~LinkSync();

    void frame(double tempo, bool startStop);
    const std::string& status() const noexcept { return status_; }

private:
    void refreshStatus(std::int64_t monoNow, double bpm);

    struct Session;
    EngineHost& engine_;
    std::unique_ptr<Session> session_;
    double projectTempo_;
    bool startStop_ = false;
    bool sessionPlaying_ = false;
    bool enginePlaying_ = false;
    std::optional<bool> expectedPlaying_;
    hal::Network* network_;
    std::string status_;
    std::size_t peers_ = ~std::size_t {0};
    double statusBpm_ = 0;
    std::vector<LinkRoute> routes_;
    std::int64_t nextStatusNs_ = 0;
};
} // namespace app
