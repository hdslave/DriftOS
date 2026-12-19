#include "unit/fx/FxTestUtil.h"

#include "base/TranceGatePattern.h"
#include "base/rt/RealtimeContract.h"
#include "fx/FxProcessor.h"
#include "fx/effects/Effects.h"
#include "fx/effects/TranceGate.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <random>
#include <string_view>

namespace
{
constexpr int N = base::kBlockFrames;
struct Gate
{
    std::unique_ptr<fx::EffectBase> fx = fx::effects::kTranceGateEffect.create();
    fx::ProcessContext ctx = fxtest::context(48000);
    std::array<float, N> l, r;

    Gate()
    {
        fx->prepare(ctx.sampleRate, N);
        fx->setParam(3, 0); // 1 ms attack and release
        fx->setParam(4, 0);
        fx->setParam(2, 1); // full width
        for (int k = 0; k < base::trance::kGroups; ++k)
            fx->setParam(base::kKnobs + k, 1);
        fx->reset();
    }

    base::trance::Playheads heads() const { return base::trance::playheads(fx->telemetry(1)); }

    void render()
    {
        l.fill(1);
        r.fill(-1);
        base::rt::ScopedRealtimeThread rt;
        fx->process(l.data(), r.data(), ctx);
    }

    void at(double ppq)
    {
        ctx.transportRunning = true;
        ctx.ppqStart = ppq;
        render();
    }
};
} // namespace

TEST_CASE("TRANCE GATE formats note lengths, level groups and step offsets independently", "[fx][trancegate]")
{
    const auto params = fx::kTranceGateParamSet.params;
    constexpr std::string_view defaults[] = {"1/16", "16",   "60 %", "3 ms", "12 ms", "100 %",
                                             "3232", "3032", "3232", "3023", "50 %",  "0"};
    REQUIRE(params.size() == std::size(defaults));
    for (const auto& def : params)
    {
        char text[16]{};
        def.format(def.defInsert, text, sizeof text);
        CHECK(defaults[def.k] == text);
    }
}

TEST_CASE("TRANCE GATE opens and closes at the actual sample, with finite smooth edges", "[fx][trancegate]")
{
    Gate gate;
    gate.fx->setParam(2, fx::valueOfStep(50, fx::trance::kWidth));
    // At 120 BPM a sixteenth is 6000 frames. Neither edge lies on a block boundary.
    std::array<float, 96 * N> g{};
    for (int block = 0; block < 96; ++block)
    {
        gate.at(block * N / 24000.0);
        for (int i = 0; i < N; ++i)
        {
            if (gate.l[i] != -gate.r[i])
                FAIL("stereo mismatch at frame " << block * N + i);
            g[block * N + i] = gate.l[i];
        }
    }
    CHECK(g[0] > 0);
    CHECK(g[23] == Catch::Approx(0.5f));
    CHECK(g[47] == 1);
    CHECK(g[2999] == 1);
    CHECK(g[3000] < 1);
    CHECK(g[3023] == Catch::Approx(0.5f));
    CHECK(g[3047] == 0);
    CHECK(g[5999] == 0);
    CHECK(g[6000] > 0);
    CHECK(g[6047] == 1);
    float biggest = 0;
    for (std::size_t i = 1; i < g.size(); ++i)
        biggest = std::max(biggest, std::abs(g[i] - g[i - 1]));
    CHECK(biggest <= 1.5f / 48);
}

TEST_CASE("TRANCE GATE follows PPQ, swing pairs, rotation and an odd length through seeks", "[fx][trancegate]")
{
    Gate gate;
    gate.at(-0.25);
    CHECK(gate.heads().left + 1 == 16);
    gate.at(1234567890.75); // more than 2^32 sixteenths
    CHECK(gate.heads().left + 1 == 12);
    gate.fx->setParam(1, fx::valueOfStep(3, fx::trance::kLength));
    gate.fx->setParam(6, base::trance::fraction(0b11000110)); // full, off, one third, unused
    gate.fx->setParam(10, 1);                                 // 75 percent, i.e. 0.375 + 0.125 quarter notes
    gate.at(-0.1);
    CHECK(gate.heads().left + 1 == 3);
    CHECK(gate.l.back() == Catch::Approx(1.0f / 3));
    gate.at(0.36);
    CHECK(gate.l.back() == 1);
    gate.at(0.375);
    CHECK(gate.l.back() == 0);
    gate.at(0.5);
    CHECK(gate.l.back() == Catch::Approx(1.0f / 3));
    gate.ctx.bpm = 151.75;
    gate.at(75000.875);
    CHECK(gate.heads().left + 1 == 1);
    gate.fx->setParam(11, fx::valueOfStep(1, fx::trance::kRotate));
    gate.at(0);
    CHECK(gate.l.back() == 0);
    gate.fx->setParam(11, 0);
    gate.fx->setParam(10, 0);
    gate.fx->setParam(0, fx::valueOfStep(9, fx::trance::kDiv)); // eighth triplet
    gate.at(1.0 / 3);
    CHECK(gate.heads().left + 1 == 2);
    gate.fx->setParam(0, fx::valueOfStep(8, fx::trance::kDiv)); // dotted sixteenth
    gate.at(0.75);
    CHECK(gate.heads().left + 1 == 3);
}

