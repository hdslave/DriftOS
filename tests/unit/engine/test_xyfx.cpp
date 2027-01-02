// XY FX (freesp16, engine/fx/XyFx.h): a live master effect between the send return + monitor and the master fader.
// It sounds while played (a touch, the touch strip in XY mode, a moment after a knob turn), fades back to the dry
// master when released unless HOLD keeps it, and meters the master before / after it.
#include "base/os/Fpu.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "dsp/kernels/xy_limiter_kernels.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxModel.h"
#include "engine/fx/SweepKernels.h"
#include "engine/fx/XyFx.h"
#include "fx/EffectRegistry.h"
#include "fx/Knobs.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

using engine::bridge::ControlId;
using engine::fxbank::XyField;

namespace
{
struct Rig
{
    dsp::SampleBuffer* buf = nullptr;
    std::unique_ptr<engine::Engine> e;
    std::unique_ptr<engine::bridge::EngineBridge> b;
    std::vector<std::vector<float>> bufs =
        std::vector<std::vector<float>>(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};

    explicit Rig(engine::AudioTopology topology = {})
    {
        // A looping 441 Hz sine at 0.25 on track 1.
        buf = dsp::allocateSampleBuffer(44100, 2, 44100.0);
        for (int c = 0; c < 2; ++c)
        {
            float* x = dsp::writableChannel(buf, c);
            for (int i = 0; i < 44100; ++i)
                x[i] = 0.25f * std::sin(2.0f * 3.14159265f * 441.0f * static_cast<float>(i) / 44100.0f);
        }
        e = std::make_unique<engine::Engine>();
        engine::EngineConfig config;
        config.topology = topology;
        e->prepare(config);
        b = std::make_unique<engine::bridge::EngineBridge>(*e);
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0});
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
    // In EXTERNAL each channel owns one pair. Keep channel 1 sounding
    // on OUT 1-2 while testing channel 2 and its headphone copy on OUT 3-4.
    // DriftOS assigns a track to the pair. DriftMix routes the second deck there.
    static constexpr int external = base::kPlaybackTracks == base::kTracks ? 0 : 1;
    void externalPair()
    {
        if constexpr (external == 0)
        {
            const auto first = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0});
            REQUIRE(b->setParam(params::ParamId::TrackOutput, first, 2.0f));
            return;
        }
        const auto scene = base::Scope::ofScene(base::SceneIndex {0});
        const auto second = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {1});
        REQUIRE(b->setParam(params::ParamId::RoutingAssign, scene, 1.0f));
        b->installSample(0, 1, buf);
        REQUIRE(b->setParam(params::ParamId::PlaybackLoop, second, 1.0f));
        run(64);
        engine::notes::LiveNote n;
        n.pad = 1;
        n.track = 1;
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
    // Renders `frames`; the peak of one output channel over them.
    float run(int frames, int channel = 0)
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
            for (const float v : bufs[static_cast<std::size_t>(channel)])
            {
                REQUIRE(std::isfinite(v));
                p = std::max(p, std::fabs(v));
            }
        }
        return p;
    }
    float peak(int frames = 4410, int channel = 0) // after 2048 frames to settle
    {
        run(2048);
        return run(frames, channel);
    }
    void set(XyField f, float v) { REQUIRE(b->control(ControlId::Xy, v, false, static_cast<int>(f))); }
    void strip(int position, bool contact)
    {
        REQUIRE(b->control(ControlId::RibbonStrip, static_cast<float>(position), contact));
    }
};
} // namespace

TEST_CASE("xyfx: a stereo pair or single jack gets XY FX before headphone cue", "[xyfx]")
{
    const int target = GENERATE(2, 7); // OUT 3-4 or OUT 3
    Rig r({engine::bit(engine::OutPort::Main) | engine::bit(engine::OutPort::Out34) |
           engine::bit(engine::OutPort::Phones)});
    const auto scene = base::Scope::ofScene(base::SceneIndex {0});
    r.externalPair();
    REQUIRE(r.b->setParam(params::ParamId::RoutingHeadphone, scene, static_cast<float>(target)));
    const float dry = r.peak();
    REQUIRE(dry > 0.05f);
    CHECK(r.peak(4410, 2) == Catch::Approx(dry).epsilon(0.03));
    const int phones = 2 * static_cast<int>(engine::OutPort::Phones);
    REQUIRE(r.peak(4410, phones) > 0.05f);

    r.set(XyField::Output, static_cast<float>(target));
    r.run(1024);
    r.set(XyField::X, 0.05f);
    r.set(XyField::Y, 0);
    r.set(XyField::Touch, 1);
    CHECK(r.peak(4410, 2) < dry * 0.5f);
    if (target == 2)
        CHECK(r.peak(4410, 3) < dry * 0.5f);
    else
        CHECK(r.peak(4410, 3) == Catch::Approx(dry).epsilon(0.03));
    CHECK(r.peak(4410, phones) < dry * 0.5f);
    CHECK(r.peak() == Catch::Approx(dry).epsilon(0.03));
    CHECK(r.e->uiFeed().xyOutput == target);
    CHECK(r.e->uiFeed().xyActive);
}

TEST_CASE("xyfx: a held effect fades on its old output and waits for a new touch", "[xyfx]")
{
    Rig r({engine::bit(engine::OutPort::Main) | engine::bit(engine::OutPort::Out34) |
           engine::bit(engine::OutPort::Out56)});
    r.set(XyField::Output, 2);
    r.set(XyField::Effect, static_cast<float>(engine::fxbank::xyIndexOf("NOISE SWEEP")));
    r.set(XyField::Hold, 1);
    r.run(1024); // set up the route
    r.set(XyField::Touch, 1);
    r.set(XyField::Touch, 0);
    REQUIRE(r.peak(1024, 2) > 0.01f);
    r.set(XyField::Output, 3);
    CHECK(r.run(1024, 4) == 0.0f); // the old effect cannot emit onto OUT 5-6
    CHECK(r.e->xyFx().routedOutput() == 3);
    CHECK_FALSE(r.e->xyFx().engaged());
    CHECK(r.run(1024, 2) == 0.0f);
    r.set(XyField::Touch, 1);
    CHECK(r.peak(1024, 4) > 0.01f);

    r.set(XyField::Touch, 0);
    r.set(XyField::Output, 10); // OUT 6, with neither jack fed by a track
    r.run(1024);
    r.set(XyField::Touch, 1);
    CHECK(r.peak(1024, 5) > 0.01f);
    CHECK(r.peak(1024, 4) == 0.0f);

    r.set(XyField::Output, 1); // OUT 1-2 is reserved for MASTER in M + 6CH
    r.run(1024);
    CHECK(r.e->xyFx().routedOutput() == -1);
    CHECK(r.e->uiFeed().xyOutput == 1); // the choice is retained while unavailable
    CHECK((r.e->uiFeed().xyOutputs & (1u << 1)) == 0);
    REQUIRE(r.b->setParam(params::ParamId::RoutingAssign, base::Scope::ofScene(base::SceneIndex {0}), 1.0f));
    r.run(1024);
    CHECK(r.e->xyFx().routedOutput() == 1);
    CHECK_FALSE(r.e->xyFx().engaged()); // availability does not re-engage the previous touch
}

TEST_CASE("xyfx: second STOP fades a held effect and waits for a new touch", "[xyfx][stop-tails]")
{
    const bool latched = GENERATE(true, false);
    Rig r;
    REQUIRE(r.b->transport(engine::TransportCmd::Play));
    r.set(XyField::Effect, static_cast<float>(engine::fxbank::xyIndexOf("NOISE SWEEP")));
    r.set(XyField::Strip, 1.0f);
    r.set(XyField::Hold, 1.0f);
    r.set(XyField::Release, 2000.0f);
    r.strip(80, true);
    r.run(1024);
    if (latched)
        r.strip(80, false);
    REQUIRE(r.b->transport(engine::TransportCmd::Stop, 1.0));
    CHECK(r.peak(1024) > 0.01f);
    REQUIRE(r.e->xyFx().engaged());

    REQUIRE(r.b->transport(engine::TransportCmd::HardStop));
    r.run(1024);
    if (! latched)
        r.strip(85, true); // moving the same finger must not re-engage the effect
    CHECK(r.run(1024) == 0.0f);
    CHECK_FALSE(r.e->xyFx().running());
    r.strip(85, false);
    CHECK(r.run(1024) == 0.0f); // lifting that finger must not latch the effect again
    r.strip(80, true);
    CHECK(r.peak(1024) > 0.01f);
}

TEST_CASE("xyfx: GATE PLAY's release (HardStop(1)) leaves a held effect on; the second STOP still fades it",
          "[xyfx][stop-tails][gate-play]")
{
    const int held = GENERATE(0, 1, 2); // HOLD latched, a finger still on the strip, a finger still on the XY pad
    CAPTURE(held);
    Rig r;
    REQUIRE(r.b->transport(engine::TransportCmd::Play));
    r.set(XyField::Effect, static_cast<float>(engine::fxbank::xyIndexOf("NOISE SWEEP")));
    r.set(XyField::Hold, 1.0f);
    r.set(XyField::Release, 2000.0f);
    if (held == 2)
    {
        r.set(XyField::X, 0.6f); // a pad-down sends X / Y, then the contact
        r.set(XyField::Y, 0.6f);
        r.set(XyField::Touch, 1.0f);
    }
    else
    {
        r.set(XyField::Strip, 1.0f);
        r.strip(80, true);
    }
    r.run(1024);
    if (held == 0)
        r.strip(80, false);
    REQUIRE(r.e->xyFx().held());
    REQUIRE(r.e->xyFx().engaged());

    REQUIRE(r.b->transport(engine::TransportCmd::HardStop, 1.0));
    r.run(1024);
    CHECK_FALSE(r.e->transport().playing());
    CHECK(r.e->xyFx().engaged());
    CHECK(r.peak(1024) > 0.01f); // the sweep sounds on, for the next cue

    REQUIRE(r.b->transport(engine::TransportCmd::HardStop)); // the second STOP
    r.run(1024);
    CHECK_FALSE(r.e->xyFx().engaged());
    CHECK(r.run(1024) == 0.0f);
}

TEST_CASE("xyfx: GATE PLAY's release cuts an effect that is not held: a release ringing out, a knob's moment",
          "[xyfx][stop-tails][gate-play]")
{
    const bool knob = GENERATE(false, true);
    CAPTURE(knob);
    Rig r;
    REQUIRE(r.b->transport(engine::TransportCmd::Play));
    r.set(XyField::Effect, static_cast<float>(engine::fxbank::xyIndexOf("NOISE SWEEP")));
    r.set(XyField::Release, 2000.0f); // HOLD off
    if (knob)
        r.set(XyField::Y, 0.8f); // no touch: it sounds for kNudgeSeconds
    else
    {
        r.set(XyField::Strip, 1.0f);
        r.strip(80, true);
        r.run(1024);
        r.strip(80, false); // let go: it rings out over RELEASE
    }
    CHECK(r.run(1024) > 0.01f);
    REQUIRE_FALSE(r.e->xyFx().held());
    REQUIRE(r.e->xyFx().running());

    REQUIRE(r.b->transport(engine::TransportCmd::HardStop, 1.0));
    r.run(1024);
    CHECK(r.run(1024) == 0.0f);
    CHECK_FALSE(r.e->xyFx().running());
}

TEST_CASE("xyfx: a touch plays the effect on the master; released it fades back to the dry master", "[xyfx]")
{
    Rig r;
    const float dry = r.peak();
    REQUIRE(dry > 0.05f);
    r.set(XyField::Effect, 0); // FILTER, X = cutoff, Y = Q (its Master default type: LPF)
    r.set(XyField::X, 0.05f);  // a low cutoff: the 441 Hz tone goes
    r.set(XyField::Y, 0.0f);
    r.run(44100); // the knob's moment (0.6 s) passes: dry again
    CHECK(r.peak() == Catch::Approx(dry).epsilon(0.03));
    r.set(XyField::Touch, 1);
    const float played = r.peak();
    CHECK(played < dry * 0.5f);
    CHECK(r.e->xyFx().inPeak() > played);                     // in: the master before it …
    CHECK(r.e->xyFx().outPeak() < r.e->xyFx().inPeak() * 0.5f); // … out: after it
    r.set(XyField::Touch, 0);
    CHECK(r.peak() == Catch::Approx(dry).epsilon(0.03)); // 10 ms fade, then the dry master
}

TEST_CASE("xyfx: pad coordinates and settings recall do not inherit a knob preview", "[xyfx]")
{
    Rig r;
    r.set(XyField::Effect, static_cast<float>(engine::fxbank::xyIndexOf("NOISE SWEEP")));
    // Settings replay posts the last coordinates followed by an explicit no-touch.
    r.set(XyField::X, 0.5f);
    r.set(XyField::Y, 0.5f);
    r.set(XyField::Touch, 0);
    r.run(64);
    CHECK_FALSE(r.e->xyFx().running());

    // The screen posts both axes before DOWN. A short tap must respect RELEASE immediately.
    r.set(XyField::Release, 10);
    r.set(XyField::X, 0.2f);
    r.set(XyField::Y, 0.7f);
    r.set(XyField::Touch, 1);
    r.run(1024);
    REQUIRE(r.e->xyFx().running());
    r.set(XyField::Touch, 0);
    r.run(64);
    CHECK_FALSE(r.e->xyFx().engaged());
    CHECK(r.e->xyFx().wetGain() < 1.0f);
    r.run(512);
    CHECK_FALSE(r.e->xyFx().running());
}

