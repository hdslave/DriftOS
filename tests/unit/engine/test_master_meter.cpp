// MASTER METER (engine/mix/MasterMeter): the taps' ballistics, the 100 ms steps cut at the exact frame, the program
// values' gating (inactive, PAUSE, PLAY ONLY, RESET), the loudness of a reference sine, OVERS and correlation; in the
// whole engine: the three taps around the analog filter and the bridge's ControlId::MasterMeter.
#include "base/rt/RealtimeContract.h"
#include "dsp/BlockOps.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mix/MasterMeter.h"
#include "engine/mix/SignalScope.h"
#include "engine/scene/SceneImage.h"
#include "engine/taps/TrackTap.h"
#include "model/Scene.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <memory>
#include <numbers>
#include <vector>

using engine::kBlockFrames;
using engine::mix::MasterMeter;
using engine::mix::MasterMeterFeed;
using engine::mix::MasterMeterField;
using engine::mix::MeterTap;

namespace
{
constexpr double kFs = 44100.0;
constexpr int kOut = static_cast<int>(MeterTap::Output);

float dbOf(float linear) { return 20.0f * std::log10(linear); }

struct Rig
{
    MasterMeter m;
    std::array<float, kBlockFrames> l {}, r {};
    std::int64_t frame = 0;

    Rig()
    {
        m.prepare(kFs);
        m.setField(MasterMeterField::Active, 1.0f);
    }
    // `blocks` blocks of a 1 kHz sine at `amp` (peak), R = sign · L; through all three taps.
    void sine(int blocks, float amp, bool playing = true, float sign = 1.0f)
    {
        for (int b = 0; b < blocks; ++b)
        {
            for (int i = 0; i < kBlockFrames; ++i)
            {
                l[static_cast<std::size_t>(i)] =
                    amp * static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(frame + i) / kFs));
                r[static_cast<std::size_t>(i)] = sign * l[static_cast<std::size_t>(i)];
            }
            frame += kBlockFrames;
            push(playing);
        }
    }
    void silence(int blocks, bool playing = true)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        for (int b = 0; b < blocks; ++b)
            push(playing);
    }
    void push(bool playing)
    {
        m.tap(MeterTap::PreFilter, l.data(), r.data(), kBlockFrames);
        m.tap(MeterTap::PostFilter, l.data(), r.data(), kBlockFrames);
        m.output(l.data(), r.data(), kBlockFrames, playing);
    }
    MasterMeterFeed feed() const
    {
        MasterMeterFeed f;
        m.publish(f);
        return f;
    }
};

int blocksOf(double seconds) { return static_cast<int>(std::lround(seconds * kFs / kBlockFrames)); }
} // namespace

TEST_CASE("meter: off until Active; inactive taps leave everything alone", "[engine][meter]")
{
    MasterMeter m;
    m.prepare(kFs);
    std::array<float, kBlockFrames> x {};
    x.fill(0.5f);
    m.tap(MeterTap::PreFilter, x.data(), x.data(), kBlockFrames);
    m.output(x.data(), x.data(), kBlockFrames, true);
    MasterMeterFeed f;
    m.publish(f);
    CHECK_FALSE(f.active);
    CHECK_FALSE(f.accumulating);
    CHECK(f.peak[0][0] == 0.0f);
    CHECK(f.peak[kOut][0] == 0.0f);
    CHECK(f.steps == 0);
}

TEST_CASE("meter: a -23 dBFS 1 kHz stereo sine reads -23 LUFS, its peak, RMS and true peak", "[engine][meter]")
{
    Rig rig;
    const float amp = std::pow(10.0f, -23.0f / 20.0f);
    rig.sine(blocksOf(20.0), amp);
    const auto f = rig.feed();
    CHECK(f.active);
    CHECK(f.accumulating);
    CHECK(f.integrated == Catch::Approx(-23.0).margin(0.1));
    CHECK(f.momentary == Catch::Approx(-23.0).margin(0.1));
    CHECK(f.shortTerm == Catch::Approx(-23.0).margin(0.1));
    CHECK(f.momentaryMax == Catch::Approx(-23.0).margin(0.1));
    CHECK(f.shortTermMax == Catch::Approx(-23.0).margin(0.1));
    CHECK(f.rangeValid);
    CHECK(f.range < 0.5f); // a steady tone has no range
    for (int t = 0; t < engine::mix::kMeterTaps; ++t)
        for (int c = 0; c < 2; ++c)
        {
            INFO("tap " << t << " channel " << c);
            CHECK(dbOf(f.peak[t][c]) == Catch::Approx(-23.0).margin(0.05));
            CHECK(dbOf(f.max[t][c]) == Catch::Approx(-23.0).margin(0.05));
            CHECK(dbOf(f.rms[t][c]) == Catch::Approx(-23.0 - 3.0103).margin(0.05));
        }
    CHECK(dbOf(f.truePeakMax) == Catch::Approx(-23.0).margin(0.2));
    CHECK(f.overs == 0);
    CHECK(f.clip == 0);
    CHECK(f.correlationValid);
    CHECK(f.correlation == Catch::Approx(1.0).margin(1e-3));
}

TEST_CASE("meter: the true peak is never below the samples' own, up to the top of the band", "[engine][meter]")
{
    for (const double hz : {100.0, 5000.0, 11025.0, 18000.0, 20000.0, 21500.0})
    {
        CAPTURE(hz);
        Rig rig;
        for (int b = 0; b < blocksOf(1.0); ++b)
        {
            for (int i = 0; i < kBlockFrames; ++i)
            {
                const double t = static_cast<double>(rig.frame + i) / kFs;
                rig.l[static_cast<std::size_t>(i)] = rig.r[static_cast<std::size_t>(i)] =
                    static_cast<float>(0.5 * std::min(1.0, 5.0 * t) * std::sin(2.0 * std::numbers::pi * hz * t));
            }
            rig.frame += kBlockFrames;
            rig.push(true);
        }
        const auto f = rig.feed();
        CHECK(f.truePeakMax >= f.max[kOut][0]);
        CHECK(dbOf(f.truePeakMax) == Catch::Approx(-6.02).margin(0.3));
    }
}

