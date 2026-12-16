// The clock follower on its own (engine/midi_rt/ClockFollower, SYN-012/013): a master's clock as real ones deliver it —
// a late tick, a stall and its burst of catch-up ticks, gradual returns, extra ticks, phase steps, lost ticks, pauses,
// tempo changes, ±1 ms jitter and DAW clocks rendered with their audio blocks — fed tick by tick on synthetic times.
// Every F8 counts once whatever the clock does (a follower that infers ticks from gaps fails the count checks), and
// the tempo stays the clock's.
#include "engine/midi_rt/ClockFollower.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>

using engine::midi_rt::ClockFollower;

namespace
{
constexpr double kRate = base::kEngineRate;

// A master's clock at `bpm`, tick n due at n·P, the follower told tick 0 is beat 0. `shift(n)` = ms added to tick n (a
// late tick, a stall, a phase step); `sent(n)` = false for a tick that never comes; `jitterMs` = Gaussian jitter (σ) on
// top. Ticks stay in order: a tick arrives one DIN byte after the previous one at the soonest. Reports the worst
// |tempo − bpm| once locked (after the first 2 s), whether the count always equalled the ticks received (every F8
// counted once: none invented, none dropped — a follower that infers ticks from gaps fails it), and the re-locks.
struct ClockRun
{
    double worstBpm = 0.0;
    bool countExact = true;
    std::uint64_t reacquisitions = 0;
};
template <typename Shift, typename Sent>
ClockRun clockRun(double bpm, int ticks, Shift shift, Sent sent, double jitterMs = 0.0, unsigned seed = 1)
{
    ClockFollower f;
    f.prepare(kRate);
    f.setNextTickPosition(0.0);
    const double P = 60.0 * kRate / (24.0 * bpm);
    std::mt19937 rng(seed);
    std::normal_distribution<double> jitter(0.0, 1.0);
    ClockRun r;
    double prev = -1.0e9;
    std::int64_t received = 0;
    for (int n = 0; n < ticks; ++n)
    {
        if (! sent(n))
            continue;
        const double t0 = n * P + shift(n) * kRate / 1000.0 + jitterMs * jitter(rng) * kRate / 1000.0;
        const double t = std::max(t0, prev + 0.00032 * kRate);
        prev = t;
        f.onTick(t);
        r.countExact = r.countExact && std::fabs(f.lastTickPpq() - static_cast<double>(received) / 24.0) < 1e-9;
        ++received;
        if (n * P > 2.0 * kRate && f.locked())
            r.worstBpm = std::max(r.worstBpm, std::fabs(f.tempo() - bpm));
    }
    r.reacquisitions = f.reacquisitions();
    return r;
}
const auto everyTick = [](int) { return true; };
const auto onTime = [](int) { return 0.0; };
} // namespace

TEST_CASE("midi.follower: one hour of jittery fractional tempo after a week of uptime", "[clock-hour]")
{
    ClockFollower f;
    f.prepare(kRate);
    f.setNextTickPosition(0.0);
    constexpr double period = 60.0 * kRate / (base::kPpqn * 137.3 * 1.0001); // master 100 ppm fast
    constexpr double origin = 7.0 * 86400 * kRate;
    constexpr int count = static_cast<int>(3600.0 * kRate / period);
    constexpr int window = 4 * 4 * base::kPpqn; // four bars
    std::mt19937 rng(1701);
    std::uniform_real_distribution<double> jitter(-0.001 * kRate, 0.001 * kRate);
    double early = 0.0, late = 0.0, peak = 0.0;
    for (int n = 0; n < count; ++n)
    {
        const double ideal = origin + n * period;
        f.onTick(ideal + jitter(rng));
        if (n == ClockFollower::kLockTicks - 1)
            REQUIRE(f.locked());
        if (n < window)
            continue;
        if (! f.hasPosition())
            FAIL("Lost position on tick " << n);
        const double error = (f.ppqAt(ideal) * base::kPpqn - n) * period;
        peak = std::max(peak, std::abs(error));
        if (n < 2 * window)
            early += error / window;
        if (n >= count - window)
            late += error / window;
    }
    CHECK(f.ticks() == count);
    CHECK(peak < kRate * 0.001);
    CHECK(std::abs(late - early) < kRate * 0.001);
}

