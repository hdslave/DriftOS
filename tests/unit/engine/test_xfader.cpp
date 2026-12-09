// XFADER (freesp16, engine/mix/Xfader.h): an equal-power crossfader between the tracks of group A and of group B
// (per pattern), a high-pass per group, AUTO to the other side over pattern lengths, the touch strip as the fader.
// Its vector loops (xfk::vector, NEON on the unit) give the bits of their scalar references.
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mix/Xfader.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <numbers>
#include <random>
#include <vector>

using engine::bridge::ControlId;
using engine::mix::XfField;

namespace
{
struct Rig
{
    dsp::SampleBuffer* buf = nullptr;
    std::unique_ptr<engine::Engine> e;
    std::unique_ptr<engine::bridge::EngineBridge> b;
    std::vector<std::vector<float>> bufs =
        std::vector<std::vector<float>>(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out{};

    Rig()
    {
        // A looping 441 Hz sine at 0.25 on track 1 (group A in every pattern never set).
        buf = dsp::allocateSampleBuffer(44100, 2, 44100.0);
        for (int c = 0; c < 2; ++c)
        {
            float* x = dsp::writableChannel(buf, c);
            for (int i = 0; i < 44100; ++i)
                x[i] = 0.25f * std::sin(2.0f * 3.14159265f * 441.0f * static_cast<float>(i) / 44100.0f);
        }
        e = std::make_unique<engine::Engine>();
        e->prepare(engine::EngineConfig{});
        b = std::make_unique<engine::bridge::EngineBridge>(*e);
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        const auto scope = base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0});
        b->installSample(0, 0, buf);
        b->setParam(params::ParamId::PlaybackLoop, scope, 1.0f);
        run(64);
        engine::notes::LiveNote n;
        n.pad = 0;
        n.track = 0;
        n.velocity = 127;
        b->postNote(n);
        run(4096);
    }
    ~Rig()
    {
        b.reset();
        e.reset();
        dsp::freeSampleBuffer(buf);
    }
    float run(int frames)
    {
        float p = 0.0f;
        for (int k = 0; k < frames / engine::kBlockFrames; ++k)
        {
            engine::AudioIO io;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                e->process(io);
            }
            for (const float v : bufs[0])
            {
                REQUIRE(std::isfinite(v));
                p = std::max(p, std::fabs(v));
            }
        }
        return p;
    }
    float peak(int frames = 4410)
    {
        run(2048);
        return run(frames);
    }
    void set(XfField f, float v) { REQUIRE(b->control(ControlId::Xfade, v, false, static_cast<int>(f))); }
};
} // namespace

TEST_CASE("xfader: HP knob map", "[xfader]")
{
    CHECK(engine::mix::xfadeHpHz(0.0f) == 0.0f);
    CHECK(engine::mix::xfadeHpHz(1.0f) == Catch::Approx(engine::mix::kXfadeHpMinHz));
    CHECK(engine::mix::xfadeHpHz(100.0f) == Catch::Approx(engine::mix::kXfadeHpMaxHz));
    CHECK(engine::mix::xfadeHpHz(50.0f) > 200.0f);
    CHECK(engine::mix::xfadeHpHz(50.0f) < 400.0f);
}

TEST_CASE("xfader: untouched until engaged", "[xfader]")
{
    Rig r;
    const float full = r.peak();
    r.e->xfader().setGroups(0, 0, 0x0001); // track 1 in B, the fader at A …
    r.set(XfField::HpB, 100.0f);
    CHECK(r.peak() == Catch::Approx(full).epsilon(0.02)); // … but not engaged: as always
    CHECK_FALSE(r.e->uiFeed().xfadeEngaged);
    CHECK(r.e->uiFeed().xfadeGain[8] == 1.0f);
    r.set(XfField::Engage, 1);
    CHECK(r.peak() < 1e-4f);
    CHECK(r.e->uiFeed().xfadeEngaged);
}

TEST_CASE("xfader: starts at A; no dip in the middle; the far side silences the group", "[xfader]")
{
    Rig r;
    const float full = r.peak();
    REQUIRE(full > 0.05f);
    r.set(XfField::Engage, 1);
    r.run(256);
    CHECK(r.e->xfader().position() == 0.0f);
    CHECK(r.e->uiFeed().xfadeGain[0] == Catch::Approx(1.0f)); // track 1: A
    CHECK(r.e->uiFeed().xfadeGain[8] == Catch::Approx(0.0f)); // track 9: B
    r.set(XfField::Pos, 0.5f);
    CHECK(r.peak() == Catch::Approx(full).epsilon(0.02)); // the middle: both groups at full level
    r.set(XfField::Pos, 0.75f);
    CHECK(r.peak() == Catch::Approx(full * 0.70710678f).epsilon(0.03)); // half way down A's fade
    r.set(XfField::Pos, 1.0f);
    CHECK(r.peak() < 1e-4f);
    r.set(XfField::Pos, 0.0f);
    CHECK(r.peak() == Catch::Approx(full).epsilon(0.02));
}