TEST_CASE("meter: 100 ms steps are cut at the exact frame, whatever the block", "[engine][meter]")
{
    Rig rig;
    // 44100 frames = 689 blocks + 4 frames: ten steps of 4410 frames, the tenth closed by the last 4 frames.
    rig.sine(689, 0.1f);
    CHECK(rig.feed().steps == 9);
    rig.l.fill(0.1f);
    rig.r.fill(0.1f);
    rig.m.output(rig.l.data(), rig.r.data(), 3, true);
    CHECK(rig.feed().steps == 9);
    rig.m.output(rig.l.data(), rig.r.data(), 1, true);
    CHECK(rig.feed().steps == 10);
    // The recent ring holds each step's MOMENTARY and SHORT TERM.
    const auto f = rig.feed();
    CHECK(f.recentMomentary[(f.steps - 1) % MasterMeterFeed::kRecent] == f.momentary);
    CHECK(f.recentShortTerm[(f.steps - 1) % MasterMeterFeed::kRecent] == f.shortTerm);
}

TEST_CASE("meter: the feed says which SHORT TERM covers 3 s of the program", "[engine][meter]")
{
    Rig rig;
    const auto last = [&rig]
    {
        const auto f = rig.feed();
        return (f.recentWhole >> ((f.steps - 1) % MasterMeterFeed::kRecent) & 1u) != 0;
    };
    const auto to = [&rig](std::uint32_t steps)
    {
        while (rig.feed().steps < steps)
            rig.sine(1, 0.1f);
    };
    to(29);
    CHECK(rig.feed().recentWhole == 0);
    to(30);
    CHECK(last());
    CHECK(rig.feed().shortTermMax == rig.feed().shortTerm); // the first one the maximum counts
    to(60);
    CHECK(rig.feed().recentWhole == 0xFFFF);
    rig.m.setField(MasterMeterField::Pause, 1.0f);
    rig.sine(blocksOf(0.5), 0.1f);
    rig.m.setField(MasterMeterField::Pause, 0.0f);
    to(62); // part of these 3 s was paused
    CHECK_FALSE(last());
    to(95);
    CHECK(last());
    rig.m.setField(MasterMeterField::Reset, 1.0f);
    CHECK(rig.feed().recentWhole == 0);
}

TEST_CASE("meter: program values grow only while accumulating (PAUSE, PLAY ONLY), RESET clears them",
          "[engine][meter]")
{
    Rig rig;
    const float amp = std::pow(10.0f, -20.0f / 20.0f);
    rig.m.setField(MasterMeterField::PlayingOnly, 1.0f);
    rig.sine(blocksOf(5.0), amp, false); // stopped: live values only
    auto f = rig.feed();
    CHECK(f.playingOnly);
    CHECK_FALSE(f.accumulating);
    CHECK(f.steps == 0);
    CHECK(f.integrated <= -199.0f);
    CHECK(f.max[0][0] == 0.0f);
    CHECK(f.momentary == Catch::Approx(-20.0).margin(0.1)); // live
    CHECK(dbOf(f.peak[0][0]) == Catch::Approx(-20.0).margin(0.05));

    rig.sine(blocksOf(5.0), amp, true); // playing
    f = rig.feed();
    CHECK(f.accumulating);
    CHECK(f.steps >= 49);
    CHECK(f.integrated == Catch::Approx(-20.0).margin(0.1));

    rig.m.setField(MasterMeterField::Pause, 1.0f);
    const auto steps = f.steps;
    rig.sine(blocksOf(5.0), amp * 2.0f, true); // louder, paused: no change to the program
    f = rig.feed();
    CHECK(f.paused);
    CHECK_FALSE(f.accumulating);
    CHECK(f.steps == steps);
    CHECK(f.integrated == Catch::Approx(-20.0).margin(0.1));
    CHECK(f.momentary == Catch::Approx(-20.0 + 6.02).margin(0.1)); // live still follows

    rig.m.setField(MasterMeterField::Reset, 1.0f);
    f = rig.feed();
    CHECK(f.resets == 1);
    CHECK(f.steps == 0);
    CHECK(f.integrated <= -199.0f);
    CHECK(f.momentaryMax <= -199.0f);
    CHECK_FALSE(f.rangeValid);
    CHECK(f.max[kOut][0] == 0.0f);
    CHECK(f.truePeakMax == 0.0f);
}

TEST_CASE("meter: a gating block counts only when all its steps accumulated", "[engine][meter]")
{
    Rig rig;
    const float amp = std::pow(10.0f, -20.0f / 20.0f);
    rig.m.setField(MasterMeterField::PlayingOnly, 1.0f);
    // Loud while stopped, then quiet while playing: the first blocks after PLAY must not carry the loud steps.
    rig.sine(blocksOf(1.0), amp * 4.0f, false);
    rig.sine(blocksOf(3.0), amp, true);
    CHECK(rig.feed().integrated == Catch::Approx(-20.0).margin(0.1));
    CHECK(rig.feed().momentaryMax == Catch::Approx(-20.0).margin(0.1));
}

TEST_CASE("meter: peak falls 20 dB/s, the held peak stays 2 s, the clip lamp and OVERS", "[engine][meter]")
{
    Rig rig;
    rig.l.fill(0.0f);
    rig.r.fill(0.0f);
    rig.l[5] = 1.0f;  // at full scale: a clip and one OVER
    rig.r[7] = -1.2f; // over: a clip and one OVER
    rig.r[8] = 0.5f;
    rig.push(true);
    auto f = rig.feed();
    CHECK(f.overs == 2);
    CHECK((f.clip >> (2 * kOut) & 3u) == 3u);
    CHECK((f.clip & 3u) == 3u); // PRE FILTER too
    CHECK(f.peak[kOut][0] == 1.0f);
    CHECK(f.max[kOut][1] == Catch::Approx(1.2f));

    rig.silence(blocksOf(1.0));
    f = rig.feed();
    CHECK(f.hold[kOut][0] == 1.0f);                               // held
    CHECK(dbOf(f.peak[kOut][0]) == Catch::Approx(-20.0).margin(0.2)); // 1 s at 20 dB/s
    CHECK((f.clip >> (2 * kOut) & 1u) == 1u);                     // the lamp holds 2 s

    rig.silence(blocksOf(1.5));
    f = rig.feed();
    CHECK(dbOf(f.hold[kOut][0]) == Catch::Approx(-10.0).margin(0.3)); // held 2 s, then 0.5 s of fall
    CHECK((f.clip >> (2 * kOut) & 1u) == 0u);
    CHECK(f.overs == 2);
    CHECK(f.max[kOut][0] == 1.0f); // the program's maximum stays

    rig.silence(blocksOf(10.0));
    f = rig.feed();
    CHECK(f.peak[kOut][0] == 0.0f); // fell to silence, flushed (no denormals)
    CHECK(f.hold[kOut][0] == 0.0f);
    CHECK(f.rms[kOut][0] == 0.0f);
    CHECK_FALSE(f.correlationValid);
}