TEST_CASE("xyfx: HOLD keeps the last position after the release until HOLD goes off", "[xyfx]")
{
    Rig r;
    const float dry = r.peak();
    r.set(XyField::Effect, 0);
    r.set(XyField::Hold, 1);
    r.set(XyField::Touch, 1);
    r.set(XyField::X, 0.05f);
    r.set(XyField::Touch, 0);
    CHECK(r.peak(44100) < dry * 0.5f); // a second later: still filtered
    r.set(XyField::Hold, 0);
    CHECK(r.peak() == Catch::Approx(dry).epsilon(0.03));
}

TEST_CASE("xyfx: DRY / WET scales the effect's share", "[xyfx]")
{
    Rig r;
    const float dry = r.peak();
    r.set(XyField::Effect, 0);
    r.set(XyField::X, 0.0f);
    r.set(XyField::Touch, 1);
    const float full = r.peak();
    r.set(XyField::Mix, 50);
    const float half = r.peak();
    CHECK(full < dry * 0.3f);
    CHECK(half > full + 0.05f);
    CHECK(half < dry * 0.8f);
    r.set(XyField::Mix, 0);
    CHECK(r.peak() == Catch::Approx(dry).epsilon(0.03));
}

TEST_CASE("xyfx: a knob turn sounds for a moment; the touch strip in XY mode plays X and Y together", "[xyfx]")
{
    Rig r;
    const float dry = r.peak();
    r.set(XyField::Effect, 0);
    r.set(XyField::X, 0.05f); // no touch: a knob
    CHECK(r.peak(4410) < dry * 0.5f);
    r.run(44100);
    CHECK(r.peak() == Catch::Approx(dry).epsilon(0.03)); // 0.6 s later: released

    r.set(XyField::Strip, 1);
    r.strip(5, true); // position 5 / 127 on both axes: a low cutoff
    CHECK(r.peak() < dry * 0.5f);
    CHECK(r.e->xyFx().x() == Catch::Approx(5.0f / 127.0f));
    CHECK(r.e->xyFx().y() == Catch::Approx(5.0f / 127.0f));
    r.strip(5, false);
    CHECK(r.peak() == Catch::Approx(dry).epsilon(0.03));
}

TEST_CASE("xyfx: master and deck pads start PHASER at 0.50 Hz", "[xyfx][phaser]")
{
    using namespace engine::fxbank;
    constexpr int phaser = xyIndexOf("PHASER");
    static_assert(phaser >= 0);
    const auto rate = ::fx::freeGrid(::fx::Family::Phaser); // hundredths of a hertz
    Rig r;
    r.set(XyField::Effect, phaser);
    r.run(engine::kBlockFrames);
    const auto& master = r.e->xyFx();
    CHECK(master.knobX() == 3);
    CHECK(master.knobY() == 4);
    CHECK(::fx::stepIndex(master.knobDefault(phaser, 0), rate) == 50);
    r.set(XyField::XParam, 0); // a custom axis can still take over RATE
    r.run(engine::kBlockFrames);
    CHECK(master.knobX() == 0);

    XyFx deck;
    deck.build(::fx::EffectRegistry::builtin());
    CHECK(::fx::stepIndex(deck.knobDefault(phaser, 0), rate) == 50);

    const auto* slotRate = ::fx::paramByK(::fx::kPhaserParamSet, 0);
    REQUIRE(slotRate != nullptr);
    CHECK(::fx::stepIndex(::fx::defaultFor(*slotRate, ::fx::kSlotMaster), rate) == 200);
}

TEST_CASE("xyfx: every listed effect is a registered master type and runs without blowing up", "[xyfx]")
{
    for (int i = 0; i < engine::fxbank::kXyFxCount; ++i)
    {
        INFO(engine::fxbank::kXyFxEffects[i].id);
        Rig r;
        r.set(XyField::Effect, static_cast<float>(i));
        r.set(XyField::Touch, 1);
        r.set(XyField::X, 0.8f);
        r.set(XyField::Y, 0.3f);
        CHECK(r.peak(22050) < 4.0f); // run() requires every sample finite
        CHECK(r.e->xyFx().running());
        CHECK(r.e->xyFx().knobX() == engine::fxbank::kXyFxEffects[i].kx);
    }
}

TEST_CASE("xyfx: RELEASE lets the effect ring out after the release, then the dry master", "[xyfx]")
{
    Rig r;
    const float dry = r.peak();
    r.set(XyField::Effect, 0);
    r.set(XyField::Release, 1000.0f); // 1 s
    r.set(XyField::X, 0.05f);
    r.set(XyField::Touch, 1);
    r.run(22050);
    r.set(XyField::Touch, 0);
    CHECK(r.peak(4410) < dry * 0.7f); // 0.1–0.2 s after: still mostly filtered
    CHECK(r.e->xyFx().running());
    r.run(44100);
    CHECK(r.peak() == Catch::Approx(dry).epsilon(0.03)); // past the second: dry again
    CHECK_FALSE(r.e->xyFx().running());
}

TEST_CASE("xyfx: a marble rolls on the wet envelope even at partial mix", "[xyfx][marble]")
{
    Rig r;
    auto& xy = r.e->xyFx();
    r.set(XyField::Marble, 1);
    r.set(XyField::Release, 1000);
    r.set(XyField::Mix, 40);
    r.set(XyField::X, 0.1f);
    r.set(XyField::Y, 0.7f);
    r.set(XyField::Touch, 1);
    r.run(1024);
    r.set(XyField::Touch, 0);
    r.set(XyField::Throw, 1);
    r.run(22050);
    CHECK_FALSE(xy.engaged()); // no knob nudge or extra hold
    REQUIRE(xy.rolling());
    CHECK(xy.wetGain() == Catch::Approx(0.2f).margin(0.002f));
    CHECK(xy.x() == Catch::Approx(0.475f).margin(0.002f)); // integrated linear slowdown
    CHECK(xy.y() == 0.7f);
    CHECK(r.e->uiFeed().xyActive);
    CHECK(r.e->uiFeed().xyX == xy.x());
    SECTION("the last step and dry output arrive together")
    {
        r.run(22336);
        CHECK(xy.x() == Catch::Approx(0.6f).margin(0.002f));
    }
    SECTION("shortening RELEASE changes the remaining slope in place")
    {
        r.set(XyField::Release, 200);
        r.run(4608);
        CHECK(xy.x() == Catch::Approx(0.5f).margin(0.002f));
    }
    CHECK_FALSE(xy.rolling());
    CHECK_FALSE(xy.running());
    CHECK_FALSE(r.e->uiFeed().xyActive);
    const auto rest = xy.x();
    r.run(1024);
    CHECK(xy.x() == rest);
}

TEST_CASE("xyfx: gravity curves a drop and HOLD keeps the bounce height", "[xyfx][marble]")
{
    Rig r;
    auto& xy = r.e->xyFx();
    r.set(XyField::Marble, 1);
    r.set(XyField::Gravity, 1);
    r.set(XyField::Release, 500);
    r.set(XyField::Hold, 1);
    r.set(XyField::Mix, 40);
    r.set(XyField::X, 0.3f);
    r.set(XyField::Y, 0.375f);
    r.set(XyField::Touch, 1);
    r.run(1024);
    r.set(XyField::Touch, 0);
    r.set(XyField::Throw, 0);
    r.run(5504); // half the time to the first impact, a quarter of the drop
    REQUIRE(xy.rolling());
    CHECK(xy.y() == Catch::Approx(0.28125f).margin(0.002f));
    r.run(5504);
    CHECK(xy.y() < 0.005f);
    r.run(11008);
    CHECK(xy.y() == Catch::Approx(0.375f).margin(0.001f));
    CHECK(xy.x() == 0.3f);
    SECTION("HOLD off keeps the bounce inside the wet fade at a partial mix")
    {
        r.set(XyField::Hold, 0);
        r.run(11008);
        CHECK(xy.rolling());
        CHECK(xy.wetGain() == Catch::Approx(0.2f).margin(0.002f));
        r.run(11264);
        CHECK_FALSE(xy.rolling());
        CHECK_FALSE(xy.running());
        const float y = xy.y();
        r.run(256);
        CHECK(xy.y() == y);
    }
    SECTION("switch gravity live and catch the throw")
    {
        r.run(4096);
        r.set(XyField::Gravity, 0);
        const float y = xy.y();
        r.run(1024);
        const float first = xy.y();
        CHECK(first < y);
        r.run(1024);
        CHECK(xy.y() < first);
        CHECK(first - xy.y() < y - first);
        r.set(XyField::Gravity, 1);
        r.run(1024);
        CHECK(xy.y() < first + 2 * (first - y));
        r.set(XyField::Marble, 0);
        r.run(128);
        CHECK_FALSE(xy.rolling());
    }
}

TEST_CASE("xyfx: gravity reflects hard upward throws from the ceiling then the floor", "[xyfx][marble]")
{
    Rig r;
    auto& xy = r.e->xyFx();
    r.set(XyField::Marble, 1);
    r.set(XyField::Gravity, 1);
    r.set(XyField::Release, 2000);
    r.set(XyField::Y, 0.95f);
    r.set(XyField::Touch, 1);
    r.run(1024);
    r.set(XyField::Touch, 0);
    REQUIRE(r.b->control(ControlId::Xy, 4.0f, false, static_cast<int>(XyField::Throw), 1));
    r.run(512);
    CHECK(xy.y() > 0.98f);
    r.run(4096);
    CHECK(xy.y() < 0.8f);
    float low = 1.0f, rebound = 0.0f;
    for (int i = 0; i < 460; ++i)
    {
        r.run(engine::kBlockFrames);
        const float y = xy.y();
        REQUIRE(y >= 0.0f);
        REQUIRE(y <= 1.0f);
        low = std::min(low, y);
        if (low < 0.01f)
            rebound = std::max(rebound, y);
    }
    CHECK(low < 0.01f);
    CHECK(rebound > 0.5f);
    CHECK(rebound < 0.99f);
}

TEST_CASE("xyfx: a whole flick in one block attacks and releases without a knob preview", "[xyfx][marble]")
{
    Rig r;
    auto& xy = r.e->xyFx();
    r.set(XyField::Marble, 1);
    r.set(XyField::Release, 100);
    r.set(XyField::Touch, 1);
    r.set(XyField::X, 0.25f);
    r.set(XyField::Touch, 0);
    r.set(XyField::Throw, 2);
    r.run(64);
    REQUIRE(xy.rolling());
    CHECK(xy.x() > 0.25f);
    CHECK(xy.wetGain() > 0.0f);
    CHECK(xy.wetGain() < 1.0f);
    r.run(448);
    CHECK(xy.wetGain() > 0.95f);
    r.run(4608);
    CHECK_FALSE(xy.rolling());
    CHECK_FALSE(xy.running());
}

TEST_CASE("xyfx: the marble reflects at corners and hands control back", "[xyfx][marble]")
{
    Rig r;
    auto& xy = r.e->xyFx();
    r.set(XyField::Marble, 1);
    r.set(XyField::Release, 100);
    r.set(XyField::Hold, 1);
    r.set(XyField::X, 0.99f);
    r.set(XyField::Y, 0.01f);
    r.set(XyField::Touch, 1);
    r.run(1024);
    r.set(XyField::Touch, 0);
    r.set(XyField::Throw, 2);
    REQUIRE(r.b->control(ControlId::Xy, -2, false, static_cast<int>(XyField::Throw), 1));
    r.run(1024);
    REQUIRE(xy.rolling());
    CHECK(xy.x() < 0.99f);
    CHECK(xy.y() > 0.01f);
    r.run(4608);
    REQUIRE_FALSE(xy.rolling());
    const float settled = xy.x();
    r.run(11008);
    CHECK(xy.x() == settled);
    CHECK(xy.held());
    CHECK(xy.wetGain() == 1.0f);
    SECTION("lifting HOLD fades the effect after the throw settles")
    {
        r.set(XyField::Hold, 0);
        r.run(4608);
        CHECK_FALSE(xy.running());
    }
    SECTION("a new finger wins immediately")
    {
        r.set(XyField::X, 0.2f);
        r.set(XyField::Y, 0.3f);
        r.set(XyField::Touch, 1);
        r.run(512);
        CHECK(xy.x() == 0.2f);
        CHECK(xy.y() == 0.3f);
    }
    SECTION("switching off stops movement at the current point")
    {
        const float x = xy.x();
        r.set(XyField::Marble, 0);
        r.run(512);
        CHECK(xy.x() == x);
        CHECK(xy.engaged());
    }
    SECTION("the strip takes over")
    {
        r.set(XyField::Strip, 1);
        r.strip(100, true);
        r.run(512);
        CHECK(xy.x() == xy.y());
    }
    SECTION("hard stop")
    {
        xy.stop();
        r.run(1024);
        CHECK_FALSE(xy.running());
    }
    SECTION("bypass")
    {
        r.set(XyField::Tracks, 0);
        r.run(1024);
    }
    CHECK_FALSE(xy.rolling());
}