TEST_CASE("xfader: the groups are the playing pattern's", "[xfader]")
{
    Rig r;
    const float full = r.peak();
    r.set(XfField::Engage, 1);
    r.e->xfader().setGroups(0, 0, 0x0001); // track 1 in B in scene 1 pattern 1 (the one that plays)
    CHECK(r.peak() < 1e-4f);
    r.set(XfField::Pos, 1.0f);
    CHECK(r.peak() == Catch::Approx(full).epsilon(0.02));
    CHECK(r.e->uiFeed().xfadeGain[0] == Catch::Approx(1.0f));
}

TEST_CASE("xfader: HP A cuts the low tone of group A only", "[xfader]")
{
    Rig r;
    const float full = r.peak();
    r.set(XfField::Engage, 1);
    r.set(XfField::HpB, 100.0f); // B's filter: not track 1's
    CHECK(r.peak() == Catch::Approx(full).epsilon(0.02));
    r.set(XfField::HpA, 100.0f); // 4 kHz high-pass on 441 Hz: about −40 dB
    CHECK(r.peak() < full * 0.05f);
    r.set(XfField::HpA, 0.0f); // OFF: untouched
    CHECK(r.peak() == Catch::Approx(full).epsilon(0.02));
}

TEST_CASE("xfader: AUTO goes to the far side over pattern lengths; a fader move stops it", "[xfader]")
{
    Rig r;
    r.set(XfField::AutoLen, 0); // 1 pattern: 16 steps = 4 quarters = 2 s at 120 BPM (stopped: in time)
    r.set(XfField::Auto, 1);
    r.run(44100); // 1 s
    CHECK(r.e->xfader().autoRunning());
    CHECK(r.e->xfader().position() == Catch::Approx(0.5f).margin(0.05));
    CHECK(r.e->uiFeed().xfadeAuto);
    r.run(44100 + 4096);
    CHECK_FALSE(r.e->xfader().autoRunning());
    CHECK(r.e->xfader().position() == 1.0f);
    r.set(XfField::Auto, 1); // back to A
    r.run(4096);
    CHECK(r.e->xfader().autoRunning());
    r.set(XfField::Pos, 0.25f);
    r.run(64);
    CHECK_FALSE(r.e->xfader().autoRunning());
    CHECK(r.e->xfader().position() == 0.25f);
}

TEST_CASE("xfader: TOUCH STRIP moves the fader instead of the ribbon", "[xfader]")
{
    Rig r;
    REQUIRE(r.b->control(ControlId::RibbonStrip, 127.0f, true));
    r.run(64);
    CHECK(r.e->xfader().position() == 0.0f); // off: the strip is the ribbon's
    r.set(XfField::Strip, 1);
    REQUIRE(r.b->control(ControlId::RibbonStrip, 127.0f, true));
    r.run(64);
    CHECK(r.e->xfader().position() == 1.0f);
    CHECK(r.e->xfader().engaged()); // the strip engaged it
}

TEST_CASE("xfader: the curve — full to the middle, then a quarter cosine", "[xfader]")
{
    float a = 0, b = 0;
    engine::mix::xfadeGains(0.0f, a, b);
    CHECK(a == 1.0f);
    CHECK(b == 0.0f);
    engine::mix::xfadeGains(0.5f, a, b);
    CHECK(a == 1.0f);
    CHECK(b == 1.0f);
    engine::mix::xfadeGains(0.25f, a, b);
    CHECK(a == 1.0f);
    CHECK(b == Catch::Approx(0.70710678f));
    engine::mix::xfadeGains(1.0f, a, b);
    CHECK(a == 0.0f);
    CHECK(b == 1.0f);
}

