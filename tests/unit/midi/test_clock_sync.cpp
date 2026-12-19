// External MIDI clock sync end to end (plan §9.3, P8 exit criteria; ported from v1 PR #13 tests/unit/midi/
// test_midi_sync): the engine follows a clock whose ticks arrive the way real masters deliver them, and the transport
// stays on the master's position for minutes, not only on its tempo; the clock out regenerates it tick for tick.
//
//   jitter   clean; ±1 ms uniform random; "spiky": 1 tick in 50 arrives 12 ms late
//   master   exact, or 100 ppm fast (its crystal against ours)
//   start    MIDI Start (FA) then ticks; the unit's own PLAY with IN START/STOP/CONTINUE off under a running clock
//
// Targets: drift (the last bar's mean error minus the first bar's) < 1 ms over two minutes; locked within 6 ticks of
// the first; the error stays inside the master's own jitter.
#include "MidiRig.h"
#include "dsp/SampleBuffer.h"
#include "engine/bridge/EngineBridge.h"
#include "midi/Parser.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <utility>
#include <vector>

using engine::midi_rt::Enable;
using engine::midi_rt::SyncSource;

namespace
{
constexpr double kRate = base::kEngineRate;
constexpr double kMsFrames = kRate / 1000.0;
constexpr int kTicksPerBar = 4 * base::kPpqn;

enum class Jitter { Clean, Random1ms, Spiky };
enum class Start { MidiStart, LocalPlay };

struct SyncResult
{
    double maxErr = 0, startErr = 0, endErr = 0; // frames
    double shownBpm = 0;
    std::uint64_t ticksToLock = 0;
    bool locked = false;
};

// Feeds every message due before the end of the next block (as the input queue would schedule it).
struct Feed
{
    struct Msg
    {
        double at;
        std::uint8_t b0, b1, b2;
        int size, port;
    };
    std::vector<Msg> q;
    std::size_t next = 0;
    void sort()
    {
        std::stable_sort(q.begin(), q.end(), [](const Msg& a, const Msg& b) { return a.at < b.at; });
    }
    void pump(miditest::Rig& r)
    {
        const double end = static_cast<double>(r.frame() + engine::kBlockFrames);
        for (; next < q.size() && q[next].at < end; ++next)
        {
            engine::midi_rt::MidiInEvent m;
            m.port = static_cast<std::uint8_t>(q[next].port);
            m.size = static_cast<std::uint8_t>(q[next].size);
            m.bytes = {q[next].b0, q[next].b1, q[next].b2};
            r.midi().injectAt(m, q[next].at);
        }
    }
    bool done() const { return next >= q.size(); }
};

SyncResult follow(double bpm, Jitter jitter, Start start, double ppm, int bars)
{
    miditest::Rig r;
    r.e->transport().setTempo(97.0); // the project's own tempo, far from the clock's
    if (start == Start::LocalPlay)
        r.midi().setEnable(false, Enable::StartStop, false);
    r.midi().setSyncSource(SyncSource::DinMidi);
    const double P = 60.0 * kRate / (base::kPpqn * bpm) / (1.0 + ppm * 1e-6);
    const double t0 = static_cast<double>(r.frame()) + kTicksPerBar * P + 3000.0; // tick 0 of the song
    std::mt19937 rng(5);
    Feed f;
    const int total = (bars + 2) * kTicksPerBar;
    for (int n = -kTicksPerBar; n < total; ++n)
    {
        const double t = t0 + n * P;
        double a = t;
        if (jitter == Jitter::Random1ms)
            a = t + std::uniform_real_distribution<double>(-1.0, 1.0)(rng) * kMsFrames;
        else if (jitter == Jitter::Spiky && n % 50 == 49)
            a = t + 12.0 * kMsFrames;
        f.q.push_back({a, 0xF8, 0, 0, 1, 0});
    }
    if (start == Start::MidiStart)
        f.q.push_back({t0 - P / 2, 0xFA, 0, 0, 1, 0});
    f.sort();

    SyncResult res;
    bool started = false;
    double sumS = 0, sumE = 0, origin = t0;
    int nS = 0, nE = 0;
    bool originFixed = start == Start::MidiStart;
    while (! f.done())
    {
        if (start == Start::LocalPlay && ! started && static_cast<double>(r.frame()) > t0 - P / 2)
        {
            r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
            started = true;
        }
        f.pump(r);
        r.blocks(1);
        r.out.clear();
        if (! res.locked && r.midi().follower().locked())
        {
            res.locked = true;
            res.ticksToLock = r.midi().stats().ticksIn;
        }
        const double F = static_cast<double>(r.frame());
        const double ppq = r.e->transport().ppq();
        if (! originFixed && (F - t0) / (base::kPpqn * P) >= 8.0)
        {
            // No Start: the unit counts its own bars; its position must hold its offset to the clock's tick grid.
            const double target = (F - t0) / (base::kPpqn * P);
            const double offsetTicks = std::nearbyint((ppq - target) * base::kPpqn);
            origin = t0 - offsetTicks * P;
            originFixed = true;
        }
        if (! originFixed)
            continue;
        const double target = (F - origin) / (base::kPpqn * P);
        const double bar = target / 4.0;
        if (bar < 2.0 || bar >= bars)
            continue;
        const double err = (ppq - target) * base::kPpqn * P;
        res.maxErr = std::max(res.maxErr, std::fabs(err));
        if (bar < 3.0)
        {
            sumS += err;
            ++nS;
        }
        if (bar >= bars - 1)
        {
            sumE += err;
            ++nE;
        }
    }
    res.startErr = nS > 0 ? sumS / nS : 1e9;
    res.endErr = nE > 0 ? sumE / nE : -1e9;
    res.shownBpm = r.midi().follower().displayTempo();
    return res;
}

const char* name(Jitter j)
{
    switch (j)
    {
        case Jitter::Clean: return "clean";
        case Jitter::Random1ms: return "random +/-1 ms";
        case Jitter::Spiky: return "1 in 50 ticks 12 ms late";
    }
    return "";
}
} // namespace