TEST_CASE("xyfx: FILTER TYPE HPF (an option) keeps the 441 Hz tone at a low cutoff", "[xyfx]")
{
    Rig r;
    const float dry = r.peak();
    r.set(XyField::Effect, 0);
    REQUIRE(r.b->control(ControlId::Xy, 1.0f, false, static_cast<int>(XyField::Option),
                         0 * engine::fxbank::XyFx::kOptions +
                             engine::fxbank::optionIndexOf(*::fx::EffectRegistry::builtin().find("filter"), "filter",
                                                           "type1"))); // HPF
    r.set(XyField::X, 0.05f);
    r.set(XyField::Touch, 1);
    CHECK(r.peak() > dry * 0.7f); // a high-pass far below the tone: it passes
    CHECK(r.e->xyFx().option(0, engine::fxbank::optionIndexOf(*::fx::EffectRegistry::builtin().find("filter"),
                                                              "filter", "type1")) == 1);
}

TEST_CASE("xyfx: FILTER / REVERB runs the filter, then the reverb, on two processors", "[xyfx]")
{
    using engine::fxbank::kXyFxEffects;
    const int fr = engine::fxbank::xyIndexOf("FILTER / REVERB");
    REQUIRE(kXyFxEffects[fr].second == "reverb");
    REQUIRE(kXyFxEffects[engine::fxbank::xyIndexOf("FILTER / DELAY")].second == "delayBus");
    REQUIRE(fr == engine::fxbank::xyIndexOf("LOOPER") + 1); // the pairs after LOOPER
    REQUIRE(engine::fxbank::xyIndexOf("FILTER / DELAY") == fr + 1);
    Rig r;
    const float dry = r.peak();
    r.set(XyField::Effect, static_cast<float>(fr));
    r.run(64);
    CHECK(r.e->xyFx().knobX() == 0);  // X: the filter's CUT OFF
    CHECK(r.e->xyFx().knobY() == 11); // Y: the reverb's MIX
    r.set(XyField::X, 0.05f);
    r.set(XyField::Y, 1.0f);
    r.set(XyField::Touch, 1);
    CHECK(r.peak(22050) < 4.0f);
    CHECK(r.e->xyFx().running());
    CHECK(r.e->xyFx().secondRunning());
    r.set(XyField::Effect, 0); // a single effect: the second processor idles
    r.run(4410);
    CHECK(r.e->xyFx().running());
    CHECK_FALSE(r.e->xyFx().secondRunning());
    r.set(XyField::Touch, 0);
    r.run(44100);
    CHECK(r.peak() == Catch::Approx(dry).epsilon(0.03));
}

TEST_CASE("xyfx: FILTER / DELAY's SYNC is the delay's own option", "[xyfx]")
{
    Rig r;
    const auto* delay = ::fx::EffectRegistry::builtin().find("delayBus");
    const int sync = engine::fxbank::optionIndexOf(*delay, "delayBus", "sync");
    REQUIRE(sync >= 0);
    const int which = engine::fxbank::XyFx::kOptions / 2 + sync; // the pair's second effect
    const int fd = engine::fxbank::xyIndexOf("FILTER / DELAY");
    REQUIRE(r.b->control(ControlId::Xy, 1.0f, false, static_cast<int>(XyField::Option),
                         fd * engine::fxbank::XyFx::kOptions + which));
    r.set(XyField::Effect, static_cast<float>(fd));
    r.set(XyField::Touch, 1);
    CHECK(r.peak(22050) < 4.0f);
    CHECK(r.e->xyFx().option(fd, which) == 1);
}

TEST_CASE("xyfx: an axis set to OFF moves nothing", "[xyfx]")
{
    Rig r;
    r.set(XyField::Effect, 0);
    r.set(XyField::XParam, static_cast<float>(engine::fxbank::kXyAxisOff));
    r.set(XyField::YParam, static_cast<float>(engine::fxbank::kXyAxisOff));
    r.run(64);
    CHECK(r.e->xyFx().knobX() == engine::fxbank::kXyAxisOff);
    r.set(XyField::X, 0.05f);
    r.set(XyField::Touch, 1);
    const float low = r.peak();
    r.set(XyField::X, 1.0f);
    const float high = r.peak();
    CHECK(low == Catch::Approx(high).epsilon(0.02)); // the cutoff stays where it was
}

TEST_CASE("xyfx: LOOPER's LENGTH steps and SPEED curve", "[xyfx][looper]")
{
    using namespace engine::fxbank;
    CHECK(looperStep(0.0f) == 0);
    CHECK(looperStep(0.99f) == kLooperSteps - 1);
    CHECK(kLooperLabels[looperStep(0.4f)] == "1/4");
    CHECK(looperSpeed(0.5f) == 1.0f);
    CHECK(looperSpeed(0.0f) == -2.0f);
    CHECK(looperSpeed(1.0f) == 2.0f);
    CHECK(looperSpeed(0.47f * 2.0f / 3.0f) == Catch::Approx(0.0f).margin(1e-5)); // a stop on the way to reverse
}

TEST_CASE("xyfx: LOOPER repeats the master from the nearest beat while played", "[xyfx][looper]")
{
    Rig r;
    const int looper = engine::fxbank::xyIndexOf("LOOPER");
    REQUIRE(engine::fxbank::kXyFxEffects[looper].looper);
    r.b->transport(engine::TransportCmd::Play);
    r.run(44100 + 64 * 30); // a little past a beat (120 BPM: a beat = 22050 frames)
    r.set(XyField::Effect, static_cast<float>(looper));
    r.set(XyField::X, 0.3f); // 1/8 = half a beat
    r.set(XyField::Y, 0.25f); // DIRECTION: forward (1×)
    r.set(XyField::Touch, 1);
    r.run(64);
    REQUIRE(r.e->xyFx().running());
    CHECK(r.e->xyFx().loopFrames() == 11025);
    // The anchor is on the beat grid: the block that started the loop ran [ppqStart, ppqEnd).
    const auto& c = r.e->context();
    const double perFrame = (c.ppqEnd - c.ppqStart) / engine::kBlockFrames;
    const auto blockStart = r.e->xyFx().frame() - engine::kBlockFrames;
    const double anchorPpq = c.ppqStart + static_cast<double>(r.e->xyFx().loopAnchor() - blockStart) * perFrame;
    CHECK(anchorPpq == Catch::Approx(std::round(anchorPpq)).margin(1e-3));
    CHECK(anchorPpq < c.ppqStart); // a little past the beat: the nearest is behind (its audio is in the ring)
    CHECK(r.peak(22050) < 4.0f);
    r.set(XyField::Touch, 0);
    r.run(4410);
    CHECK_FALSE(r.e->xyFx().running());
}

TEST_CASE("xyfx: LOOPER's loop is periodic: the output repeats every LENGTH", "[xyfx][looper]")
{
    Rig r; // stopped: the loop starts at the touch
    const int looper = engine::fxbank::xyIndexOf("LOOPER");
    r.set(XyField::Effect, static_cast<float>(looper));
    r.set(XyField::X, 0.3f); // 1/8 at 120 BPM: 11025 frames
    r.set(XyField::Y, 0.25f); // DIRECTION: forward
    r.set(XyField::Touch, 1);
    std::vector<float> out;
    for (int k = 0; k < 2 * 11025 / 64 + 400; ++k)
    {
        r.run(64);
        out.insert(out.end(), r.bufs[0].begin(), r.bufs[0].end());
    }
    REQUIRE(r.e->xyFx().loopFrames() == 11025);
    // After the first pass the output repeats with the loop's period (away from the wrap's crossfade).
    const std::size_t start = 11025 + 2000;
    double diff = 0.0, level = 0.0;
    for (std::size_t i = start; i < start + 4000; ++i)
    {
        diff = std::max(diff, static_cast<double>(std::fabs(out[i] - out[i + 11025])));
        level = std::max(level, static_cast<double>(std::fabs(out[i])));
    }
    CHECK(level > 0.05);
    CHECK(diff < 1e-3);
}

TEST_CASE("xyfx: REVERSE plays the LOOPER in reverse from where its head is", "[xyfx][looper]")
{
    Rig r;
    const int looper = engine::fxbank::xyIndexOf("LOOPER");
    r.set(XyField::Effect, static_cast<float>(looper));
    r.set(XyField::X, 0.4f); // 1/4: a beat, 22050 frames at 120 BPM
    r.set(XyField::Y, 0.25f); // DIRECTION: forward (1×)
    r.set(XyField::Touch, 1);
    r.run(64 * 40);
    const double forward = r.e->xyFx().loopHead();
    CHECK(forward > 0.0);
    REQUIRE(r.b->control(ControlId::Shift, 0.0f, true)); // SHIFT is the knobs' fine step again: no reverse
    r.run(64 * 4);
    CHECK_FALSE(r.e->xyFx().reversed());
    REQUIRE(r.b->control(ControlId::Shift, 0.0f, false));
    const double before = r.e->xyFx().loopHead();
    r.set(XyField::Reverse, 1);
    r.run(64 * 10);
    CHECK(r.e->xyFx().reversed());
    CHECK(r.e->xyFx().loopHead() < before); // backwards, no jump
    CHECK(r.e->xyFx().loopHead() == Catch::Approx(before - 64.0 * 9).margin(64.0 * 2));
    r.set(XyField::Reverse, 0);
    r.run(64 * 4);
    CHECK_FALSE(r.e->xyFx().reversed());
    CHECK(r.peak(4410) < 4.0f);
}

TEST_CASE("xyfx: LOOPER's Y is DIRECTION: the lower half loops forward, the upper half backwards, both at 1x",
          "[xyfx][looper]")
{
    using namespace engine::fxbank;
    CHECK_FALSE(looperReverse(0.49f));
    CHECK(looperReverse(0.5f));
    Rig r;
    const int looper = xyIndexOf("LOOPER");
    REQUIRE(kXyFxEffects[looper].ky == kLooperDirection);
    r.set(XyField::Effect, static_cast<float>(looper));
    r.set(XyField::X, 0.4f);
    r.set(XyField::Y, 0.1f); // forward, 1× (SPEED is on no axis)
    r.set(XyField::Touch, 1);
    r.run(64 * 20);
    const double a = r.e->xyFx().loopHead();
    r.run(64 * 10);
    CHECK(r.e->xyFx().loopHead() == Catch::Approx(a + 64.0 * 10).margin(1.0)); // exactly 1× forward
    r.set(XyField::Y, 0.9f); // backwards, still 1×
    r.run(64);
    const double b = r.e->xyFx().loopHead();
    r.run(64 * 10);
    CHECK(r.e->xyFx().loopHead() == Catch::Approx(b - 64.0 * 10).margin(1.0));
    // SPEED on Y (Y PARAM): the tape speed again.
    r.set(XyField::YParam, static_cast<float>(kLooperSpeed));
    r.set(XyField::Y, 1.0f); // 2×
    r.run(64);
    const double c = r.e->xyFx().loopHead();
    r.run(64 * 4);
    CHECK(r.e->xyFx().loopHead() == Catch::Approx(c + 64.0 * 8).margin(2.0));
}

TEST_CASE("xyfx: FILTER / DELAY's Y is the delay's TIME by default", "[xyfx]")
{
    using namespace engine::fxbank;
    CHECK(kXyFxEffects[xyIndexOf("FILTER / DELAY")].ky == base::kKnobs + 0);
    CHECK(kXyFxEffects[xyIndexOf("FILTER / REVERB")].ky == base::kKnobs + 5); // the reverb's MIX
}

// ---- XY FX's own transition effects (engine/fx/XyOwn.h) ----
namespace
{
int ownIndex(std::string_view label)
{
    const int i = engine::fxbank::xyIndexOf(label);
    REQUIRE(i >= 0);
    return i;
}
} // namespace

TEST_CASE("xyfx own: NOISE SWEEP adds noise at LEVEL (Y)", "[xyfx][own]")
{
    Rig r;
    const float dry = r.peak();
    r.set(XyField::Effect, static_cast<float>(ownIndex("NOISE SWEEP")));
    r.set(XyField::X, 0.6f);
    r.set(XyField::Y, 0.0f); // LEVEL 0: the master alone
    r.set(XyField::Touch, 1);
    CHECK(r.peak() == Catch::Approx(dry).epsilon(0.03));
    r.set(XyField::Y, 1.0f);
    CHECK(r.peak() > dry * 1.3f);
}

TEST_CASE("xyfx own: SYNTH SWEEP plays a synth over the master at LEVEL", "[xyfx][own]")
{
    Rig r;
    const float dry = r.peak();
    r.set(XyField::Effect, static_cast<float>(ownIndex("SYNTH SWEEP")));
    r.set(XyField::X, 0.5f);
    r.set(XyField::Y, 0.8f);
    r.set(XyField::Touch, 1);
    CHECK(r.peak() > dry * 1.3f); // LEVEL 70 % (its default) over the 441 Hz tone
}

