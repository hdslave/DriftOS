// The MIDI clock follow and clock out, as a master drives them through the engine's own period path (a real output
// latency, DIN timing): a clock that begins with the Start, NUDGE, Start / SPP on a running clock, tempo ramps, a Stop
// just before a tick. Each test prints what it measures.
#include "MidiRig.h"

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

struct Live
{
    miditest::Rig r;
    engine::AudioIO io;
    int port = 0, lead;
    std::vector<Msg> q;
    std::size_t next = 0;
    std::vector<Block> blocks;

    explicit Live(int leadFrames = 512, double projectBpm = 97.0) : lead(leadFrames)
    {
        r.e->transport().setTempo(projectBpm);
        r.midi().setSyncSource(SyncSource::DinMidi);
        r.midi().setEnable(true, Enable::Clock, true);
        r.midi().setEnable(true, Enable::StartStop, true);
        port = r.midi().syncPort();
        io.frames = engine::kBlockFrames;
        io.outputLatencyFrames = leadFrames;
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
        const std::size_t before = r.out.size();
        r.drain();
        if (stopPushed < 0)
            for (std::size_t i = before; i < r.out.size(); ++i)
                if (r.out[i].bytes[0] == 0xFC)
                    stopPushed = static_cast<std::int64_t>(frame);
        const auto& c = r.e->context();
        blocks.push_back({r.frame() - engine::kBlockFrames, c.ppqStart, c.ppqEnd, c.playing, c.startedThisBlock,
                          r.e->transport().transport().startPpq()});
    }
    void runUntil(double frame)
    {
        while (static_cast<double>(r.frame()) < frame)
            step();
    }
    // Jumps of a playing transport (block start != previous block end), in ticks (+ forward).
    std::vector<double> jumps(std::size_t from = 0) const
    {
        std::vector<double> j;
        for (std::size_t i = std::max<std::size_t>(from, 1); i < blocks.size(); ++i)
            if (blocks[i].playing && blocks[i - 1].playing && ! blocks[i].started && blocks[i].p0 != blocks[i - 1].p1)
                j.push_back((blocks[i].p0 - blocks[i - 1].p1) * base::kPpqn);
        return j;
    }
    // Clock-out ticks sent since the last 0xFA / 0xFB, and the transport's own tick count over the same run.
    std::size_t ticksOut() const { return r.sent(0xF8).size(); }
    // The block the first Stop was handed to the port in (-1: none yet).
    std::int64_t stopPushed = -1;
    // The clock-out ticks the port (midi::Writer) puts on the wire from `from` on: a Stop drops the ticks stamped at or
    // after it that it still holds (due after the block the Stop came in, heard lead frames after their own).
    std::size_t ticksDelivered(double from = -1.0e18) const
    {
        const auto stops = r.sent(0xFC);
        std::size_t n = 0;
        for (const auto& s : r.sent(0xF8))
        {
            if (s.at < from)
                continue;
            const bool dropped =
                ! stops.empty() && s.at >= stops[0].at && s.at + lead > static_cast<double>(stopPushed);
            n += dropped ? 0 : 1;
        }
        return n;
    }
};

void printJumps(const char* what, const std::vector<double>& j)
{
    std::printf("%s: %zu jump(s)", what, j.size());
    for (std::size_t i = 0; i < j.size() && i < 6; ++i)
        std::printf(" %+.3f", j[i]);
    std::printf(" ticks\n");
}
} // namespace