TEST_CASE("midi.sync: two minutes of a jittery clock drift < 1 ms, lock within 6 ticks")
{
    for (const double bpm : {120.0, 174.0})
        for (const Jitter j : {Jitter::Clean, Jitter::Random1ms, Jitter::Spiky})
            for (const Start s : {Start::MidiStart, Start::LocalPlay})
                for (const double ppm : {0.0, 100.0})
                {
                    if (bpm != 120.0 && (j == Jitter::Spiky || ppm == 0.0))
                        continue; // keep the run short: the full matrix at 120 BPM, the fast tempo with +100 ppm
                    const int bars = static_cast<int>(bpm / 4.0 * 2.0); // two minutes
                    const auto r = follow(bpm, j, s, ppm, bars);
                    std::printf("midi.sync: %5.1f BPM %+4.0f ppm, %-26s %-10s: start %+7.2f, end %+7.2f, max %6.2f "
                                "frames, lock after %d ticks, shown %.2f\n",
                                bpm, ppm, name(j), s == Start::MidiStart ? "MIDI Start" : "unit PLAY", r.startErr,
                                r.endErr, r.maxErr, static_cast<int>(r.ticksToLock), r.shownBpm);
                    INFO(bpm << " BPM, " << ppm << " ppm, " << name(j) << (s == Start::MidiStart ? ", Start" : ", PLAY"));
                    CHECK(std::fabs(r.endErr - r.startErr) < kMsFrames); // no drift over two minutes
                    CHECK(r.locked);
                    CHECK(r.ticksToLock <= 6);
                    CHECK(r.maxErr <= 4.0 * kMsFrames); // inside the master's own jitter
                    CHECK(std::fabs(r.shownBpm - bpm * (1.0 + ppm * 1e-6)) <= 0.1);
                }
}

TEST_CASE("midi.sync: MIDI Start lands on its tick, the clock out follows the clock in tick for tick")
{
    for (const double bpm : {98.0, 120.0, 173.3})
    {
        miditest::Rig r;
        r.midi().setSyncSource(SyncSource::DinMidi);
        const double P = 60.0 * kRate / (base::kPpqn * bpm);
        const double t0 = static_cast<double>(r.frame()) + base::kPpqn * P + 1000.0;
        Feed f;
        for (int n = -base::kPpqn; n < 8 * kTicksPerBar; ++n)
            f.q.push_back({t0 + n * P, 0xF8, 0, 0, 1, 0});
        f.q.push_back({t0 - P / 2, 0xFA, 0, 0, 1, 0});
        f.sort();
        double worst = 0.0;
        bool first = true;
        while (! f.done())
        {
            f.pump(r);
            r.blocks(1);
            const double F = static_cast<double>(r.frame());
            const double target = (F - t0) / (base::kPpqn * P);
            if (target <= 0.0)
                continue;
            const double err = (r.e->transport().ppq() - target) * base::kPpqn * P;
            if (first)
            {
                INFO(bpm << " BPM: first block after Start, error " << err << " frames");
                CHECK(std::fabs(err) < 0.5);
                first = false;
            }
            worst = std::max(worst, std::fabs(err));
        }
        CHECK(worst < 0.5);
        const auto starts = r.sent(0xFA);
        REQUIRE(starts.size() == 1);
        CHECK(std::fabs(starts[0].at - t0) <= 1.0);
        std::vector<double> ticks;
        for (const auto& o : r.sent(0xF8))
            if (o.at >= starts[0].at - 0.5)
                ticks.push_back(o.at);
        REQUIRE(ticks.size() >= static_cast<std::size_t>(8 * kTicksPerBar - 2));
        double maxDev = 0.0;
        for (std::size_t n = 0; n < ticks.size(); ++n)
            maxDev = std::max(maxDev, std::fabs(ticks[n] - (t0 + static_cast<double>(n) * P)));
        INFO(bpm << " BPM: max |out - in| " << maxDev << " frames");
        CHECK(maxDev <= 1.0);
    }
}