TEST_CASE("xfader: OFF passes every track untouched, stops AUTO and the strip", "[xfader]")
{
    Rig r;
    const float full = r.peak();
    r.set(XfField::Pos, 1.0f); // track 1 (A) silent
    CHECK(r.peak() < 1e-4f);
    r.set(XfField::Enable, 0);
    CHECK(r.peak() == Catch::Approx(full).epsilon(0.02)); // OFF: as without XFADER
    CHECK(r.e->uiFeed().xfadeGain[0] == 1.0f);
    r.set(XfField::Auto, 1);
    r.run(64);
    CHECK_FALSE(r.e->xfader().autoRunning());
    r.set(XfField::Strip, 1);
    CHECK_FALSE(r.e->xfader().stripEnabled());
    r.set(XfField::Enable, 1);
    CHECK(r.peak() < 1e-4f); // ON again: where the fader was
}

TEST_CASE("xfader: RES peaks the group's high-pass at its cutoff", "[xfader]")
{
    CHECK(engine::mix::xfadeResQ(0.0f) == Catch::Approx(0.70710678f));
    CHECK(engine::mix::xfadeResQ(100.0f) == Catch::Approx(engine::mix::kXfadeMaxQ));
    // The 441 Hz tone through group A's high-pass set at about the tone: RES raises it above the flat filter.
    Rig r;
    r.set(XfField::Engage, 1);
    float knob = 1.0f; // the HP knob whose cutoff is closest to 441 Hz
    while (knob < 100.0f && engine::mix::xfadeHpHz(knob + 1.0f) <= 441.0f)
        knob += 1.0f;
    r.set(XfField::HpA, knob);
    const float flat = r.peak();
    r.set(XfField::ResA, 100.0f);
    const float peaked = r.peak();
    CHECK(peaked > flat * 2.0f);
    r.set(XfField::ResB, 100.0f); // B's resonance: not track 1's
    r.set(XfField::ResA, 0.0f);
    CHECK(r.peak() == Catch::Approx(flat).epsilon(0.03));
}

TEST_CASE("performance strip: taking over releases the ribbon's active touch", "[xfader][ribbon]")
{
    Rig r;
    REQUIRE(r.b->control(ControlId::RibbonStrip, 96.0f, true));
    r.run(engine::kBlockFrames);
    REQUIRE(r.e->ribbon().contact());

    SECTION("XFADER takes the strip")
    {
        r.set(XfField::Strip, 1.0f);
    }
    SECTION("XY FX takes the strip")
    {
        REQUIRE(r.b->control(ControlId::Xy, 1.0f, false, static_cast<int>(engine::fxbank::XyField::Strip)));
    }
    r.run(engine::kBlockFrames);
    CHECK_FALSE(r.e->ribbon().contact());
    REQUIRE(r.b->control(ControlId::RibbonStrip, 96.0f, false));
    r.run(engine::kBlockFrames);
    CHECK_FALSE(r.e->ribbon().contact());
}

namespace
{
bool sameBits(const std::vector<float>& a, const std::vector<float>& b)
{
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::bit_cast<std::uint32_t>(a[i]) != std::bit_cast<std::uint32_t>(b[i]))
            return false;
    return a.size() == b.size();
}
} // namespace

