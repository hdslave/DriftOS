// The analog filter's loop against the MIDI sync (bug report: "When turning on the filters, the ACTIVE key, it adds a
// little latency ... syncing with other machines on a MIDI chain", with INTERNAL and USB MIDI as the sync source).
//
// With ACTIVE on MASTER the master leaves through FILTER SEND and comes back on FILTER RETURN: the loop's round trip
// (its device lag + the engine's one-block input delay) later than without the filter. The tests measure that against
// the MIDI clock with a simulated loop (the return is the send, `deviceLag` frames later), each block one device
// period with a real-time anchor:
//
//   master   INTERNAL: the clock out's first tick and the audio onset of a pad pressed with PLAY in the same block.
//            The offset is when the onset is heard (its output frame + the device's output latency) less when the
//            tick leaves (its frame + the anchor's lead); 0 means a slave hears its first beat with ours.
//   slave    DIN MIDI: a master's clock; where the unit's audio is heard (its render position at a block start, heard
//            the loop's round trip later) against where the master is then.
//   lag      configured (afs_loop_latency_frames) or found by the slot on its own while ACTIVE is off (the internal
//            loop with no configured lag: the quiet calibration).
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/midi_rt/MidiStage.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

using engine::AudioIO;
using engine::Engine;
using engine::kBlockFrames;

namespace
{
constexpr double kRate = 44100.0;
constexpr double kNsPerFrame = 1.0e9 / kRate;
constexpr int kOutputLatency = 256;       // the device's queue + converter (the anchor's lead without the filter)
constexpr std::size_t kRing = 1u << 14;   // the simulated loop's delay line
constexpr std::int64_t kTimeBase = 1'000'000'000; // the monotonic time of frame 0

struct Tick
{
    double at;      // the exact frame
    double leadFrames; // the anchor's lead when it was queued
};

// An engine on the unit's topology (MAIN + FILTER SEND, LINE IN + FILTER RETURN, the internal loop), a period of one
// block, the loop simulated by a delay line, MIDI out drained after every period.
struct LoopRig
{
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample;
    std::unique_ptr<Engine> e;
    std::unique_ptr<engine::bridge::EngineBridge> bridge;
    std::array<float, kRing> ringL {}, ringR {};
    std::int64_t frame = 0; // the next period's first frame
    int deviceLag;
    std::vector<float> main, send;
    std::vector<Tick> ticks; // F8 on port 0

    LoopRig(int configuredLag, int lag) : deviceLag(lag)
    {
        sample.reset(dsp::allocateSampleBuffer(44100, 1, kRate));
        std::fill_n(dsp::writableChannel(sample.get(), 0), 44100, 0.5f);
        e = std::make_unique<Engine>();
        engine::EngineConfig cfg;
        cfg.sampleRate = kRate;
        cfg.topology = engine::AudioTopology {
            .outputs = engine::bit(engine::OutPort::Main) | engine::bit(engine::OutPort::FilterSend),
            .inputs = 0x3u,
            .analogLoop = true,
            .analogLoopLatencyFrames = configuredLag,
        };
        e->prepare(cfg);
        e->midi().hub().setOutputMask(0xFF);
        bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
        REQUIRE(bridge->installSample(0, 1, sample.get()));
    }

    void active(bool on) { e->analogFilter().setConfig({.active = on, .track = -1}); }