// 1. A master that only sends its clock while it plays (FA, then the clock): the follower needs 6 ticks to lock and
//    the transport runs on the project's tempo meanwhile; the lock's first correction is a phase jump of several ticks
//    (forward: clock-out ticks lost downstream; back: a step and clock-out ticks played twice).
TEST_CASE("midi.clock: a clock that starts with the Start (none while stopped) is followed without a jump",
          "[clock-reliability]")
{
    for (const double bpm : {140.0, 70.0})
    {
        Live L(512, 97.0);
        const double P = 60.0 * kRate / (base::kPpqn * bpm);
        const double t0 = 20000.5;
        L.add(t0 - P / 2, 0xFA);
        const int n = 4 * kTicksPerBar;
        for (int i = 0; i < n; ++i)
            L.add(t0 + i * P, 0xF8);
        L.add(t0 + (n - 0.5) * P, 0xFC);
        L.sort();
        L.runUntil(t0 + (n + 4) * P);
        const auto j = L.jumps();
        char what[64];
        std::snprintf(what, sizeof what, "clock with the Start, master %.0f, project 97", bpm);
        printJumps(what, j);
        // The master sent n ticks from the Start; the unit sends its own clock out: one tick per master tick. The port
        // (midi::Writer) drops the ticks rendered past the Stop (stamped at or after it).
        REQUIRE(L.r.sent(0xFC).size() == 1);
        const std::size_t outTicks = L.ticksDelivered();
        std::printf("  master ticks %d, clock-out ticks %zu (FA %zu, FB %zu)\n", n, outTicks, L.r.sent(0xFA).size(),
                    L.r.sent(0xFB).size());
        CHECK(j.empty());
        CHECK(static_cast<int>(outTicks) == n);
    }
}

// 2. NUDGE while following with an amount over the steer's 5 %: the target runs away faster than the transport may
//    steer, so it jumps half a tick at a time (skipping, or with -, repeating, clock-out ticks and events).
TEST_CASE("midi.clock: NUDGE over 5 % while following steers, never jumps", "[clock-reliability]")
{
    for (const int dir : {1, -1})
    {
        Live L(512);
        const double P = 60.0 * kRate / (base::kPpqn * 120.0);
        const double t0 = 3 * P + 100.0;
        for (int i = -kTicksPerBar; i < 8 * kTicksPerBar; ++i)
            L.add(t0 + i * P, 0xF8);
        L.add(t0 - P / 2, 0xFA);
        L.sort();
        L.runUntil(t0 + 2 * kTicksPerBar * P);
        const std::size_t from = L.blocks.size();
        const std::size_t ticksBefore = L.ticksOut();
        L.r.e->transport().setNudgeAmount(10.0f);
        L.r.e->transport().setNudge(dir);
        L.runUntil(t0 + 2 * kTicksPerBar * P + 0.5 * kRate); // held 0.5 s
        L.r.e->transport().setNudge(0);
        L.runUntil(t0 + 6 * kTicksPerBar * P);
        const auto j = L.jumps(from);
        printJumps(dir > 0 ? "NUDGE + 10 % for 0.5 s" : "NUDGE - 10 % for 0.5 s", j);
        // The nudge moved the unit by 10 % of 0.5 s against the master: 50 ms, ±2.4 ticks of clock out.
        const auto sent = static_cast<long long>(L.ticksOut() - ticksBefore);
        const long long master = 4 * kTicksPerBar;
        std::printf("  clock-out ticks %lld over %lld master ticks (nudge offset %.3f ticks)\n", sent, master,
                    L.r.midi().nudgeOffset() * base::kPpqn);
        CHECK(j.empty());
    }
}

// 3. A NUDGE offset left in place (cleared only by RESET) shifts every later Start: startAt(0 + offset) begins past
//    step 1 (a positive offset), and the clock out sends SPP + Continue instead of Start.
TEST_CASE("midi.clock: a Start after a NUDGE begins on step 1 and sends Start", "[clock-reliability]")
{
    Live L(512);
    const double P = 60.0 * kRate / (base::kPpqn * 120.0);
    const double t0 = 3 * P + 100.0;
    for (int i = -kTicksPerBar; i < 8 * kTicksPerBar; ++i)
        L.add(t0 + i * P, 0xF8);
    L.add(t0 - P / 2, 0xFA);
    const double t1 = t0 + 4 * kTicksPerBar * P; // the master stops and starts again: a new Start at bar 5's tick
    L.add(t0 + (3 * kTicksPerBar + 12) * P + P / 2, 0xFC);
    L.add(t1 - P / 2, 0xFA);
    L.sort();
    L.runUntil(t0 + kTicksPerBar * P);
    L.r.e->transport().setNudgeAmount(3.0f); // the default amount
    L.r.e->transport().setNudge(1);
    L.runUntil(t0 + kTicksPerBar * P + 0.25 * kRate);
    L.r.e->transport().setNudge(0);
    L.runUntil(t1 - P);
    const std::size_t from = L.blocks.size();
    L.runUntil(t1 + kTicksPerBar * P);
    std::printf("nudge offset %.4f quarters\n", L.r.midi().nudgeOffset());
    for (std::size_t i = from; i < L.blocks.size(); ++i)
        if (L.blocks[i].started)
        {
            std::printf("restart after NUDGE: start ppq %.4f, block [%.4f, %.4f)\n", L.blocks[i].startPpq,
                        L.blocks[i].p0, L.blocks[i].p1);
            CHECK(L.blocks[i].startPpq == 0.0);
            break;
        }
    std::printf("  FA sent %zu, FB sent %zu\n", L.r.sent(0xFA).size(), L.r.sent(0xFB).size());
    CHECK(L.r.sent(0xFA).size() == 2);
    CHECK(L.r.sent(0xFB).empty());
}