TEST_CASE("xfader: the two-lane high-pass gives the per-channel reference's bits", "[xfader][simd]")
{
    namespace xfk = engine::mix::xfk;
    std::mt19937 rng(21);
    std::uniform_real_distribution<float> sample(-1.0f, 1.0f), unit(0.0f, 1.0f);
    for (int trial = 0; trial < 300; ++trial)
    {
        // A resonant high-pass (the cookbook form) from 20 Hz to 18 kHz, Q 0.5 … 8, and odd coefficient sets.
        xfk::Biquad q;
        if (trial % 10 != 9)
        {
            const double w = 2.0 * std::numbers::pi * 20.0 * std::pow(900.0, static_cast<double>(unit(rng))) / 44100.0;
            const double alpha = std::sin(w) / (2.0 * (0.5 + 7.5 * static_cast<double>(unit(rng))));
            const double a0 = 1.0 + alpha, c = std::cos(w);
            q = {static_cast<float>((1.0 + c) / 2.0 / a0), static_cast<float>(-(1.0 + c) / a0),
                 static_cast<float>((1.0 + c) / 2.0 / a0), static_cast<float>(-2.0 * c / a0),
                 static_cast<float>((1.0 - alpha) / a0)};
        }
        else
            q = {sample(rng), sample(rng), sample(rng), 0.5f * sample(rng), 0.25f * sample(rng)};
        xfk::State got {}, want {};
        if (trial % 3 == 1) // a filter already ringing, the two channels apart
            for (int c = 0; c < 2; ++c)
            {
                got.x1[c] = want.x1[c] = sample(rng);
                got.x2[c] = want.x2[c] = sample(rng);
                got.y1[c] = want.y1[c] = sample(rng);
                got.y2[c] = want.y2[c] = sample(rng);
            }
        // Several blocks in a row, the state carried: noise, then silence (the output falls through the 1e-20 guard
        // to exact zero), one channel silent throughout in some trials, and block lengths 0 … 64.
        for (int block = 0; block < 40; ++block)
        {
            const int n = block % 7 == 3 ? static_cast<int>(rng() % 65u) : engine::kBlockFrames;
            const float level = block < 6 ? 1.0f : (block < 8 ? 1e-18f : 0.0f);
            std::vector<float> gl(engine::kBlockFrames + 4, 3.0f), gr(gl), wl(gl), wr(gl);
            for (int i = 0; i < n; ++i)
            {
                const auto k = static_cast<std::size_t>(i);
                gl[k] = wl[k] = level * sample(rng);
                gr[k] = wr[k] = trial % 4 == 2 ? 0.0f : level * sample(rng);
            }
            xfk::vector::highPass(q, got, gl.data(), gr.data(), n);
            xfk::scalar::highPass(q, want, wl.data(), wr.data(), n);
            INFO("trial " << trial << " block " << block << " n " << n);
            REQUIRE(sameBits(gl, wl));
            REQUIRE(sameBits(gr, wr));
            for (int c = 0; c < 2; ++c)
            {
                REQUIRE(std::bit_cast<std::uint32_t>(got.x1[c]) == std::bit_cast<std::uint32_t>(want.x1[c]));
                REQUIRE(std::bit_cast<std::uint32_t>(got.x2[c]) == std::bit_cast<std::uint32_t>(want.x2[c]));
                REQUIRE(std::bit_cast<std::uint32_t>(got.y1[c]) == std::bit_cast<std::uint32_t>(want.y1[c]));
                REQUIRE(std::bit_cast<std::uint32_t>(got.y2[c]) == std::bit_cast<std::uint32_t>(want.y2[c]));
            }
        }
    }
    // The guard itself: a filter left ringing just above 1e-20 with no input falls to exact zero in both versions
    // (without the guard a 12 kHz high-pass of Q 0.7 would still be at 1e-25 or so after a block, not at zero).
    const double w = 2.0 * std::numbers::pi * 12000.0 / 44100.0, alpha = std::sin(w) / 1.4, a0 = 1.0 + alpha;
    const xfk::Biquad q {static_cast<float>((1.0 + std::cos(w)) / 2.0 / a0), static_cast<float>(-(1.0 + std::cos(w)) / a0),
                         static_cast<float>((1.0 + std::cos(w)) / 2.0 / a0), static_cast<float>(-2.0 * std::cos(w) / a0),
                         static_cast<float>((1.0 - alpha) / a0)};
    xfk::State got {}, want {};
    got.y1[0] = want.y1[0] = 4e-19f;
    got.y1[1] = want.y1[1] = -5e-19f;
    got.y2[1] = want.y2[1] = 2e-19f;
    std::vector<float> gl(engine::kBlockFrames, 0.0f), gr(gl), wl(gl), wr(gl);
    xfk::vector::highPass(q, got, gl.data(), gr.data(), engine::kBlockFrames);
    xfk::scalar::highPass(q, want, wl.data(), wr.data(), engine::kBlockFrames);
    CHECK(sameBits(gl, wl));
    CHECK(sameBits(gr, wr));
    CHECK(wl[0] != 0.0f);
    CHECK(wr[0] != 0.0f);
    for (int c = 0; c < 2; ++c)
    {
        CHECK(std::bit_cast<std::uint32_t>(want.y1[c]) == 0u); // +0, not a tiny value and not −0
        CHECK(std::bit_cast<std::uint32_t>(got.y1[c]) == 0u);
        CHECK(std::bit_cast<std::uint32_t>(got.y2[c]) == 0u);
    }
}