TEST_CASE("midi.follower: a single late tick is jitter, however late: the tempo and the count hold")
{
    for (const double bpm : {60.0, 90.0, 120.0, 174.0})
        for (const double ms : {12.0, 20.0, 30.0, 45.0})
        {
            const auto r = clockRun(bpm, 600, [&](int n) { return n == 300 ? ms : 0.0; }, everyTick);
            std::printf("midi.follower: %5.1f BPM, one tick %4.1f ms late: worst tempo error %.4f BPM, re-locks %llu\n",
                        bpm, ms, r.worstBpm, static_cast<unsigned long long>(r.reacquisitions));
            INFO(bpm << " BPM, one tick " << ms << " ms late");
            // The late tick is off the line by more than the deviation limit: held out of it, the line goes on
            // untouched. (Kept in the line, it bent the 2 s fit by its leverage, ≈ 0.1 BPM at 60 BPM, 30 ms; a re-lock
            // on it would be tens of BPM.)
            CHECK(r.worstBpm < 0.01);
            CHECK(r.countExact);
            CHECK(r.reacquisitions == 0);
        }
}

TEST_CASE("midi.follower: a stall of the master and its burst of catch-up ticks leave the tempo and the count")
{
    // The master stops sending for `stall` ms and then sends the ticks it owes at once, back on its grid after them.
    for (const double bpm : {120.0, 174.0})
        for (const double stall : {45.0, 150.0, 300.0})
        {
            const double P = 60.0 / (24.0 * bpm) * 1000.0, from = 300 * P; // ms
            const auto owed = [&](int n) { return n * P >= from && n * P < from + stall ? from + stall - n * P : 0.0; };
            const auto r = clockRun(bpm, 700, owed, everyTick);
            std::printf("midi.follower: %5.1f BPM, %3.0f ms stall + catch-up burst: worst tempo error %.4f BPM, "
                        "re-locks %llu\n",
                        bpm, stall, r.worstBpm, static_cast<unsigned long long>(r.reacquisitions));
            INFO(bpm << " BPM, " << stall << " ms stall");
            CHECK(r.worstBpm < 0.25);
            CHECK(r.countExact);
            CHECK(r.reacquisitions == 0);
        }
}

TEST_CASE("midi.follower: a stall's catch-up ticks on USB polls, a gradual return and a jump ahead keep the tempo")
{
    // A DAW renderer that stalls and then renders the blocks it owes 2 ms apart: the missed ticks come 5 ms apart (one
    // per USB poll) and then the clock is back on its grid. A tick 40 ms late whose followers come back 5 ms a tick. A
    // master that jumps ahead: three extra ticks back to back while the previous one was on time.
    for (const double bpm : {120.0, 174.0, 200.0})
    {
        const double P = 60.0 / (24.0 * bpm) * 1000.0, from = 300 * P; // ms
        for (const double stall : {60.0, 150.0, 300.0})
        {
            // Tick n of the stall goes out at the stall's end plus 5 ms per tick before it, if still before its time.
            const auto polled = [&](int n)
            {
                if (n * P < from || n * P >= from + stall + 0.0)
                    return 0.0;
                const int k = static_cast<int>((n * P - from) / P);
                const double at = from + stall + 5.0 * k;
                return at > n * P ? at - n * P : 0.0;
            };
            const auto r = clockRun(bpm, 700, polled, everyTick);
            std::printf("midi.follower: %5.1f BPM, %3.0f ms stall, catch-up on 5 ms polls: worst tempo error %.4f "
                        "BPM\n",
                        bpm, stall, r.worstBpm);
            INFO(bpm << " BPM, " << stall << " ms stall, polled catch-up");
            CHECK(r.worstBpm < 0.25);
            CHECK(r.countExact);
        }
        const auto returning = [&](int n) { return n >= 300 && n < 308 ? 40.0 - 5.0 * (n - 300) : 0.0; };
        auto r = clockRun(bpm, 700, returning, everyTick);
        std::printf("midi.follower: %5.1f BPM, 40 ms late coming back 5 ms a tick: worst tempo error %.4f BPM\n", bpm,
                    r.worstBpm);
        INFO(bpm << " BPM, gradual return");
        CHECK(r.worstBpm < 0.25);
        CHECK(r.countExact);
        // Three extra ticks right after tick 299 (the master's count runs ahead by three), then its grid three on.
        ClockFollower f;
        f.prepare(kRate);
        f.setNextTickPosition(0.0);
        const double Pf = P * kRate / 1000.0;
        double worst = 0.0;
        int received = 0;
        for (int n = 0; n < 700; ++n)
        {
            f.onTick(n * Pf);
            ++received;
            if (n == 299)
                for (int extra = 1; extra <= 3; ++extra, ++received)
                    f.onTick(n * Pf + extra * 0.00032 * kRate);
            if (n * Pf > 2.0 * kRate && f.locked())
                worst = std::max(worst, std::fabs(f.tempo() - bpm));
        }
        std::printf("midi.follower: %5.1f BPM, 3 extra ticks at once: worst tempo error %.4f BPM\n", bpm, worst);
        INFO(bpm << " BPM, 3 extra ticks at once");
        CHECK(worst < 0.005 * bpm); // the re-lock starts on the first tick spaced like the clock (0.4 % at worst)
        CHECK(std::fabs(f.lastTickPpq() - (received - 1) / 24.0) < 1e-9);
    }
}