TEST_CASE("midi.sync: real-time ticks interleaved with incoming notes keep the beat and every key", "[clock-notes]")
{
    const auto source = GENERATE(SyncSource::DinMidi, SyncSource::UsbMidi);
    miditest::Rig r;
    r.setType(0, model::TrackType::Midi);
    r.e->transport().setTempo(90.0);
    r.midi().setSyncSource(source);
    const int port = r.midi().syncPort();
    midi::Parser parser;
    constexpr double period = 60.0 * kRate / (base::kPpqn * 120.0);
    constexpr int ticks = 2 * kTicksPerBar;
    const auto stamp = [](double frame) { return 1'000'000'000LL + std::llround(frame * 1.0e9 / kRate); };
    const auto feed = [&](double frame, std::initializer_list<std::uint8_t> bytes) {
        parser.feed(bytes, stamp(frame), [&](const midi::Message& m) {
            engine::midi_rt::MidiInEvent e;
            e.timeNs = m.timeNs;
            e.port = static_cast<std::uint8_t>(port);
            e.size = static_cast<std::uint8_t>(m.bytes.size());
            std::copy(m.bytes.begin(), m.bytes.end(), e.bytes.begin());
            r.midi().hub().pushIn(port, e);
        });
    };
    engine::AudioIO io;
    io.frames = engine::kBlockFrames;
    int n = 0;
    while (static_cast<double>(r.frame()) < ticks * period)
    {
        const auto frame = static_cast<double>(r.frame());
        if (n < ticks && n * period <= frame)
        {
            // Start without a count-in. The clock can split a key message, even in running status.
            if (n == 0)
                feed(0, {0xFA, 0x90});
            if (n % 6 == 0)
                feed(n * period, {60, 0xF8, 100});
            else if (n % 6 == 3)
                feed(n * period, {60, 0xF8, 0});
            else
                feed(n * period, {0xF8});
            ++n;
        }
        io.timeNs = stamp(frame);
        r.e->process(io);
        r.drain();
    }
    CHECK(parser.dropped() == 0);
    CHECK(r.midi().stats().ticksIn == ticks);
    CHECK(r.midi().stats().notesIn == ticks / 6);
    CHECK(r.sent(0x90).size() == ticks / 6);
    CHECK(r.sent(0x80).size() == ticks / 6);
    CHECK(r.midi().out().soundingCount() == 0);
    CHECK(r.midi().syncTempo() == 120.0f);
    CHECK_FALSE(r.midi().syncLost());
    REQUIRE(r.e->transport().playing());
    // Heard with the master: the render at a frame is heard the anchor's lead later, where the master's clock is then
    // (it used to sit on the ticks as placed, arrival + input latency: input latency + lead behind the master).
    const auto& anchor = r.midi().clock().anchor();
    const double expected = static_cast<double>(r.frame()) + static_cast<double>(anchor.leadNs) / anchor.nsPerFrame;
    CHECK(std::abs(r.e->transport().ppq() * base::kPpqn * period - expected) < 1.0);
}

TEST_CASE("midi.sync: a clock that drops out is kept at its tempo (KEEP TEMPO) or stops (STOP), and is lost after 500 ms")
{
    for (const auto loss : {engine::midi_rt::ClockLoss::KeepTempo, engine::midi_rt::ClockLoss::Stop})
    {
        miditest::Rig r;
        r.midi().setSyncSource(SyncSource::DinMidi);
        r.midi().setClockLoss(loss);
        const double P = 60.0 * kRate / (base::kPpqn * 130.0);
        const double t0 = static_cast<double>(r.frame()) + 1000.0;
        Feed f;
        f.q.push_back({t0 - P / 2, 0xFA, 0, 0, 1, 0});
        for (int n = 0; n < 4 * kTicksPerBar; ++n)
            f.q.push_back({t0 + n * P, 0xF8, 0, 0, 1, 0});
        f.sort();
        while (! f.done())
        {
            f.pump(r);
            r.blocks(1);
        }
        CHECK(r.e->transport().playing());
        CHECK_FALSE(r.midi().clockLost());
        r.blocks(static_cast<int>(0.4 * kRate / engine::kBlockFrames));
        CHECK_FALSE(r.midi().clockLost());
        r.blocks(static_cast<int>(0.2 * kRate / engine::kBlockFrames));
        CHECK(r.midi().clockLost());
        r.blocks(2);
        if (loss == engine::midi_rt::ClockLoss::KeepTempo)
        {
            CHECK(r.e->transport().playing());
            CHECK(std::fabs(r.e->transport().effectiveBpm() - 130.0) < 0.5);
        }
        else
            CHECK_FALSE(r.e->transport().playing());
    }
}

TEST_CASE("midi.clockout: 24 PPQN ticks on exact frames, Start / Stop / Continue with SPP (internal clock)")
{
    miditest::Rig r;
    r.play(120.0);
    const double P = 60.0 * kRate / (base::kPpqn * 120.0); // 918.75 frames
    r.blocks(static_cast<int>(4 * kTicksPerBar * P / engine::kBlockFrames) + 1);
    const auto starts = r.sent(0xFA);
    REQUIRE(starts.size() == 1);
    CHECK(starts[0].frame == 0);
    const auto ticks = r.sent(0xF8);
    REQUIRE(ticks.size() == static_cast<std::size_t>(4 * kTicksPerBar) + 1);
    for (std::size_t n = 0; n < ticks.size(); ++n)
        CHECK(std::fabs(ticks[n].at - static_cast<double>(n) * P) < 1e-3);
    // The port 1 copy (both default unit outputs) is identical.
    CHECK(r.sent(0xF8, 1).size() == ticks.size());

    // Stop: FC, no clock while stopped (default); Locate: F2; Continue: F2 + FB, ticks resume on the grid.
    r.clear();
    r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 0.0});
    r.blocks(100);
    CHECK(r.sent(0xFC).size() == 1);
    CHECK(r.sent(0xF8).empty());
    r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Locate, 8.0});
    r.blocks(2);
    auto spp = r.sent(0xF2);
    REQUIRE(spp.size() == 1);
    CHECK((spp[0].bytes[1] | spp[0].bytes[2] << 7) == 32); // sixteenths
    r.clear();
    r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Continue, 0.0});
    r.blocks(100);
    spp = r.sent(0xF2);
    const auto cont = r.sent(0xFB);
    REQUIRE(spp.size() == 1);
    REQUIRE(cont.size() == 1);
    CHECK(r.sent(0xFA).empty());
    // F2 precedes FB and the first tick, on the same frame.
    std::size_t iSpp = 0, iCont = 0, iTick = 0;
    for (std::size_t i = 0; i < r.out.size(); ++i)
    {
        if (r.out[i].port != 0)
            continue;
        const auto b = r.out[i].bytes[0];
        if (b == 0xF2)
            iSpp = i;
        else if (b == 0xFB)
            iCont = i;
        else if (b == 0xF8 && iTick == 0)
            iTick = i;
    }
    CHECK(iSpp < iCont);
    CHECK(iCont < iTick);
    CHECK(r.out[iTick].frame == cont[0].frame);
}