TEST_CASE("xfader: two tracks' high-passes in one four-lane filter give each track's reference bits", "[xfader][simd]")
{
    namespace xfk = engine::mix::xfk;
    std::mt19937 rng(23);
    std::uniform_real_distribution<float> sample(-1.0f, 1.0f), unit(0.0f, 1.0f);
    const auto filter = [&](bool odd)
    {
        if (odd)
            return xfk::Biquad {sample(rng), sample(rng), sample(rng), 0.5f * sample(rng), 0.25f * sample(rng)};
        const double w = 2.0 * std::numbers::pi * 20.0 * std::pow(900.0, static_cast<double>(unit(rng))) / 44100.0;
        const double alpha = std::sin(w) / (2.0 * (0.5 + 7.5 * static_cast<double>(unit(rng))));
        const double a0 = 1.0 + alpha, c = std::cos(w);
        return xfk::Biquad {static_cast<float>((1.0 + c) / 2.0 / a0), static_cast<float>(-(1.0 + c) / a0),
                            static_cast<float>((1.0 + c) / 2.0 / a0), static_cast<float>(-2.0 * c / a0),
                            static_cast<float>((1.0 - alpha) / a0)};
    };
    const auto sameState = [](const xfk::State& a, const xfk::State& b)
    {
        bool same = true;
        for (int c = 0; c < 2; ++c)
            same = same && std::bit_cast<std::uint32_t>(a.x1[c]) == std::bit_cast<std::uint32_t>(b.x1[c]) &&
                   std::bit_cast<std::uint32_t>(a.x2[c]) == std::bit_cast<std::uint32_t>(b.x2[c]) &&
                   std::bit_cast<std::uint32_t>(a.y1[c]) == std::bit_cast<std::uint32_t>(b.y1[c]) &&
                   std::bit_cast<std::uint32_t>(a.y2[c]) == std::bit_cast<std::uint32_t>(b.y2[c]);
        return same;
    };
    for (int trial = 0; trial < 300; ++trial)
    {
        // Two tracks with different filters (every tenth pair shares one, as two tracks of a group do), different
        // states and different signals: no lane may see another's coefficients, history or samples.
        const xfk::Biquad first = filter(trial % 10 == 9);
        const xfk::Biquad q[2] = {first, trial % 10 == 4 ? first : filter(trial % 10 == 8)};
        xfk::State got[2] {}, want[2] {}, both[2] {};
        if (trial % 3 != 0)
            for (int t = 0; t < 2; ++t)
                for (int c = 0; c < 2; ++c)
                {
                    got[t].x1[c] = want[t].x1[c] = both[t].x1[c] = sample(rng);
                    got[t].x2[c] = want[t].x2[c] = both[t].x2[c] = sample(rng);
                    got[t].y1[c] = want[t].y1[c] = both[t].y1[c] = sample(rng);
                    got[t].y2[c] = want[t].y2[c] = both[t].y2[c] = sample(rng);
                }
        for (int block = 0; block < 40; ++block)
        {
            // Lengths 0 … 64 (whole fours and the frames left over), noise, then levels that fall through the guard
            // to exact zero, one track or one channel silent in some trials. The frames past n must stay.
            const int n = block % 3 == 1 ? static_cast<int>(rng() % 65u) : engine::kBlockFrames;
            const float level = block < 6 ? 1.0f : (block < 8 ? 1e-18f : 0.0f);
            std::vector<float> g[4], w[4], r[4];
            for (int lane = 0; lane < 4; ++lane)
            {
                g[lane].assign(engine::kBlockFrames + 4, 3.0f + static_cast<float>(lane));
                const bool silent = (trial % 4 == 2 && lane == 1) || (trial % 5 == 3 && lane >= 2);
                for (int i = 0; i < n; ++i)
                    g[lane][static_cast<std::size_t>(i)] = silent ? 0.0f : level * sample(rng);
                w[lane] = g[lane];
                r[lane] = g[lane];
            }
            xfk::vector::highPassPair(q[0], got[0], g[0].data(), g[1].data(), q[1], got[1], g[2].data(), g[3].data(), n);
            xfk::scalar::highPass(q[0], want[0], w[0].data(), w[1].data(), n);
            xfk::scalar::highPass(q[1], want[1], w[2].data(), w[3].data(), n);
            xfk::scalar::highPassPair(q[0], both[0], r[0].data(), r[1].data(), q[1], both[1], r[2].data(), r[3].data(), n);
            INFO("trial " << trial << " block " << block << " n " << n);
            for (int lane = 0; lane < 4; ++lane)
            {
                REQUIRE(sameBits(g[lane], w[lane]));
                REQUIRE(sameBits(r[lane], w[lane]));
            }
            for (int t = 0; t < 2; ++t)
            {
                REQUIRE(sameState(got[t], want[t]));
                REQUIRE(sameState(both[t], want[t]));
            }
        }
    }
    // The guard per lane: one track left ringing just above 1e-20 falls to exact +0 while the other plays on.
    const double w = 2.0 * std::numbers::pi * 12000.0 / 44100.0, alpha = std::sin(w) / 1.4, a0 = 1.0 + alpha;
    const xfk::Biquad q {static_cast<float>((1.0 + std::cos(w)) / 2.0 / a0), static_cast<float>(-(1.0 + std::cos(w)) / a0),
                         static_cast<float>((1.0 + std::cos(w)) / 2.0 / a0), static_cast<float>(-2.0 * std::cos(w) / a0),
                         static_cast<float>((1.0 - alpha) / a0)};
    xfk::State got[2] {}, want[2] {};
    got[1].y1[0] = want[1].y1[0] = 4e-19f;
    got[1].y1[1] = want[1].y1[1] = -5e-19f;
    got[1].y2[1] = want[1].y2[1] = 2e-19f;
    std::vector<float> g[4], x[4];
    for (int lane = 0; lane < 4; ++lane)
    {
        g[lane].assign(engine::kBlockFrames, 0.0f);
        if (lane < 2)
            for (auto& v : g[lane])
                v = sample(rng);
        x[lane] = g[lane];
    }
    xfk::vector::highPassPair(q, got[0], g[0].data(), g[1].data(), q, got[1], g[2].data(), g[3].data(), engine::kBlockFrames);
    xfk::scalar::highPass(q, want[0], x[0].data(), x[1].data(), engine::kBlockFrames);
    xfk::scalar::highPass(q, want[1], x[2].data(), x[3].data(), engine::kBlockFrames);
    for (int lane = 0; lane < 4; ++lane)
        CHECK(sameBits(g[lane], x[lane]));
    CHECK(x[2][0] != 0.0f);
    CHECK(x[3][0] != 0.0f);
    CHECK(want[0].y1[0] != 0.0f);
    for (int c = 0; c < 2; ++c)
    {
        CHECK(std::bit_cast<std::uint32_t>(want[1].y1[c]) == 0u);
        CHECK(std::bit_cast<std::uint32_t>(got[1].y1[c]) == 0u);
        CHECK(std::bit_cast<std::uint32_t>(got[1].y2[c]) == 0u);
        CHECK(std::bit_cast<std::uint32_t>(got[0].y1[c]) == std::bit_cast<std::uint32_t>(want[0].y1[c]));
    }
}

