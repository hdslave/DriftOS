#include "app/DriftNetRoute.h"

#include "app/DriftNetDiscovery.h"
#include "base/Log.h"
#include "base/os/Poller.h"
#include "base/os/Time.h"
#include "base/threads/Spawn.h"

#include <memory>

namespace app::driftnet
{
namespace
{
using base::os::NetInterface;
using base::os::UdpSocket;

bool linkLocal(Ipv4 ip)
{
    return ip.octets[0] == 169 && ip.octets[1] == 254;
}

// Prefer the operating system's address. Only the SP-16's physical eth0
// can request our temporary lease, never a desktop or another interface.
NetInterface wired(const std::string& name, bool unit, base::os::WiredLease& lease, std::int64_t now)
{
    NetInterface found, alias;
    bool present = false;
    for (const auto& nic : base::os::networkInterfaces())
    {
        if (nic.name == name)
        {
            present = ! nic.loopback && (nic.up || nic.address == Ipv4::any());
            if (nic.up && ! nic.loopback)
                found = nic;
        }
        if (nic.name == "eth0:driftnet" && nic.up)
            alias = nic;
    }
    if (unit && name == "eth0" && present)
    {
        const bool ready = found.address != Ipv4::any() && ! linkLocal(found.address);
        lease.poll(now, ready);
        if (! ready && ! alias.name.empty())
            return alias;
    }
    return found;
}

bool send(UdpSocket& socket, Ipv4 to, std::string_view text)
{
    return socket.sendTo(to, kDiscoveryPort, std::as_bytes(std::span(text.data(), text.size())));
}
} // namespace

Route::Route(int period, const base::threads::ThreadMap& map, std::string nic, std::string tai, bool unit)
    : period_(period), map_(map), nic_(std::move(nic)), tai_(std::move(tai)), unit_(unit)
{
    tap.deactivate();
    tap.setPeriod(period);
}

Route::~Route()
{
    quit_.store(true, std::memory_order_release);
    event_.signal();
    if (worker_.joinable())
        worker_.join();
}

void Route::frame(const SettingsValues& prefs, const std::optional<std::string>& launch)
{
    if (revision_ == prefs.revision() && launch == launch_)
        return;
    revision_ = prefs.revision();
    const int mode = launch ? -1 : static_cast<int>(prefs.get("driftnet.mode", 0));
    tap.setPreFilter(prefs.get("driftnet.master", 0) >= 0.5f);
    const int buses = static_cast<int>(prefs.get("driftnet.buses", 0));
    const int stereo = static_cast<int>(prefs.get("driftnet.stereo", 0));
    const auto transport = prefs.get("driftnet.transport", 0) >= 0.5f ? Transport::Vban : Transport::DriftNet;
    if (transport_ == transport && mode_ == mode && buses_ == buses && stereo_ == stereo && launch == launch_)
        return;
    const bool settle = mode_ != -2 && (mode == 1 || mode == 2);
    transport_ = transport;
    mode_ = mode;
    buses_ = buses;
    stereo_ = stereo;
    launch_ = launch;
    std::string target;
    if (launch)
        target = *launch;
    else if (mode == 3)
        target = "auto";
    else if (mode == 2)
        target = "239.16.0.16";
    else if (mode == 1)
    {
        for (const auto key : {"driftnet.ip1", "driftnet.ip2", "driftnet.ip3", "driftnet.ip4"})
        {
            if (! target.empty())
                target += '.';
            target += std::to_string(static_cast<int>(prefs.get(key, 0)));
        }
        const auto ip = destination(target);
        if (! ip || ip->octets[0] >= 224)
            target = "invalid";
    }
    if (target == "off")
        target.clear();
    if (! worker_.joinable() && target.empty())
        return;
    {
        const std::lock_guard lock(mutex_);
        request_ = std::move(target);
        requestedTransport_ = transport;
        requestedBuses_ = buses;
        requestedStereo_ = stereo;
        // Do not briefly stream to an intermediate destination when the
        // encoder moves between Auto and Off. Stopping is always immediate.
        startAfter_ = settle ? base::os::monotonicNs() + 350'000'000 : 0;
    }
    if (! worker_.joinable())
    {
        auto control = map_;
        auto& role = control[base::threads::Role::Worker];
        if (unit_)
            role.cores = control[base::threads::Role::Hotplug].cores;
        auto created = base::threads::spawn(control, base::threads::Role::Worker, [this] { run(); }, "driftnet-ctrl");
        if (! created)
        {
            report("CONTROL ERROR");
            return;
        }
        worker_ = std::move(created.value());
    }
    event_.signal();
}

std::string Route::status() const
{
    const std::lock_guard lock(mutex_);
    return state_;
}

void Route::report(std::string state)
{
    const std::lock_guard lock(mutex_);
    state_ = std::move(state);
}

void Route::run()
{
    using namespace base::os;
    Poller poll;
    if (! poll.add(event_.nativeHandle(), kReadable, 1))
    {
        report("CONTROL ERROR");
        return;
    }
    const std::string wiredName = nic_.empty() ? "eth0" : nic_;
    std::string mode, active;
    NetInterface local;
    WiredLease lease;
    UdpSocket socket;
    std::optional<Subscription> subscription;
    std::unique_ptr<Sender> sender;
    auto stop = [&] {
        tap.deactivate();
        sender.reset();
        active.clear();
    };
    auto close = [&] {
        if (socket.valid())
            poll.remove(socket.nativeHandle());
        socket = {};
        subscription.reset();
        local = {};
    };
    std::int64_t next = 0, retry = 0, blocked = 0;
    bool watching = false, activeBuses = false;
    Transport manualTransport = Transport::DriftNet, activeTransport = Transport::DriftNet;
    Layout activeLayout = Layout::Mono;
    int busMode = 0, stereoMode = 0;
    while (! quit_.load(std::memory_order_acquire))
    {
        const auto now = monotonicNs();
        if (event_.consume())
        {
            bool moved = false;
            {
                const std::lock_guard lock(mutex_);
                moved = mode != request_ || (mode != "auto" && manualTransport != requestedTransport_);
                manualTransport = requestedTransport_;
                mode = request_;
                busMode = requestedBuses_;
                stereoMode = requestedStereo_;
                if (moved)
                    retry = startAfter_;
            }
            // STEREO BUSES and STEREO TRACKS alone keep the route: the Mac's
            // lease, its key and the network address. The check below starts
            // a new session with the new layout.
            if (moved)
            {
                stop();
                close();
                lease.stop();
                next = blocked = 0;
                watching = false;
                report(mode.empty() ? "OFF" : "STARTING");
            }
        }
        const bool automatic = mode == "auto";
        auto transport = manualTransport;
        std::string target = mode;
        if (automatic)
        {
            // Keep the address stable for the duration of a take. A lost
            // link expires by itself. No interface scans or new DHCP
            // clients while audio is moving.
            if (! sender && now >= next)
            {
                next = now + kSecond;
                const auto nic = wired(wiredName, unit_, lease, now);
                if (local.address != nic.address || local.netmask != nic.netmask || local.name != nic.name)
                {
                    stop();
                    close();
                    watching = false;
                    local = nic;
                }
                if (! socket.valid() && local.address != Ipv4::any() && local.broadcastAddress != Ipv4::any())
                {
                    auto bound = UdpSocket::bind(local.address, 0, false);
                    const auto id = cookie();
                    if (bound && ! id.empty() && poll.add(bound->nativeHandle(), kReadable, 2))
                    {
                        socket = std::move(bound.value());
                        subscription.emplace(id);
                        watching = true;
                    }
                }
                if (! subscription)
                    report(local.address == Ipv4::any() ? "WAITING FOR IP" : "CHECK NETWORK");
                else if (! subscription->target())
                {
                    bool sent = true;
                    for (const auto& hello : subscription->hellos())
                        sent = send(socket, local.broadcastAddress, hello) && sent;
                    report(sent ? "DISCOVERABLE" : "CHECK LINK");
                }
            }
            target.clear();
            if (subscription)
            {
                subscription->expire(now);
                // Bound each turn. An overfull control socket sleeps before
                // being polled again, independent of the media thread.
                if (! watching && now >= blocked)
                    watching = poll.add(socket.nativeHandle(), kReadable, 2);
                for (int i = 0; watching && i < 8; ++i)
                {
                    std::array<std::byte, 96> buf;
                    Datagram packet;
                    if (! socket.receive(buf, packet))
                        break;
                    if (i == 7)
                    {
                        poll.remove(socket.nativeHandle());
                        watching = false;
                        blocked = now + 100'000'000;
                    }
                    if (packet.fromPort != kDiscoveryPort || ! sameLan(local, packet.from))
                        continue;
                    const auto reply = subscription->handle(packet.from,
                        {reinterpret_cast<const char*>(buf.data()), packet.size}, now);
                    if (! reply.empty())
                        send(socket, packet.from, reply);
                }
                if (const auto peer = subscription->target())
                {
                    target = peer->text();
                    transport = subscription->transport();
                }
            }
        }
        // AUTO adds the bus flow and the stereo layout only for a client that
        // requested them. Manual IP and multicast require an explicit ON. A
        // layout never changes inside a session: a request that arrives on a
        // renewal restarts the sender, so the Mac sees new SSRCs and markers.
        const bool vban = transport == Transport::Vban;
        const bool buses = vban || optionalFlow(automatic ? 0 : busMode, subscription && subscription->buses());
        const auto layout = vban ? Layout::Native
                                 : trackLayout(automatic ? 0 : stereoMode, subscription && subscription->stereo(),
                                               subscription && subscription->native(), ! tai_.empty());
        // Repair packets change nothing for the other flows. Add them in place.
        const bool repair = ! vban && repairFlow(layout, subscription && subscription->repair());
        if (sender && target == active)
            sender->setRepair(repair);
        if (sender && target == active &&
            (transport != activeTransport || buses != activeBuses || layout != activeLayout))
        {
            stop();
            retry = 0;
        }
        if (sender && (target != active || sender->sendFailed()))
        {
            stop();
            report(target.empty() ? "DISCOVERABLE" : "CHECK LINK");
            retry = target.empty() ? 0 : now + kSecond;
        }
        if (! sender && ! target.empty() && now >= retry)
        {
            const auto ip = destination(target);
            if (! ip)
                report("CHECK IP");
            else
            {
                auto candidate = std::make_unique<Sender>(period_, tap, buses, layout, repair, transport);
                const auto nic = automatic ? local.name : unit_ && ip->octets[0] == 239 ? wiredName : nic_;
                if (auto result = candidate->start(map_, target, nic, tai_))
                {
                    sender = std::move(candidate);
                    active = target;
                    activeTransport = transport;
                    activeBuses = buses;
                    activeLayout = layout;
                    report(target);
                }
                else
                {
                    report("CHECK NETWORK");
                    APP_LOG_WARN("driftnet", "disabled: %s", result.error().message.c_str());
                }
            }
            retry = now + kSecond;
        }
        std::array<PollReady, 2> ready {};
        auto until = now + kSecond;
        if (automatic)
        {
            if (! sender)
                until = next;
            else if (subscription)
                until = std::min(until, subscription->expiry());
        }
        if (! sender && ! target.empty() && retry > now)
            until = std::min(until, retry);
        if (blocked > now)
            until = std::min(until, blocked);
        if (poll.wait(ready, mode.empty() ? -1 : std::max<std::int64_t>(0, until - monotonicNs())) < 0)
            sleepForNs(100'000'000);
    }
    stop();
}
} // namespace app::driftnet