namespace
{
// XyOwnFx alone at 48 kHz: SYNTH SWEEP's output over `frames` of silence, the left channel.
std::vector<float> synth(engine::fxbank::XyOwnFx& fx, engine::fxbank::XyOwnBlock b, int frames)
{
    std::vector<float> out;
    for (int k = 0; k < frames / engine::kBlockFrames; ++k)
    {
        float l[engine::kBlockFrames] {}, r[engine::kBlockFrames] {};
        fx.process(engine::fxbank::XyOwn::Synth, l, r, b);
        out.insert(out.end(), l, l + engine::kBlockFrames);
    }
    return out;
}
int risingCrossings(const std::vector<float>& x, std::size_t from)
{
    int n = 0;
    for (std::size_t i = from + 1; i < x.size(); ++i)
        n += x[i - 1] < 0.0f && x[i] >= 0.0f ? 1 : 0;
    return n;
}
} // namespace

TEST_CASE("xyfx own: SYNTH SWEEP's PITCH (X) sets the note; STEP SEMITONE snaps it; it glides", "[xyfx][own]")
{
    namespace fb = engine::fxbank;
    CHECK(fb::synthNote(0.0f) == Catch::Approx(33.0f)); // A1
    CHECK(fb::synthNote(1.0f) == Catch::Approx(93.0f)); // A6
    CHECK(fb::synthHz(69.0f) == Catch::Approx(440.0f));

    fb::XyOwnFx fx;
    fx.prepare(48000.0);
    fx.start(fb::XyOwn::Synth);
    fb::XyOwnBlock b;
    b.sampleRate = 48000.0;
    b.knob[0] = 0.5f;  // note 63: D#4, 311 Hz
    b.knob[1] = 0.0f;  // CUTOFF at the fundamental: close to a sine
    b.knob[2] = 1.0f;
    b.option[0] = 1;   // SAW: one oscillator
    const auto x = synth(fx, b, 48000);
    CHECK(fx.synthHzNow() == Catch::Approx(fb::synthHz(63.0f)).epsilon(0.001)); // the first block jumps there
    CHECK(risingCrossings(x, 24000) == Catch::Approx(311.1 / 2.0).margin(3)); // half a second: 155 cycles

    b.knob[0] = 7.4f / 60.0f; // note 40.4 …
    b.option[1] = 1;          // … STEP SEMITONE: E2 (40)
    (void)synth(fx, b, 64);
    CHECK(fx.synthHzNow() > fb::synthHz(40.0f) * 1.5f); // the first block after the move: still gliding down
    (void)synth(fx, b, 24000);
    CHECK(fx.synthHzNow() == Catch::Approx(fb::synthHz(40.0f)).epsilon(0.001));
}

TEST_CASE("xyfx own: a saw's block is the plain loop's, bit for bit, at every pitch and glide", "[xyfx][own]")
{
    constexpr int n = engine::kBlockFrames;
    const auto plain = [](double& t, const float* hz, float ratio, double invRate, float* out) {
        for (int i = 0; i < n; ++i)
        {
            const double dt = static_cast<double>(hz[i] * ratio) * invRate;
            float jump = 0.0f; // polyBLEP: the last step before the jump and the first behind it
            if (t < dt)
            {
                const double x = t / dt;
                jump = static_cast<float>(x + x - x * x - 1.0);
            }
            else if (t > 1.0 - dt)
            {
                const double x = (t - 1.0) / dt;
                jump = static_cast<float>(x * x + x + x + 1.0);
            }
            out[i] = static_cast<float>(2.0 * t - 1.0) - jump;
            t += dt;
            if (t >= 1.0)
                t -= 1.0;
        }
    };
    for (const double rate : {44100.0, 96000.0})
        for (const float from : {40.0f, 55.0f, 440.0f, 689.0625f, 1760.0f, 3000.0f, 9000.0f, 15000.0f})
            for (const float slide : {0.0f, 0.02f, -0.03f, 1.0f, -0.5f}) // … of the pitch in one block
            {
                double a = 0.0, b = 0.0;
                float hz[n], x[n], y[n];
                const float ratio = slide == 0.0f ? 1.0f : 1.0214f - 0.3f * slide * slide; // a detuned one
                bool same = true;
                for (int block = 0; block < 60; ++block)
                {
                    const float way = block % 2 ? -slide : slide, start = block % 2 ? from * (1.0f + slide) : from;
                    for (int i = 0; i < n; ++i)
                        hz[i] = start + from * way * static_cast<float>(i + 1) / static_cast<float>(n);
                    engine::fxbank::sawBlock(a, hz, ratio, 1.0 / rate, x);
                    plain(b, hz, ratio, 1.0 / rate, y);
                    same = same && std::equal(x, x + n, y) && a == b;
                }
                INFO(from << " Hz, slide " << slide << ", " << rate);
                CHECK(same);
            }
}

TEST_CASE("xyfx own: SYNTH SWEEP's one saw is the same on both sides until the room answers", "[xyfx][own]")
{
    namespace fb = engine::fxbank;
    for (const int wave : {1, 2}) // SAW, SQUARE
    {
        fb::XyOwnFx fx;
        fx.prepare(44100.0);
        fx.start(fb::XyOwn::Synth);
        fb::XyOwnBlock b;
        b.sampleRate = 44100.0;
        b.option[0] = wave;
        b.knob[0] = 0.5f;
        b.knob[1] = 0.6f;
        b.knob[2] = 1.0f;
        for (int k = 0; k < 3; ++k) // the room's shortest line is longer
        {
            float l[engine::kBlockFrames] {}, r[engine::kBlockFrames] {};
            fx.process(fb::XyOwn::Synth, l, r, b);
            INFO("wave " << wave << ", block " << k);
            CHECK(std::any_of(l, l + engine::kBlockFrames, [](float v) { return std::fabs(v) > 1e-3f; }));
            CHECK(std::equal(l, l + engine::kBlockFrames, r));
        }
    }
}

TEST_CASE("xyfx own: NOISE SWEEP and SYNTH SWEEP ring on in a little room", "[xyfx][own]")
{
    namespace fb = engine::fxbank;
    for (const auto kind : {fb::XyOwn::NoiseSweep, fb::XyOwn::Synth})
    {
        fb::XyOwnFx fx;
        fx.prepare(48000.0);
        fx.start(kind);
        fb::XyOwnBlock b;
        b.sampleRate = 48000.0;
        b.knob[0] = 0.5f;
        b.knob[1] = kind == fb::XyOwn::NoiseSweep ? 1.0f : 0.6f; // NOISE SWEEP's LEVEL is Y
        b.knob[2] = 1.0f;                                        // SYNTH SWEEP's LEVEL; NOISE's RESONANCE
        float l[engine::kBlockFrames] {}, r[engine::kBlockFrames] {};
        const auto blockEnergy = [&] {
            std::fill(l, l + engine::kBlockFrames, 0.0f);
            std::fill(r, r + engine::kBlockFrames, 0.0f);
            fx.process(kind, l, r, b);
            double e = 0.0;
            for (int n = 0; n < engine::kBlockFrames; ++n)
                e += static_cast<double>(l[n] * l[n]);
            return e;
        };
        double playing = 0.0;
        for (int k = 0; k < 1500; ++k) // 2 s; the second half measured
            playing += k >= 750 ? blockEnergy() : (blockEnergy(), 0.0);
        // The generator off (LEVEL 0): only the room's tail.
        (kind == fb::XyOwn::NoiseSweep ? b.knob[1] : b.knob[2]) = 0.0f;
        double tail = 0.0;
        for (int k = 0; k < 75; ++k) // its first 100 ms
            tail += blockEnergy();
        const double db = 10.0 * std::log10((tail / 75.0) / (playing / 750.0));
        CHECK(db > -26.0); // a little room: about 18 dB under the sound …
        CHECK(db < -12.0); // … not a wash
        double late = 0.0;
        for (int k = 0; k < 3000; ++k) // 4 s on: gone
            late = blockEnergy();
        CHECK(late < 1e-9 * playing);
        // A new play starts the room empty.
        fx.start(kind);
        CHECK(blockEnergy() == 0.0);
    }
}

TEST_CASE("xyfx own: SYNTH SWEEP's SUPERSAW is wide; CUTOFF (Y) brightens it", "[xyfx][own]")
{
    namespace fb = engine::fxbank;
    const auto render = [](float y, std::vector<float>& l, std::vector<float>& r) {
        fb::XyOwnFx fx;
        fx.prepare(48000.0);
        fx.start(fb::XyOwn::Synth);
        fb::XyOwnBlock b;
        b.sampleRate = 48000.0;
        b.knob[0] = 0.3f;
        b.knob[1] = y;
        b.knob[2] = 1.0f;
        b.option[0] = 0; // SUPERSAW
        for (int k = 0; k < 375; ++k)
        {
            float bl[engine::kBlockFrames] {}, br[engine::kBlockFrames] {};
            fx.process(fb::XyOwn::Synth, bl, br, b);
            l.insert(l.end(), bl, bl + engine::kBlockFrames);
            r.insert(r.end(), br, br + engine::kBlockFrames);
        }
    };
    const auto diffEnergy = [](const std::vector<float>& v) { // the high end: the first difference's energy
        double e = 0.0;
        for (std::size_t i = 1; i < v.size(); ++i)
            e += static_cast<double>((v[i] - v[i - 1]) * (v[i] - v[i - 1]));
        return e;
    };
    std::vector<float> darkL, darkR, brightL, brightR;
    render(0.1f, darkL, darkR);
    render(0.9f, brightL, brightR);
    double side = 0.0, mid = 0.0;
    for (std::size_t i = 0; i < brightL.size(); ++i)
    {
        side += std::fabs(static_cast<double>(brightL[i] - brightR[i]));
        mid += std::fabs(static_cast<double>(brightL[i] + brightR[i]));
    }
    CHECK(side > 0.2 * mid);                              // the detuned saws spread left and right
    CHECK(diffEnergy(brightL) > 4.0 * diffEnergy(darkL)); // Y up: brighter
    for (const float v : brightL)
        REQUIRE(std::isfinite(v));
    CHECK(*std::max_element(brightL.begin(), brightL.end()) < 1.0f);
}

TEST_CASE("xyfx own: GATE cuts the master in time (DEPTH 100 %)", "[xyfx][own]")
{
    Rig r;
    const float dry = r.peak();
    r.set(XyField::Effect, static_cast<float>(ownIndex("GATE")));
    r.set(XyField::X, 0.0f); // 1/4: half a beat open, half closed
    r.set(XyField::Y, 1.0f);
    r.set(XyField::Touch, 1);
    r.run(2048);
    int quiet = 0, loud = 0;
    for (int k = 0; k < 400; ++k)
    {
        const float p = r.run(64);
        quiet += p < dry * 0.05f ? 1 : 0;
        loud += p > dry * 0.9f ? 1 : 0;
    }
    CHECK(quiet > 100);
    CHECK(loud > 100);
}

TEST_CASE("xyfx own: TAPE STOP comes to silence after its TIME", "[xyfx][own]")
{
    Rig r;
    r.peak();
    r.set(XyField::Effect, static_cast<float>(ownIndex("TAPE STOP")));
    r.set(XyField::X, 0.0f); // 0.1 s
    r.set(XyField::Touch, 1);
    r.run(64);
    CHECK(r.run(1024) > 0.01f); // still turning
    r.run(8820);
    CHECK(r.run(4410) < 1e-5f);
}

TEST_CASE("xyfx own: BEAT REPEAT's DECAY fades the repeats", "[xyfx][own]")
{
    Rig r;
    r.peak();
    r.set(XyField::Effect, static_cast<float>(ownIndex("BEAT REPEAT")));
    r.set(XyField::X, 0.5f); // 1/16: 5512 frames at 120 BPM
    r.set(XyField::Y, 1.0f); // each repeat half the one before
    r.set(XyField::Touch, 1);
    r.run(5512 * 14);
    CHECK(r.run(4410) < 1e-3f);
}

TEST_CASE("xyfx own: ECHO OUT cuts the master after one echo, the echoes fade", "[xyfx][own]")
{
    Rig r;
    const float dry = r.peak();
    r.set(XyField::Effect, static_cast<float>(ownIndex("ECHO OUT")));
    r.set(XyField::X, 0.0f); // 1/8 beat
    r.set(XyField::Y, 0.0f); // the lowest feedback
    r.set(XyField::Touch, 1);
    CHECK(r.run(1024) > dry * 0.5f); // the echo's worth of the master
    r.run(44100);
    CHECK(r.run(4410) < dry * 0.01f); // only fading echoes, then nothing
}

TEST_CASE("xyfx own: SPIRAL (feedback past 1) and PING-PONG stay bounded", "[xyfx][own]")
{
    for (const auto* label : {"SPIRAL", "PING-PONG"})
    {
        INFO(label);
        Rig r;
        r.set(XyField::Effect, static_cast<float>(ownIndex(label)));
        r.set(XyField::X, 0.2f);
        r.set(XyField::Y, 1.0f);
        r.set(XyField::Touch, 1);
        const float p = r.run(44100 * 5);
        CHECK(p > 0.1f);
        CHECK(p < 4.0f);
    }
}