TEST_CASE("xfader: two tracks taken together get the bits each gets on its own", "[xfader]")
{
    // The same fader, knob and group moves on two crossfaders; one takes the sounding tracks two at a time
    // (processPair), the other one at a time (process). Tracks come and go, so a pair is at times two filtered
    // tracks, at times one filtered and one not, at times two untouched ones.
    engine::mix::Xfader pairs, singles;
    pairs.prepare(44100.0);
    singles.prepare(44100.0);
    std::mt19937 rng(24);
    std::uniform_real_distribution<float> sample(-1.0f, 1.0f), unit(0.0f, 1.0f);
    engine::BlockContext ctx;
    int filteredPairs = 0, mixedPairs = 0;
    for (int block = 0; block < 1500; ++block)
    {
        const auto both = [&](XfField f, float v)
        {
            pairs.onField(f, v);
            singles.onField(f, v);
        };
        if (block == 10)
            both(XfField::Engage, 1.0f);
        if (block > 10 && block % 13 == 0)
            both(XfField::Pos, unit(rng));
        if (block > 20 && block % 17 == 0)
            both(XfField::HpA, block % 51 == 0 ? 0.0f : 1.0f + 99.0f * unit(rng));
        if (block > 30 && block % 19 == 0)
            both(XfField::HpB, block % 38 == 0 ? 0.0f : 1.0f + 99.0f * unit(rng));
        if (block > 30 && block % 29 == 0)
            both(XfField::ResA, 100.0f * unit(rng));
        if (block % 211 == 200)
            both(XfField::Enable, 0.0f);
        if (block % 211 == 205)
            both(XfField::Enable, 1.0f);
        if (block % 97 == 0)
        {
            const auto groupB = static_cast<std::uint16_t>(rng());
            pairs.setGroups(0, 0, groupB);
            singles.setGroups(0, 0, groupB);
        }
        pairs.beginBlock(0, 0, ctx, 4.0);
        singles.beginBlock(0, 0, ctx, 4.0);
        const std::uint32_t sounding = block % 7 == 0 ? 0xFFFFu : rng() & 0xFFFFu;
        engine::StereoBlock got[engine::kTracks], want[engine::kTracks];
        for (int t = 0; t < engine::kTracks; ++t)
            for (int i = 0; i < engine::kBlockFrames; ++i)
            {
                got[t].l[i] = want[t].l[i] = sample(rng);
                got[t].r[i] = want[t].r[i] = sample(rng);
            }
        int first = -1;
        for (int t = 0; t < engine::kTracks; ++t)
        {
            if (((sounding >> t) & 1u) == 0)
                continue;
            singles.process(t, want[t].l, want[t].r);
            if (first < 0)
            {
                first = t;
                continue;
            }
            const int f = (pairs.filters(first) ? 1 : 0) + (pairs.filters(t) ? 1 : 0);
            filteredPairs += f == 2 ? 1 : 0;
            mixedPairs += f == 1 ? 1 : 0;
            pairs.processPair(first, got[first].l, got[first].r, t, got[t].l, got[t].r);
            first = -1;
        }
        if (first >= 0)
            pairs.process(first, got[first].l, got[first].r);
        INFO("block " << block);
        for (int t = 0; t < engine::kTracks; ++t)
        {
            REQUIRE(std::memcmp(&got[t], &want[t], sizeof got[t]) == 0);
            REQUIRE(pairs.gain(t) == singles.gain(t));
        }
        REQUIRE(pairs.filters() == singles.filters());
    }
    CHECK(filteredPairs > 500);
    CHECK(mixedPairs > 500);
}