// 4. Start on a jittery clock (a DAW over USB, ±1 ms): when the line puts the start tick before the block it is
//    handled in, startAt begins at ppqAt(blockStart) > 0: step 1 is outside the first block and the clock out sends
//    SPP + Continue in place of Start.
TEST_CASE("midi.clock: a Start on a jittery clock always starts at 0 and sends Start", "[clock-reliability]")
{
    int bad = 0, runs = 0, fb = 0;
    for (int seed = 1; seed <= 40; ++seed)
    {
        Live L(512);
        const double P = 60.0 * kRate / (base::kPpqn * 120.0);
        std::mt19937 rng(static_cast<unsigned>(seed));
        std::uniform_real_distribution<double> jitter(-kRate / 1000.0, kRate / 1000.0);
        std::uniform_real_distribution<double> phase(0.0, 64.0);
        const double t0 = 2 * kTicksPerBar * P + 300.0 + phase(rng);
        for (int i = -2 * kTicksPerBar; i < kTicksPerBar; ++i)
            L.add(t0 + i * P + jitter(rng), 0xF8);
        L.add(t0 - P / 2, 0xFA);
        L.sort();
        L.runUntil(t0 + kTicksPerBar * P);
        ++runs;
        for (const auto& b : L.blocks)
            if (b.started)
            {
                if (b.startPpq != 0.0)
                {
                    ++bad;
                    if (bad <= 3)
                        std::printf("seed %d: start ppq %.6f (block [%.6f, %.6f))\n", seed, b.startPpq, b.p0, b.p1);
                }
                break;
            }
        fb += L.r.sent(0xFB).empty() ? 0 : 1;
    }
    std::printf("jittery Start: %d of %d runs started past 0; %d sent Continue (FB) instead of Start\n", bad, runs, fb);
    CHECK(bad == 0);
    CHECK(fb == 0);
}

// 5. An SPP while playing to where the clock is anyway (a DAW that sends SPP at a loop or punch point that lands on
//    the running position): followLeadOn_ drops to 0, the target falls back by the whole lead (input latency + output
//    lead) and, where that is over half a tick, the transport jumps back: events and clock-out ticks repeated.
TEST_CASE("midi.clock: an SPP to the running position while playing changes nothing", "[clock-reliability]")
{
    for (const double bpm : {120.0, 300.0})
    {
        for (const int lead : {128, 512})
        {
            Live L(lead);
            const double P = 60.0 * kRate / (base::kPpqn * bpm);
            const double t0 = 3 * P + 100.0;
            const int sppTick = 4 * kTicksPerBar; // bar 5 = 64 sixteenths, on the master's tick there
            for (int i = -kTicksPerBar; i < 8 * kTicksPerBar; ++i)
                L.add(t0 + i * P, 0xF8);
            L.add(t0 - P / 2, 0xFA);
            L.add(t0 + (sppTick - 0.5) * P, 0xF2, 64, 0, 3);
            L.sort();
            L.runUntil(t0 + (sppTick - 2) * P);
            const std::size_t from = L.blocks.size();
            const std::size_t ticksBefore = L.ticksOut();
            L.runUntil(t0 + 8 * kTicksPerBar * P - P);
            const auto j = L.jumps(from);
            char what[96];
            std::snprintf(what, sizeof what, "SPP to the running position, %.0f BPM, output lead %d", bpm, lead);
            printJumps(what, j);
            const long long sent = static_cast<long long>(L.ticksOut() - ticksBefore);
            const long long master = 4 * kTicksPerBar + 1;
            std::printf("  clock-out ticks %lld for %lld master ticks; followLead %.0f\n", sent, master,
                        L.r.midi().followLead());
            CHECK(j.empty());
        }
    }
}

