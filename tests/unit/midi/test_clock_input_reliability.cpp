// The MIDI clock input path: Start on a jittery running clock, a cold Start on a far tempo, tempo ramps, an xrun.
// Same rig as test_clock_follow_lead.cpp.
#include "MidiRig.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/PatternData.h"
#include "model/Project.h"
#include <memory>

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
constexpr int kLead = 512;
constexpr int kTicksPerBar = 4 * base::kPpqn;

struct Msg
{
    double at;
    std::uint8_t b0, b1, b2;
    int size;
};
struct Block
{
    std::int64_t frame;
    double p0, p1;
    bool playing, started;
    double startPpq;
};
struct Rig2
{
    miditest::Rig r;
    engine::AudioIO io;
    int port = 0;
    std::vector<Msg> q;
    std::size_t next = 0;
    std::vector<Block> blocks;
    explicit Rig2(SyncSource source, double projectBpm = 97.0)
    {
        r.e->transport().setTempo(projectBpm);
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
    const Block* firstPlaying() const
    {
        for (const auto& b : blocks)
            if (b.playing)
                return &b;
        return nullptr;
    }
    // frame (block start) at which the transport first reaches ppq q (heard at that + kLead)
    double crossing(double qq) const
    {
        for (const auto& b : blocks)
            if (b.playing && b.p0 <= qq && b.p1 > qq)
                return static_cast<double>(b.frame) + (qq - b.p0) / (b.p1 - b.p0) * engine::kBlockFrames;
        return -1.0;
    }
};
} // namespace

TEST_CASE("midi.clock: Start on a running jittery clock starts on step 1 (ppq 0)", "[clock-reliability]")
{
    int skipped = 0, runs = 0;
    double worstStart = 0.0;
    for (unsigned seed = 1; seed <= 40; ++seed)
    {
        Rig2 L(SyncSource::UsbMidi);
        const double P = 60.0 * kRate / (base::kPpqn * 120.0);
        const double t0 = 2 * kTicksPerBar * P + 100.0 + 7.0 * seed;
        std::mt19937 rng(seed);
        std::uniform_real_distribution<double> jitter(-kRate / 1000.0, kRate / 1000.0);
        for (int n = -2 * kTicksPerBar; n < kTicksPerBar; ++n)
            L.add(t0 + n * P + jitter(rng), 0xF8);
        L.add(t0 - P / 2, 0xFA);
        L.sort();
        L.runUntil(t0 + kTicksPerBar * P);
        const Block* b = L.firstPlaying();
        REQUIRE(b != nullptr);
        ++runs;
        if (b->startPpq > 0.0 || b->p0 > 0.0)
        {
            ++skipped;
            worstStart = std::max(worstStart, b->startPpq);
        }
    }
    std::printf("jittery Start: %d of %d starts begin after ppq 0 (worst start ppq %.5f)\n", skipped, runs, worstStart);
    CHECK(skipped == 0);
}

TEST_CASE("midi.clock: Start on a jittery running clock plays step 1's note", "[clock-reliability]")
{
    int missed = 0, runs = 0;
    for (unsigned seed = 1; seed <= 40; ++seed)
    {
        Rig2 L(SyncSource::UsbMidi);
        auto p = model::newProject();
        p->scenes[0].tracks[0].type = model::TrackType::Midi;
        p->scenes[0].tracks[0].midi.length = 1.0;
        for (int s = 0; s < 16; s += 4)
        {
            auto& c = p->scenes[0].patterns[0].cells[0][static_cast<std::size_t>(s)];
            c.trig = model::Trig::Full;
            c.velocity = 100;
        }
        L.r.e->installScene(*engine::scene::buildSceneImage(*p, 0, L.r.e->fx()));
        const auto* d = engine::seq::buildPattern(p->scenes[0].patterns[0]);
        L.r.e->sequencer().install(0, 0, d);
        const double P = 60.0 * kRate / (base::kPpqn * 120.0);
        const double t0 = 2 * kTicksPerBar * P + 100.0 + 7.0 * seed;
        std::mt19937 rng(seed);
        std::uniform_real_distribution<double> jitter(-kRate / 1000.0, kRate / 1000.0);
        for (int n = -2 * kTicksPerBar; n < kTicksPerBar; ++n)
            L.add(t0 + n * P + jitter(rng), 0xF8);
        L.add(t0 - P / 2, 0xFA);
        L.sort();
        L.runUntil(t0 + kTicksPerBar * P - 2 * P);
        int ons = 0;
        for (const auto& s : L.r.sent(0x90, 0))
            if (s.bytes[2] > 0)
                ++ons;
        ++runs;
        const Block* b = L.firstPlaying();
        if (ons < 4)
        {
            ++missed;
            std::printf("  seed %u: %d of 4 notes in the first bar, start ppq %.5f\n", seed, ons,
                        b ? b->startPpq : -1.0);
        }
        L.r.e->sequencer().install(0, 0, nullptr);
        engine::seq::destroyPattern(d);
    }
    std::printf("jittery Start: step 1 missing in %d of %d starts\n", missed, runs);
    CHECK(missed == 0);
}