TEST_CASE("meter: PEAK HOLD sets the held peak's time; HOLD keeps it and the clip lamp until RESET",
          "[engine][meter]")
{
    Rig rig;
    rig.m.setField(MasterMeterField::HoldSeconds, 5.0f);
    rig.l.fill(0.0f);
    rig.r.fill(0.0f);
    rig.l[3] = 0.5f;
    rig.push(true);
    rig.silence(blocksOf(4.5));
    CHECK(rig.feed().hold[kOut][0] == 0.5f); // 4.5 s: still held
    rig.silence(blocksOf(1.0));
    CHECK(dbOf(rig.feed().hold[kOut][0]) == Catch::Approx(dbOf(0.5f) - 10.0f).margin(0.3)); // held 5 s, 0.5 s falling

    rig.m.setField(MasterMeterField::HoldSeconds, 0.0f); // HOLD
    rig.l[3] = 1.0f;                                       // a clip
    rig.push(true);
    rig.silence(blocksOf(30.0));
    auto f = rig.feed();
    CHECK(f.hold[kOut][0] == 1.0f);
    CHECK((f.clip >> (2 * kOut) & 1u) == 1u);
    CHECK(f.peak[kOut][0] == 0.0f); // the peak itself still falls
    rig.m.setField(MasterMeterField::Reset, 1.0f);
    rig.silence(1);
    f = rig.feed();
    CHECK(f.hold[kOut][0] == 0.0f);
    CHECK((f.clip >> (2 * kOut) & 1u) == 0u);

    rig.m.setField(MasterMeterField::HoldSeconds, 1.0f); // shorter than the lamp's 2 s: the lamp keeps its 2 s
    rig.l[3] = 1.0f;
    rig.push(true);
    rig.silence(blocksOf(1.5));
    f = rig.feed();
    CHECK(f.hold[kOut][0] < 1.0f);            // the held peak falls after 1 s
    CHECK((f.clip >> (2 * kOut) & 1u) == 1u); // the lamp is still lit
}

TEST_CASE("meter: correlation reads -1 for opposite channels, +1 for mono", "[engine][meter]")
{
    Rig rig;
    rig.sine(blocksOf(1.0), 0.25f, true, -1.0f);
    CHECK(rig.feed().correlation == Catch::Approx(-1.0).margin(1e-3));
    rig.sine(blocksOf(2.0), 0.25f, true, 1.0f);
    CHECK(rig.feed().correlation == Catch::Approx(1.0).margin(1e-2));
}

TEST_CASE("meter: a shared output scan matches separate taps and dot products exactly", "[engine][meter]")
{
    Rig rig;
    double ll = 0.0, rr = 0.0, lr = 0.0;
    const float perFrame = static_cast<float>(1.0 / (MasterMeter::kRmsSeconds * kFs));
    const double alpha = static_cast<double>(1.0f - std::exp(-perFrame * kBlockFrames));
    std::uint32_t seed = 7;
    const auto next = [&] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / 8388608.0f - 1.0f;
    };
    for (int i = 0; i < 100; ++i)
    {
        for (auto& v : rig.l)
            v = next();
        for (auto& v : rig.r)
            v = next();
        rig.push(true);
        const auto update = [&](double& average, const auto& x, const auto& y) {
            const double sum = static_cast<double>(dsp::dot(x.data(), y.data(), kBlockFrames));
            average += alpha * (sum / kBlockFrames - average);
        };
        update(ll, rig.l, rig.l);
        update(rr, rig.r, rig.r);
        update(lr, rig.l, rig.r);
        const auto f = rig.feed();
        CHECK(f.correlation == static_cast<float>(lr / std::sqrt(ll * rr)));
        for (int c = 0; c < 2; ++c)
        {
            CHECK(f.peak[kOut][c] == f.peak[0][c]);
            CHECK(f.rms[kOut][c] == f.rms[0][c]);
        }
    }
}

TEST_CASE("meter: a restart (Active off, on) clears the live windows and keeps the program", "[engine][meter]")
{
    Rig rig;
    const float amp = std::pow(10.0f, -20.0f / 20.0f);
    rig.sine(blocksOf(5.0), amp);
    const auto before = rig.feed();
    rig.m.setField(MasterMeterField::Active, 0.0f);
    rig.sine(blocksOf(1.0), amp * 4.0f); // not measured
    CHECK_FALSE(rig.feed().active);
    rig.m.setField(MasterMeterField::Active, 1.0f);
    auto f = rig.feed();
    CHECK(f.active);
    CHECK(f.momentary <= -199.0f);
    CHECK(f.peak[kOut][0] == 0.0f);
    CHECK(f.steps == before.steps);
    CHECK(f.integrated == before.integrated);
    CHECK(f.max[kOut][0] == before.max[kOut][0]);
    rig.sine(blocksOf(1.0), amp);
    CHECK(rig.feed().momentary == Catch::Approx(-20.0).margin(0.1));
}

// ---- STEREO IMAGE ---------------------------------------------------------------------------------------------------