// ---- the safety limiter (XyField::Limiter, xy.limiter, dsp/kernels/xy_limiter_kernels.h) ----
namespace
{
// XyFx alone, by default at 48 kHz: FILTER wide open (X = cutoff top, Y = Q bottom), the pad held, full wet.
struct XyDirect
{
    engine::fxbank::XyFx xy;
    ::fx::ProcessContext ctx {};
    double phase = 0.0;
    double step;

    explicit XyDirect(double rate = 48000.0, double hz = 100.0)
        : step(2.0 * 3.141592653589793 * hz / rate)
    {
        xy.build(::fx::EffectRegistry::builtin());
        xy.prepare(rate, engine::kBlockFrames);
        ctx.sampleRate = rate;
        ctx.bpm = 120.0;
        ctx.transportRunning = false;
        ctx.triggerMask = 0;
        ctx.triggerOffset.fill(-1);
        ctx.midiTrackMask = 0;
        xy.setContext(&ctx);
        xy.onField(XyField::Effect, 0);
        xy.onField(XyField::Touch, 1); // X and Y move under a finger, without a knob's extra play time
        xy.onField(XyField::X, 1.0f);
        xy.onField(XyField::Y, 0.0f);
    }
    // One block of a sine tone at `peak` through (in place); the output peak. The block is kept in
    // lastL/lastR for exact comparisons.
    float block(float peak, float rightGain = 1.0f)
    {
        float l[engine::kBlockFrames], r[engine::kBlockFrames];
        for (int n = 0; n < engine::kBlockFrames; ++n)
        {
            phase += step;
            l[n] = peak * static_cast<float>(std::sin(phase));
            r[n] = rightGain * l[n];
        }
        base::rt::ScopedRealtimeThread rt;
        xy.process(l, r);
        float p = 0.0f;
        for (int n = 0; n < engine::kBlockFrames; ++n)
        {
            REQUIRE(std::isfinite(l[n]));
            REQUIRE(std::isfinite(r[n]));
            lastL[n] = l[n];
            lastR[n] = r[n];
            p = std::max({p, std::fabs(l[n]), std::fabs(r[n])});
        }
        return p;
    }
    float settled(float peak, int blocks = 24) // past the engage fade and the shell's input fade
    {
        for (int k = 0; k < blocks; ++k)
            block(peak);
        return block(peak);
    }
    float lastL[engine::kBlockFrames] {}, lastR[engine::kBlockFrames] {};
};
} // namespace

TEST_CASE("xyfx: resonance has headroom before the limiter on both slopes", "[xyfx][filter]")
{
    for (double rate : {44100.0, 48000.0})
        for (int type : {0, 1, 2})
            for (int slope : {0, 1})
            {
                CAPTURE(rate, type, slope);
                XyDirect d(rate, 1000.0);
                d.xy.onField(XyField::Option, static_cast<float>(type), 0);
                d.xy.onField(XyField::Option, static_cast<float>(slope), 1);
                d.xy.onField(XyField::X, static_cast<float>(std::log(50.0) / std::log(1000.0)));
                d.xy.onField(XyField::Y, 1.0f);
                d.xy.onField(XyField::Limiter, 0);
                const float peak = d.settled(0.7f, 64);
                // At cutoff the untrimmed response is Q. Check the voiced
                // resonance and level compensation independently of LIMIT.
                const double expected = type == 2 ? 0.70 : (slope == 0 ? 0.72003 : 0.67953);
                CHECK(peak == Catch::Approx(expected).margin(0.002));
                d.xy.onField(XyField::Limiter, 1);
                d.settled(0.7f);
                CHECK(d.xy.limiterGain() == 1.0f);
            }
}

TEST_CASE("xyfx: both open ends return to unity even at maximum resonance", "[xyfx][filter]")
{
    for (int type : {0, 1})
        for (int slope : {0, 1})
        {
            CAPTURE(type, slope);
            XyDirect d(48000.0, type == 0 ? 12000.0 : 100.0);
            d.xy.onField(XyField::Option, static_cast<float>(type), 0);
            d.xy.onField(XyField::Option, static_cast<float>(slope), 1);
            d.xy.onField(XyField::X, type == 0 ? 1.0f : 0.0f);
            d.xy.onField(XyField::Y, 1.0f);
            d.xy.onField(XyField::Limiter, 0);
            d.settled(0.7f, 160);
            float peak = 0;
            for (int i = 0; i < 8; ++i)
                peak = std::max(peak, d.block(0.7f));
            // The final 10 Hz DC blocker stays in circuit.
            CHECK(peak == Catch::Approx(type == 0 ? 0.7 : 0.6965).margin(0.001));
        }
}

TEST_CASE("xyfx: live type and slope changes follow the filter response on both sides of cutoff", "[xyfx][filter]")
{
    constexpr double pi = 3.141592653589793, rate = 48000.0;
    XyDirect d(rate, 1000.0);
    d.xy.onField(XyField::Y, 5.0f / 98.0f); // neutral Q, no level compensation
    d.xy.onField(XyField::Limiter, 0);
    for (int type : {0, 1, 2})
        for (int slope : {0, 1})
        {
            d.xy.onField(XyField::Option, static_cast<float>(type), 0);
            d.xy.onField(XyField::Option, static_cast<float>(slope), 1);
            for (double hz : {250.0, 4000.0})
            {
                CAPTURE(type, slope, hz);
                d.xy.onField(XyField::X, static_cast<float>(std::log(hz / 20.0) / std::log(1000.0)));
                const double w = std::tan(pi * 1000.0 / rate) / std::tan(pi * hz / rate);
                const double band = w / (slope ? std::sqrt(0.7) : 0.7);
                const double numerator = type == 0 ? 1.0 : (type == 1 ? w * w : band);
                const double magnitude = numerator / std::hypot(1.0 - w * w, band);
                const double expected = 0.5 * (slope ? magnitude * magnitude : magnitude);
                CHECK(d.settled(0.5f, 48) == Catch::Approx(expected).margin(0.002));
            }
        }
}

TEST_CASE("xyfx: jumping across the pad leaves the low-pass passband continuous", "[xyfx][filter]")
{
    XyDirect d;
    d.xy.onField(XyField::Y, 5.0f / 98.0f);
    for (int b = 0; b < 64; ++b)
        d.block(0.6f, 0.0f);
    float previous = d.lastL[engine::kBlockFrames - 1];
    float worst = 0.0f;
    double energy = 0.0;
    for (int block = 0; block < 96; ++block)
    {
        // Both endpoints pass 100 Hz. No gated dip or sudden phase step.
        if (block % 24 == 0)
            d.xy.onField(XyField::X, block % 48 == 0 ? 0.54f : 0.95f);
        d.block(0.6f, 0.0f);
        for (float sample : d.lastL)
        {
            energy += static_cast<double>(sample) * static_cast<double>(sample);
            worst = std::max(worst, std::abs(sample - previous));
            previous = sample;
        }
        if (block % 8 == 7)
        {
            CHECK(std::sqrt(energy / (8 * engine::kBlockFrames)) > 0.36);
            energy = 0;
        }
    }
    CHECK(worst < 0.012f);
    for (float sample : d.lastR)
        CHECK(std::abs(sample) < 0.001f);
}

TEST_CASE("xyfx limiter: a hot wet signal is capped at the ceiling; off, it passes", "[xyfx][limiter]")
{
    namespace xl = dsp::xy_limiter;
    XyDirect d;
    REQUIRE(d.xy.limiter()); // on by default
    d.xy.onField(XyField::Limiter, 0);
    const float hot = d.settled(2.0f);
    CHECK(hot > 1.7f); // the wide-open filter passes the tone hot; nothing holds it now
    d.xy.onField(XyField::Limiter, 1);
    REQUIRE(d.xy.limiter());
    CHECK(d.settled(2.0f) <= xl::kCeiling);
    CHECK(d.xy.limiterGain() < 1.0f);
}

TEST_CASE("xyfx limiter: under the ceiling it is bit-transparent", "[xyfx][limiter]")
{
    XyDirect on, off;
    off.xy.onField(XyField::Limiter, 0);
    for (int k = 0; k < 24; ++k)
    {
        on.block(0.5f);
        off.block(0.5f);
        for (int n = 0; n < engine::kBlockFrames; ++n) // sample for sample, not just the peaks
        {
            CHECK(on.lastL[n] == off.lastL[n]);
            CHECK(on.lastR[n] == off.lastR[n]);
        }
    }
    CHECK(on.xy.limiterGain() == 1.0f);
}

TEST_CASE("xyfx limiter: the gain is released at once when it goes off, and eases back when the peak passes",
          "[xyfx][limiter]")
{
    XyDirect d;
    d.settled(2.0f);
    REQUIRE(d.xy.limiterGain() < 1.0f);
    d.xy.onField(XyField::Limiter, 0);
    CHECK(d.xy.limiterGain() == 1.0f);
    CHECK(d.settled(2.0f, 2) > 1.7f); // untouched from the next block on
    d.xy.onField(XyField::Limiter, 1);
    d.settled(2.0f);
    const float reduced = d.xy.limiterGain();
    REQUIRE(reduced < 1.0f);
    d.settled(0.1f, 16);
    CHECK(d.xy.limiterGain() > reduced);
    CHECK(d.xy.limiterGain() < 1.0f);
    d.settled(0.1f, 800); // quiet again: the 50 ms release lands exactly back on unity
    CHECK(d.xy.limiterGain() == 1.0f);
}

TEST_CASE("xyfx limiter: the first hot block uses one stereo gain and a fresh play starts at unity", "[xyfx][limiter]")
{
    XyDirect limited, reference;
    reference.xy.onField(XyField::Limiter, 0);
    limited.settled(0.1f);
    reference.settled(0.1f);
    const float peak = reference.block(3.0f, 0.25f);
    REQUIRE(peak > 1.0f);
    limited.block(3.0f, 0.25f);
    const float gain = dsp::xy_limiter::targetFor(peak);
    for (int i = 0; i < engine::kBlockFrames; ++i)
    {
        CHECK(std::abs(limited.lastL[i] - gain * reference.lastL[i]) < 1.0e-6f);
        CHECK(std::abs(limited.lastR[i] - gain * reference.lastR[i]) < 1.0e-6f);
    }

    limited.xy.onField(XyField::Touch, 0);
    limited.settled(3.0f, 64);
    REQUIRE_FALSE(limited.xy.running());
    REQUIRE(limited.xy.limiterGain() < 1.0f);
    limited.xy.onField(XyField::Touch, 1);
    limited.block(0.1f);
    CHECK(limited.xy.limiterGain() == 1.0f);
}

TEST_CASE("xyfx limiter kernels: the ceiling is the LIMITER's −0.3 dB, scalar and vector agree bit for bit",
          "[xyfx][limiter]")
{
    namespace xl = dsp::xy_limiter;
    CHECK(xl::kCeiling == static_cast<float>(std::pow(10.0, -0.3 / 20.0)));
    CHECK(xl::targetFor(0.5f) == 1.0f);
    CHECK(xl::targetFor(xl::kCeiling) == 1.0f);
    CHECK(xl::targetFor(2.0f) == xl::kCeiling / 2.0f);
    constexpr float kG0[] = {1.0f, 0.5f, 0.11f}, kStep[] = {-0.01f, 0.0f, 0.002f};
    for (const int n : {0, 1, 3, 4, 5, 63, 64, 65, 128})
    {
        INFO(n);
        std::vector<float> l(static_cast<std::size_t>(n)), r(static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) // [-2, 2), plus the ceiling's own edges
        {
            const auto u = static_cast<std::uint32_t>(i * 2654435761u);
            l[static_cast<std::size_t>(i)] = static_cast<float>(u >> 8) / 8388608.0f - 2.0f;
            r[static_cast<std::size_t>(i)] = -l[static_cast<std::size_t>(i)];
        }
        if (n > 2)
        {
            l[0] = xl::kCeiling;
            l[1] = -xl::kCeiling;
            r[0] = xl::kCeiling * 1.000001f;
            r[1] = -xl::kCeiling * 1.000001f;
        }
        for (const float g0 : kG0)
            for (const float step : kStep)
            {
                auto a = l, b = r, c = l, e = r;
                xl::scalar::applyRamp(a.data(), b.data(), n, g0, step);
                xl::vec::applyRamp(c.data(), e.data(), n, g0, step);
                CHECK(a == c); // element-wise ==: bit for bit (and UBSan-clean at n = 0)
                CHECK(b == e);
                for (int i = 0; i < n; ++i)
                {
                    CHECK(std::fabs(c[static_cast<std::size_t>(i)]) <= xl::kCeiling);
                    CHECK(std::fabs(e[static_cast<std::size_t>(i)]) <= xl::kCeiling);
                }
            }
    }
}