    // `before(frame)` runs before each period (MIDI in, commands).
    template <class Before>
    void periods(int n, Before&& before)
    {
        std::array<float, kBlockFrames> inL {}, inR {}, retL {}, retR {}, oL {}, oR {}, sL {}, sR {};
        std::array<const float*, 4> in {inL.data(), inR.data(), retL.data(), retR.data()};
        std::array<float*, Engine::kOutputs> outs {};
        outs[0] = oL.data();
        outs[1] = oR.data();
        constexpr int fs = 2 * static_cast<int>(engine::OutPort::FilterSend);
        outs[fs] = sL.data();
        outs[fs + 1] = sR.data();
        for (int p = 0; p < n; ++p)
        {
            before(frame);
            for (int i = 0; i < kBlockFrames; ++i)
            {
                const std::size_t r = static_cast<std::size_t>(frame + i - deviceLag) & (kRing - 1);
                retL[static_cast<std::size_t>(i)] = frame + i >= deviceLag ? ringL[r] : 0.0f;
                retR[static_cast<std::size_t>(i)] = frame + i >= deviceLag ? ringR[r] : 0.0f;
            }
            sL.fill(0.0f);
            sR.fill(0.0f);
            AudioIO io;
            io.in = in.data();
            io.numIn = 4;
            io.out = outs.data();
            io.numOut = Engine::kOutputs;
            io.frames = kBlockFrames;
            io.timeNs = kTimeBase + std::llround(static_cast<double>(frame) * kNsPerFrame);
            io.outputLatencyFrames = kOutputLatency;
            {
                base::rt::ScopedRealtimeThread rt;
                e->process(io);
            }
            for (int i = 0; i < kBlockFrames; ++i)
            {
                const std::size_t w = static_cast<std::size_t>(frame + i) & (kRing - 1);
                ringL[w] = sL[static_cast<std::size_t>(i)];
                ringR[w] = sR[static_cast<std::size_t>(i)];
            }
            main.insert(main.end(), oL.begin(), oL.end());
            send.insert(send.end(), sL.begin(), sL.end());
            const auto& a = e->midi().clock().anchor();
            engine::midi_rt::MidiOutEvent m;
            for (int port = 0; port < engine::midi_rt::kMaxPorts; ++port)
                while (e->midi().hub().popOut(port, m))
                    if (port == 0 && m.size == 1 && m.bytes[0] == 0xF8)
                        ticks.push_back({static_cast<double>(m.frame) + m.frac / 65536.0,
                                         static_cast<double>(a.leadNs) / a.nsPerFrame});
            frame += kBlockFrames;
        }
    }
    void periods(int n)
    {
        periods(n, [](std::int64_t) {});
    }
};

// The loop's round trip: the device's lag and the engine's input block.
int roundTrip(int deviceLag) { return deviceLag + kBlockFrames; }

enum class Lag { Off, Configured, Calibrated };

// Frames from the clock out's first tick leaving to the first beat's audio being heard (+ = the audio is late).
double masterOffset(Lag lag, int deviceLag)
{
    LoopRig rig(lag == Lag::Configured ? deviceLag : 0, deviceLag);
    if (lag == Lag::Calibrated)
    {
        rig.periods(1200); // ACTIVE off: the slot finds the loop's lag on its own (≈ 1 s, then the measurement)
        REQUIRE(rig.e->analogFilter().loop().lastGoodLatency() == roundTrip(deviceLag));
        CHECK(rig.e->analogFilter().measuredLatency() == 0); // MEASURE's readout is untouched
        CHECK(rig.e->analogFilter().pingCount() == 0);
    }
    else
        rig.periods(32);
    if (lag != Lag::Off)
    {
        rig.active(true);
        rig.periods(200); // the switch (a primed crossfade, or the dip) settles
        REQUIRE(rig.e->analogFilter().looping());
        REQUIRE(rig.e->analogFilter().masterLatencyFrames() == roundTrip(deviceLag));
    }
    rig.main.clear();
    const std::int64_t start = rig.frame;
    rig.e->transport().setTempo(120.0);
    REQUIRE(rig.bridge->transport(engine::TransportCmd::Play));
    REQUIRE(rig.bridge->postNote({.pad = 1, .track = 1, .velocity = 127}));
    rig.periods(64);
    REQUIRE(! rig.ticks.empty());
    std::int64_t onset = -1;
    for (std::size_t i = 0; i < rig.main.size() && onset < 0; ++i)
        if (std::fabs(rig.main[i]) > 0.01f)
            onset = start + static_cast<std::int64_t>(i);
    REQUIRE(onset >= 0);
    const Tick& t = rig.ticks.front();
    const double heard = static_cast<double>(onset) + kOutputLatency;
    const double sent = t.at + t.leadFrames;
    return heard - sent;
}

// The slave: a master's clock at 120 BPM on DIN MIDI from frame t0. Mean and largest |error| over bars 3…8, in frames,
// of where the unit's audio is heard against the master (+ = the unit is ahead).
struct SlaveResult
{
    double mean = 0, maxAbs = 0;
    double syncLead = 0, followLead = 0; // the MIDI stage's leads at the end (frames)
};
SlaveResult slaveOffset(Lag lag, int deviceLag)
{
    LoopRig rig(lag == Lag::Configured ? deviceLag : 0, deviceLag);
    rig.e->midi().setSyncSource(engine::midi_rt::SyncSource::DinMidi);
    rig.e->transport().setTempo(97.0);
    rig.periods(lag == Lag::Calibrated ? 1200 : 32);
    const int loopLag = lag == Lag::Off ? 0 : roundTrip(deviceLag);
    if (lag != Lag::Off)
    {
        rig.active(true);
        rig.periods(200);
        REQUIRE(rig.e->analogFilter().masterLatencyFrames() == roundTrip(deviceLag));
    }
    const double P = 60.0 * kRate / (24.0 * 120.0); // frames per tick
    const double t0 = static_cast<double>(rig.frame) + 4000.0;
    std::vector<double> due;
    due.push_back(t0 - P / 2); // Start
    const int ticks = 9 * 4 * 24;
    for (int n = 0; n < ticks; ++n)
        due.push_back(t0 + n * P);
    std::size_t next = 0;
    SlaveResult res;
    int count = 0;
    while (next < due.size())
    {
        rig.periods(1, [&](std::int64_t f) {
            for (; next < due.size() && due[next] < static_cast<double>(f + kBlockFrames); ++next)
            {
                engine::midi_rt::MidiInEvent m;
                m.port = 0;
                m.size = 1;
                m.bytes = {static_cast<std::uint8_t>(next == 0 ? 0xFA : 0xF8), 0, 0};
                rig.e->midi().injectAt(m, due[next]);
            }
        });
        // The position rendered at the next period's start is heard the loop's round trip later (the device's own
        // latency is common to both: the master's ticks are taken as heard when they arrive).
        const double f = static_cast<double>(rig.frame);
        const double heardAt = f + loopLag;
        const double masterPpq = (heardAt - t0) / (24.0 * P);
        if (masterPpq < 8.0 || masterPpq >= 32.0 || ! rig.e->transport().playing())
            continue;
        const double ppq = rig.e->transport().ppq();
        const double err = (ppq - masterPpq) * 24.0 * P;
        res.mean += err;
        res.maxAbs = std::max(res.maxAbs, std::fabs(err));
        ++count;
    }
    REQUIRE(count > 1000);
    res.mean /= count;
    res.syncLead = rig.e->midi().syncLead();
    res.followLead = rig.e->midi().followLead();
    return res;
}
} // namespace

