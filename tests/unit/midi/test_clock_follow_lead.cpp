// A followed MIDI clock is heard in time with the master (bug report: "MIDI In ... lags and shifted timing").
//
// A tick is placed at its arrival + the input latency, and what the unit renders is heard the device's output lead
// later. Following the ticks as placed put the unit's audio (and its clock out, its MIDI tracks) input latency + output
// lead behind the master: 192 frames (≈ 4.4 ms) on the SP-16's default 64-frame period. The follower is read that far
// ahead, brought in by steering after each Start, Continue or SPP so the transport never jumps past the step there; a
// transport adopted onto a running clock where it is (PLAY with IN START/STOP off, the clock back after a loss) takes
// it at once, so it stays where it is heard.
//
// Each test runs the engine on a real-time anchor: one 64-frame period per call, the device's output latency
// kLead frames (more than the jump threshold at 120 BPM, so a jump would show), messages stamped with their arrival.
// The master is heard on its own ticks: its tick n is at t0 + n·P, where it is sent. The unit's position at a block
// start F is heard at F + kLead; it should be the master's position then.
#include "MidiRig.h"
#include "midi/Parser.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using engine::midi_rt::Enable;
using engine::midi_rt::SyncSource;

namespace
{
constexpr double kRate = base::kEngineRate;
constexpr int kLead = 512;            // the device's output latency (frames)
constexpr int kTicksPerBar = 4 * base::kPpqn;

struct Msg
{
    double at; // arrival (engine frames on the device clock)
    std::uint8_t b0, b1, b2;
    int size;
};

struct Block
{
    std::int64_t frame;  // the block's first frame
    double p0, p1;       // the transport's [ppqStart, ppqEnd)
    bool playing, started;
    double startPpq;
};

// The engine on a real device clock, fed the master's messages as they arrive.
struct LiveRig
{
    miditest::Rig r;
    engine::AudioIO io;
    int port = 0;
    std::vector<Msg> q;
    std::size_t next = 0;
    std::vector<Block> blocks;