TEST_CASE("midi.follower: a Continue after a pause in the first beats starts on its tick, at the tempo it had")
{
    // Start, 12 ticks, the master stops and sends nothing for 300 ms, Continue: the follower has had no quarter of
    // ticks yet, but the Continue's tick starts a fresh line on itself at the locked tempo.
    for (const double bpm : {120.0, 174.0})
    {
        ClockFollower f;
        f.prepare(kRate);
        const double P = 60.0 * kRate / (24.0 * bpm), pause = 0.3 * kRate;
        f.setNextTickPosition(0.0);
        for (int n = 0; n < 12; ++n)
            f.onTick(n * P);
        REQUIRE(f.locked());
        f.setNextTickPosition(12.0 / 24.0);
        const double t = 11 * P + pause;
        f.onTick(t);
        INFO(bpm << " BPM");
        CHECK(f.locked());
        CHECK(std::fabs(f.tempo() - bpm) < 0.01);
        CHECK(f.lastTickTime() == t); // its own sample, where the transport starts
        CHECK(std::fabs(f.lastTickPpq() - 0.5) < 1e-12);
        double worst = 0.0;
        for (int n = 1; n < 200; ++n)
        {
            f.onTick(t + n * P);
            if (f.locked())
                worst = std::max(worst, std::fabs(f.tempo() - bpm));
        }
        CHECK(worst < 0.01);
    }
}

TEST_CASE("midi.follower: a phase step under the break threshold moves the line, it does not bend it")
{
    // Half a period: no break by the gap, but every tick is off the line by more than the deviation limit. They are
    // held, and three on one line at the clock's period start a fresh line there with the tempo it had. (Taken into
    // the 2 s line, the step bent it ≈ 0.9 BPM, 4.5 % at 20 BPM where 2 s holds 16 ticks.)
    for (const double bpm : {20.0, 60.0, 120.0, 174.0})
    {
        const double P = 60.0 / (24.0 * bpm) * 1000.0;
        const auto r = clockRun(bpm, 600, [&](int n) { return n >= 300 ? 0.5 * P : 0.0; }, everyTick);
        std::printf("midi.follower: %5.1f BPM, phase step of half a period: worst tempo error %.4f BPM, re-locks "
                    "%llu\n",
                    bpm, r.worstBpm, static_cast<unsigned long long>(r.reacquisitions));
        INFO(bpm << " BPM");
        CHECK(r.worstBpm < 0.01);
        CHECK(r.countExact);
    }
}