TEST_CASE("xyfx: track choices crossfade on HOLD and follow the current XFADER groups without engaging it",
          "[xyfx][routing]")
{
    Rig r;
    const float dry = r.peak();
    REQUIRE(dry > 0.05f);
    r.set(XyField::Tracks, 1);
    r.set(XyField::Hold, 1);
    r.set(XyField::Touch, 1);
    r.set(XyField::X, 0.05f);
    r.set(XyField::Y, 0);
    r.set(XyField::Touch, 0);
    REQUIRE(r.peak() < dry * 0.5f);
    r.set(XyField::Tracks, 2);
    r.run(64);
    CHECK(r.e->xyFx().wetGain() > 0.0f);
    CHECK(r.e->xyFx().wetGain() < 1.0f);
    CHECK(r.e->xyFx().routedTracks() == 1);
    CHECK(r.peak() == Catch::Approx(dry).epsilon(0.03));
    CHECK(r.e->xyFx().routedTracks() == 2);
    CHECK(r.e->xyFx().engaged());
    r.e->xfader().setGroups(0, 0, 1);
    r.set(XyField::Tracks, base::xy::kGroupB);
    CHECK(r.peak() < dry * 0.5f);
    r.e->xfader().setGroups(0, 0, 2);
    CHECK(r.peak() == Catch::Approx(dry).epsilon(0.03));
    r.set(XyField::Tracks, base::xy::kGroupA);
    CHECK(r.peak() < dry * 0.5f);
    CHECK_FALSE(r.e->xfader().engaged());
    r.set(XyField::Tracks, 0);
    CHECK(r.peak() == Catch::Approx(dry).epsilon(0.03));
    CHECK_FALSE(r.e->xyFx().running());
    r.set(XyField::Effect, static_cast<float>(ownIndex("NOISE SWEEP")));
    r.set(XyField::Y, 1);
    CHECK(r.peak() == Catch::Approx(dry).epsilon(0.03)); // BYPASS also silences generators
}

TEST_CASE("xyfx: an output assignment filters just the selected track's copy", "[xyfx][routing]")
{
    const int output = GENERATE(2, 7, 8);
    Rig r({engine::bit(engine::OutPort::Main) | engine::bit(engine::OutPort::Out34)});
    r.externalPair();
    const float dry = r.peak();
    REQUIRE(dry > 0.05f);
    r.set(XyField::Output, static_cast<float>(output));
    r.run(1024);
    r.set(XyField::Tracks, 1 << (1 - Rig::external));
    r.set(XyField::Touch, 1);
    r.set(XyField::X, 0.05f);
    r.set(XyField::Y, 0);
    CHECK(r.peak(1024, 2) == Catch::Approx(dry).epsilon(0.03));
    r.set(XyField::Tracks, 1 << Rig::external);
    CHECK(r.peak(1024, 2) == Catch::Approx(output == 8 ? dry : 0.0f).margin(dry * 0.2f));
    CHECK(r.peak(1024, 3) == Catch::Approx(output == 7 ? dry : 0.0f).margin(dry * 0.2f));
    CHECK(r.peak() == Catch::Approx(dry).epsilon(0.03));
}

TEST_CASE("xyfx: one submix of selected strips reaches Master FX alongside dry strips", "[xyfx][mixer]")
{
    struct Insert final : engine::mix::BusInsert
    {
        int calls = 0;
        float in = 0;
        void process(float* left, float* right) noexcept override
        {
            ++calls;
            in = left[0];
            for (int n = 0; n < engine::kBlockFrames; ++n)
            {
                left[n] *= 0.5f;
                right[n] *= 0.5f;
            }
        }
    } xy, master;
    auto mixer = std::make_unique<engine::mix::Mixer>();
    auto b = std::make_unique<engine::BlockBuffers>();
    engine::mix::Hooks hooks;
    hooks.xyFx = &xy;
    hooks.masterFx = &master;
    constexpr auto last = base::kPlaybackTracks - 1;
    b->activeTracks = (1u << last) | 3u;
    const auto fill = [](engine::StereoBlock& block, float v) {
        std::fill_n(block.l, engine::kBlockFrames, v);
        std::fill_n(block.r, engine::kBlockFrames, -v);
    };
    fill(b->track[0], 0.125f);
    fill(b->track[1], 0.25f);
    fill(b->track[last], 0.375f);
    engine::StereoBlock monitor {};
    fill(monitor, 0.125f);
    mixer->setMonitorInput(monitor.l, monitor.r);
    mixer->setXyTracks((1u << last) | 1u);
    mixer->process(*b, hooks);
    CHECK(xy.calls == 1);
    CHECK(master.calls == 1);
    CHECK(xy.in == 0.5f);
    CHECK(master.in == 0.5f);
    CHECK(b->master.l[0] == 0.375f);
    CHECK(b->master.r[0] == -0.375f);
    CHECK(b->track[last].l[0] == 0.375f); // post-fader output feed stays dry
    b->activeTracks = 0;
    mixer->process(*b, hooks);
    CHECK(xy.calls == 2); // tails keep running on silence
    CHECK(xy.in == 0.0f);
}

TEST_CASE("xyfx: no hard edges at the first repeat, echo capture or end of a tape stop", "[xyfx][own]")
{
    using namespace engine::fxbank;
    const auto label = GENERATE("LOOPER", "BEAT REPEAT", "TAPE STOP", "ECHO OUT", "SPIRAL", "PING-PONG");
    INFO(label);
    const bool sweep = GENERATE(false, true);
    CAPTURE(sweep);
    auto xy = std::make_unique<XyFx>();
    xy->build(fx::EffectRegistry::builtin());
    REQUIRE(xy->prepare(base::kEngineRate, engine::kBlockFrames));
    fx::ProcessContext ctx {};
    xy->setContext(&ctx);
    xy->onField(XyField::Effect, static_cast<float>(xyIndexOf(label)));
    xy->onField(XyField::Touch, 1);
    xy->onField(XyField::X, 0);
    xy->onField(XyField::Y, 0.45f);
    float previous = 0.4f, worst = 0.0f;
    for (int block = 0; block < 750; ++block)
    {
        if (sweep && block % 17 == 0)
        {
            xy->onField(XyField::X, static_cast<float>(block % 113) / 112.0f);
            xy->onField(XyField::Y, static_cast<float>(block % 31) / 30.0f);
        }
        engine::StereoBlock audio {};
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            const int n = block * engine::kBlockFrames + i;
            audio.l[i] = audio.r[i] = 0.4f * std::cos(6.2831853f * 121.0f * static_cast<float>(n) / 44100.0f);
        }
        xy->process(audio.l, audio.r);
        for (const float sample : audio.l)
        {
            worst = std::max(worst, std::fabs(sample - previous));
            previous = sample;
        }
    }
    CHECK(worst < (sweep ? 0.10f : 0.04f));
}

TEST_CASE("xyfx: holding beyond the history length preserves the loop and reassignment drops it", "[xyfx][looper]")
{
    using namespace engine::fxbank;
    auto xy = std::make_unique<XyFx>();
    xy->build(fx::EffectRegistry::builtin());
    REQUIRE(xy->prepare(base::kEngineRate, engine::kBlockFrames));
    fx::ProcessContext ctx {};
    xy->setContext(&ctx);
    xy->onField(XyField::Effect, static_cast<float>(xyIndexOf("LOOPER")));
    xy->onField(XyField::Touch, 1);
    xy->onField(XyField::X, 0);
    xy->onField(XyField::Y, 0);
    const auto play = [&](int blocks, float v) {
        engine::StereoBlock audio {};
        for (int i = 0; i < blocks; ++i)
        {
            xy->routeOutput(1, 0);
            std::fill_n(audio.l, engine::kBlockFrames, v);
            std::fill_n(audio.r, engine::kBlockFrames, -v);
            xy->process(audio.l, audio.r);
        }
        return audio.l[0];
    };
    REQUIRE(play(60, 0.25f) == 0.25f);
    CHECK(play(7100, 0.0f) == 0.25f);
    xy->onField(XyField::Tracks, 4);
    CHECK(play(70, 0.0f) == 0.0f);
    CHECK(xy->routedTracks() == 4);
}

TEST_CASE("xyfx: switching a held reverb to a quiet track leaves no previous tail", "[xyfx][routing]")
{
    using namespace engine::fxbank;
    auto xy = std::make_unique<XyFx>();
    xy->build(fx::EffectRegistry::builtin());
    REQUIRE(xy->prepare(base::kEngineRate, engine::kBlockFrames));
    fx::ProcessContext ctx {};
    xy->setContext(&ctx);
    xy->onField(XyField::Effect, static_cast<float>(xyIndexOf("REVERB")));
    xy->onField(XyField::Tracks, 1);
    xy->onField(XyField::Hold, 1);
    xy->onField(XyField::Touch, 1);
    float tail = 0;
    for (int b = 0; b < 350; ++b)
    {
        if (b == 300)
        {
            xy->onField(XyField::Touch, 0);
            xy->onField(XyField::Tracks, 2);
        }
        xy->routeOutput(1, 0);
        engine::StereoBlock audio {};
        const bool quiet = xy->routedTracks() == 2;
        if (! quiet)
            for (int i = 0; i < engine::kBlockFrames; ++i)
                audio.l[i] = audio.r[i] = 0.4f * std::cos(0.037f * static_cast<float>(b * engine::kBlockFrames + i));
        xy->process(audio.l, audio.r);
        if (quiet)
            for (const float sample : audio.l)
                tail = std::max(tail, std::fabs(sample));
    }
    CHECK(xy->routedTracks() == 2);
    CHECK(xy->running());
    CHECK(tail < 1.0e-6f);
}

TEST_CASE("xyfx: retouching during release joins the new play to the wet tail", "[xyfx][own]")
{
    using namespace engine::fxbank;
    const std::string_view label = GENERATE("LOOPER", "BEAT REPEAT", "TAPE STOP", "ECHO OUT", "SPIRAL", "PING-PONG");
    CAPTURE(label);
    auto xy = std::make_unique<XyFx>();
    xy->build(fx::EffectRegistry::builtin());
    REQUIRE(xy->prepare(base::kEngineRate, engine::kBlockFrames));
    fx::ProcessContext ctx {};
    xy->setContext(&ctx);
    xy->onField(XyField::Effect, static_cast<float>(ownIndex(label)));
    xy->onField(XyField::Touch, 1);
    const float x = label == "TAPE STOP" ? 0.99f : (label == "BEAT REPEAT" ? 0.9f : 0.0f);
    xy->onField(XyField::X, x);
    xy->onField(XyField::Y, 0.45f);
    xy->onField(XyField::Mix, 53);
    xy->onField(XyField::Release, 650);
    float last = 0, worst = 0, meterError = 0;
    for (int block = 0; block < 512; ++block)
    {
        const bool retouch = block > 0 && block % 85 == 0;
        if (retouch || block % 85 == 65)
            xy->onField(XyField::Touch, retouch ? 1 : 0);
        engine::StereoBlock audio {};
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            const float t = 6.2831853f * static_cast<float>(block * engine::kBlockFrames + i) / 44100.0f;
            audio.l[i] = 0.4f * std::cos(121.0f * t);
            audio.r[i] = 0.3f * std::sin(371.0f * t);
        }
        xy->process(audio.l, audio.r);
        if (retouch)
            worst = std::max(worst, std::fabs(audio.l[0] - last));
        last = audio.l[engine::kBlockFrames - 1];
        float peak = 0;
        for (int i = 0; i < engine::kBlockFrames; ++i)
            peak = std::max({peak, std::fabs(audio.l[i]), std::fabs(audio.r[i])});
        meterError = std::max(meterError, std::fabs(xy->outPeak() - peak));
    }
    CHECK(worst < 0.02f);
    CHECK(meterError < 1.0e-6f);
}

TEST_CASE("xyfx: fractional playback follows a 10 kHz tone across the ring boundary", "[xyfx][own]")
{
    using namespace engine::fxbank;
    const bool tape = GENERATE(false, true);
    CAPTURE(tape);
    auto xy = std::make_unique<XyFx>();
    xy->build(fx::EffectRegistry::builtin());
    REQUIRE(xy->prepare(base::kEngineRate, engine::kBlockFrames));
    fx::ProcessContext ctx {};
    xy->setContext(&ctx);
    const int blocks = static_cast<int>(kLooperSeconds * base::kEngineRate) / engine::kBlockFrames;
    for (int i = 0; i < blocks - 16; ++i)
        xy->skipOutputBlock();
    xy->onField(XyField::Effect, static_cast<float>(ownIndex(tape ? "TAPE STOP" : "LOOPER")));
    xy->onField(XyField::Touch, 1);
    xy->onField(XyField::X, 0);
    if (! tape)
        xy->onField(XyField::YParam, kLooperSpeed);
    constexpr float half = 0.47f * 2.5f / 3.0f;
    xy->onField(XyField::Y, tape ? 0.45f : half);
    constexpr double omega = 6.283185307179586 * 10000.0 / base::kEngineRate;
    const double total = static_cast<double>(tapeStopSeconds(0)) * base::kEngineRate;
    double head = 0, energy = 0, error = 0;
    for (int first = 0; first < 4000; first += engine::kBlockFrames)
    {
        engine::StereoBlock audio {};
        for (int i = 0; i < engine::kBlockFrames; ++i)
            audio.l[i] = audio.r[i] = static_cast<float>(0.4 * std::sin(omega * (first + i)));
        xy->process(audio.l, audio.r);
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            const int frame = first + i;
            if (frame > 500) // past the engage ramp
            {
                const double expected = 0.4 * std::sin(omega * head);
                const double diff = static_cast<double>(audio.l[i]) - expected;
                error += diff * diff;
                energy += expected * expected;
            }
            head += tape ? std::pow(1.0 - frame / total, 1.9) : static_cast<double>(looperSpeed(half));
        }
    }
    CHECK(error < 0.01 * energy); // at least 20 dB below the ideal tone
}