TEST_CASE("afs.sync: ACTIVE on MASTER keeps the clock out with the audio (INTERNAL)", "[engine][afs][afs-sync]")
{
    for (int deviceLag : {300, 740})
    {
        INFO("device lag " << deviceLag);
        const double off = masterOffset(Lag::Off, deviceLag);
        const double configured = masterOffset(Lag::Configured, deviceLag);
        const double calibrated = masterOffset(Lag::Calibrated, deviceLag);
        std::printf("afs.sync master, device lag %d: tick → audio heard: OFF %.1f, ON (configured lag) %.1f, ON "
                    "(calibrated lag) %.1f frames\n",
                    deviceLag, off, configured, calibrated);
        CHECK(std::fabs(off) <= 1.0);
        CHECK(std::fabs(configured - off) <= 1.0);
        CHECK(std::fabs(calibrated - off) <= 1.0);
    }
}

TEST_CASE("afs.sync: ACTIVE on MASTER keeps the unit's audio on a followed clock (DIN / USB MIDI)",
          "[engine][afs][afs-sync]")
{
    for (int deviceLag : {300, 740})
    {
        INFO("device lag " << deviceLag);
        const auto off = slaveOffset(Lag::Off, deviceLag);
        const auto configured = slaveOffset(Lag::Configured, deviceLag);
        const auto calibrated = slaveOffset(Lag::Calibrated, deviceLag);
        std::printf("afs.sync slave, device lag %d: unit heard vs master: OFF %.1f (max %.1f), ON (configured) %.1f "
                    "(max %.1f), ON (calibrated) %.1f (max %.1f) frames\n",
                    deviceLag, off.mean, off.maxAbs, configured.mean, configured.maxAbs, calibrated.mean,
                    calibrated.maxAbs);
        CHECK(std::fabs(configured.mean - off.mean) <= 2.0);
        CHECK(std::fabs(calibrated.mean - off.mean) <= 2.0);
        CHECK(configured.maxAbs <= off.maxAbs + 4.0);
        // The followed clock's device lead (input latency + the device's output lead) leaves the loop out: the loop's
        // lead is applied once, on its own.
        CHECK(off.syncLead == 0.0);
        CHECK(configured.syncLead > 0.0);
        CHECK(configured.followLead == Catch::Approx(off.followLead).margin(0.01));
        CHECK(calibrated.followLead == Catch::Approx(off.followLead).margin(0.01));
    }
}