TEST_CASE("TRANCE GATE stereo reads, duck inversion and depth automation preserve polarity", "[fx][trancegate]")
{
    Gate gate;
    gate.fx->setParam(1, fx::valueOfStep(4, fx::trance::kLength));
    gate.fx->setParam(6, base::trance::fraction(0b11000110));
    gate.fx->setOption(0, 1);
    gate.at(0.25);
    CHECK(gate.l.back() == 0);
    CHECK(gate.r.back() == -1);
    gate.fx->setOption(0, 4); // mirror
    gate.at(0);
    CHECK(gate.r.back() == Catch::Approx(-2.0f / 3));
    gate.fx->setOption(0, 5); // split
    gate.at(0);
    CHECK(gate.r.back() == 0);
    gate.fx->setOption(1, 1);
    gate.at(0);
    CHECK(gate.l.back() == 0);
    CHECK(gate.r.back() == -1);
    gate.fx->setParam(5, 0);
    gate.at(0);
    CHECK(gate.l.front() == 1.0f / N);
    CHECK(gate.l.back() == 1);
    gate.at(0.25);
    CHECK(std::all_of(gate.l.begin(), gate.l.end(), [](float v) { return v == 1; }));
    CHECK(std::all_of(gate.r.begin(), gate.r.end(), [](float v) { return v == -1; }));
}

TEST_CASE("TRANCE GATE keeps time while stopped and asleep, then rejoins the running clock", "[fx][trancegate]")
{
    Gate gate;
    gate.fx->setParam(6, base::trance::fraction(0b11001100));
    gate.render();
    gate.fx->advance(6000 - N);
    gate.render();
    CHECK(gate.l.front() > 0.99f); // start the release at the edge
    CHECK(gate.l.back() == 0);
    gate.fx->advance(6000 - N);
    gate.render();
    CHECK(gate.l.front() < 0.01f); // start the attack at the edge
    CHECK(gate.l.back() == 1);
    gate.fx->advance(500);
    gate.fx->setParam(5, 0);
    gate.at(0.25);
    CHECK(gate.heads().left + 1 == 2);
    CHECK(gate.l.front() == 1);
    CHECK(gate.l.back() == 1);
}

TEST_CASE("TRANCE GATE preserves the quiet end of long fades on vectors and single samples", "[fx][trancegate]")
{
    // At 44.1 kHz the final gain before closing from one third is just 1.285e-8.
    for (const int mode : {0, 2, 4})
    {
        Gate gate;
        gate.ctx.sampleRate = 44100;
        gate.fx->prepare(44100, N);
        gate.fx->setParam(0, 0); // whole notes
        gate.fx->setParam(2, 1);
        gate.fx->setParam(4, 1);
        gate.fx->setParam(6, base::trance::fraction(0b01000000));
        gate.fx->setOption(1, mode);
        for (int i = 0; i < 4; ++i)
            gate.at(0);
        const double gain = static_cast<double>(gate.l.back());
        REQUIRE(gain > 0);
        // Start the release three frames before the block ends to exercise both paths.
        constexpr int frames = 8820;
        int firstZero = -1;
        double maxRelative = 0;
        for (int pos = 3 - N; pos < frames; pos += N)
        {
            gate.at(4.0 + pos / 22050.0);
            for (int i = 0; i < N; ++i)
            {
                const int n = pos + i + 1;
                if (gate.l[i] == 0 && firstZero < 0)
                    firstZero = n;
                if (n <= 0 || n >= frames)
                    continue;
                const double t = static_cast<double>(frames - n) / frames;
                const double ref = gain * t * t * (3 - 2 * t);
                maxRelative = std::max(maxRelative, std::abs(static_cast<double>(gate.l[i]) / ref - 1));
            }
        }
        CHECK(firstZero == frames);
        CHECK(maxRelative < 1.0e-6);
        CHECK(gate.l.back() == 0);
    }
}