TEST_CASE("midi.follower: a phase step, lost ticks and a short pause add no tick to the count; the tempo holds")
{
    // Every F8 counts once and a gap never adds one (a step of about a period looks the same as a lost tick): the
    // count is the ticks received, and the line, re-fitted on the clock after the break, keeps the tempo.
    for (const double bpm : {90.0, 120.0, 174.0})
    {
        const double P = 60.0 / (24.0 * bpm) * 1000.0; // ms
        for (const double step : {15.0, 25.0, 45.0, 80.0})
        {
            const auto r = clockRun(bpm, 600, [&](int n) { return n >= 300 ? step : 0.0; }, everyTick);
            std::printf("midi.follower: %5.1f BPM, phase step %4.1f ms: worst tempo error %.4f BPM\n", bpm, step,
                        r.worstBpm);
            INFO(bpm << " BPM, phase step " << step << " ms");
            // A step past the break threshold (0.9 period) or the deviation limit restarts the line on the clock with
            // the tempo it had. (Taken into the 2 s line, a step under the break threshold bent it, ≈ 1.7 BPM at
            // 90 BPM, 25 ms.)
            CHECK(r.worstBpm < 0.01);
            CHECK(r.countExact);
        }
        for (const int missing : {1, 3, static_cast<int>(300.0 / P)})
        {
            const auto r = clockRun(bpm, 600, onTime, [&](int n) { return n < 300 || n >= 300 + missing; });
            std::printf("midi.follower: %5.1f BPM, %2d ticks missing: worst tempo error %.4f BPM\n", bpm, missing,
                        r.worstBpm);
            INFO(bpm << " BPM, " << missing << " ticks missing");
            CHECK(r.worstBpm < 0.25);
            CHECK(r.countExact);
        }
    }
}

TEST_CASE("midi.follower: with ±1 ms jitter or a DAW burst clock, a break never adds a tick to the count")
{
    // Jitter blurs a break: the follower may take a late tick for a step, or a step for jitter. Whatever it takes it
    // for, the count stays the ticks received, and the tempo stays within the jitter's 6-tick lock error.
    double worst[4] = {0.0, 0.0, 0.0, 0.0}; // relative tempo error per case
    int runs = 0;
    for (const double bpm : {120.0, 174.0})
    {
        const double P = 60.0 / (24.0 * bpm) * 1000.0;
        for (unsigned seed = 1; seed <= 20; ++seed)
        {
            const ClockRun cases[] = {
                clockRun(
                    bpm, 600, [](int n) { return n == 300 ? 30.0 : 0.0; }, everyTick, 1.0, seed),
                clockRun(
                    bpm, 600, [](int n) { return n >= 300 ? 25.0 : 0.0; }, everyTick, 1.0, seed),
                clockRun(
                    bpm, 600, onTime, [](int n) { return n != 300; }, 1.0, seed),
                clockRun(
                    bpm, 600,
                    [&](int n) { return n * P >= 300 * P && n * P < 300 * P + 150.0 ? 300 * P + 150.0 - n * P : 0.0; },
                    everyTick, 1.0, seed)};
            for (int c = 0; c < 4; ++c)
            {
                INFO(bpm << " BPM, seed " << seed << ", case " << c);
                CHECK(cases[c].countExact);
                worst[c] = std::max(worst[c], cases[c].worstBpm / bpm);
                ++runs;
            }
        }
    }
    // The DAW burst model of test_midi_sync.cpp (each 512-frame block's ticks at its start, 48 kHz, then a 5 ms USB
    // poll), with one tick 30 / 50 / 80 ms late, over 30 clock phases.
    const double block = 512.0 / 48000.0 * 1000.0, poll = 5.0;
    double burstWorst = 0.0;
    for (const double late : {30.0, 50.0, 80.0})
        for (int phase = 0; phase < 30; ++phase)
        {
            const double bpm = 174.0, P = 60.0 / (24.0 * bpm) * 1000.0, off = phase * 0.37;
            const auto burst = [&](int n)
            {
                const double t = n * P + off, sent = std::ceil(t / block) * block;
                return std::ceil(sent / poll) * poll - n * P + (n == 300 ? late : 0.0);
            };
            const auto r = clockRun(bpm, 600, burst, everyTick);
            INFO("DAW burst clock, one tick " << late << " ms late, phase " << phase);
            CHECK(r.countExact);
            burstWorst = std::max(burstWorst, r.worstBpm / bpm);
            ++runs;
        }
    std::printf(
        "midi.follower: %d jittered / burst runs; worst tempo error with +/-1 ms: late tick %.2f %%, phase step "
        "%.2f %%, lost tick %.2f %%, stall %.2f %%\n",
        runs, worst[0] * 100.0, worst[1] * 100.0, worst[2] * 100.0, worst[3] * 100.0);
    // A fresh line on jittered ticks keeps the tempo it had as its prior until its own slope shows another, so the
    // error stays the 2 s line's own. (A 6-tick line on them, the re-lock before, was σ_t · √(12 / (6 · 35)) ≈ 0.24 ms
    // of period error, 1.1 % at 120 BPM per σ: a few % at worst over these runs.)
    for (const double w : worst)
        CHECK(w < 0.01);
    std::printf("midi.follower: DAW burst clock with a late tick: worst tempo error %.2f %%\n", burstWorst * 100.0);
    CHECK(burstWorst < 0.01);
}

