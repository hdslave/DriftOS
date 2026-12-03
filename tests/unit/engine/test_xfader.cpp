// XFADER (freesp16, engine/mix/Xfader.h): an equal-power crossfader between the tracks of group A and of group B
// (per pattern), a high-pass per group, AUTO to the other side over pattern lengths, the touch strip as the fader.
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mix/Xfader.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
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