    explicit LiveRig(SyncSource source)
    {
        r.e->transport().setTempo(97.0); // the project's own tempo, far from the clock's
        r.midi().setSyncSource(source);
        r.midi().setEnable(true, Enable::Clock, true);
        r.midi().setEnable(true, Enable::StartStop, true);
        port = r.midi().syncPort();
        io.frames = engine::kBlockFrames;
        io.outputLatencyFrames = kLead;
    }
    static std::int64_t stamp(double frame) { return 1'000'000'000LL + std::llround(frame * 1.0e9 / kRate); }
    void add(double at, std::uint8_t b0, std::uint8_t b1 = 0, std::uint8_t b2 = 0, int size = 1)
    {
        q.push_back({at, b0, b1, b2, size});
    }
    void sort()
    {
        std::stable_sort(q.begin() + static_cast<std::ptrdiff_t>(next), q.end(),
                         [](const Msg& a, const Msg& b) { return a.at < b.at; });
    }
    // One period: every message that has arrived by its start goes in, stamped with its arrival.
    void step()
    {
        const auto frame = static_cast<double>(r.frame());
        for (; next < q.size() && q[next].at <= frame; ++next)
        {
            engine::midi_rt::MidiInEvent e;
            e.timeNs = stamp(q[next].at);
            e.port = static_cast<std::uint8_t>(port);
            e.size = static_cast<std::uint8_t>(q[next].size);
            e.bytes = {q[next].b0, q[next].b1, q[next].b2};
            r.midi().hub().pushIn(port, e);
        }
        io.timeNs = stamp(frame);
        r.e->process(io);
        r.drain();
        const auto& c = r.e->context();
        blocks.push_back({r.frame() - engine::kBlockFrames, c.ppqStart, c.ppqEnd, c.playing, c.startedThisBlock,
                          r.e->transport().transport().startPpq()});
    }
    void runUntil(double frame)
    {
        while (static_cast<double>(r.frame()) < frame)
            step();
    }
    // The unit's heard error against a master whose position is `masterPpq(t)` at time t (frames; + = the unit early).
    template <class F>
    double heardError(const Block& b, double framesPerTick, F masterPpq) const
    {
        return (b.p0 - masterPpq(static_cast<double>(b.frame + kLead))) * base::kPpqn * framesPerTick;
    }
};

// Every position the transport plays is played once: each playing block starts where the last one ended (no jump
// forward that would skip an event, none back that would play one twice), at a rate the steer allows.
void checkContinuous(const std::vector<Block>& blocks, std::size_t from, std::size_t to, double framesPerTick)
{
    const double nominal = engine::kBlockFrames / (base::kPpqn * framesPerTick); // quarters per block
    for (std::size_t i = from + 1; i < to && i < blocks.size(); ++i)
    {
        const auto& a = blocks[i - 1];
        const auto& b = blocks[i];
        if (! a.playing || ! b.playing || b.started)
            continue;
        INFO("block at frame " << b.frame << ": ppq " << a.p1 << " → " << b.p0 << ", advance " << (b.p1 - b.p0));
        REQUIRE(b.p0 == a.p1);
        REQUIRE(b.p1 - b.p0 <= nominal * 1.0501);
        REQUIRE(b.p1 - b.p0 >= nominal * 0.9499);
    }
}

// The first playing block from `from` on: a start edge on `ppq` (step 1's position played, not skipped).
std::size_t checkStartsOn(const std::vector<Block>& blocks, std::size_t from, double ppq)
{
    for (std::size_t i = from; i < blocks.size(); ++i)
        if (blocks[i].playing)
        {
            INFO("first playing block at frame " << blocks[i].frame << ": [" << blocks[i].p0 << ", " << blocks[i].p1
                                                  << "), start " << blocks[i].startPpq);
            REQUIRE(blocks[i].started);
            CHECK(blocks[i].startPpq == ppq);
            CHECK(blocks[i].p0 <= ppq);
            CHECK(blocks[i].p1 > ppq);
            return i;
        }
    FAIL("never started");
    return blocks.size();
}
} // namespace

TEST_CASE("midi.sync.lead: a followed clock is heard on the master's ticks, step 1 is never skipped",
          "[clock-lead]")
{
    const auto source = GENERATE(SyncSource::DinMidi, SyncSource::UsbMidi);
    for (const double bpm : {98.0, 120.0, 173.3})
    {
        INFO((source == SyncSource::DinMidi ? "DIN" : "USB") << ", " << bpm << " BPM");
        LiveRig L(source);
        const double P = 60.0 * kRate / (base::kPpqn * bpm);
        const double t0 = 2.0 * kTicksPerBar * P + 777.0; // tick 0 of the song: a bar of clock before it
        for (int n = -kTicksPerBar; n < 10 * kTicksPerBar; ++n)
            L.add(t0 + n * P, 0xF8);
        L.add(t0 - P / 2, 0xFA);
        L.sort();
        L.runUntil(t0 + 10 * kTicksPerBar * P);

        REQUIRE(L.r.midi().followLead() == Catch::Approx(kLead + L.r.midi().inputLatency()));
        const std::size_t first = checkStartsOn(L.blocks, 0, 0.0);
        checkContinuous(L.blocks, first, L.blocks.size(), P);
        const auto master = [&](double t) { return (t - t0) / (base::kPpqn * P); };
        // From the second bar on the unit is heard with the master (before the fix: input latency + lead behind).
        double worst = 0.0, sum = 0.0;
        int n = 0;
        for (const auto& b : L.blocks)
            if (b.playing && master(static_cast<double>(b.frame)) >= 4.0)
            {
                const double err = L.heardError(b, P, master);
                worst = std::max(worst, std::fabs(err));
                sum += err;
                ++n;
            }
        std::printf("clock lead %s %.1f BPM: heard vs master mean %.2f, max %.2f frames\n",
                    source == SyncSource::DinMidi ? "DIN" : "USB", bpm, sum / n, worst);
        CHECK(worst < 1.5);
        // The clock out goes on to the next unit in the chain with the master's ticks: once each, when it is heard.
        const auto starts = L.r.sent(0xFA);
        REQUIRE(starts.size() == 1);
        std::vector<double> ticks;
        for (const auto& o : L.r.sent(0xF8))
            if (o.at >= starts[0].at - 0.5)
                ticks.push_back(o.at);
        REQUIRE(ticks.size() >= static_cast<std::size_t>(10 * kTicksPerBar - 4));
        for (std::size_t i = 1; i < ticks.size(); ++i)
        {
            INFO("out tick " << i);
            REQUIRE(ticks[i] - ticks[i - 1] > 0.9 * P);
            REQUIRE(ticks[i] - ticks[i - 1] < 1.1 * P);
        }
        for (std::size_t i = static_cast<std::size_t>(kTicksPerBar); i < ticks.size(); ++i)
        {
            INFO("out tick " << i << " leaves at " << ticks[i] + kLead << ", the master's at " << t0 + i * P);
            CHECK(std::fabs(ticks[i] + kLead - (t0 + static_cast<double>(i) * P)) <= 1.5);
        }
    }
}

TEST_CASE("midi.sync.lead: Stop, SPP and Continue resume on the SPP; repeated Start / Stop always begins on step 1",
          "[clock-lead]")
{
    const auto source = GENERATE(SyncSource::DinMidi, SyncSource::UsbMidi);
    LiveRig L(source);
    const double P = 60.0 * kRate / (base::kPpqn * 120.0);
    // The master's clock runs throughout. It plays 1 bar from each of 5 Starts and stops a quarter later, then sends
    // an SPP to bar 3 and a Continue.
    constexpr int kCycle = kTicksPerBar + 2 * base::kPpqn; // ticks from one Start to the next
    double t = kTicksPerBar * P + 500.0;
    std::vector<double> origins;
    for (int n = -kTicksPerBar; n < 0; ++n)
        L.add(t + n * P, 0xF8);
    for (int cycle = 0; cycle < 5; ++cycle)
    {
        L.add(t - P / 3, 0xFA);
        origins.push_back(t);
        for (int n = 0; n < kCycle; ++n)
            L.add(t + n * P, 0xF8);
        L.add(t + (kTicksPerBar + base::kPpqn - 0.5) * P, 0xFC);
        t += kCycle * P;
    }
    L.add(t, 0xF8);
    L.add(t + 0.25 * P, 0xF2, 32, 0, 3); // SPP 32 sixteenths: bar 3
    L.add(t + 0.5 * P, 0xFB);
    const double tc = t + P; // the Continue's first tick
    for (int n = 0; n < 3 * kTicksPerBar; ++n)
        L.add(tc + n * P, 0xF8);
    L.sort();

    std::size_t from = 0;
    for (const double origin : origins)
    {
        L.runUntil(origin + kTicksPerBar * P);
        const std::size_t first = checkStartsOn(L.blocks, from, 0.0);
        checkContinuous(L.blocks, first, L.blocks.size(), P);
        const auto master = [&](double at) { return (at - origin) / (base::kPpqn * P); };
        // Within the bar the start's lag is steered out (no jump): the last beat is heard with the master.
        const auto& b = L.blocks.back();
        CHECK(std::fabs(L.heardError(b, P, master)) < 1.5);
        L.runUntil(origin + (kTicksPerBar + base::kPpqn + 12) * P);
        CHECK_FALSE(L.r.e->transport().playing());
        from = L.blocks.size();
    }
    L.runUntil(tc + 3 * kTicksPerBar * P);
    const std::size_t first = checkStartsOn(L.blocks, from, 8.0);
    checkContinuous(L.blocks, first, L.blocks.size(), P);
    const auto master = [&](double at) { return 8.0 + (at - tc) / (base::kPpqn * P); };
    CHECK(std::fabs(L.heardError(L.blocks.back(), P, master)) < 1.5);
    CHECK(L.r.sent(0xFA).size() == 5);
}

TEST_CASE("midi.sync.lead: a master that changes tempo, or whose ticks jitter, is still heard on its beat",
          "[clock-lead]")
{
    LiveRig L(SyncSource::UsbMidi);
    // 120 BPM for 4 bars, then 132 BPM; every tick ±1 ms (a DAW over USB).
    const double P1 = 60.0 * kRate / (base::kPpqn * 120.0), P2 = 60.0 * kRate / (base::kPpqn * 132.0);
    const double t0 = kTicksPerBar * P1 + 300.0;
    std::mt19937 rng(11);
    std::uniform_real_distribution<double> jitter(-kRate / 1000.0, kRate / 1000.0);
    const auto tickTime = [&](int n) {
        return n <= 4 * kTicksPerBar ? t0 + n * P1 : t0 + 4 * kTicksPerBar * P1 + (n - 4 * kTicksPerBar) * P2;
    };
    for (int n = -kTicksPerBar; n < 12 * kTicksPerBar; ++n)
        L.add(tickTime(n) + jitter(rng), 0xF8);
    L.add(t0 - P1 / 2, 0xFA);
    L.sort();
    L.runUntil(tickTime(12 * kTicksPerBar - 1));
    const std::size_t first = checkStartsOn(L.blocks, 0, 0.0);
    (void) first;
    const auto master = [&](double at) {
        const double change = tickTime(4 * kTicksPerBar);
        return at < change ? (at - t0) / (base::kPpqn * P1) : 16.0 + (at - change) / (base::kPpqn * P2);
    };
    for (const auto& [fromQ, toQ, P] : {std::tuple {8.0, 16.0, P1}, std::tuple {40.0, 47.0, P2}})
    {
        double sum = 0.0;
        int n = 0;
        for (const auto& b : L.blocks)
        {
            const double q = master(static_cast<double>(b.frame + kLead));
            if (b.playing && q >= fromQ && q < toQ)
            {
                sum += L.heardError(b, P, master);
                ++n;
            }
        }
        INFO("bars " << fromQ / 4 + 1 << "–" << toQ / 4 << ": mean heard error " << sum / n << " frames");
        REQUIRE(n > 0);
        CHECK(std::fabs(sum / n) < 0.5 * kRate / 1000.0); // within the master's own jitter
    }
}

TEST_CASE("midi.sync.lead: INTERNAL and offline renders read nothing ahead", "[clock-lead]")
{
    // No device clock (tests, offline renders): nothing to lead by.
    miditest::Rig r;
    r.midi().setSyncSource(SyncSource::DinMidi);
    r.blocks(4);
    CHECK(r.midi().followLead() == 0.0);
    // INTERNAL on a device clock: the transport runs on its own tempo, untouched.
    LiveRig L(SyncSource::Internal);
    L.r.play(120.0);
    L.runUntil(4 * kRate);
    CHECK(L.r.midi().followLead() == 0.0);
    const double P = 60.0 * kRate / (base::kPpqn * 120.0);
    const std::size_t first = checkStartsOn(L.blocks, 0, 0.0);
    checkContinuous(L.blocks, first, L.blocks.size(), P);
    const double perBlock = engine::kBlockFrames / (base::kPpqn * P);
    for (std::size_t i = first + 1; i < L.blocks.size(); ++i)
        REQUIRE(L.blocks[i].p1 - L.blocks[i].p0 == Catch::Approx(perBlock).epsilon(1e-9));
}

TEST_CASE("midi.sync.lead: an SPP while playing lands on its position (its step plays), then is heard in time",
          "[clock-lead]")
{
    const auto source = GENERATE(SyncSource::DinMidi, SyncSource::UsbMidi);
    for (const double bpm : {98.0, 120.0})
    {
        INFO(bpm << " BPM");
        LiveRig L(source);
        const double P = 60.0 * kRate / (base::kPpqn * bpm);
        const double t0 = kTicksPerBar * P + 400.0;
        // 2 bars from a Start, then the master loops: an SPP to bar 5 (quarter 16) before its next tick.
        const int jumpTick = 2 * kTicksPerBar;
        for (int n = -kTicksPerBar; n < 6 * kTicksPerBar; ++n)
            L.add(t0 + n * P, 0xF8);
        L.add(t0 - P / 2, 0xFA);
        L.add(t0 + (jumpTick - 0.5) * P, 0xF2, 64, 0, 3); // 64 sixteenths
        L.sort();
        L.runUntil(t0 + 6 * kTicksPerBar * P);
        const auto tj = t0 + jumpTick * P; // the tick that is quarter 16
        std::size_t jump = 0;
        for (std::size_t i = 1; i < L.blocks.size(); ++i)
            if (L.blocks[i].playing && L.blocks[i - 1].playing && L.blocks[i].p0 != L.blocks[i - 1].p1)
            {
                REQUIRE(jump == 0); // one jump
                jump = i;
            }
        REQUIRE(jump > 0);
        INFO("the jump's block: [" << L.blocks[jump].p0 << ", " << L.blocks[jump].p1 << ")");
        CHECK(L.blocks[jump].p0 <= 16.0);
        CHECK(L.blocks[jump].p1 > 16.0);
        checkContinuous(L.blocks, jump, L.blocks.size(), P);
        const auto master = [&](double at) { return 16.0 + (at - tj) / (base::kPpqn * P); };
        CHECK(std::fabs(L.heardError(L.blocks.back(), P, master)) < 1.5);
    }
}

TEST_CASE("midi.sync.lead: a clock that drops out and comes back keeps the unit on the master's beat, no wobble",
          "[clock-lead]")
{
    for (const double bpm : {120.0, 173.3})
    {
        INFO(bpm << " BPM");
        LiveRig L(SyncSource::DinMidi);
        const double P = 60.0 * kRate / (base::kPpqn * bpm);
        const double t0 = kTicksPerBar * P + 400.0;
        // 2 bars, then 3 s with no clock (lost, past the follower's hold), then the clock again in the master's time.
        const int gapFrom = 2 * kTicksPerBar;
        const int gapTo = gapFrom + static_cast<int>(std::ceil(3.0 * kRate / P));
        for (int n = -kTicksPerBar; n < gapTo + 4 * kTicksPerBar; ++n)
            if (n < gapFrom || n >= gapTo)
                L.add(t0 + n * P, 0xF8);
        L.add(t0 - P / 2, 0xFA);
        L.sort();
        L.runUntil(t0 + (gapTo + 4 * kTicksPerBar) * P);
        REQUIRE(L.r.e->transport().playing()); // KEEP TEMPO
        const auto master = [&](double at) { return (at - t0) / (base::kPpqn * P); };
        double worst = 0.0;
        for (const auto& b : L.blocks)
            if (b.playing && static_cast<double>(b.frame) > t0 + (gapTo + 2) * P)
                worst = std::max(worst, std::fabs(L.heardError(b, P, master)));
        INFO("worst heard error after the clock came back: " << worst << " frames");
        CHECK(worst < 4.0);
        CHECK(std::fabs(L.heardError(L.blocks.back(), P, master)) < 1.5);
    }
}

TEST_CASE("midi.sync.lead: PLAY on a running clock with IN START/STOP off keeps the unit's bars on the master's ticks",
          "[clock-lead]")
{
    LiveRig L(SyncSource::DinMidi);
    L.r.midi().setEnable(false, Enable::StartStop, false);
    const double P = 60.0 * kRate / (base::kPpqn * 120.0);
    const double t0 = 400.0;
    for (int n = 0; n < 8 * kTicksPerBar; ++n)
        L.add(t0 + n * P, 0xF8);
    L.sort();
    L.runUntil(t0 + 2 * kTicksPerBar * P + 333.0);
    L.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    L.runUntil(t0 + 8 * kTicksPerBar * P - 2 * P);
    const std::size_t first = checkStartsOn(L.blocks, 0, 0.0);
    checkContinuous(L.blocks, first, L.blocks.size(), P);
    // Heard a whole number of ticks off the master (its own bars), on the master's tick grid.
    const auto master = [&](double at) { return (at - t0) / (base::kPpqn * P); };
    const double err = L.heardError(L.blocks.back(), P, master);
    INFO("heard error " << err << " frames");
    CHECK(std::fabs(err - std::nearbyint(err / P) * P) < 1.5);
}