TEST_CASE("midi.follower: DAW clocks of every common block size and long stalls keep the tempo")
{
    // A DAW that renders its clock with its audio: each block's ticks go out at the block's start, then wait for the
    // next USB poll. 256 / 512 / 1024 frames at 44.1 and 48 kHz, 1 and 5 ms polls: the jitter estimate must learn
    // the clock's spread from all its ticks (ticks 0…26 ms late), so no false re-lock or break comes of it.
    double worst = 0.0;
    std::uint64_t relocks = 0;
    for (const double frames : {256.0, 512.0, 1024.0})
        for (const double dawRate : {44100.0, 48000.0})
            for (const double poll : {1.0, 5.0})
                for (const double bpm : {120.0, 160.0, 200.0})
                    for (int phase = 0; phase < 8; ++phase)
                    {
                        const double P = 60.0 / (24.0 * bpm) * 1000.0, block = frames / dawRate * 1000.0;
                        const double off = phase * block / 8.0 + 0.123;
                        const auto daw = [&](int n)
                        {
                            const double t = n * P + off, sent = std::ceil(t / block) * block;
                            return std::ceil(sent / poll) * poll - n * P;
                        };
                        const auto r = clockRun(bpm, 1200, daw, everyTick);
                        INFO(frames << " frames at " << dawRate << " Hz, " << poll << " ms poll, " << bpm << " BPM");
                        CHECK(r.countExact);
                        worst = std::max(worst, r.worstBpm / bpm);
                        relocks += r.reacquisitions;
                    }
    std::printf("midi.follower: DAW clocks (block sizes, rates, polls): worst tempo error after 2 s %.2f %%, re-locks "
                "%llu\n",
                worst * 100.0, static_cast<unsigned long long>(relocks));
    CHECK(worst < 0.01);
    CHECK(relocks == 0);
    // A stall up to the 0.5 s loss limit and past it, the owed ticks following on 2 ms polls.
    for (const double bpm : {120.0, 200.0, 240.0})
        for (const double stall : {200.0, 400.0, 480.0})
        {
            const double P = 60.0 / (24.0 * bpm) * 1000.0, from = 300 * P, end = from + stall;
            const auto owed = [&](int n)
            {
                if (n < 300)
                    return 0.0;
                const double at = end + 2.0 * (n - 300);
                return at > n * P ? at - n * P : 0.0;
            };
            const auto r = clockRun(bpm, 900, owed, everyTick);
            INFO(bpm << " BPM, " << stall << " ms stall, catch-up on 2 ms polls");
            CHECK(r.worstBpm < 0.01 * bpm);
            CHECK(r.countExact);
        }
}

namespace
{
// A DAW that renders its clock with its audio blocks: a tick due at `t` ms goes out at the next block's start, then
// waits for the next USB poll (the model of the DAW clock tests above).
double dawArrival(double t, double blockMs, double pollMs)
{
    return std::ceil(std::ceil(t / blockMs) * blockMs / pollMs) * pollMs;
}

// Gaussian numbers that are the same with every standard library (std::normal_distribution's are not): Box–Muller on
// std::mt19937, whose sequence the standard fixes.
struct PortableGauss
{
    std::mt19937 rng;
    bool have = false;
    double spare = 0.0;
    explicit PortableGauss(unsigned seed) : rng(seed) {}
    double operator()()
    {
        if (have)
        {
            have = false;
            return spare;
        }
        const double u1 = (static_cast<double>(rng()) + 1.0) / 4294967297.0;
        const double u2 = static_cast<double>(rng()) / 4294967296.0;
        const double m = std::sqrt(-2.0 * std::log(u1));
        spare = m * std::sin(6.283185307179586 * u2);
        have = true;
        return m * std::cos(6.283185307179586 * u2);
    }
};
} // namespace