TEST_CASE("midi.clock: a cold Start (no clock before FA) with project tempo far from the master's",
          "[clock-reliability]")
{
    for (const double bpm : {140.0, 80.0})
    {
        Rig2 L(SyncSource::DinMidi, 110.0);
        const double P = 60.0 * kRate / (base::kPpqn * bpm);
        const double t0 = 20000.0;
        L.add(t0 - 0.3 * P, 0xFA);
        for (int n = 0; n < 4 * kTicksPerBar; ++n)
            L.add(t0 + n * P, 0xF8);
        L.sort();
        L.runUntil(t0 + 4 * kTicksPerBar * P);
        // heard error of steps 1..8 (sixteenths): (crossing + kLead) − master's time of that step
        std::printf("cold start, project 110, master %.0f BPM, heard error of 16ths (ms):", bpm);
        double late = 0.0, early = 0.0, last = 0.0;
        for (int s = 0; s < 8; ++s)
        {
            const double at = L.crossing(s * 0.25);
            const double err = (at + kLead - (t0 + s * 6 * P)) * 1000.0 / kRate;
            late = std::max(late, err);
            early = std::min(early, err);
            last = err;
            std::printf(" %+.1f", err);
        }
        std::printf("\n");
        // Step 1 can only be heard the output latency after its tick arrives (13 ms with this rig's 512 frames; the
        // SP-16's own period is far shorter), and the first ticks run on the project tempo until three agree. From
        // there it is steered in, never jumped: never early, on the beat within two beats (before: a jump of up to
        // two ticks at the lock, step 2 up to 38 ms early, a clock-out tick doubled or lost).
        CHECK(early > -0.5);
        CHECK(late < 20.0);
        CHECK(std::fabs(last) < 0.5);
    }
}

TEST_CASE("midi.clock: a tempo ramp is followed without a phase sawtooth", "[clock-reliability]")
{
    // DIN master, clean clock, 120 BPM for 2 bars, then a linear ramp over `bars` bars, then steady.
    for (const auto& [delta, rampBars] : {std::pair{20.0, 8}, std::pair{8.0, 16}, std::pair{-20.0, 8}})
    {
        Rig2 L(SyncSource::DinMidi);
        const double P1 = 60.0 * kRate / (base::kPpqn * 120.0);
        const double t0 = kTicksPerBar * P1 + 300.0;
        std::vector<double> T;
        double t = t0;
        const int rampFrom = 2 * kTicksPerBar, rampTicks = rampBars * kTicksPerBar,
                  total = (rampBars + 6) * kTicksPerBar;
        for (int n = 0; n < total; ++n)
        {
            T.push_back(t);
            double bpm = 120.0;
            if (n >= rampFrom)
                bpm = n < rampFrom + rampTicks ? 120.0 + delta * (n - rampFrom) / rampTicks : 120.0 + delta;
            t += 60.0 * kRate / (base::kPpqn * bpm);
        }
        for (int n = -kTicksPerBar; n < 0; ++n)
            L.add(t0 + n * P1, 0xF8);
        for (double x : T)
            L.add(x, 0xF8);
        L.add(t0 - P1 / 2, 0xFA);
        L.sort();
        L.runUntil(T.back());
        const auto master = [&](double at)
        {
            // piecewise-linear interpolation of tick times
            auto it = std::upper_bound(T.begin(), T.end(), at);
            if (it == T.begin() || it == T.end())
                return -1.0;
            const std::size_t i = static_cast<std::size_t>(it - T.begin()) - 1;
            return (static_cast<double>(i) + (at - T[i]) / (T[i + 1] - T[i])) / base::kPpqn;
        };
        double worst = 0.0, sum = 0.0;
        int n = 0;
        double worstQ = 0.0;
        for (const auto& b : L.blocks)
        {
            const double heard = static_cast<double>(b.frame + kLead);
            const double q = master(heard);
            if (! b.playing || q < 8.0 || q > 4.0 * (rampBars + 2))
                continue;
            const double fpq = 60.0 * kRate / 130.0;
            const double errMs = (b.p0 - q) * fpq * 1000.0 / kRate;
            if (std::fabs(errMs) > worst)
            {
                worst = std::fabs(errMs);
                worstQ = q;
            }
            sum += errMs;
            ++n;
        }
        std::printf("ramp 120->%.0f over %d bars: heard error mean %+.2f ms, worst %.2f ms (at quarter %.1f), "
                    "reacquisitions %llu\n",
                    120.0 + delta, rampBars, sum / n, worst, worstQ,
                    static_cast<unsigned long long>(L.r.midi().follower().reacquisitions()));
        CHECK(worst < 1.5); // before: 3.8 to 4.4 ms behind on the steeper ramps (a straight line through 2 s of ticks)
    }
}