TEST_CASE("xyfx: generator cutoff glides and a new touch starts with an empty room", "[xyfx][own]")
{
    using namespace engine::fxbank;
    const auto kind = GENERATE(XyOwn::NoiseSweep, XyOwn::Synth);
    const bool noise = kind == XyOwn::NoiseSweep;
    CAPTURE(noise);
    XyOwnFx sweep;
    sweep.prepare(base::kEngineRate);
    sweep.start(kind);
    XyOwnBlock b {};
    b.sampleRate = base::kEngineRate;
    b.knob[0] = 0.4f;
    b.knob[1] = 0.75f;
    b.knob[2] = 0.7f;
    const int cutoff = noise ? 0 : 1;
    b.knob[cutoff] = 1;
    for (int i = 0; i < 45; ++i)
    {
        engine::StereoBlock audio {};
        sweep.process(kind, audio.l, audio.r, b);
    }
    // The same oscillator/noise and filter state, with and without a large cutoff move.
    auto steady = sweep;
    engine::StereoBlock ref {}, moved {};
    steady.process(kind, ref.l, ref.r, b);
    b.knob[cutoff] = 0;
    sweep.process(kind, moved.l, moved.r, b);
    CHECK(std::fabs(moved.l[0] - ref.l[0]) < (noise ? 0.025f : 0.004f));
    CHECK(std::fabs(moved.r[0] - ref.r[0]) < (noise ? 0.025f : 0.004f));

    sweep.start(kind);
    b.knob[noise ? 1 : 2] = 0;
    float peak = 0;
    for (int i = 0; i < 50; ++i)
    {
        engine::StereoBlock audio {};
        sweep.process(kind, audio.l, audio.r, b);
        for (int n = 0; n < engine::kBlockFrames; ++n)
            peak = std::max({peak, std::fabs(audio.l[n]), std::fabs(audio.r[n])});
    }
    CHECK(peak == 0);
}

TEST_CASE("xyfx: ZERO sustains a free flick without HOLD and exits at the current speed", "[xyfx][marble]")
{
    XyDirect d;
    auto& xy = d.xy;
    xy.onField(XyField::Marble, 1);
    xy.onField(XyField::Gravity, 2);
    xy.onField(XyField::Mix, 40);
    xy.onField(XyField::Release, 100);
    xy.onField(XyField::X, 0.25f);
    xy.onField(XyField::Y, 0.75f);
    xy.onField(XyField::Touch, 0);
    xy.onField(XyField::Throw, 2);
    xy.onField(XyField::Throw, -3, 1);
    const auto run = [&](int count) {
        for (int i = 0; i < count; ++i)
        {
            engine::StereoBlock block {};
            base::rt::ScopedRealtimeThread rt;
            xy.process(block.l, block.r);
        }
    };
    // Eight seconds at 48 kHz. After 16 horizontal and 24 vertical
    // reflections the point should return to exactly the same heading.
    run(6000);
    REQUIRE(xy.rolling());
    CHECK_FALSE(xy.held());
    CHECK(xy.engaged());
    CHECK(xy.wetGain() == Catch::Approx(0.4f));
    CHECK(xy.x() == Catch::Approx(0.25f).margin(0.001));
    CHECK(xy.y() == Catch::Approx(0.75f).margin(0.001));
    xy.onField(XyField::Hold, 1);
    xy.onField(XyField::Hold, 0);
    run(75);
    CHECK(xy.x() == Catch::Approx(0.45f).margin(0.001));
    CHECK(xy.y() == Catch::Approx(0.45f).margin(0.001));
    SECTION("the third tap restores normal release")
    {
        xy.onField(XyField::Gravity, 0);
        run(38);
        CHECK(xy.rolling());
        CHECK(xy.wetGain() == Catch::Approx(0.2f).margin(0.005));
        run(40);
        CHECK_FALSE(xy.running());
    }
    SECTION("a stationary touch catches it and does not drop or latch")
    {
        xy.onField(XyField::Touch, 1);
        xy.onField(XyField::Touch, 0);
        xy.onField(XyField::Throw, 0);
        xy.onField(XyField::Throw, 0, 1);
        run(80);
        CHECK_FALSE(xy.running());
    }
    SECTION("STOP wins even if a throw is still coming through the bridge")
    {
        xy.stop();
        xy.onField(XyField::Throw, 2);
        run(16);
        CHECK_FALSE(xy.running());
    }
    SECTION("bypass cancels the throw and returning does not restart it")
    {
        xy.onField(XyField::Tracks, 0);
        xy.routeOutput(1, 0);
        run(16);
        xy.onField(XyField::Tracks, base::xy::kOutput);
        xy.routeOutput(1, 0);
        run(16);
        CHECK_FALSE(xy.running());
    }
    CHECK_FALSE(xy.rolling());
}

TEST_CASE("xyfx: switching a falling marble to ZERO carries the current velocity", "[xyfx][marble]")
{
    XyDirect d;
    auto& xy = d.xy;
    xy.onField(XyField::Marble, 1);
    xy.onField(XyField::Gravity, 1);
    xy.onField(XyField::Release, 500);
    xy.onField(XyField::Y, 0.8f);
    d.settled(0);
    xy.onField(XyField::Touch, 0);
    xy.onField(XyField::Throw, 1);
    d.settled(0, 150);
    const float x = xy.x(), y = xy.y();
    d.block(0);
    const float dx = xy.x() - x, dy = xy.y() - y;
    REQUIRE(dy < 0);
    xy.onField(XyField::Gravity, 2);
    d.settled(0, 74);
    CHECK(xy.x() == Catch::Approx(x + 76 * dx).margin(0.001));
    CHECK(xy.y() == Catch::Approx(y + 76 * dy).margin(0.001));
    CHECK(xy.wetGain() == 1.0f);
    xy.onField(XyField::Marble, 0);
    CHECK_FALSE(xy.rolling());
    CHECK_FALSE(xy.engaged());
}

TEST_CASE("xyfx: HOLD keeps a rolling marble rolling when the effect changes", "[xyfx][marble]")
{
    using engine::fxbank::xyIndexOf;
    const auto start = [](XyDirect& d, int gravity) {
        auto& xy = d.xy;
        xy.onField(XyField::Marble, 1);
        xy.onField(XyField::Release, 1000);
        xy.onField(XyField::Hold, 1);
        xy.onField(XyField::Gravity, static_cast<float>(gravity));
        xy.onField(XyField::X, 0.25f);
        xy.onField(XyField::Y, 0.75f);
        xy.onField(XyField::Touch, 0);
        xy.onField(XyField::Throw, 1.0f);
        d.settled(0.0f, 24);
        REQUIRE(xy.rolling());
        REQUIRE(xy.held());
    };
    SECTION("a library effect switch keeps its speed and wet level")
    {
        XyDirect d;
        start(d, 0);
        auto& xy = d.xy;
        const float x = xy.x();
        d.block(0.0f);
        const float step = xy.x() - x;
        REQUIRE(step > 0.0f);
        xy.onField(XyField::Effect, 1); // FILTER -> DELAY
        CHECK(xy.rolling());
        CHECK(xy.effect() == 1);
        d.block(0.0f);
        CHECK(xy.x() == Catch::Approx(x + 2 * step).margin(0.0002f));
        CHECK(xy.wetGain() == 1.0f);
        CHECK(xy.running());
    }
    SECTION("a switch to an own effect keeps rolling through its start")
    {
        XyDirect d;
        start(d, 0);
        auto& xy = d.xy;
        const float x = xy.x();
        d.block(0.0f);
        const float step = xy.x() - x;
        xy.onField(XyField::Effect, static_cast<float>(xyIndexOf("TAPE STOP")));
        CHECK(xy.rolling());
        const float before = xy.x();
        d.block(0.0f);
        CHECK(xy.x() == Catch::Approx(before + step).margin(0.0002f));
        CHECK(xy.engaged());
        CHECK(xy.running());
        CHECK(xy.wetGain() > 0.0f);
    }
    SECTION("ZERO keeps rolling across a switch while HOLD is on")
    {
        XyDirect d;
        start(d, 2);
        auto& xy = d.xy;
        const float x = xy.x();
        d.block(0.0f);
        const float step = xy.x() - x;
        xy.onField(XyField::Effect, 1);
        CHECK(xy.rolling());
        const float before = xy.x();
        d.block(0.0f);
        CHECK(xy.x() == Catch::Approx(before + step).margin(0.0002f));
    }
}

TEST_CASE("xyfx: without HOLD an effect change catches the rolling marble and releases it", "[xyfx][marble]")
{
    XyDirect d;
    auto& xy = d.xy;
    xy.onField(XyField::Marble, 1);
    xy.onField(XyField::Release, 100);
    const int gravity = GENERATE(0, 2);
    CAPTURE(gravity);
    xy.onField(XyField::Gravity, static_cast<float>(gravity));
    xy.onField(XyField::X, 0.25f);
    xy.onField(XyField::Y, 0.75f);
    xy.onField(XyField::Touch, 0);
    xy.onField(XyField::Throw, 1.0f);
    d.settled(0.0f, 12);
    REQUIRE(xy.rolling());
    REQUIRE_FALSE(xy.held());
    const float x = xy.x();
    d.block(0.0f);
    REQUIRE(xy.x() > x);
    xy.onField(XyField::Effect, 1);
    CHECK_FALSE(xy.rolling());
    CHECK_FALSE(xy.engaged());
    const float caught = xy.x();
    d.block(0.0f);
    CHECK(xy.x() == caught);
    for (int i = 0; i < 128; ++i)
        d.block(0.0f);
    CHECK_FALSE(xy.running());
    CHECK(xy.wetGain() == 0.0f);
}

TEST_CASE("xyfx: ECHO repeats just the generator at half a beat and decays after a tap", "[xyfx][own]")
{
    using namespace engine::fxbank;
    const auto label = GENERATE("NOISE SWEEP", "SYNTH SWEEP");
    const int effect = xyIndexOf(label);
    const int delay = GENERATE(12000, 16000); // 120 and 90 BPM at 48 kHz
    CAPTURE(label, delay);
    XyDirect d;
    auto& xy = d.xy;
    engine::BlockContext context;
    context.bpm = 30.0 * 48000 / delay;
    xy.setBlock(&context);
    xy.onField(XyField::Effect, static_cast<float>(effect));
    xy.onField(XyField::X, 0.45f);
    xy.onField(XyField::Y, 0.7f);
    xy.onField(XyField::Release, 10);
    const int option = effect * XyFx::kOptions + kSweepEchoOption;
    REQUIRE(xy.option(effect, kSweepEchoOption) == 0);
    xy.onField(XyField::Option, 1, option);
    // Only the first 32 blocks have contact. Their echoes must outlast
    // the short release and leave the underlying stereo signal alone.
    float peak[3] {}, quiet = 0;
    for (int first = 0; first < 9 * delay; first += engine::kBlockFrames)
    {
        if (first == 32 * engine::kBlockFrames)
            xy.onField(XyField::Touch, 0);
        engine::StereoBlock block {};
        std::fill_n(block.l, engine::kBlockFrames, 0.08f);
        std::fill_n(block.r, engine::kBlockFrames, -0.07f);
        {
            base::rt::ScopedRealtimeThread rt;
            xy.process(block.l, block.r);
        }
        for (int n = 0; n < engine::kBlockFrames; ++n)
        {
            const int frame = first + n;
            const int repeat = frame / delay, offset = frame % delay;
            const float change = std::max(std::fabs(block.l[n] - 0.08f), std::fabs(block.r[n] + 0.07f));
            if (repeat < 3 && offset >= 512 && offset < 2048)
                peak[repeat] = std::max(peak[repeat], change);
            if (offset >= 2600)
                quiet = std::max(quiet, change);
        }
    }
    REQUIRE(peak[0] > 0.03f);
    CHECK(peak[1] == Catch::Approx(0.35f * peak[0]).margin(1e-6f));
    CHECK(peak[2] == Catch::Approx(0.35f * peak[1]).margin(1e-6f));
    CHECK(quiet < 1e-6f);
    CHECK_FALSE(xy.running());
}