TEST_CASE("midi.follower: late ticks that come back slowly and extra ticks a few ms apart keep the tempo")
{
    // A tick late and its followers coming back to the clock's grid a little each tick (a master's scheduler catching
    // up smoothly): a fresh line on them would be the faster clock they are meanwhile. Extra ticks 5 ms apart (the
    // master's count runs ahead) look like a faster clock for as many ticks.
    for (const double bpm : {120.0, 200.0})
    {
        for (const double late : {10.0, 20.0, 40.0})
            for (const double back : {0.5, 1.0, 2.0})
            {
                const auto returning = [&](int n) { return n >= 300 ? std::max(0.0, late - back * (n - 300)) : 0.0; };
                const auto r = clockRun(bpm, 900, returning, everyTick);
                INFO(bpm << " BPM, " << late << " ms late coming back " << back << " ms a tick");
                CHECK(r.worstBpm < 0.01 * bpm);
                CHECK(r.countExact);
            }
        const double Pf = 60.0 * kRate / (24.0 * bpm);
        for (const int extra : {1, 2, 3})
        {
            ClockFollower f;
            f.prepare(kRate);
            f.setNextTickPosition(0.0);
            double worst = 0.0;
            int received = 0;
            for (int n = 0; n < 700; ++n)
            {
                f.onTick(n * Pf);
                ++received;
                if (n == 299)
                    for (int e = 1; e <= extra; ++e, ++received)
                        f.onTick(n * Pf + e * 0.005 * kRate);
                if (n * Pf > 2.0 * kRate && f.locked())
                    worst = std::max(worst, std::fabs(f.tempo() - bpm));
            }
            std::printf("midi.follower: %5.1f BPM, %d extra ticks 5 ms apart: worst tempo error %.4f BPM\n", bpm, extra,
                        worst);
            INFO(bpm << " BPM, " << extra << " extra ticks 5 ms apart");
            CHECK(worst < 0.01);
            CHECK(std::fabs(f.lastTickPpq() - (received - 1) / 24.0) < 1e-9);
        }
    }
    // The same returns under ±1 ms (σ) jitter, coming back no faster than the jitter scatters them: a known limit. The
    // fresh line keeps the tempo while its ticks head back to the old line, but now and then it takes the faster clock
    // they are meanwhile for a new tempo (≈ 8 % at worst over these runs, 21 % before); this checks it stays there.
    double worst = 0.0;
    for (const double bpm : {120.0, 174.0})
        for (unsigned seed = 1; seed <= 10; ++seed)
            for (const double back : {1.0, 2.0})
            {
                const auto returning = [&](int n) { return n >= 300 ? std::max(0.0, 20.0 - back * (n - 300)) : 0.0; };
                const auto r = clockRun(bpm, 900, returning, everyTick, 1.0, seed);
                CHECK(r.countExact);
                worst = std::max(worst, r.worstBpm / bpm);
            }
    std::printf("midi.follower: 20 ms late coming back 1-2 ms a tick, +/-1 ms jitter: worst tempo error %.2f %%\n",
                worst * 100.0);
    CHECK(worst < 0.10);
}