namespace
{
struct ImageRig : Rig
{
    ImageRig() { m.setField(MasterMeterField::Image, 1.0f); }
    // `seconds` of L = amp·sin(f), R = `right`·amp·sin(f + `shift` of a turn), added to what play() adds.
    void tones(double seconds, std::initializer_list<std::array<double, 4>> parts) // {hz, amp, right, shift}
    {
        for (int b = blocksOf(seconds); b > 0; --b)
        {
            l.fill(0.0f);
            r.fill(0.0f);
            for (const auto& p : parts)
                for (int i = 0; i < kBlockFrames; ++i)
                {
                    const double t = static_cast<double>(frame + i) / kFs;
                    l[static_cast<std::size_t>(i)] +=
                        static_cast<float>(p[1] * std::sin(2.0 * std::numbers::pi * p[0] * t));
                    r[static_cast<std::size_t>(i)] +=
                        static_cast<float>(p[1] * p[2] * std::sin(2.0 * std::numbers::pi * (p[0] * t + p[3])));
                }
            frame += kBlockFrames;
            push(true);
        }
    }
    engine::mix::StereoImageFeed image() const { return feed().image; }
};
bool shown(const engine::mix::StereoImageFeed& f, int s) { return (f.valid >> s & 1u) != 0; }
} // namespace

TEST_CASE("meter.image: measured only while its page is open", "[engine][meter][image]")
{
    ImageRig rig;
    rig.tones(1.0, {{1000, 0.5, 1, 0}});
    CHECK(rig.image().active);
    CHECK(rig.image().level[0] > 0.3f);
    rig.m.setField(MasterMeterField::Image, 0.0f);
    rig.tones(0.1, {{1000, 0.5, 1, 0}});
    CHECK_FALSE(rig.image().active);
    CHECK(rig.image().level[0] == 0.0f);
    rig.m.setField(MasterMeterField::Image, 1.0f);
    CHECK(rig.image().level[0] == 0.0f); // from silence
    rig.m.setField(MasterMeterField::Active, 0.0f); // the meter itself off: the image too
    CHECK_FALSE(rig.image().active);
    rig.m.setField(MasterMeterField::Image, 1.0f);
    CHECK_FALSE(rig.image().active);
}

TEST_CASE("meter.image: correlation, width, MID and SIDE of known signals", "[engine][meter][image]")
{
    using engine::mix::monoChangeDb;
    using engine::mix::stereoWidth;
    const auto read = [](double right, double shift)
    {
        ImageRig rig;
        rig.tones(3.0, {{1000, 0.5, right, shift}});
        return rig.image();
    };
    const float rms = 0.5f / std::sqrt(2.0f);
    const auto mono = read(1, 0);
    CHECK(mono.correlation[0] == Catch::Approx(1.0).margin(1e-3));
    CHECK(mono.left == Catch::Approx(rms).margin(1e-3));
    CHECK(mono.mid == Catch::Approx(rms * std::sqrt(2.0f)).margin(1e-3));
    CHECK(mono.side < 1e-3f);
    CHECK(stereoWidth(mono.mid, mono.side) < 0.5f);
    CHECK(monoChangeDb(mono.mid, mono.side) == Catch::Approx(0.0).margin(0.01));

    const auto quarter = read(1, 0.25); // unrelated: a quarter of a turn
    CHECK(quarter.correlation[0] == Catch::Approx(0.0).margin(0.01));
    CHECK(stereoWidth(quarter.mid, quarter.side) == Catch::Approx(100.0).margin(1.0));
    CHECK(monoChangeDb(quarter.mid, quarter.side) == Catch::Approx(-3.01).margin(0.1));

    const auto sixth = read(1, 1.0 / 6); // cos 60°
    CHECK(sixth.correlation[0] == Catch::Approx(0.5).margin(0.01));

    const auto opposite = read(-1, 0);
    CHECK(opposite.correlation[0] == Catch::Approx(-1.0).margin(1e-3));
    CHECK(stereoWidth(opposite.mid, opposite.side) == Catch::Approx(200.0).margin(0.5));
    CHECK(monoChangeDb(opposite.mid, opposite.side) < -50.0f);

    const auto left = read(0, 0); // one channel: nothing to correlate, as wide as two unrelated ones
    CHECK_FALSE(shown(left, 0));
    CHECK(stereoWidth(left.mid, left.side) == Catch::Approx(100.0).margin(0.1));
    CHECK(left.mid * left.mid + left.side * left.side ==
          Catch::Approx(left.left * left.left + left.right * left.right).margin(1e-4));

    CHECK(stereoWidth(0.0f, 0.0f) == 0.0f);
    CHECK(monoChangeDb(0.0f, 0.0f) == 0.0f);
}

TEST_CASE("meter.image: every band has its own correlation", "[engine][meter][image]")
{
    ImageRig rig;
    // Mono lows, low mids a third of a turn apart, high mids opposite, highs a quarter of a turn apart.
    rig.tones(3.0, {{50, 0.3, 1, 0}, {400, 0.2, 1, 1.0 / 3}, {2200, 0.2, -1, 0}, {12000, 0.2, 1, 0.25}});
    const auto f = rig.image();
    const float expected[] = {1.0f, -0.5f, -1.0f, 0.0f};
    for (int b = 0; b < 4; ++b)
    {
        CAPTURE(b);
        REQUIRE(shown(f, 1 + b));
        CHECK(f.correlation[1 + b] == Catch::Approx(expected[b]).margin(0.06));
    }
    CHECK(f.level[1] == Catch::Approx(0.3 / std::sqrt(2.0)).margin(0.02)); // a band's own level, unchanged inside it
    CHECK(f.level[4] == Catch::Approx(0.2 / std::sqrt(2.0)).margin(0.02));

    ImageRig lows;
    lows.tones(3.0, {{50, 0.5, 1, 0}});
    CHECK(shown(lows.image(), 1));
    CHECK_FALSE(shown(lows.image(), 4)); // nothing up there
}