TEST_CASE("midi.clockout: a tick on a block boundary goes out once; free-running while stopped when enabled")
{
    // 105 BPM at 44.1 kHz: a tick every 1050 frames, every 32nd of them exactly on a block boundary.
    const double P = 60.0 * kRate / (base::kPpqn * 105.0);
    REQUIRE(P == 1050.0);
    miditest::Rig r;
    r.play(105.0);
    r.blocks(33600 * 10 / engine::kBlockFrames);
    const auto ticks = r.sent(0xF8);
    REQUIRE(ticks.size() == 320);
    for (std::size_t n = 0; n < ticks.size(); ++n)
        CHECK(ticks[n].at == static_cast<double>(n) * P);

    miditest::Rig s;
    s.midi().setClockWhileStopped(true);
    s.e->transport().setTempo(120.0);
    s.blocks(static_cast<int>(kRate / engine::kBlockFrames)); // one second stopped
    const auto free = s.sent(0xF8);
    CHECK(free.size() >= 47);
    CHECK(free.size() <= 49);
    CHECK(s.sent(0xFA).empty());
}

TEST_CASE("midi.clockout: CLOCK WHILE STOPPED uses the incoming tempo and releases it with IN CLOCK", "[clock-edge]")
{
    miditest::Rig r;
    r.e->transport().setTempo(90.0);
    r.midi().setClockWhileStopped(true);
    r.midi().setSyncSource(SyncSource::UsbMidi);
    const double period = 60.0 * kRate / (base::kPpqn * 120.0);
    Feed f;
    for (int n = 0; n < 72; ++n)
        f.q.push_back({1.0 + n * period, 0xF8, 0, 0, 1, 1});
    while (! f.done())
    {
        f.pump(r);
        r.blocks(1);
    }
    REQUIRE_FALSE(r.e->transport().playing());
    REQUIRE(r.midi().syncTempo() == 120.0f);
    const auto ticks = r.sent(0xF8, 0);
    REQUIRE(ticks.size() >= 24);
    CHECK(std::abs(ticks.back().at - ticks[ticks.size() - 24].at - 23.0 * period) < 1.0);

    r.midi().setEnable(false, Enable::Clock, false);
    r.clear();
    r.blocks(static_cast<int>(kRate / engine::kBlockFrames));
    CHECK_FALSE(r.midi().following());
    CHECK(r.midi().syncTempo() == 0.0f);
    CHECK(std::abs(static_cast<int>(r.sent(0xF8).size()) - 36) <= 1);
}