TEST_CASE("midi.follower: a stall in the first beats after a Start leaves the tempo")
{
    // The master stalls 100…300 ms after the k-th tick and sends the ticks it owes back to back or on 5 ms polls: a
    // break, held once the line has a period, before the jitter is measured too. The tempo while locked stays within
    // 1 % from the Start on. (Known limits: a stall right after the first tick, before there is a period, and one
    // under kEarlyGapSeconds past a period in the first 2 s still go into the line.)
    for (const double bpm : {120.0, 174.0})
        for (const double poll : {0.32, 5.0})
            for (const int k : {2, 4, 8, 12, 20, 23})
                for (const double stall : {100.0, 200.0, 300.0})
                {
                    const double P = 60.0 / (24.0 * bpm) * 1000.0, end = k * P + stall;
                    ClockFollower f;
                    f.prepare(kRate);
                    f.setNextTickPosition(0.0);
                    double worst = 0.0;
                    bool countExact = true;
                    for (int n = 0; n < 300; ++n)
                    {
                        const double t = n >= k ? std::max(n * P, end + poll * (n - k)) : n * P;
                        f.onTick((t + 50.0) * kRate / 1000.0);
                        countExact = countExact && std::fabs(f.lastTickPpq() - n / 24.0) < 1e-9;
                        if (f.locked())
                            worst = std::max(worst, std::fabs(f.tempo() - bpm) / bpm);
                    }
                    INFO(bpm << " BPM, " << stall << " ms stall after tick " << k << ", catch-up " << poll
                             << " ms apart");
                    CHECK(worst < 0.01);
                    CHECK(countExact);
                }
}

TEST_CASE("midi.follower: a DAW clock that stalls past the loss limit, and 2048-frame DAW clocks, keep the tempo")
{
    // A DAW clock of 1024-frame blocks stalls 450 / 600 ms, past the 0.5 s loss limit, and catches up on its grid: the
    // locked line is held across the loss, so the catch-up ticks go back onto it instead of starting a line of their
    // own. Then DAW clocks of 2048-frame blocks at fast tempos (a block longer than three ticks): the jitter estimate
    // learns their spread, no false break or re-lock comes of it.
    const double block = 1024.0 / 44100.0 * 1000.0;
    for (const double bpm : {60.0, 90.0, 120.0})
        for (const double stall : {450.0, 600.0})
            for (const double poll : {2.0, 5.0})
                for (int phase = 0; phase < 6; ++phase)
                {
                    const double P = 60.0 / (24.0 * bpm) * 1000.0, from = 300 * P, end = from + stall;
                    const double off = phase * block / 6.0 + 0.123;
                    const auto stalled = [&](int n)
                    {
                        double t = n * P;
                        if (n >= 300)
                            t = std::max(t, end + poll * (n - 300));
                        return dawArrival(t + off, block, 5.0) - n * P;
                    };
                    const auto r = clockRun(bpm, 900, stalled, everyTick);
                    INFO(bpm << " BPM, " << stall << " ms stall, catch-up on " << poll << " ms polls, phase " << phase);
                    CHECK(r.worstBpm < 0.01 * bpm);
                    CHECK(r.countExact);
                }
    double worst = 0.0;
    std::uint64_t relocks = 0;
    for (const double dawRate : {44100.0, 48000.0})
        for (const double poll : {1.0, 5.0, 10.0})
            for (const double bpm : {174.0, 200.0})
                for (int phase = 0; phase < 8; ++phase)
                {
                    const double P = 60.0 / (24.0 * bpm) * 1000.0, big = 2048.0 / dawRate * 1000.0;
                    const double off = phase * big / 8.0 + 0.123;
                    const auto daw = [&](int n) { return dawArrival(n * P + off, big, poll) - n * P; };
                    const auto r = clockRun(bpm, 1200, daw, everyTick);
                    INFO("2048 frames at " << dawRate << " Hz, " << poll << " ms poll, " << bpm << " BPM, phase "
                                           << phase);
                    CHECK(r.countExact);
                    worst = std::max(worst, r.worstBpm / bpm);
                    relocks += r.reacquisitions;
                }
    std::printf("midi.follower: 2048-frame DAW clocks at 174 / 200 BPM: worst tempo error after 2 s %.2f %%, re-locks "
                "%llu\n",
                worst * 100.0, static_cast<unsigned long long>(relocks));
    CHECK(worst < 0.01);
    CHECK(relocks == 0);
}