// 6. Measurements (no pass/fail): heard error at 30 and 300 BPM, on a tempo ramp, with a large output latency.
TEST_CASE("midi.clock: heard error at extreme tempos, ramps and large latency", "[clock-reliability]")
{
    struct Case
    {
        double bpm0, bpm1;
        int lead;
    };
    for (const auto c : {Case{30, 30, 512}, Case{300, 300, 512}, Case{100, 140, 128}, Case{120, 120, 4096}})
    {
        Live L(c.lead);
        const double P0 = 60.0 * kRate / (base::kPpqn * c.bpm0);
        const double t0 = 2 * kTicksPerBar * P0 + 333.0;
        const int bars = c.bpm0 == 30 ? 4 : 16;
        const int n = bars * kTicksPerBar;
        // tick times: a linear tempo ramp over the run (bpm per tick), master position = tick index / 24
        std::vector<double> T;
        double t = t0 - 2 * kTicksPerBar * P0;
        for (int i = -2 * kTicksPerBar; i < n; ++i)
        {
            T.push_back(t);
            const double frac = i < 0 ? 0.0 : static_cast<double>(i) / n;
            const double bpm = c.bpm0 + (c.bpm1 - c.bpm0) * frac;
            t += 60.0 * kRate / (base::kPpqn * bpm);
        }
        for (std::size_t i = 0; i < T.size(); ++i)
            L.add(T[i], 0xF8);
        L.add(t0 - P0 / 2, 0xFA);
        L.sort();
        L.runUntil(T.back());
        const auto master = [&](double at)
        {
            // position (quarters) by interpolation between ticks
            auto it = std::upper_bound(T.begin(), T.end(), at);
            if (it == T.begin() || it == T.end())
                return -1e9;
            const std::size_t k = static_cast<std::size_t>(it - T.begin()) - 1;
            const double idx = static_cast<double>(k) - 2 * kTicksPerBar + (at - T[k]) / (T[k + 1] - T[k]);
            return idx / base::kPpqn;
        };
        double worst = 0, sum = 0, worstLate = 0;
        int cnt = 0;
        double firstWorst = 0;
        for (const auto& b : L.blocks)
        {
            if (! b.playing)
                continue;
            const double heardAt = static_cast<double>(b.frame + c.lead);
            const double mq = master(heardAt);
            if (mq < 0)
                continue;
            const auto it = std::upper_bound(T.begin(), T.end(), heardAt);
            const double localP = it != T.end() && it != T.begin() ? *it - *(it - 1) : P0;
            const double err = (b.p0 - mq) * base::kPpqn * localP; // frames, + early
            if (mq < 1.0)
                firstWorst = std::max(firstWorst, std::fabs(err));
            if (mq >= 4.0)
            {
                worst = std::max(worst, std::fabs(err));
                sum += err;
                ++cnt;
                worstLate = std::min(worstLate, err);
            }
        }
        std::printf(
            "%.0f→%.0f BPM, lead %d: first beat worst %.0f frames (%.2f ms); from beat 5 mean %+.1f, max |%.1f| "
            "frames; jumps %zu\n",
            c.bpm0, c.bpm1, c.lead, firstWorst, firstWorst / kRate * 1000.0, cnt ? sum / cnt : 0.0, worst,
            L.jumps().size());
        CHECK(L.jumps().empty());
        // From beat 5 on the master's grid within a frame or two, a ramp included. (A lead of 4096 frames, 85 ms, is
        // still being steered in then: a Start that comes less than the lead before its tick, see startEarly.)
        if (c.lead <= 512)
            CHECK(worst < 2.0);
    }
}