TEST_CASE("midi.clockout: a MIDI Start while following and playing restarts: Stop, then Start out")
{
    miditest::Rig r;
    r.midi().setSyncSource(SyncSource::DinMidi);
    const double P = 60.0 * kRate / (base::kPpqn * 120.0);
    const double t0 = static_cast<double>(r.frame()) + 1000.0;
    Feed f;
    f.q.push_back({t0 - P / 2, 0xFA, 0, 0, 1, 0});
    for (int n = 0; n < 3 * kTicksPerBar; ++n)
        f.q.push_back({t0 + n * P, 0xF8, 0, 0, 1, 0});
    f.q.push_back({t0 + (2 * kTicksPerBar) * P - P / 2, 0xFA, 0, 0, 1, 0}); // a second Start two bars in
    f.sort();
    while (! f.done())
    {
        f.pump(r);
        r.blocks(1);
    }
    const auto starts = r.sent(0xFA), stops = r.sent(0xFC);
    REQUIRE(starts.size() == 2);
    REQUIRE(stops.size() == 1);
    CHECK(stops[0].at <= starts[1].at);
    CHECK(std::fabs(starts[1].at - (t0 + 2 * kTicksPerBar * P)) <= 1.0);
    // The transport restarted from 0 on the tick after the second Start.
    CHECK(r.e->transport().ppq() > 3.5);
    CHECK(r.e->transport().ppq() < 4.1);
}

TEST_CASE("midi.sync: a MIDI Start while following and playing is a restart, not a first STOP: a loop plays on "
          "(FIRST PRESS CUTS LOOPS); a STOP then cuts it",
          "[stop-tails]")
{
    // The sample outlives the engine that plays it.
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(dsp::allocateSampleBuffer(44100, 1, 44100.0));
    REQUIRE(sample);
    std::fill_n(dsp::writableChannel(sample.get(), 0), 44100, 0.5f);
    miditest::Rig r;
    r.midi().setSyncSource(SyncSource::DinMidi);
    REQUIRE(r.e->stopCutsLoops());
    engine::bridge::EngineBridge bridge(*r.e);
    REQUIRE(bridge.installSample(0, 1, sample.get()));
    auto playback = r.e->playback(0, 1);
    playback.region.length = 256; // a loop: it plays on until something cuts it
    playback.region.loop = true;
    r.e->setPlayback(0, 1, playback);
    const auto& voice = r.e->sources().sample(1);

    const double P = 60.0 * kRate / (base::kPpqn * 120.0);
    const double t0 = static_cast<double>(r.frame()) + 1000.0;
    Feed f;
    f.q.push_back({t0 - P / 2, 0xFA, 0, 0, 1, 0});
    for (int n = 0; n < 3 * kTicksPerBar; ++n)
        f.q.push_back({t0 + n * P, 0xF8, 0, 0, 1, 0});
    const double restart = t0 + (2 * kTicksPerBar) * P - P / 2; // a second Start two bars in, half a tick early
    f.q.push_back({restart, 0xFA, 0, 0, 1, 0});
    f.sort();
    bool posted = false, cut = false, waited = false;
    while (! f.done())
    {
        f.pump(r);
        r.blocks(1);
        if (! posted && r.e->transport().playing() && static_cast<double>(r.frame()) > t0 + kTicksPerBar * P)
        {
            REQUIRE(bridge.postNote({.pad = 1, .track = 1, .velocity = 100}));
            r.blocks(2);
            REQUIRE(voice.sounding());
            posted = true;
        }
        if (posted && ! r.e->transport().playing())
            waited = true; // the transport stopped for the second Start, waiting for its tick
        if (posted && ! voice.sounding())
            cut = true;
    }
    REQUIRE(posted);
    CHECK(waited); // the restart spanned a stopped block: the case FIRST PRESS CUTS LOOPS must not take for a STOP
    CHECK(r.e->transport().playing());
    CHECK_FALSE(cut);

    REQUIRE(bridge.transport(engine::TransportCmd::Stop, 1.0)); // the first STOP cuts it
    r.blocks(4);
    CHECK_FALSE(voice.sounding());
}