TEST_CASE("meter.image: SOURCE picks the point of the signal and starts over", "[engine][meter][image]")
{
    ImageRig rig;
    const auto mixed = [&rig](double seconds) // PRE FILTER mono, OUTPUT opposite
    {
        std::array<float, kBlockFrames> a {}, b {};
        for (int n = blocksOf(seconds); n > 0; --n)
        {
            for (int i = 0; i < kBlockFrames; ++i)
            {
                a[static_cast<std::size_t>(i)] = 0.3f * std::sin(0.1f * static_cast<float>(rig.frame % 44100 + i));
                b[static_cast<std::size_t>(i)] = -a[static_cast<std::size_t>(i)];
            }
            rig.frame += kBlockFrames;
            rig.m.tap(MeterTap::PreFilter, a.data(), a.data(), kBlockFrames);
            rig.m.tap(MeterTap::PostFilter, a.data(), a.data(), kBlockFrames);
            rig.m.output(a.data(), b.data(), kBlockFrames, true);
        }
    };
    mixed(2.0);
    CHECK(rig.image().tap == kOut);
    CHECK(rig.image().correlation[0] < -0.99f);
    REQUIRE(rig.image().programValid);
    CHECK(rig.image().correlationMin < -0.99f);
    rig.m.setField(MasterMeterField::ImageSource, 0.0f);
    CHECK_FALSE(rig.image().programValid);
    mixed(2.0);
    CHECK(rig.image().tap == 0);
    CHECK(rig.image().correlation[0] > 0.99f);
    CHECK(rig.image().correlationMin > 0.99f);
    // METER picks another signal for OUTPUT: PRE FILTER's goes on, the values since RESET start over with the rest.
    REQUIRE(rig.image().programValid);
    rig.m.setField(MasterMeterField::Source, 3.0f);
    CHECK_FALSE(rig.image().programValid);
    CHECK(rig.image().correlation[0] > 0.99f);
    rig.m.setField(MasterMeterField::ImageSource, 9.0f); // past the end: OUTPUT
    CHECK(rig.image().tap == kOut);
}

TEST_CASE("meter.image: the worst since RESET, only while accumulating", "[engine][meter][image]")
{
    ImageRig rig;
    rig.tones(0.8, {{1000, 0.5, 1, 0}});
    CHECK_FALSE(rig.image().programValid); // the first second settles
    rig.tones(1.2, {{1000, 0.5, 1, 0}});
    REQUIRE(rig.image().programValid);
    CHECK(rig.image().correlationMin > 0.99f);
    rig.m.setField(MasterMeterField::Pause, 1.0f);
    rig.tones(2.0, {{1000, 0.5, -1, 0}}); // paused: not counted
    CHECK(rig.image().correlationMin > 0.99f);
    rig.tones(3.0, {{1000, 0.5, 1, 0}});
    rig.m.setField(MasterMeterField::Pause, 0.0f);
    rig.tones(2.0, {{1000, 0.5, 1, 0.25}});
    CHECK(rig.image().correlationMin == Catch::Approx(0.0).margin(0.02));
    CHECK(rig.image().widthMax == Catch::Approx(100.0).margin(2.0));
    CHECK(rig.image().monoWorstDb == Catch::Approx(-3.0).margin(0.1));
    rig.tones(2.0, {{1000, 0.5, 1, 0}});
    CHECK(rig.image().correlationMin == Catch::Approx(0.0).margin(0.02)); // stays
    rig.m.setField(MasterMeterField::Reset, 1.0f);
    CHECK_FALSE(rig.image().programValid);
    rig.tones(2.0, {{1000, 0.5, 1, 0}});
    CHECK(rig.image().correlationMin > 0.99f);
}

TEST_CASE("meter.image: the points are every fourth frame", "[engine][meter][image]")
{
    using engine::mix::StereoImage;
    Rig rig;
    for (int i = 0; i < kBlockFrames; ++i)
    {
        rig.l[static_cast<std::size_t>(i)] = 0.01f * static_cast<float>(i);
        rig.r[static_cast<std::size_t>(i)] = i < 32 ? -0.5f : 3.0f; // past what a point can hold
    }
    rig.push(true);
    StereoImage::Point p;
    CHECK_FALSE(rig.m.image().points().pop(p)); // closed: none
    rig.m.setField(MasterMeterField::Image, 1.0f);
    rig.push(true);
    for (int i = 0; i < kBlockFrames; i += 4)
    {
        REQUIRE(rig.m.image().points().pop(p));
        CHECK(std::abs(static_cast<float>(p.l) / StereoImage::kPointFull - 0.01f * static_cast<float>(i)) < 1e-3f);
        CHECK(static_cast<float>(p.r) / StereoImage::kPointFull == Catch::Approx(i < 32 ? -0.5f : 1.99f).margin(1e-3));
    }
    CHECK_FALSE(rig.m.image().points().pop(p));
    for (int i = 0; i < 1000; ++i) // nobody reads: it fills and drops
        rig.push(true);
    int n = 0;
    while (rig.m.image().points().pop(p))
        ++n;
    CHECK(n == 4096);
}

// ---- In the engine --------------------------------------------------------------------------------------------------

namespace
{
constexpr float kReturn = 0.125f;
float gLineLevel = 0.25f; // LINE IN's peak
float lineAt(std::int64_t f) { return gLineLevel * std::sin(0.01f * static_cast<float>(f)); }

std::unique_ptr<engine::Engine> makeEngine(const engine::afs::AfsConfig& afs)
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare({});
    engine::scene::SceneImage im;
    im.afs = afs;
    e->installScene(im);
    e->router().setTrackParam(0, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Thru));
    e->router().setTrackParam(0, 0, engine::notes::TrackField::Input, static_cast<float>(model::input::kCodeLine));
    return e;
}

// LINE IN = lineAt; with `loop`, the analog filter's return is kReturn and the FILTER SEND port exists.
void run(engine::Engine& e, std::int64_t frames, bool loop)
{
    constexpr int period = 256;
    std::vector<float> inL(period), inR(period), ret(period, kReturn), oL(period), oR(period), sL(period), sR(period);
    std::array<const float*, 4> in {inL.data(), inR.data(), ret.data(), ret.data()};
    std::array<float*, engine::Engine::kOutputs> outs {};
    outs[0] = oL.data();
    outs[1] = oR.data();
    constexpr int fs = 2 * static_cast<int>(engine::OutPort::FilterSend);
    if (loop)
    {
        outs[fs] = sL.data();
        outs[fs + 1] = sR.data();
    }
    for (std::int64_t pos = 0; pos < frames; pos += period)
    {
        for (int i = 0; i < period; ++i)
            inL[static_cast<std::size_t>(i)] = inR[static_cast<std::size_t>(i)] = lineAt(pos + i);
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = loop ? 4 : 2;
        io.out = outs.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = period;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
}
} // namespace