TEST_CASE("xyfx: generator ECHO can close and reopen live without old repeats", "[xyfx][own]")
{
    using namespace engine::fxbank;
    const auto kind = GENERATE(XyOwn::NoiseSweep, XyOwn::Synth);
    XyOwnFx a, dry;
    a.prepare(base::kEngineRate);
    dry.prepare(base::kEngineRate);
    a.start(kind);
    dry.start(kind);
    XyOwnBlock b {};
    b.sampleRate = base::kEngineRate;
    b.knob[0] = 0.4f;
    b.knob[1] = b.knob[2] = 0.6f;
    float wet = 0, stale = 0;
    for (int i = 0; i < 480; ++i)
    {
        engine::StereoBlock x {}, y {};
        b.option[kSweepEchoOption] = i < 280 || i >= 330;
        a.process(kind, x.l, x.r, b);
        b.option[kSweepEchoOption] = 0;
        dry.process(kind, y.l, y.r, b);
        for (int n = 0; n < engine::kBlockFrames; ++n)
        {
            const float diff = std::max(std::fabs(x.l[n] - y.l[n]), std::fabs(x.r[n] - y.r[n]));
            if (i < 172 || i > 280)
                stale = std::max(stale, diff);
            else
                wet = std::max(wet, diff);
        }
    }
    CHECK(wet > 0.01f);
    CHECK(stale == 0.0f);
    a.start(kind);
    CHECK_FALSE(a.echoRinging());
}

TEST_CASE("xyfx: a generator tail gives way to a new throw, ECHO off, bypass or STOP", "[xyfx][own][marble]")
{
    using namespace engine::fxbank;
    XyDirect d;
    auto& xy = d.xy;
    constexpr int effect = xyIndexOf("SYNTH SWEEP");
    constexpr int option = effect * XyFx::kOptions + kSweepEchoOption;
    xy.onField(XyField::Effect, effect);
    xy.onField(XyField::Option, 1, option);
    xy.onField(XyField::Marble, 1);
    xy.onField(XyField::Gravity, 2);
    REQUIRE(d.settled(0.0f) > 0.01f);
    xy.onField(XyField::Touch, 0);
    REQUIRE(d.settled(0.0f) == 0.0f); // waiting for the first repeat
    REQUIRE(xy.running());
    SECTION("a whole new flick between blocks starts a fresh generator")
    {
        xy.onField(XyField::Touch, 1);
        xy.onField(XyField::Touch, 0);
        xy.onField(XyField::Throw, 1);
        CHECK(d.settled(0.0f) > 0.01f);
        CHECK(xy.rolling());
        CHECK(xy.engaged());
        xy.stop();
    }
    SECTION("cancel the remaining repeats") { xy.onField(XyField::Option, 0, option); }
    SECTION("hard stop") { xy.stop(); }
    SECTION("bypass")
    {
        xy.onField(XyField::Tracks, 0);
        xy.routeOutput(1, 0);
    }
    CHECK(d.settled(0.0f) == 0.0f);
    CHECK_FALSE(xy.running());
    CHECK_FALSE(xy.rolling());
}

TEST_CASE("xyfx: the strip's HOLD keeps XY FX on after a lift until it goes off, apart from XY FX's HOLD",
          "[xyfx][strip-hold]")
{
    using engine::mod::RibbonMode;
    const bool user2 = GENERATE(true, false); // USER2 XY FX, or XY FX's own STRIP
    CAPTURE(user2);
    Rig r;
    const auto& xy = r.e->xyFx();
    const auto hold = [&](bool on) { REQUIRE(r.b->control(ControlId::RibbonHold, 0, on)); };
    const auto mode = [&](RibbonMode m) { REQUIRE(r.b->control(ControlId::RibbonMode, static_cast<float>(m))); };
    const auto play = [&](int position)
    {
        r.strip(position, true);
        r.run(1024);
        r.strip(position, false);
        r.run(1024);
    };
    r.set(XyField::Effect, static_cast<float>(engine::fxbank::xyIndexOf("NOISE SWEEP")));
    mode(RibbonMode::User2);
    if (user2)
        REQUIRE(r.b->control(ControlId::RibbonUser2Xy, 0, true));
    else
        r.set(XyField::Strip, 1);

    play(97);
    CHECK_FALSE(xy.engaged()); // HOLD off
    hold(true);
    r.strip(97, false); // a lift that comes twice
    r.run(64);
    CHECK_FALSE(xy.engaged()); // nothing to keep
    play(97);
    CHECK(xy.held());
    CHECK(xy.engaged());
    CHECK(xy.x() == Catch::Approx(97.0f / 127.0f));
    CHECK(r.peak() > 0.01f);

    SECTION("HOLD off releases it, and keeps a finger's play")
    {
        hold(false);
        r.run(1024);
        CHECK_FALSE(xy.held());
        CHECK_FALSE(xy.running());
        hold(true);
        r.strip(80, true);
        hold(false);
        r.run(1024);
        CHECK(xy.engaged());
        r.strip(80, false);
        r.run(1024);
        CHECK_FALSE(xy.running());
    }
    SECTION("the two HOLDs are apart")
    {
        r.set(XyField::Hold, 1);
        play(80);
        r.set(XyField::Hold, 0);
        r.run(64);
        CHECK(xy.engaged()); // the strip's
        r.set(XyField::Hold, 1);
        play(80);
        hold(false);
        r.run(64);
        CHECK(xy.engaged()); // XY FX's
        r.set(XyField::Hold, 0);
        r.run(1024);
        CHECK_FALSE(xy.running());
    }
    SECTION("a play on the pad leaves it on")
    {
        r.set(XyField::Touch, 1);
        r.run(64);
        r.set(XyField::Touch, 0);
        r.run(1024);
        CHECK(xy.engaged());
    }
    SECTION("another strip mode releases it")
    {
        mode(RibbonMode::Pitch);
        r.run(1024);
        CHECK_FALSE(xy.running());
    }
    SECTION("so does taking XY FX off the strip, and HOLD stays on for the next play")
    {
        const auto taken = [&](bool on)
        {
            if (user2)
                REQUIRE(r.b->control(ControlId::RibbonUser2Xy, 0, on));
            else
                r.set(XyField::Strip, on ? 1.0f : 0.0f);
            r.run(1024);
        };
        taken(false);
        CHECK_FALSE(xy.running());
        taken(true);
        play(80);
        CHECK(xy.engaged());
    }
    SECTION("the settings sent again leave it on")
    {
        r.set(XyField::Strip, user2 ? 0.0f : 1.0f);
        r.set(XyField::Hold, 0);
        mode(RibbonMode::User2);
        r.run(1024);
        CHECK(xy.engaged());
    }
    SECTION("GATE PLAY's release leaves it on, the second STOP ends it until the next touch")
    {
        REQUIRE(r.b->transport(engine::TransportCmd::Play));
        r.run(1024);
        REQUIRE(r.b->transport(engine::TransportCmd::HardStop, 1.0));
        r.run(1024);
        CHECK(xy.engaged());
        REQUIRE(r.b->transport(engine::TransportCmd::HardStop));
        r.run(1024);
        CHECK_FALSE(xy.running());
        play(80);
        CHECK(xy.engaged());
        r.strip(80, true);
        REQUIRE(r.b->transport(engine::TransportCmd::HardStop));
        r.run(1024);
        r.strip(80, false); // the finger that was down lifts: nothing to keep
        r.run(1024);
        CHECK_FALSE(xy.running());
    }
}

TEST_CASE("xyfx: XFADER taking the strip lets go of the finger playing XY FX on it", "[xyfx][strip-hold]")
{
    const bool held = GENERATE(false, true);
    CAPTURE(held);
    Rig r;
    const auto& xy = r.e->xyFx();
    const auto xfade = [&](engine::mix::XfField field)
    { REQUIRE(r.b->control(ControlId::Xfade, 1, false, static_cast<int>(field))); };
    r.set(XyField::Effect, static_cast<float>(engine::fxbank::xyIndexOf("NOISE SWEEP")));
    REQUIRE(r.b->control(ControlId::RibbonMode, static_cast<float>(engine::mod::RibbonMode::User2)));
    REQUIRE(r.b->control(ControlId::RibbonUser2Xy, 0, true));
    REQUIRE(r.b->control(ControlId::RibbonHold, 0, held));
    r.strip(97, true);
    r.run(1024);
    REQUIRE(xy.engaged());
    xfade(engine::mix::XfField::Enable);
    xfade(engine::mix::XfField::Strip);
    r.strip(97, false); // XFADER's
    r.run(1024);
    CHECK(xy.engaged() == held);
    REQUIRE(r.b->control(ControlId::RibbonHold, 0, false));
    r.run(1024);
    CHECK_FALSE(xy.running());
}

TEST_CASE("xyfx: the sweeps' saws, mix, low-pass and room match their references bit for bit", "[xyfx][own][simd]")
{
    namespace w = engine::fxbank::sweep;
    const base::os::ScopedDenormalsOff ftz;
    std::uint32_t seed = 1;
    const auto random = [&seed] { // −1 … 1
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(static_cast<std::int32_t>(seed) >> 8) / 8388608.0f;
    };
    const auto noise = [&random](std::size_t n) {
        std::vector<float> x(n);
        std::generate(x.begin(), x.end(), random);
        return x;
    };
    const auto same = [](const auto& a, const auto& b) {
        return std::memcmp(&a[0], &b[0], sizeof(a[0]) * std::size(a)) == 0;
    };
    static constexpr float kUntouched = 7.0f;
    using Block = std::array<float, 80>;
    const auto untouched = [] {
        Block x;
        x.fill(kUntouched);
        return x;
    };
    for (int n = 0; n <= 64; ++n)
        for (int turn = 0; turn < 8; ++turn)
        {
            INFO("saw, " << n << " frames, turn " << turn);
            auto hz = noise(80);
            for (auto& v : hz)
                v = 200.0f * (v + 1.5f);
            const float ratio = 1.0f + 0.03f * random();
            const double rate = 1.0 / (turn % 2 == 0 ? 44100.0 : 96000.0), t = 0.5 + 0.4 * static_cast<double>(random());
            auto a = untouched(), b = a;
            const double left = w::plain::saw(t, hz.data() + 1, ratio, rate, a.data() + 1, n);
            REQUIRE(w::saw(t, hz.data() + 1, ratio, rate, b.data() + 1, n) == left);
            REQUIRE(same(a, b));
        }
    for (int n = 4; n <= 64; n += 4)
        for (int turn = 0; turn < 16; ++turn)
        {
            INFO(n << " frames, turn " << turn);
            auto saws = noise(w::kSaws * 64 + 4), pairs = noise(128);
            if (turn <= 1) // silence, of either sign
                std::fill(saws.begin(), saws.end(), turn == 0 ? 0.0f : -0.0f);
            std::array<float, 136> m1, m2;
            m1.fill(kUntouched);
            m2.fill(kUntouched);
            w::plain::mix(saws.data() + turn % 3, 64, 0.42f, m1.data(), n);
            w::mix(saws.data() + turn % 3, 64, 0.42f, m2.data(), n);
            REQUIRE(same(m1, m2));

            w::LowPass p {{0.5f + 0.4f * random(), 0.3f * random(), 0.1f * random(), 0.0f},
                          {0.001f * random(), 0.001f * random(), 0.001f * random(), 0.0f},
                          {random(), random()}, {random(), random()}, {0.3f, 0.3f}, {0.001f, 0.001f}};
            if (turn == 2 || turn == 3) // where a state becomes 0
                for (auto& v : pairs)
                    v *= turn == 2 ? 1e-22f : 1e-20f;
            if (turn == 2)
                p.ic1[0] = p.ic1[1] = p.ic2[0] = p.ic2[1] = 1e-21f;
            auto q = p;
            auto l1 = untouched(), r1 = l1, l2 = l1, r2 = l1;
            w::plain::lowPass(p, pairs.data(), l1.data(), r1.data(), n);
            w::lowPass(q, pairs.data(), l2.data(), r2.data(), n);
            REQUIRE(same(l1, l2));
            REQUIRE(same(r1, r2));
            REQUIRE(std::memcmp(&p, &q, sizeof(p)) == 0);

            // The room: in place, and on a first lap of some of its lines.
            w::Room s1;
            for (auto& v : s1.damped)
                v = random();
            auto s2 = s1;
            std::array<std::vector<float>, w::kRoomLines> lines1, lines2;
            static constexpr float silence[64] {};
            const float *from1[w::kRoomLines], *from2[w::kRoomLines];
            float *to1[w::kRoomLines], *to2[w::kRoomLines];
            for (std::size_t j = 0; j < lines1.size(); ++j)
            {
                lines1[j] = lines2[j] = noise(80);
                to1[j] = lines1[j].data() + j;
                to2[j] = lines2[j].data() + j;
                const bool first = turn >= 10 && static_cast<int>(j) == turn - 10;
                from1[j] = first ? silence : to1[j];
                from2[j] = first ? silence : to2[j];
            }
            const auto in = noise(80);
            auto o1 = untouched(), o2 = o1;
            w::plain::room(s1, in.data() + 1, from1, to1, o1.data(), n);
            w::room(s2, in.data() + 1, from2, to2, o2.data(), n);
            REQUIRE(same(o1, o2));
            REQUIRE(same(s1.damped, s2.damped));
            for (std::size_t j = 0; j < lines1.size(); ++j)
                REQUIRE(lines1[j] == lines2[j]);
        }
}