// 7. A Stop that arrives in the last followLead frames before the master's next tick: the unit has already rendered
//    (and scheduled on its clock out) that tick, which the master never sends. Before PR 36 the render was not ahead
//    of the placed ticks, so the Stop always came first.
TEST_CASE("midi.clock: a Stop just before the master's next tick sends no extra tick", "[clock-reliability]")
{
    for (const double early : {0.5, 0.15, 0.05}) // the Stop's arrival before the next tick, in ticks
    {
        Live L(128); // followLead 192 frames: the SP-16's default period
        const double P = 60.0 * kRate / (base::kPpqn * 120.0);
        const double t0 = 3 * P + 100.0;
        const int last = 2 * kTicksPerBar - 1; // the master's last tick before its Stop (tick 192 would be bar 3)
        for (int i = -kTicksPerBar; i <= last; ++i)
            L.add(t0 + i * P, 0xF8);
        L.add(t0 - P / 2, 0xFA);
        L.add(t0 + (last + 1 - early) * P, 0xFC);
        L.sort();
        L.runUntil(t0 + (last + 6) * P);
        const auto starts = L.r.sent(0xFA);
        REQUIRE(starts.size() == 1);
        REQUIRE(L.r.sent(0xFC).size() == 1);
        const std::size_t out = L.ticksDelivered(starts[0].at - 0.5);
        std::printf("Stop %.2f tick before the next tick: master sent %d ticks from its Start, clock out %zu; the unit "
                    "paused at %.4f quarters (master at %.4f)\n",
                    early, last + 1, out, L.r.e->transport().ppq(), (last + 1) / 24.0 - 1.0 / 24.0);
        // A Stop more than the input latency and a block before the tick is in time to drop the tick the unit had
        // already rendered for it. Later than that (0.05 tick: 1 ms at 120 BPM) the tick is already on the wire, as
        // the master's own would be a moment later: one extra tick at most.
        if (early >= 0.15)
            CHECK(static_cast<int>(out) == last + 1);
        else
            CHECK(static_cast<int>(out) <= last + 2);
    }
}

// 8. On a tempo ramp: how much of the heard lag is the steering loop (transport vs the follower's target) and how much
//    the follower's line (its target vs the master).
TEST_CASE("midi.clock: ramp lag split between the steer and the follower", "[clock-reliability]")
{
    Live L(128);
    const double P0 = 60.0 * kRate / (base::kPpqn * 100.0);
    const int n = 16 * kTicksPerBar;
    std::vector<double> T;
    double t = 2 * kTicksPerBar * P0 + 333.0 - 2 * kTicksPerBar * P0;
    const double t0 = 2 * kTicksPerBar * P0 + 333.0;
    for (int i = -2 * kTicksPerBar; i < n; ++i)
    {
        T.push_back(t);
        const double bpm = 100.0 + 40.0 * (i < 0 ? 0.0 : static_cast<double>(i) / n);
        t += 60.0 * kRate / (base::kPpqn * bpm);
    }
    for (const double x : T)
        L.add(x, 0xF8);
    L.add(t0 - P0 / 2, 0xFA);
    L.sort();
    double steerSum = 0, biasSum = 0;
    int cnt = 0;
    while (static_cast<double>(L.r.frame()) < T.back())
    {
        L.step();
        const auto& m = L.r.midi();
        const auto& f = m.follower();
        if (! L.r.e->transport().playing() || ! f.hasPosition())
            continue;
        const double F = static_cast<double>(L.r.frame());
        const double ahead = F + m.syncLead() + m.followLeadApplied();
        const double target = f.ppqAt(ahead);
        const double ppq = L.r.e->transport().ppq();
        // master at the heard time of F (arrival-frame time = F + 128)
        const double heard = F + 128.0;
        auto it = std::upper_bound(T.begin(), T.end(), heard);
        if (it == T.begin() || it == T.end())
            continue;
        const std::size_t k = static_cast<std::size_t>(it - T.begin()) - 1;
        const double mq = (static_cast<double>(k) - 2 * kTicksPerBar + (heard - T[k]) / (T[k + 1] - T[k])) / 24.0;
        if (mq < 4.0)
            continue;
        const double fpq = (T[k + 1] - T[k]) * 24.0;
        steerSum += (ppq - target) * fpq;
        biasSum += (target - mq) * fpq;
        ++cnt;
    }
    std::printf("ramp 100→140 over 16 bars: transport − target mean %+.1f frames (steer); target − master mean %+.1f "
                "frames (follower line)\n",
                steerSum / cnt, biasSum / cnt);
    // Before: the steer lagged ~21 frames and the follower's straight line ~150 (a ramp's 2 s window).
    CHECK(std::fabs(steerSum / cnt) < 5.0);
    CHECK(std::fabs(biasSum / cnt) < 20.0);
}