namespace
{
// A master's clock at `bpm` (tick n due at t0 + n·P) and its transport messages, fed at their due frames; the unit's
// position is recorded after every block.
struct Slave
{
    explicit Slave(double bpm) : P(60.0 * kRate / (base::kPpqn * bpm))
    {
        r.midi().setSyncSource(SyncSource::DinMidi);
        t0 = static_cast<double>(r.frame()) + base::kPpqn * P + 1000.0;
    }
    void add(double at, std::uint8_t b0, std::uint8_t b1 = 0, std::uint8_t b2 = 0, int port = 0)
    {
        f.q.push_back({at, b0, b1, b2, b0 == 0xF2 ? 3 : 1, port});
    }
    void ticks(int from, int to)
    {
        for (int n = from; n < to; ++n)
            add(t0 + n * P, 0xF8);
    }
    // Runs blocks until frame `until` (the messages added since the last run are due after it).
    void run(double until)
    {
        f.sort();
        while (static_cast<double>(r.frame()) < until)
        {
            f.pump(r);
            r.blocks(1);
            r.out.clear();
            ppq.push_back({static_cast<double>(r.frame()), r.e->transport().ppq()});
        }
    }
    // The worst error (frames) of the unit's position against `from` quarters at stream tick `tick` and on at the
    // clock's tempo, over the blocks from one tick after it; `n` = the blocks checked.
    double worstFrom(double tick, double from, int& n) const
    {
        double worst = 0.0;
        n = 0;
        for (const auto& [frame, p] : ppq)
        {
            const double k = (frame - t0) / P - tick;
            if (k < 1.0)
                continue;
            worst = std::max(worst, std::fabs(p - (from + k / base::kPpqn)) * base::kPpqn * P);
            ++n;
        }
        return worst;
    }

    miditest::Rig r;
    Feed f;
    double P, t0 = 0;
    std::vector<std::pair<double, double>> ppq; // (frame after the block, the transport's ppq)
};
} // namespace

TEST_CASE("midi.sync: through a late tick, a lost tick or a short pause the unit never runs at a wrong tempo")
{
    // A late tick: the unit stays on the master's grid. A lost tick or a pause of the clock (the master's song
    // position runs on): every F8 counts once, so the unit ends exactly the missing ticks behind, on the grid, the way
    // a counting receiver does; meanwhile it is on one grid or the other at every block, never off at a wrong tempo.
    struct Case
    {
        const char* what;
        int from, missing, lateTick;
        double lateMs;
    };
    for (const Case& c : {Case {"one tick 20 ms late", 150, 0, 150, 20.0}, Case {"one tick lost", 150, 1, -1, 0.0},
                          Case {"a 300 ms pause", 150, 14, -1, 0.0}})
    {
        Slave s(120.0);
        s.add(s.t0 - s.P / 2, 0xFA);
        double prevAt = -1.0e9;
        for (int n = 0; n < 480; ++n)
        {
            if (n >= c.from && n < c.from + c.missing)
                continue;
            const double at =
                std::max(s.t0 + n * s.P + (n == c.lateTick ? c.lateMs * kMsFrames : 0.0), prevAt + 0.32 * kMsFrames);
            prevAt = at;
            s.add(at, 0xF8);
        }
        s.run(s.t0 + 470 * s.P);
        double prev = -1.0, worst = 0.0;
        int backSteps = 0;
        for (const auto& [frame, p] : s.ppq)
        {
            if (prev >= 0.0 && p < prev)
                ++backSteps;
            prev = p;
            const double ticksIn = (frame - s.t0) / s.P;
            if (ticksIn < 96.0)
                continue; // the lock at the start
            const double onMaster = std::fabs(p * base::kPpqn - ticksIn);
            const double onCount = std::fabs(p * base::kPpqn - (ticksIn - c.missing));
            worst = std::max(worst, std::min(onMaster, onCount) * s.P);
        }
        const auto [frame, p] = s.ppq.back();
        const double endTicks = p * base::kPpqn - (frame - s.t0) / s.P;
        std::printf("midi.sync: %s at 120 BPM: off both grids by %.2f frames at worst, ends %+.4f ticks from the "
                    "master, %d step(s) back\n",
                    c.what, worst, endTicks, backSteps);
        INFO(c.what);
        CHECK(worst <= 4.0 * kMsFrames); // inside a clean master's jitter allowance (the drift test's)
        CHECK(std::fabs(endTicks + c.missing) * s.P < 1.0); // on the counted grid at the end
        CHECK(backSteps <= (c.missing > 0 ? 1 : 0));        // one move onto the counted grid, no wandering
    }
}