TEST_CASE("meter.engine: PRE / POST FILTER around the analog filter's MASTER point, OUTPUT at MAIN OUT",
          "[engine][meter][afs]")
{
    auto e = makeEngine({.active = true, .track = -1});
    engine::bridge::EngineBridge bridge(*e);
    run(*e, 20000, true); // the loop primed
    CHECK_FALSE(e->uiFeed().meter.active); // off until the page asks
    REQUIRE(bridge.control(engine::bridge::ControlId::MasterMeter, 1.0f, false,
                           static_cast<int>(MasterMeterField::Active)));
    run(*e, 132300, true); // 3 s: the RMS settled
    const auto m = e->uiFeed().meter;
    CHECK(m.active);
    CHECK(m.filterPoint == engine::mix::MeterFilterPoint::Master);
    // PRE: the master (LINE IN, peak 0.25); POST and OUTPUT: the loop's return (the constant kReturn).
    CHECK(m.max[0][0] == Catch::Approx(0.25f).margin(0.002f));
    CHECK(m.max[1][0] == Catch::Approx(kReturn));
    CHECK(m.max[kOut][0] == Catch::Approx(kReturn));
    CHECK(m.rms[1][0] == Catch::Approx(kReturn).margin(1e-4));
    CHECK(m.rms[0][0] == Catch::Approx(0.25f / std::sqrt(2.0f)).margin(0.01f));
    CHECK(m.steps > 0);
}

TEST_CASE("meter.engine: with the analog filter off all three taps read the master; the feed names the filter",
          "[engine][meter][afs]")
{
    auto e = makeEngine({.active = false, .track = -1});
    e->masterMeter().setField(MasterMeterField::Active, 1.0f);
    run(*e, 20000, false);
    auto m = e->uiFeed().meter;
    CHECK(m.filterPoint == engine::mix::MeterFilterPoint::Off);
    for (int t = 0; t < engine::mix::kMeterTaps; ++t)
    {
        INFO("tap " << t);
        CHECK(m.max[t][0] == Catch::Approx(0.25f).margin(0.002f));
        CHECK(m.rms[t][1] == Catch::Approx(m.rms[0][1]));
    }

    auto t = makeEngine({.active = true, .track = 2});
    t->masterMeter().setField(MasterMeterField::Active, 1.0f);
    run(*t, 4096, false);
    m = t->uiFeed().meter;
    CHECK(m.filterPoint == engine::mix::MeterFilterPoint::Track);
    CHECK(m.filterTrack == 2);
}

TEST_CASE("meter.engine: METER picks MAIN OUT, DriftNet's master, a track or the external inputs", "[engine][meter][afs]")
{
    using engine::mix::MeterSource;
    // Track 1 plays LINE IN (peak 0.25) through the analog filter's MASTER point, whose loop returns the constant kReturn.
    auto e = makeEngine({.active = true, .track = -1});
    engine::bridge::EngineBridge bridge(*e);
    const auto field = [&bridge](MasterMeterField f, float v)
    {
        REQUIRE(bridge.control(engine::bridge::ControlId::MasterMeter, v, false, static_cast<int>(f)));
    };
    const auto measure = [&](int source)
    {
        field(MasterMeterField::Source, static_cast<float>(source));
        run(*e, 66150, true);
        return e->uiFeed().meter;
    };
    run(*e, 20000, true);
    field(MasterMeterField::Active, 1.0f);
    auto m = measure(static_cast<int>(MeterSource::MainOut));
    CHECK(m.rms[kOut][0] == Catch::Approx(kReturn).margin(1e-3));
    CHECK(m.steps > 10);
    const auto resets = m.resets;
    field(MasterMeterField::Source, 0.0f); // the same again (the page repeats it): nothing starts over
    run(*e, 4410, true);
    CHECK(e->uiFeed().meter.resets == resets);

    m = measure(static_cast<int>(MeterSource::DriftNetPost)); // after the filter
    CHECK(m.resets == resets + 1);
    CHECK(m.source == static_cast<int>(MeterSource::DriftNetPost));
    CHECK(m.rms[kOut][0] == Catch::Approx(kReturn).margin(1e-3));
    m = measure(static_cast<int>(MeterSource::DriftNetPre)); // before it: PRE FILTER's signal
    CHECK(m.max[kOut][0] == Catch::Approx(0.25f).margin(0.002f));
    CHECK(m.rms[kOut][0] == Catch::Approx(m.rms[0][0]).margin(1e-4));
    CHECK(m.rms[1][0] == Catch::Approx(kReturn).margin(1e-3)); // POST FILTER goes on as it was
    m = measure(static_cast<int>(MeterSource::ExtIn)); // LINE IN itself
    CHECK(m.max[kOut][0] == Catch::Approx(0.25f).margin(0.002f));
    m = measure(static_cast<int>(MeterSource::Track1));
    CHECK(m.max[kOut][0] == Catch::Approx(e->uiFeed().peakHold[0][0]).margin(0.002f)); // as MIXER's strip reads it
    m = measure(static_cast<int>(MeterSource::Track1) + 5); // track 6 plays nothing
    CHECK(m.max[kOut][0] == 0.0f);
    CHECK(m.rms[kOut][0] == 0.0f);
    m = measure(99); // past the end: the last track
    CHECK(m.source == engine::mix::kMeterSources - 1);

    // MAIN OUT's trim moves MAIN OUT and not what DriftNet sends; mute-all silences both.
    e->outputs().setOutputTrim(300.0f);
    m = measure(static_cast<int>(MeterSource::MainOut));
    CHECK(m.rms[kOut][0] < 0.5f * kReturn);
    m = measure(static_cast<int>(MeterSource::DriftNetPost));
    CHECK(m.rms[kOut][0] == Catch::Approx(kReturn).margin(1e-3));
    e->outputs().router().setMuteAll(true);
    for (const auto source : {MeterSource::DriftNetPre, MeterSource::DriftNetPost, MeterSource::MainOut})
    {
        m = measure(static_cast<int>(source));
        CHECK(m.rms[kOut][0] < 1e-3f);
    }
    m = measure(static_cast<int>(MeterSource::ExtIn)); // an input is not muted
    CHECK(m.max[kOut][0] > 0.24f);
}