// 9. NUDGE at the top of its range (the amount goes up to 50 %): its rate is fed forward at the master's tempo, so the
//    transport never jumps and the offset is exactly the amount held (found by a second review: from about 22 % the
//    offset grew at the nudged rate, feed² past the steer).
TEST_CASE("midi.clock: NUDGE at 30-50 % while following steers, never jumps, and moves by its amount",
          "[clock-reliability]")
{
    for (const float amount : {30.0f, 50.0f})
        for (const int dir : {1, -1})
        {
            Live L(512);
            const double P = 60.0 * kRate / (base::kPpqn * 120.0);
            const double t0 = 3 * P + 100.0;
            for (int i = -kTicksPerBar; i < 8 * kTicksPerBar; ++i)
                L.add(t0 + i * P, 0xF8);
            L.add(t0 - P / 2, 0xFA);
            L.sort();
            L.runUntil(t0 + 2 * kTicksPerBar * P);
            const std::size_t from = L.blocks.size();
            L.r.e->transport().setNudgeAmount(amount);
            L.r.e->transport().setNudge(dir);
            L.runUntil(t0 + 2 * kTicksPerBar * P + 0.5 * kRate); // held 0.5 s
            L.r.e->transport().setNudge(0);
            L.runUntil(t0 + 6 * kTicksPerBar * P);
            const double expected = dir * static_cast<double>(amount) / 100.0 * 0.5 * 48.0; // ticks
            const double got = L.r.midi().nudgeOffset() * base::kPpqn;
            std::printf("NUDGE %+d × %.0f %% for 0.5 s: offset %+.2f ticks (expected %+.2f), %zu jump(s)\n", dir,
                        static_cast<double>(amount), got, expected, L.jumps(from).size());
            CHECK(L.jumps(from).empty());
            CHECK(std::fabs(got - expected) < 0.05 * std::fabs(expected));
        }
}

// 10. A master that sends its clock only while playing, stopped and started again at another tempo within 2 s: the
//     follower's fresh line rests on the last run's tempo at first, then drops it. The error that leaves is steered
//     out like a cold start's, not jumped (before: jumps of up to 1.6 ticks, 2 clock-out ticks doubled or lost).
TEST_CASE("midi.clock: a master restarted at another tempo within 2 s is followed without a jump",
          "[clock-reliability]")
{
    for (const double bpm1 : {170.0, 80.0})
    {
        Live L(128, 97.0);
        const double P0 = 60.0 * kRate / (base::kPpqn * 120.0), P1 = 60.0 * kRate / (base::kPpqn * bpm1);
        const double t0 = 20000.5;
        const int n = 2 * kTicksPerBar;
        L.add(t0 - P0 / 2, 0xFA); // clock only while playing: run 1 at 120
        for (int i = 0; i < n; ++i)
            L.add(t0 + i * P0, 0xF8);
        L.add(t0 + (n - 0.5) * P0, 0xFC);
        const double t1 = t0 + n * P0 + 1.0 * kRate; // 1 s later, Start at the new tempo
        L.add(t1 - P1 / 2, 0xFA);
        for (int i = 0; i < n; ++i)
            L.add(t1 + i * P1, 0xF8);
        L.add(t1 + (n - 0.5) * P1, 0xFC);
        L.sort();
        L.runUntil(t1 + (n + 4) * P1);
        std::size_t from = 0;
        while (from < L.blocks.size() && static_cast<double>(L.blocks[from].frame) < t1 - P1)
            ++from;
        const auto fa = L.r.sent(0xFA), fc = L.r.sent(0xFC);
        REQUIRE(fa.size() == 2);
        REQUIRE(fc.size() == 2);
        std::size_t out = 0;
        for (const auto& s : L.r.sent(0xF8))
            out += s.at >= fa[1].at - 0.5 && s.at < fc[1].at ? 1 : 0;
        char what[80];
        std::snprintf(what, sizeof what, "restart 120 → %.0f BPM", bpm1);
        printJumps(what, L.jumps(from));
        CHECK(L.jumps(from).empty());
        CHECK(static_cast<int>(out) == n);
    }
}