TEST_CASE("midi.clock: AudioClock after a one-period xrun (time jumps, the engine's frames do not)",
          "[clock-reliability]")
{
    engine::midi_rt::AudioClock c;
    c.prepare(kRate);
    const int P = 64;
    const double nsPerFrame = 1.0e9 / kRate;
    std::int64_t frame = 0;
    double t = 1.0e9;
    for (int i = 0; i < 4000; ++i, frame += P, t += P * nsPerFrame)
        c.period(frame, std::llround(t), P, 128);
    t += P * nsPerFrame; // one period of real time lost (the device restarted a period later)
    int settled = -1;
    double first = 0.0;
    for (int i = 0; i < 4000; ++i, frame += P, t += P * nsPerFrame)
    {
        c.period(frame, std::llround(t), P, 128, 0.0, i == 0); // the device reports the time it lost
        const double err = (c.frameOf(std::llround(t)) - static_cast<double>(frame)); // frames; 0 = right
        if (i == 0)
            first = err;
        if (settled < 0 && std::fabs(err) < 2.0)
            settled = i;
    }
    std::printf("AudioClock: arrival→frame error right after a 1-period xrun %.1f frames; within 2 frames after %d "
                "periods (%.0f ms)\n",
                first, settled, settled * P * 1000.0 / kRate);
    CHECK(settled < 4);
}

TEST_CASE("midi.clock: a second cold Start at the same tempo, and one after the DAW's tempo changed",
          "[clock-reliability]")
{
    for (const double bpm2 : {80.0, 100.0})
    {
        Rig2 L(SyncSource::DinMidi, 110.0);
        const double P = 60.0 * kRate / (base::kPpqn * 80.0), P2 = 60.0 * kRate / (base::kPpqn * bpm2);
        const double t0 = 20000.0;
        L.add(t0 - 0.3 * P, 0xFA);
        for (int n = 0; n < 2 * kTicksPerBar; ++n)
            L.add(t0 + n * P, 0xF8);
        L.add(t0 + (2 * kTicksPerBar - 0.5) * P, 0xFC);
        const double t1 = t0 + 2 * kTicksPerBar * P + 3.0 * kRate; // 3 s stopped, no clock
        L.add(t1 - 0.3 * P2, 0xFA);
        for (int n = 0; n < 2 * kTicksPerBar; ++n)
            L.add(t1 + n * P2, 0xF8);
        L.sort();
        L.runUntil(t1 + 2 * kTicksPerBar * P2);
        std::vector<Block> second;
        for (const auto& b : L.blocks)
            if (static_cast<double>(b.frame) > t1 - P2)
                second.push_back(b);
        std::printf("second cold start (80 then %.0f BPM), heard error of 16ths (ms):", bpm2);
        double late = 0.0, early = 0.0, last = 0.0;
        for (int s = 0; s < 6; ++s)
        {
            double at = -1.0;
            for (const auto& b : second)
                if (b.playing && b.p0 <= s * 0.25 && b.p1 > s * 0.25)
                {
                    at = static_cast<double>(b.frame) + (s * 0.25 - b.p0) / (b.p1 - b.p0) * engine::kBlockFrames;
                    break;
                }
            REQUIRE(at >= 0.0);
            const double err = (at + kLead - (t1 + s * 6 * P2)) * 1000.0 / kRate;
            late = std::max(late, err);
            early = std::min(early, err);
            last = err;
            std::printf(" %+.1f", err);
        }
        std::printf("\n");
        CHECK(early > -0.5); // as the first cold start: never early, steered in
        CHECK(late < 20.0);
        CHECK(std::fabs(last) < 0.5);
    }
}