TEST_CASE("afs.sync: the quiet calibration sends only its click, never while ACTIVE, and yields to MEASURE",
          "[engine][afs][afs-sync]")
{
    LoopRig rig(0, 300);
    // A pad plays all along with ACTIVE off: MAIN carries it and never the click; FILTER SEND carries the click and
    // never the program.
    REQUIRE(rig.bridge->postNote({.pad = 1, .track = 1, .velocity = 127}));
    // Before it settles: nothing on the send.
    rig.periods(600);
    CHECK(rig.e->analogFilter().loop().lastGoodLatency() == 0);
    CHECK_FALSE(rig.e->analogFilter().loop().pinging());
    CHECK(std::all_of(rig.send.begin(), rig.send.end(), [](float x) { return x == 0.0f; }));
    rig.periods(600);
    CHECK(rig.e->analogFilter().loop().lastGoodLatency() == roundTrip(300));
    CHECK(rig.e->analogFilter().measuredLatency() == 0);
    const auto* click = engine::afs::ExternalLoop::click();
    int clickFrames = 0;
    for (std::size_t i = 0; i < rig.send.size(); ++i)
        if (rig.send[i] != 0.0f)
        {
            ++clickFrames;
            const std::size_t at = i % kBlockFrames;
            REQUIRE(at < static_cast<std::size_t>(engine::afs::ExternalLoop::kClickLength));
            CHECK(rig.send[i] == click[at]);
        }
    CHECK(clickFrames > 0);
    CHECK(clickFrames <= engine::afs::ExternalLoop::kClickLength); // one try, one click
    // MAIN is the pad, bit for bit as on an engine that does not calibrate (a configured lag): the click and its
    // return never reach it.
    LoopRig reference(300, 300);
    REQUIRE(reference.bridge->postNote({.pad = 1, .track = 1, .velocity = 127}));
    reference.periods(1200);
    CHECK(std::all_of(reference.send.begin(), reference.send.end(), [](float x) { return x == 0.0f; }));
    REQUIRE(reference.main.size() == rig.main.size());
    CHECK(std::any_of(rig.main.begin(), rig.main.end(), [](float x) { return std::fabs(x) > 0.01f; }));
    CHECK(rig.main == reference.main);

    // A new connection forgets it; ACTIVE on before the next try: no calibration while the loop is in use.
    LoopRig busy(0, 300);
    busy.active(true);
    busy.periods(1500);
    CHECK(busy.e->analogFilter().loop().lastGoodLatency() == 0);
    CHECK_FALSE(busy.e->analogFilter().loop().pinging());

    // MEASURE during the quiet calibration: MEASURE fails (ACTIVE is off), as it did; the readout says so.
    LoopRig measure(0, 300);
    measure.periods(700); // the calibration has started
    REQUIRE(measure.e->analogFilter().loop().quietPinging());
    measure.e->analogFilter().ping();
    CHECK(measure.e->analogFilter().measuredLatency() == -1);
    CHECK(measure.e->analogFilter().pingCount() == 1);
}