TEST_CASE("TRANCE GATE accent curves keep the endpoints and invert the step in DUCK", "[fx][trancegate]")
{
    Gate gate;
    gate.fx->setParam(6, base::trance::fraction(0b00011011));
    constexpr double levels[][4] = {
        {0, 1.0 / 3, 2.0 / 3, 1}, {0, 0.0316227766, 0.316227766, 1}, {0, 0.501187234, 0.794328235, 1}};
    for (int mode = 0; mode < static_cast<int>(std::size(fx::trance::kModes)); ++mode)
    {
        gate.fx->setOption(1, mode);
        for (int step = 0; step < 4; ++step)
        {
            gate.at(step * 0.25);
            const int level = (mode & 1) ? 3 - step : step;
            CHECK(gate.l.back() == Catch::Approx(levels[mode / 2][level]).epsilon(1.0e-6));
            CHECK(gate.r.back() == -gate.l.back());
        }
    }
}

TEST_CASE("TRANCE GATE SPLIT holds the mono sum through asymmetric and interrupted edges", "[fx][trancegate]")
{
    Gate gate;
    gate.fx->setParam(3, fx::valueOfStep(3, fx::trance::kAttack));
    gate.fx->setParam(4, fx::valueOfStep(12, fx::trance::kRelease));
    gate.fx->setParam(6, base::trance::fraction(0b11001001));
    gate.fx->setOption(0, 5);
    for (int i = 0; i < 12; ++i)
        gate.at(0);
    float error = 0;
    for (int block = 0; block < 128; ++block)
    {
        gate.fx->setOption(1, (block / 24) % 6);
        gate.at((block / 5 % 4) * 0.25);
        for (int i = 0; i < N; ++i)
            error = std::max(error, std::abs(gate.l[i] - gate.r[i] - 1));
    }
    CHECK(error < 1.0e-6f);
}

TEST_CASE("TRANCE GATE wakes at the audible point of an attack or release", "[fx][trancegate]")
{
    for (int mode : {0, 2, 3})
    {
        Gate awake, asleep;
        for (Gate* gate : {&awake, &asleep})
        {
            gate->fx->setParam(2, fx::valueOfStep(50, fx::trance::kWidth));
            gate->fx->setParam(3, fx::valueOfStep(35, fx::trance::kAttack));
            gate->fx->setParam(4, fx::valueOfStep(23, fx::trance::kRelease));
            gate->fx->setParam(6, base::trance::fraction(0b11011000));
            gate->fx->setOption(0, 1);
            gate->fx->setOption(1, mode);
        }
        int block = 0;
        for (int gap : {12, 47, 10, 50, 1024})
        {
            asleep.fx->advance(gap * N);
            for (int k = 0; k < gap; ++k)
                awake.at(block++ * N / 24000.0);
            awake.at(block * N / 24000.0);
            asleep.at(block++ * N / 24000.0);
            CHECK(awake.l == asleep.l);
            CHECK(awake.r == asleep.r);
        }
    }
}

TEST_CASE("TRANCE GATE keeps a quiet WIDE accent when an insert or send wakes", "[fx][trancegate][sleep]")
{
    const auto kind = GENERATE(fx::SlotKind::Insert, fx::SlotKind::Send);
    CAPTURE(static_cast<int>(kind));
    fx::FxProcessor slot;
    const fx::EffectDescriptor* types[] = {&fx::effects::kTranceGateEffect};
    slot.build(kind, types);
    REQUIRE(slot.prepare(48000, N));
    slot.setSleepWhenSilent(true);
    for (const auto& d : fx::kTranceGateParamSet.params)
        slot.setParam(0, d.k, kind == fx::SlotKind::Insert ? d.defInsert : d.defSend);
    slot.setOption(0, 0, 1); // right channel one step late
    slot.setOption(0, 1, 2); // WIDE GATE
    slot.setParam(0, 3, 1);  // 100 ms attack
    for (int k = 0; k < base::trance::kGroups; ++k)
        slot.setParam(0, base::kKnobs + k, base::trance::fraction(k == 3 ? 0b01000000 : 0));
    slot.requestType(0);
    auto ctx = fxtest::context(48000);
    ctx.transportRunning = true;
    std::array<float, N> l{}, r{};
    // 12 sixteenths of silence and 768 frames into the attack on step 13.
    constexpr int onset = 12 * 6000 + 768;
    static_assert(onset % N == 0);
    for (int frame = 0; frame < onset; frame += N)
    {
        ctx.ppqStart = frame / 24000.0;
        if (kind == fx::SlotKind::Insert && slot.asleep())
            slot.skipSilentBlock();
        else
            slot.process(l.data(), r.data(), ctx);
    }
    REQUIRE(slot.asleep());
    ctx.ppqStart = onset / 24000.0;
    l.fill(1);
    r.fill(1);
    slot.process(l.data(), r.data(), ctx);
    CHECK_FALSE(slot.asleep());
    constexpr double t = 769.0 / 4800;
    CHECK(l.front() == Catch::Approx(0.0316227766 * t * t * (3 - 2 * t)).epsilon(1e-5));
    CHECK(l.back() > l.front());
    CHECK(r.back() == 0);
}