namespace
{
using engine::mix::MeterSource;
using engine::mix::ScopeChunk;
using engine::mix::ScopeField;
// The chunks that came, and the last.
struct Taken
{
    int count = 0;
    std::uint32_t firstTake = 0;
    ScopeChunk last {};
    float a = 0.0f, b = 0.0f; // the peaks of the last take
};
float peakOf(const std::array<float, 64>& x)
{
    float p = 0.0f;
    for (const float v : x)
        p = std::max(p, std::abs(v));
    return p;
}
Taken take(engine::Engine& e)
{
    Taken t;
    for (ScopeChunk c; e.signalScope().chunks().pop(c); ++t.count)
    {
        if (t.count == 0)
            t.firstTake = c.take;
        if (c.take != t.last.take)
            t.a = t.b = 0.0f;
        t.a = std::max(t.a, peakOf(c.a));
        t.b = std::max(t.b, peakOf(c.b));
        t.last = c;
    }
    return t;
}
} // namespace

TEST_CASE("meter.engine: EXT IN is the input as it comes, before the sampler's limiter", "[engine][meter][afs]")
{
    gLineLevel = 0.99f; // over the limiter's ceiling (−0.3 dBFS)
    auto e = makeEngine({.active = false, .track = -1});
    e->sampling().setLimiter(true);
    engine::bridge::EngineBridge bridge(*e);
    const auto field = [&bridge](MasterMeterField f, float v)
    { REQUIRE(bridge.control(engine::bridge::ControlId::MasterMeter, v, false, static_cast<int>(f))); };
    field(MasterMeterField::Active, 1.0f);
    field(MasterMeterField::Source, static_cast<float>(engine::mix::MeterSource::ExtIn));
    run(*e, 44100, false);
    const auto m = e->uiFeed().meter;
    CHECK(m.max[kOut][0] == Catch::Approx(0.99f).margin(0.002f));
    CHECK(e->sampling().inputStage().peak(model::input::kInLineL) < 0.97f); // what the sampler records is limited
    gLineLevel = 0.25f;
}

TEST_CASE("scope.engine: the two inputs as samples, whole blocks of one take", "[engine][meter][scope]")
{
    auto e = makeEngine({.active = true, .track = -1}); // LINE IN (0.25) through the filter, whose loop returns kReturn
    engine::bridge::EngineBridge bridge(*e);
    const auto field = [&bridge](ScopeField f, float v)
    { REQUIRE(bridge.control(engine::bridge::ControlId::SignalScope, v, false, static_cast<int>(f))); };
    run(*e, 20000, true);
    CHECK(take(*e).count == 0); // closed: nothing
    field(ScopeField::Active, 1.0f);
    run(*e, 64 * 100, true);
    auto t = take(*e);
    CHECK(t.count == 100);
    CHECK(t.firstTake == t.last.take);
    CHECK(t.last.second == ScopeChunk::kOff); // MAIN OUT's left and right
    CHECK(peakOf(t.last.a) == Catch::Approx(kReturn).margin(1e-3));
    CHECK(peakOf(t.last.b) == Catch::Approx(kReturn).margin(1e-3));

    // Two inputs: LINE IN itself, and the master as DriftNet has it before the filter.
    const auto before = t.last.take;
    field(ScopeField::First, static_cast<float>(MeterSource::ExtIn));
    field(ScopeField::Second, static_cast<float>(MeterSource::DriftNetPre));
    run(*e, 64 * 100, true);
    t = take(*e);
    CHECK(t.last.take != before);
    CHECK(t.last.first == static_cast<int>(MeterSource::ExtIn));
    CHECK(t.last.second == static_cast<int>(MeterSource::DriftNetPre));
    CHECK(t.a == Catch::Approx(0.25f).margin(0.002f));
    CHECK(t.b == Catch::Approx(0.25f).margin(0.002f)); // not what the loop returns
    field(ScopeField::Second, static_cast<float>(MeterSource::DriftNetPost));
    field(ScopeField::First, static_cast<float>(MeterSource::Track1) + 5); // plays nothing
    run(*e, 64 * 100, true);
    t = take(*e);
    CHECK(peakOf(t.last.a) == 0.0f);
    CHECK(peakOf(t.last.b) == Catch::Approx(kReturn).margin(1e-3));
    // The scope and the network sender can independently choose opposite sides of the same in-place filter.
    const auto tap = std::make_unique<engine::TrackTap>();
    e->setTrackTap(tap.get());
    tap->activate(true);
    for (const bool networkPre : {false, true})
    {
        CAPTURE(networkPre);
        tap->setPreFilter(networkPre);
        const auto source = networkPre ? MeterSource::DriftNetPost : MeterSource::DriftNetPre;
        field(ScopeField::Second, static_cast<float>(source));
        run(*e, kBlockFrames, true);
        const auto scope = take(*e);
        CHECK(scope.b == Catch::Approx(networkPre ? kReturn : 0.25f).margin(0.002f));
        float networkPeak = 0.0f;
        int networkBlocks = 0;
        // run() supplies whole device periods. Drain every block before changing the sender's tap.
        while (tap->consume([&](const engine::TrackTap::Block& block) {
            const float* channel = block.row(engine::TrackTap::kBusBase);
            for (int frame = 0; frame < kBlockFrames; ++frame)
                networkPeak = std::max(networkPeak, std::abs(channel[frame]));
        }))
            ++networkBlocks;
        REQUIRE(networkBlocks == scope.count);
        REQUIRE(networkBlocks > 0);
        CHECK(networkPeak == Catch::Approx(networkPre ? 0.25f : kReturn).margin(0.002f));
    }
    e->setTrackTap(nullptr); // the test owns the tap
    field(ScopeField::Second, static_cast<float>(MeterSource::DriftNetPost));
    run(*e, kBlockFrames, true);
    t = take(*e);
    // The same settings again (the page repeats them): the same take.
    const auto same = t.last.take;
    field(ScopeField::Active, 1.0f);
    field(ScopeField::Second, static_cast<float>(MeterSource::DriftNetPost));
    run(*e, 64 * 10, true);
    CHECK(take(*e).last.take == same);
    // Nobody takes them for longer than the queue lasts: what comes after the gap is another take.
    run(*e, 64 * 200, true);
    t = take(*e);
    CHECK(t.count == 128);
    CHECK(t.last.take == same);
    run(*e, 64 * 10, true);
    CHECK(take(*e).firstTake != same);
    field(ScopeField::Active, 0.0f);
    run(*e, 64 * 10, true);
    CHECK(take(*e).count == 0);
}