TEST_CASE("midi.follower: under ±1 ms jitter a tempo change is followed within two sixteenths; grown jitter is learnt")
{
    // A 10 % step either way under ±1 ms (σ) jitter: the ticks leave the line, three of them on one line at the new
    // period start a fresh line, whose own slope soon outweighs the old tempo. Within 1 % from 24 ticks after the step
    // on. (The jitter estimate used to learn the deviation itself as jitter, which held the re-lock off for ~120
    // ticks.)
    double worst = 0.0;
    for (const double bpm : {120.0, 200.0})
        for (const double ratio : {0.9, 1.1})
            for (unsigned seed = 1; seed <= 10; ++seed)
            {
                ClockFollower f;
                f.prepare(kRate);
                f.setNextTickPosition(0.0);
                std::mt19937 rng(seed);
                std::normal_distribution<double> jitter(0.0, 0.001 * kRate);
                const double P0 = 60.0 * kRate / (24.0 * bpm), P1 = P0 / ratio;
                double prev = -1.0e9;
                for (int n = 0; n < 600; ++n)
                {
                    const double ideal = n < 300 ? n * P0 : 300 * P0 + (n - 300) * P1;
                    const double t = std::max(ideal + jitter(rng), prev + 0.00032 * kRate);
                    prev = t;
                    f.onTick(t);
                    if (n >= 300 + 24)
                    {
                        INFO(bpm << " BPM x" << ratio << ", seed " << seed << ", tick " << n - 300
                                 << " after the step");
                        REQUIRE(f.locked());
                        worst = std::max(worst, std::fabs(f.tempo() / (bpm * ratio) - 1.0));
                    }
                }
            }
    std::printf("midi.follower: 10 %% tempo steps, +/-1 ms jitter: worst tempo error from 24 ticks on %.2f %%\n",
                worst * 100.0);
    CHECK(worst < 0.01);
    // Jitter that grows mid-run, 0.5 → 2, 1 → 3 and 0.2 → 4 ms (σ): held ticks on both sides of the line end their
    // hold as jitter, which is learnt, and the line keeps the tempo. (Over 400 runs of the 20× jump the follower before
    // was 4.7 % off once.)
    for (const double to : {2.0, 3.0, 4.0})
    {
        const double from = to == 2.0 ? 0.5 : to == 3.0 ? 1.0 : 0.2;
        double w = 0.0;
        for (const double bpm : {120.0, 200.0})
            for (unsigned seed = 1; seed <= 50; ++seed)
            {
                PortableGauss g(seed);
                const double P = 60.0 * kRate / (24.0 * bpm);
                ClockFollower f;
                f.prepare(kRate);
                f.setNextTickPosition(0.0);
                double prev = -1.0e9;
                for (int n = 0; n < 1500; ++n)
                {
                    const double j = (n < 500 ? from : to) * 0.001 * kRate;
                    const double t = std::max(n * P + j * g(), prev + 0.00032 * kRate);
                    prev = t;
                    f.onTick(t);
                    if (n >= 500 && f.locked())
                        w = std::max(w, std::fabs(f.tempo() / bpm - 1.0));
                }
            }
        std::printf("midi.follower: jitter %.1f -> %.1f ms: worst tempo error after the change %.2f %%\n", from, to,
                    w * 100.0);
        INFO("jitter " << from << " -> " << to << " ms");
        CHECK(w < 0.01);
    }
}

TEST_CASE("midi.follower: a sudden drop to half the tempo is followed within a sixteenth or two")
{
    for (const double to : {60.0, 50.0})
    {
        ClockFollower f;
        f.prepare(kRate);
        f.setNextTickPosition(0.0);
        const double from = 120.0, P0 = 60.0 * kRate / (24.0 * from), P1 = 60.0 * kRate / (24.0 * to);
        int n = 0;
        double t = 0.0;
        for (; n < 300; ++n, t += P0)
            f.onTick(t);
        double lockedAfter = -1.0;
        for (int k = 0; k < 120; ++k, ++n, t += P1)
        {
            f.onTick(t);
            const bool onTempo = std::fabs(f.tempo() - to) < ClockFollower::kHysteresisBpm;
            if (lockedAfter < 0.0 && f.locked() && onTempo)
                lockedAfter = k;
        }
        std::printf("midi.follower: 120 -> %.0f BPM at once: on the new tempo after %.0f ticks\n", to, lockedAfter);
        INFO("120 -> " << to << " BPM");
        CHECK(std::fabs(f.lastTickPpq() - (n - 1) / 24.0) < 1e-9); // every F8 counted once, none invented
        CHECK(lockedAfter >= 0.0);
        CHECK(lockedAfter <= 12.0);
        CHECK(std::fabs(f.tempo() - to) < ClockFollower::kHysteresisBpm);
    }
}