TEST_CASE("midi.sync: Stop, then Continue after a short pause of the clock, resumes at the clock's tempo")
{
    // A master that sends no clock while stopped: Stop, 300 ms of silence (under the 0.5 s loss limit), Continue. The
    // first tick after the pause starts the transport, at the tempo of the clock before it.
    Slave s(120.0);
    s.add(s.t0 - s.P / 2, 0xFA);
    s.ticks(0, 192);
    s.add(s.t0 + 191.5 * s.P, 0xFC);
    const double pause = 0.3 * kRate;
    s.add(s.t0 + 191.6 * s.P + pause, 0xFB);
    for (int n = 192; n < 480; ++n)
        s.add(s.t0 + n * s.P + pause, 0xF8);
    s.run(s.t0 + 470 * s.P + pause);
    double worst = 0.0;
    int n = 0;
    for (const auto& [frame, p] : s.ppq)
    {
        const double k = (frame - (s.t0 + pause)) / s.P - 192.0;
        if (k < 0.0)
            continue;
        worst = std::max(worst, std::fabs(p - (192.0 + k) / base::kPpqn) * base::kPpqn * s.P);
        ++n;
    }
    INFO("after the Continue: max error " << worst << " frames over " << n << " blocks");
    CHECK(n > 100);
    CHECK(worst < 1.0);
}

TEST_CASE("midi.sync: a followed Continue's start is a Continue's (BlockContext::continuedThisBlock), a Start's not")
{
    // What a LOOP AFTER REC take tells apart: a Continue keeps the song position (the loop keeps its place in the
    // bars), a Start is a new run from step 1.
    Slave s(120.0);
    s.add(s.t0 - s.P / 2, 0xFA);
    s.ticks(0, 120);
    s.add(s.t0 + 47.5 * s.P, 0xFC);
    s.add(s.t0 + 71.5 * s.P, 0xFB);
    s.add(s.t0 + 95.5 * s.P, 0xFA); // a Start while playing: a restart from the top
    s.f.sort();
    std::vector<bool> continued; // each start edge's flag
    while (static_cast<double>(s.r.frame()) < s.t0 + 110 * s.P)
    {
        s.f.pump(s.r);
        s.r.blocks(1);
        s.r.out.clear();
        if (const auto& c = s.r.e->context(); c.startedThisBlock)
            continued.push_back(c.continuedThisBlock);
    }
    REQUIRE(continued.size() == 3);
    CHECK_FALSE(continued[0]);
    CHECK(continued[1]);
    CHECK_FALSE(continued[2]);
}

TEST_CASE("midi.sync: an SPP while the master is stopped is where its Continue resumes, ticks or Stop meanwhile")
{
    // The master has stopped (its Stop came) with its clock running: it sends SPP 16 (bar 2), a Stop again, then
    // Continue. Its stopped clock's ticks are not song progress.
    Slave s(120.0);
    s.ticks(0, 96);
    s.add(s.t0 + 5.5 * s.P, 0xFC);
    s.add(s.t0 + 20.5 * s.P, 0xF2, 16, 0);
    s.add(s.t0 + 70.5 * s.P, 0xFC);
    s.add(s.t0 + 95.5 * s.P, 0xFB);
    s.ticks(96, 300);
    s.run(s.t0 + 290 * s.P);
    int n = 0;
    const double worst = s.worstFrom(96.0, 4.0, n);
    INFO("after the Continue: max error " << worst << " frames over " << n << " blocks");
    CHECK(n > 100);
    CHECK(worst < 1.0);
}

TEST_CASE("midi.sync: a loop SPP while the unit is stopped and the master plays: Stop / Continue resume where the "
          "master is")
{
    // The master plays (Start), the unit is stopped by its own STOP, the master loops back to bar 1 (SPP 0, as a DAW
    // does while playing), plays on, stops and continues: the unit resumes at the master's song position then.
    Slave s(120.0);
    s.add(s.t0 - s.P / 2, 0xFA);
    s.ticks(0, 96);
    s.run(s.t0 + 40 * s.P);
    s.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0}); // the unit's own STOP
    s.add(s.t0 + 47.5 * s.P, 0xF2, 0, 0); // the master loops to bar 1
    s.add(s.t0 + 95.5 * s.P, 0xFC);       // 48 ticks later it stops
    s.add(s.t0 + 119.5 * s.P, 0xFB);      // and continues
    s.ticks(96, 320);
    s.run(s.t0 + 310 * s.P);
    // The song position at the Continue's first tick (stream tick 120): the loop's 48 ticks (from tick 48 to 95).
    int n = 0;
    const double worst = s.worstFrom(120.0, 48.0 / base::kPpqn, n);
    INFO("after the Continue: max error " << worst << " frames over " << n << " blocks");
    CHECK(n > 100);
    CHECK(worst < 1.0);
}