TEST_CASE("scope: CHANNEL picks what of each input is shown", "[engine][meter][scope]")
{
    const auto scope = std::make_unique<engine::mix::SignalScope>();
    scope->prepare();
    std::array<float, 64> l {}, r {};
    for (std::size_t i = 0; i < l.size(); ++i)
    {
        l[i] = 0.01f * static_cast<float>(i);
        r[i] = -0.5f;
    }
    const auto shown = [&]
    {
        scope->process({l.data(), r.data()}, {r.data(), nullptr});
        ScopeChunk c;
        REQUIRE(scope->chunks().pop(c));
        return c;
    };
    scope->setField(ScopeField::Active, 1.0f);
    auto c = shown(); // one input: its left and right, whatever CHANNEL says
    CHECK(c.a == l);
    CHECK(c.b == r);
    scope->setField(ScopeField::Second, 3.0f);
    c = shown();
    CHECK(c.a[40] == Catch::Approx(0.5f * (0.4f - 0.5f)));
    CHECK(c.b[40] == Catch::Approx(-0.25f)); // half the sum of one side and silence
    scope->setField(ScopeField::Channel, 1.0f);
    c = shown();
    CHECK(c.a == l);
    CHECK(c.b == r);
    scope->setField(ScopeField::Channel, 2.0f);
    c = shown();
    CHECK(c.a == r);
    CHECK(peakOf(c.b) == 0.0f);
    scope->setField(ScopeField::Second, -1.0f);
    CHECK(shown().second == ScopeChunk::kOff);
}

TEST_CASE("scope: phase analysis keeps stereo readings without emitting points", "[engine][meter][scope]")
{
    using engine::mix::StereoImage;
    using engine::mix::StereoImageFeed;
    StereoImage drawn, measured;
    for (auto* image : {&drawn, &measured})
    {
        image->prepare(kFs);
        image->setActive(true);
    }
    std::array<float, kBlockFrames> l {}, r {};
    for (int i = 0; i < kBlockFrames; ++i)
    {
        l[static_cast<std::size_t>(i)] = static_cast<float>(i) / kBlockFrames;
        r[static_cast<std::size_t>(i)] = i % 3 == 0 ? -0.3f : 0.5f;
    }
    for (int n : {1, 63, 17, 64, 2})
    {
        drawn.process(l.data(), r.data(), n, false);
        measured.process(l.data(), r.data(), n, false, false);
    }
    StereoImageFeed a, b;
    drawn.publish(a);
    measured.publish(b);
    CHECK(a.valid == b.valid);
    CHECK(a.mid == b.mid);
    CHECK(a.side == b.side);
    for (int i = 0; i < StereoImageFeed::kSignals; ++i)
    {
        CHECK(a.correlation[i] == b.correlation[i]);
        CHECK(a.level[i] == b.level[i]);
    }
    StereoImage::Point p, q;
    CHECK_FALSE(measured.points().pop(p));
    while (drawn.points().pop(p))
        ;
    for (auto* image : {&drawn, &measured})
        image->process(l.data(), r.data(), kBlockFrames, false);
    int count = 0;
    while (drawn.points().pop(p))
    {
        REQUIRE(measured.points().pop(q));
        CHECK(p.l == q.l);
        CHECK(p.r == q.r);
        ++count;
    }
    CHECK(count == kBlockFrames / StereoImage::kPointFrames);
    CHECK_FALSE(measured.points().pop(q));
}

TEST_CASE("scope: silent channels replace old samples after queue wrap", "[engine][meter][scope]")
{
    auto scope = std::make_unique<engine::mix::SignalScope>();
    scope->prepare();
    scope->setField(ScopeField::Active, 1.0f);
    std::array<float, kBlockFrames> hot {}, silence {};
    hot.fill(1.0f);
    for (std::size_t i = 0; i < scope->chunks().capacity(); ++i)
        scope->process({hot.data(), hot.data()}, {});
    ScopeChunk chunk;
    while (scope->chunks().pop(chunk))
        ;
    scope->setField(ScopeField::Second, 3.0f);
    scope->process({}, {nullptr, hot.data()});
    REQUIRE(scope->chunks().pop(chunk));
    CHECK(chunk.a == silence);
    for (float v : chunk.b)
        CHECK(v == 0.5f);
}

TEST_CASE("meter: dual mono keeps stereo filter tails and counts both channels", "[engine][meter]")
{
    // Inverting one channel preserves squared levels and absolute peaks, while forcing independent filters.
    Rig direct, inverted;
    std::uint32_t seed = 9u, overs = 0;
    for (int block = 0; block < 360; ++block)
    {
        const int frames = block % 7 == 0 ? 1 + block % kBlockFrames : kBlockFrames;
        for (int i = 0; i < frames; ++i)
        {
            const auto at = static_cast<std::size_t>(i);
            seed = seed * 1664525u + 1013904223u;
            const float v = block % 41 == 0 && i == 0 ? 1.25f : static_cast<float>(seed >> 8) / 8388608.0f - 1.0f;
            // Identical peak and sum of squares, but a different last sample and filter history.
            const float r = block % 79 == 78 && i == frames - 1 ? -v : v;
            direct.l[at] = inverted.l[at] = v;
            direct.r[at] = r;
            inverted.r[at] = -r;
            if (std::abs(v) >= 1.0f)
                overs += 2;
        }
        for (auto* rig : {&direct, &inverted})
            rig->m.output(rig->l.data(), rig->r.data(), frames, true);
        const auto a = direct.feed(), b = inverted.feed();
        CHECK(a.overs == overs);
        CHECK(a.truePeak[0] == b.truePeak[0]);
        CHECK(a.truePeak[1] == b.truePeak[1]);
        CHECK(a.truePeakMax == b.truePeakMax);
        CHECK(a.momentary == b.momentary);
        CHECK(a.integrated == b.integrated);
    }
    CHECK(direct.feed().integrated > -100.0f);
}