TEST_CASE("xfader: a group's high-pass that comes back on starts from silence, and filters(track) names its tracks",
          "[xfader]")
{
    // Two crossfaders at A with HP A on. One has filtered noise, had its high-pass off for a block and on again; the
    // other is fresh. The same block through both gives the same bits: nothing of the old ringing is left.
    engine::mix::Xfader used, fresh;
    std::mt19937 rng(25);
    std::uniform_real_distribution<float> sample(-1.0f, 1.0f);
    engine::BlockContext ctx;
    for (auto* x : {&used, &fresh})
    {
        x->prepare(44100.0);
        x->onField(XfField::Engage, 1.0f);
        CHECK_FALSE(x->filters());
        x->onField(XfField::HpA, 60.0f);
    }
    // Groups as never set: tracks 1–8 in A, 9–16 in B. Only A's high-pass is on.
    CHECK(used.filters());
    CHECK(used.filters(0));
    CHECK(used.filters(7));
    CHECK_FALSE(used.filters(8));
    CHECK_FALSE(used.filters(15));
    used.onField(XfField::Enable, 0.0f);
    CHECK_FALSE(used.filters(0));
    used.onField(XfField::Enable, 1.0f);
    used.setGroups(0, 0, 0x00FFu);
    used.beginBlock(0, 0, ctx, 4.0);
    CHECK_FALSE(used.filters(0));
    CHECK(used.filters(8));
    used.setGroups(0, 0, engine::mix::kXfadeDefaultB);

    engine::StereoBlock a, b;
    const auto fill = [&]
    {
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            a.l[i] = b.l[i] = sample(rng);
            a.r[i] = b.r[i] = sample(rng);
        }
    };
    for (int block = 0; block < 10; ++block)
    {
        fill();
        used.beginBlock(0, 0, ctx, 4.0);
        used.process(0, a.l, a.r);
        used.process(1, b.l, b.r);
    }
    used.onField(XfField::HpA, 0.0f);
    fill();
    used.beginBlock(0, 0, ctx, 4.0);
    used.process(0, a.l, a.r);
    used.processPair(1, b.l, b.r, 2, a.l, a.r); // track 2 sounds too: the pair's entry clears the same way
    used.onField(XfField::HpA, 60.0f);

    for (int track = 0; track < 2; ++track)
    {
        fill();
        engine::StereoBlock keep = a;
        used.beginBlock(0, 0, ctx, 4.0);
        fresh.beginBlock(0, 0, ctx, 4.0);
        if (track == 0)
        {
            used.process(0, a.l, a.r);
            fresh.process(0, b.l, b.r);
        }
        else
        {
            engine::StereoBlock other = keep, other2 = keep;
            used.processPair(1, a.l, a.r, 3, other.l, other.r);
            fresh.processPair(1, b.l, b.r, 3, other2.l, other2.r);
            CHECK(std::memcmp(&other, &other2, sizeof other) == 0);
        }
        INFO("track " << track);
        CHECK(std::memcmp(&a, &b, sizeof a) == 0);
        CHECK(std::memcmp(&a, &keep, sizeof a) != 0); // filtered at all
    }
}