TEST_CASE("midi.sync: a song position after Start or Continue applies on the first clock tick", "[clock-edge]")
{
    const auto source = GENERATE(SyncSource::DinMidi, SyncSource::UsbMidi);
    const auto command = GENERATE(0xFA, 0xFB);
    miditest::Rig r;
    r.midi().setSyncSource(source);
    const int port = r.midi().syncPort();
    r.in(1, {static_cast<std::uint8_t>(command)}, port);
    r.in(8, {0xF2, 16, 0}, port); // bar 2
    r.in(12, {0xF2, 32, 0}, 1 - port); // the other input must not move it
    r.blocks(1);
    CHECK_FALSE(r.e->transport().playing());
    r.in(r.frame() + 4, {0xF8}, port);
    r.blocks(1);
    REQUIRE(r.e->transport().playing());
    CHECK(r.e->transport().transport().startPpq() == 4.0);
    CHECK(r.sent(0xFA).empty());
    CHECK(r.sent(0xFB).size() == 1);
    const auto spp = r.sent(0xF2);
    REQUIRE(spp.size() == 1);
    CHECK(spp[0].bytes[1] == 16);
}

TEST_CASE("midi.sync: switching off incoming transport cancels a start waiting for clock", "[clock-edge]")
{
    miditest::Rig r;
    r.midi().setSyncSource(SyncSource::DinMidi);
    r.in(1, {0xFA});
    r.blocks(1);
    REQUIRE_FALSE(r.e->transport().playing());
    r.midi().setEnable(false, Enable::StartStop, false);
    r.in(r.frame() + 4, {0xF8});
    r.blocks(1);
    CHECK(r.midi().stats().ticksIn == 1);
    CHECK_FALSE(r.e->transport().playing());
    CHECK(r.sent(0xFA).empty());
}

TEST_CASE("midi.sync: an SPP and a Continue with no tick between resume at the SPP")
{
    // The master plays, the unit is stopped by its own STOP; the master sends SPP 16 and, before any tick, a Stop and
    // a Continue: the unit resumes at bar 2.
    Slave s(120.0);
    s.add(s.t0 - s.P / 2, 0xFA);
    s.ticks(0, 48);
    s.run(s.t0 + 30 * s.P);
    s.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
    s.add(s.t0 + 47.3 * s.P, 0xF2, 16, 0);
    s.add(s.t0 + 47.5 * s.P, 0xFC);
    s.add(s.t0 + 47.7 * s.P, 0xFB);
    s.ticks(48, 300);
    s.run(s.t0 + 290 * s.P);
    int n = 0;
    const double worst = s.worstFrom(48.0, 4.0, n);
    INFO("after the Continue: max error " << worst << " frames over " << n << " blocks");
    CHECK(n > 100);
    CHECK(worst < 1.0);
}

TEST_CASE("midi.sync: the master's state is forgotten when IN START/STOP/CONTINUE is switched, the clock is lost or "
          "another port is followed")
{
    // Switched: the master stopped at bar 1.5 (its resume position), IN START/STOP/CONTINUE goes off and on while the
    // unit is located to bar 3 on its own. The master's Continue resumes where the unit is, not at the old position.
    {
        Slave s(120.0);
        s.add(s.t0 - s.P / 2, 0xFA);
        s.add(s.t0 + 47.5 * s.P, 0xFC);
        s.ticks(0, 72);
        s.run(s.t0 + 60 * s.P);
        s.r.midi().setEnable(false, Enable::StartStop, false);
        s.r.midi().setEnable(false, Enable::StartStop, true);
        s.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Locate, 8.0});
        s.add(s.t0 + 71.5 * s.P, 0xFB);
        s.ticks(72, 300);
        s.run(s.t0 + 290 * s.P);
        int n = 0;
        const double worst = s.worstFrom(72.0, 8.0, n);
        INFO("switched: after the Continue: max error " << worst << " frames over " << n << " blocks");
        CHECK(n > 100);
        CHECK(worst < 1.0);
    }
    // Lost, or another port followed: the master played (Start), the unit stopped on its own, then the clock went
    // silent for 1 s, or SYNC SOURCE moved to USB. An SPP that comes with the clock (back, or from the other port) is a
    // cue (located to), not the playing master's loop.
    for (const bool lost : {true, false})
    {
        Slave s(120.0);
        s.add(s.t0 - s.P / 2, 0xFA);
        s.ticks(0, 96);
        s.run(s.t0 + 40 * s.P);
        s.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
        double back = s.t0 + 95 * s.P + kRate;
        int port = 0;
        if (! lost)
        {
            s.run(s.t0 + 60 * s.P);
            s.r.midi().setSyncSource(SyncSource::UsbMidi);
            back = s.t0 + 70 * s.P;
            port = s.r.midi().syncPort();
            REQUIRE(port != 0);
        }
        s.add(back, 0xF2, 16, 0, port);
        for (int n = 0; n < 48; ++n)
            s.add(back + (n + 0.5) * s.P, 0xF8, 0, 0, port);
        s.run(back + 48 * s.P);
        INFO((lost ? "clock lost" : "another port"));
        CHECK_FALSE(s.r.e->transport().playing());
        CHECK(s.r.e->transport().ppq() == 4.0);
    }
}