TEST_CASE("TRANCE GATE reads edits inside a held pulse, including the other channel's group", "[fx][trancegate]")
{
    Gate gate;
    gate.fx->setOption(0, 1); // step five on the left, four on the right
    gate.at(1);
    gate.at(1.01);
    CHECK(gate.l.back() == 1);
    CHECK(gate.r.back() == -1);
    gate.fx->setParam(6, base::trance::fraction(0b11111100));
    gate.at(1.02);
    CHECK(gate.l.back() == 1);
    CHECK(gate.r.back() == 0);
    gate.fx->setParam(7, base::trance::fraction(0b01000000));
    gate.at(1.03);
    CHECK(gate.l.back() == Catch::Approx(1.0 / 3));
    gate.fx->setOption(1, 2); // WIDE
    gate.at(1.04);
    CHECK(gate.l.back() == Catch::Approx(0.0316227766));
    gate.fx->setParam(2, 0); // shortening the active pulse closes it now
    gate.at(1.05);
    CHECK(gate.l.back() == 0);
    gate.at(1.0); // seek back across the width edge
    CHECK(gate.l.back() == Catch::Approx(0.0316227766));
    CHECK(gate.r.back() == 0);
}

TEST_CASE("TRANCE GATE respects a tempo jump across a held pulse edge", "[fx][trancegate]")
{
    Gate gate;
    gate.fx->setParam(6, base::trance::fraction(0b11000000));
    gate.ctx.bpm = 60;
    gate.at(0.246);
    REQUIRE(gate.l.back() == 1);
    // At the new tempo there are 24 samples left on step one.
    gate.ctx.bpm = 240;
    gate.at(0.248);
    CHECK(gate.l[23] == 1);
    CHECK(gate.l[24] < 1);
    CHECK(gate.l[47] == Catch::Approx(0.5f));
    CHECK(gate.heads().left + 1 == 2);
}

TEST_CASE("TRANCE GATE stereo fades match independent mono patterns during live edits", "[fx][trancegate]")
{
    Gate stereo, left, right;
    stereo.fx->setOption(0, 1);
    right.fx->setParam(11, 1); // +15 steps gives the same offset as R +1
    double ppq = 0;
    for (int block = 0; block < 1024; ++block)
    {
        for (auto* gate : {&stereo, &left, &right})
        {
            if (block == 0)
            {
                gate->fx->setParam(0, 1);
                gate->fx->setParam(2, fx::valueOfStep(60, fx::trance::kWidth));
                gate->fx->setParam(3, fx::valueOfStep(28, fx::trance::kAttack));
                gate->fx->setParam(4, fx::valueOfStep(45, fx::trance::kRelease));
                for (int i = 0; i < base::trance::kGroups; ++i)
                    gate->fx->setParam(base::kKnobs + i, base::trance::fraction(0b11100110));
            }
            if (block == 70)
                gate->fx->setParam(3, 1); // a running fade retains its original duration
            if (block % 160 == 0)
                gate->fx->setOption(1, block / 160 % 6);
            if (block >= 240)
                gate->fx->setParam(5, static_cast<float>(block % 99) / 98);
            gate->at(ppq);
        }
        if (stereo.l != left.l || stereo.r != right.r)
            FAIL("stereo gain mismatch at block " << block);
        ppq += N / 24000.0;
    }
    CHECK(stereo.heads().right == right.heads().left);
}

TEST_CASE("TRANCE GATE bounds both channels during fast edits and short interrupted ramps", "[fx][trancegate]")
{
    Gate gate;
    std::mt19937 rng(41);
    std::uniform_real_distribution<float> knob(-0.25f, 1.25f);
    for (const auto rate : {44100.0, 48000.0, 96000.0})
    {
        gate.ctx.sampleRate = rate;
        gate.fx->prepare(rate, N);
        gate.ctx.bpm = 999;
        double ppq = -4;
        for (int block = 0; block < 1024; ++block)
        {
            gate.fx->setParam(0, 1); // 1/64
            gate.fx->setParam(10, 1);
            gate.fx->setParam(block % base::kEffectKnobs, knob(rng));
            gate.fx->setOption(0, block % 6);
            gate.fx->setOption(1, (block / 6) % 6);
            gate.at(ppq);
            ppq += N * gate.ctx.bpm / (60 * rate);
            for (int i = 0; i < N; ++i)
                if (! (gate.l[i] >= 0 && gate.l[i] <= 1 && gate.r[i] >= -1 && gate.r[i] <= 0))
                    FAIL("gain outside [0, 1] at " << rate << " Hz, block " << block << ", frame " << i);
        }
    }
}