TEST_CASE("xfader: the vector gain ramp gives the reference's bits", "[xfader][simd]")
{
    namespace xfk = engine::mix::xfk;
    std::mt19937 rng(22);
    std::uniform_real_distribution<float> sample(-1.5f, 1.5f), unit(0.0f, 1.0f);
    for (int trial = 0; trial < 600; ++trial)
    {
        const int n = trial <= 2 * engine::kBlockFrames ? trial : static_cast<int>(rng() % 200u);
        const float from = trial % 5 == 0 ? 1.0f : unit(rng), to = trial % 7 == 0 ? from : unit(rng);
        const float step = (to - from) / static_cast<float>(engine::kBlockFrames);
        std::vector<float> gl(204, 0.0f), gr(gl), wl, wr;
        for (std::size_t i = 0; i < gl.size(); ++i)
        {
            gl[i] = sample(rng);
            gr[i] = trial % 4 == 0 ? -0.0f : sample(rng);
        }
        wl = gl;
        wr = gr;
        xfk::vector::ramp(from, step, gl.data(), gr.data(), n);
        xfk::scalar::ramp(from, step, wl.data(), wr.data(), n);
        INFO("trial " << trial << " n " << n);
        REQUIRE(sameBits(gl, wl)); // and nothing past n
        REQUIRE(sameBits(gr, wr));
    }
}

TEST_CASE("performance strip: Scratch HOLD clears when another effect takes the strip", "[xfader][ribbon][scratch-review]")
{
    Rig r;
    using Mode = engine::mod::RibbonMode;
    REQUIRE(r.b->control(ControlId::RibbonMode, static_cast<float>(Mode::Scratch)));
    REQUIRE(r.b->control(ControlId::RibbonHold, 0, true));
    REQUIRE(r.b->control(ControlId::RibbonStrip, 96.0f, true));
    r.run(engine::kBlockFrames);
    REQUIRE(r.e->ribbon().scratchActive());
    REQUIRE(r.e->uiFeed().scratchStripLeds != 0);

    SECTION("XFADER takes and returns the strip")
    {
        r.set(XfField::Strip, 1.0f);
        r.run(engine::kBlockFrames);
        r.set(XfField::Strip, 0.0f);
    }
    SECTION("XY FX takes and returns the strip")
    {
        const auto setStrip = [&](float v) {
            REQUIRE(r.b->control(ControlId::Xy, v, false, static_cast<int>(engine::fxbank::XyField::Strip)));
        };
        setStrip(1.0f);
        r.run(engine::kBlockFrames);
        setStrip(0.0f);
    }
    r.run(engine::kBlockFrames);
    CHECK(r.e->ribbon().mode() == Mode::Scratch);
    CHECK(r.e->ribbon().scratchHold());
    CHECK_FALSE(r.e->ribbon().scratchActive());
    CHECK(r.e->uiFeed().scratchStripLeds == 0);
    REQUIRE(r.b->control(ControlId::RibbonStrip, 32.0f, true));
    r.run(engine::kBlockFrames);
    CHECK(r.e->ribbon().scratchActive());
    CHECK(r.e->uiFeed().scratchStripLeds != 0);
}

TEST_CASE("performance strip: SCRATCH on all tracks passes a frozen track's print by",
          "[xfader][ribbon][pluginfreeze]")
{
    Rig r;
    using Mode = engine::mod::RibbonMode;
    const int scene = r.e->currentScene();
    auto frozen = r.e->playback(scene, 2);
    frozen.printed = true; // what the scene image gives a frozen PLUGIN track
    r.e->setPlayback(scene, 2, frozen);
    REQUIRE(r.b->control(ControlId::RibbonApplyTo, static_cast<float>(engine::mod::RibbonApplyTo::AllTracks)));
    REQUIRE(r.b->control(ControlId::RibbonMode, static_cast<float>(Mode::Scratch)));
    REQUIRE(r.b->control(ControlId::RibbonStrip, 96.0f, true));
    r.run(engine::kBlockFrames);
    REQUIRE(r.e->ribbon().scratchTargets() == 0xFFFFu);
    CHECK(r.e->sources().sample(0).voice().scratchEngaged());
    CHECK(r.e->sources().sample(3).voice().scratchEngaged());
    CHECK_FALSE(r.e->sources().sample(2).voice().scratchEngaged());
}
