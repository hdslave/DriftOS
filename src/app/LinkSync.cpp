#include "app/LinkSync.h"

#include "app/EngineHost.h"
#include "app/LinkStatus.h"
#include "base/Log.h"
#include "base/os/Time.h"
#include "hal/System.h"

#include <ableton/Link.hpp> // lint-ok: third-party public C++ session API

#include <chrono>
#include <cstdint>
#include <utility>

namespace app
{
namespace
{
constexpr double kQuantum = 4.0; // lint-ok: the SP-16 transport's 4/4 bar
constexpr std::int64_t kNsPerUs = 1000;
constexpr std::int64_t kStatusPeriodNs = 2'000'000'000; // routes and peers: a hot-plugged cable shows within 2 s
}

struct LinkSync::Session
{
    explicit Session(double tempo) : link(tempo) { link.enable(true); }
    ableton::Link link;
};

LinkSync::LinkSync(EngineHost& engine, double tempo, hal::Network* network)
    : engine_(engine), session_(std::make_unique<Session>(tempo)), projectTempo_(tempo), network_(network)
{
    // Once per session: whether this kernel can offer a USB route at all (the unit; "" elsewhere).
    if (network_ != nullptr)
        if (const auto report = network_->usbNetworkReport(); ! report.empty())
            APP_LOG_INFO("sync", "ABLETON LINK: %s", report.c_str());
}

LinkSync::~LinkSync()
{
    engine_.engine().midi().hub().publishLinkGrid({});
}

void LinkSync::frame(double tempo, bool startStop)
{
    auto& link = session_->link;
    if (startStop != startStop_)
    {
        link.enableStartStopSync(startStop);
        startStop_ = startStop;
        expectedPlaying_.reset();
    }

    // Link and the audio driver can use different monotonic clock epochs. Measure the offset
    // alongside each snapshot rather than treating Link timestamps as audio-driver timestamps.
    const auto before = base::os::monotonicNs();
    const auto linkNow = link.clock().micros();
    const auto after = base::os::monotonicNs();
    const auto monoNow = before + (after - before) / 2;
    const bool playing = engine_.feed().playing;

    auto state = link.captureAppSessionState();
    const auto changeNs = (state.timeForIsPlaying() - linkNow).count() * kNsPerUs;
    bool commit = false;
    if (projectTempo_ != tempo)
    {
        state.setTempo(tempo, linkNow);
        projectTempo_ = tempo;
        commit = true;
    }
    if (startStop_)
    {
        if (expectedPlaying_ && playing == *expectedPlaying_)
            expectedPlaying_.reset();
        if (state.isPlaying() != sessionPlaying_ && changeNs <= 0)
        {
            using Cmd = engine::TransportCmd;
            if (playing == state.isPlaying() ||
                engine_.bridge().transport(state.isPlaying() ? Cmd::Play : Cmd::Stop, state.isPlaying() ? 0 : 1))
            {
                sessionPlaying_ = state.isPlaying();
                if (playing != sessionPlaying_)
                    expectedPlaying_ = sessionPlaying_;
            }
        }
        else if (state.isPlaying() == sessionPlaying_ && ! expectedPlaying_ && playing != enginePlaying_)
        {
            state.setIsPlaying(playing, linkNow);
            sessionPlaying_ = playing;
            commit = true;
        }
    }
    enginePlaying_ = playing;
    if (commit)
        link.commitAppSessionState(state);

    const double beat = state.beatAtTime(linkNow, kQuantum);
    const auto bar = state.timeAtBeat(beat - state.phaseAtTime(linkNow, kQuantum), kQuantum);
    engine::midi_rt::BeatGrid grid;
    grid.valid = true;
    grid.bpm = state.tempo();
    grid.beatNs = monoNow + (bar - linkNow).count() * kNsPerUs;
    engine_.engine().midi().hub().publishLinkGrid(grid);
    refreshStatus(monoNow, state.tempo());
}

void LinkSync::refreshStatus(std::int64_t monoNow, double bpm)
{
    if (monoNow < nextStatusNs_)
        return;
    nextStatusNs_ = monoNow + kStatusPeriodNs;
    const auto interfaces = network_ != nullptr ? network_->interfaces() : base::os::networkInterfaces();
    auto routes = linkRoutes(interfaces, [this](const std::string& name) {
        return network_ != nullptr && network_->usbInterface(name);
    });
    const auto peers = session_->link.numPeers();
    const bool changed = peers != peers_ || routes != routes_;
    if (! changed && bpm == statusBpm_)
        return;
    statusBpm_ = bpm;
    status_ = describeLink(peers, bpm, routes);
    if (changed) // Tempo changes update the console without filling the log.
    {
        peers_ = peers;
        routes_ = std::move(routes);
        APP_LOG_INFO("sync", "%s", status_.c_str());
    }
}
} // namespace app
