// Steps 8b–13 with the real mixer (FX-012, MIX-023, MIX-031, MIX-050; bus FX never reach a direct output: a reverb-only
// send gives silence on OUT3-4): the assign feed is the strip's post-fader, post-pan block, the send return and the
// Master FX stay in the master, the trim reaches every output but not the resample tap, the input monitor feeds the
// master and the headphones.
#include "unit/engine/RoutingTestUtil.h"

#include "dsp/GainLaw.h"

#include <catch_amalgamated.hpp>

#include <utility>

using namespace routingtest;
using engine::OutPort;
using engine::mix::RoutingParam;

namespace
{
struct Reverb final : engine::mix::BusInsert // a "reverb": writes its own constant tail into the bus
{
    void process(float* l, float* r) noexcept override
    {
        for (int i = 0; i < kN; ++i)
            l[i] = r[i] = 0.3f;
    }
};
struct Doubler final : engine::mix::BusInsert // a Master FX that changes the master
{
    void process(float* l, float* r) noexcept override
    {
        for (int i = 0; i < kN; ++i)
        {
            l[i] *= 2.0f;
            r[i] *= 2.0f;
        }
    }
};

void assign(ChainRig& c, int track, int index) { c.stage->set(RoutingParam::OutAssign, routingtest::trackScope(0, track), static_cast<float>(index)); }
} // namespace

TEST_CASE("routing.chain: the assign mode fade includes audio produced by XY FX", "[routing][xyfx]")
{
    ChainRig c;
    Reverb tail;
    const auto block = [&] {
        c.stage->process(*c.b, *c.mixer, &tail, 2); // OUT 3-4, with no dry tracks feeding it
        c.stage->output(*c.b);
        const float* const samples = c.port(OutPort::Out34, 0);
        REQUIRE(samples != nullptr);
        return samples;
    };
    REQUIRE(block()[kN - 1] == Catch::Approx(0.3f));
    c.stage->set(RoutingParam::AssignMode, routingtest::sceneScope(0), 1.0f);
    CHECK(block()[kN - 1] < 0.16f); // first half of the fade out
    CHECK(block()[kN - 1] < 0.004f);
    CHECK(block()[0] < 0.004f); // new mode enters from the bottom of the dip
    CHECK(block()[kN - 1] == Catch::Approx(0.3f).margin(0.004f));
}

TEST_CASE("routing.chain: a reverb-only send gives silence on OUT 3-4; Send/Master FX stay in the master (FX-012)",
          "[routing]")
{
    ChainRig c;
    Reverb reverb;
    Doubler doubler;
    c.hooks.sendFx = &reverb;
    c.hooks.masterFx = &doubler;
    engine::mix::StripParams p;
    p.volume = 0; // fader down, send up: the track only reaches the send bus
    p.send = 127;
    c.mixer->setStrip(0, 0, p, 0);
    c.mixer->prepare(44100.0, kN);
    assign(c, 0, 2); // OUT 3-4
    for (int b = 0; b < 6; ++b)
        c.dc(1);
    CHECK(c.peak(OutPort::Out34) == 0.0f);
    CHECK(c.peak(OutPort::Main) > 0.29f); // the return (0.3) is in the master
    // Fader up: OUT 3-4 = the post-fader track exactly, without the Master FX's doubling or the return.
    p.volume = 100;
    c.mixer->setStrip(0, 0, p, 0);
    for (int b = 0; b < 4; ++b)
        c.dc(1);
    REQUIRE(c.port(OutPort::Out34, 0) != nullptr);
    CHECK(c.port(OutPort::Out34, 0)[9] == 0.5f);
    CHECK(c.port(OutPort::Main, 0)[9] == 0.5f * 2.0f + 0.3f);
}

TEST_CASE("routing.chain: the assign feed is post-pan and post-fader; a muted track feeds nothing (MIX-031)", "[routing]")
{
    ChainRig c;
    engine::mix::StripParams p;
    p.pan = 32;
    p.volume = 50;
    c.mixer->setStrip(0, 3, p, 0);
    c.mixer->prepare(44100.0, kN);
    assign(c, 3, 3); // OUT 5-6
    for (int b = 0; b < 5; ++b)
        c.dc(1u << 3);
    const float g = dsp::GainLaw::gain(50);
    REQUIRE(c.port(OutPort::Out56, 0) != nullptr);
    CHECK(c.port(OutPort::Out56, 0)[0] == (0.5f * 0.5f) * g); // pan +32: L = 32/64
    CHECK(c.port(OutPort::Out56, 1)[0] == 0.5f * g);
    p.mute = true;
    c.mixer->setStrip(0, 3, p, 0);
    for (int b = 0; b < 3; ++b)
        c.dc(1u << 3);
    CHECK(c.peak(OutPort::Out56) == 0.0f);
}

TEST_CASE("routing.chain: 8CH — OUT 1-2 carries only its tracks; M + 6CH — the master plus a copy on the pair",
          "[routing]")
{
    ChainRig c;
    assign(c, 0, 2); // track 1 → OUT 3-4
    for (int b = 0; b < 5; ++b)
        c.dc(0b11); // tracks 1 and 2
    CHECK(c.port(OutPort::Main, 0)[0] == 1.0f); // both in the master (M + 6CH)
    CHECK(c.port(OutPort::Out34, 0)[0] == 0.5f);
    c.stage->set(RoutingParam::AssignMode, routingtest::sceneScope(0), 1.0f);
    for (int b = 0; b < 5; ++b)
        c.dc(0b11);
    CHECK(c.port(OutPort::Main, 0)[0] == 0.5f); // only track 2 ("--" = OUT 1-2 in 8CH)
    CHECK(c.port(OutPort::Out34, 0)[0] == 0.5f);
    c.stage->set(RoutingParam::AssignMode, routingtest::sceneScope(1), 0.0f); // scene 2: not the current scene
    c.dc(0b11);
    CHECK(c.stage->router().mode() == AssignMode::EightChannel);
    c.stage->setScene(1); // a scene switch applies the scene's routing (scene 2 = M + 6CH)
    for (int b = 0; b < 5; ++b)
        c.dc(0b11);
    CHECK(c.stage->router().mode() == AssignMode::MasterPlus6);
    CHECK(c.peak(OutPort::Out34) == 0.0f); // scene 2's track 1 is "--"
}

TEST_CASE("routing.chain: the output trim reaches every output incl. headphones, not the resample tap (MIX-023)",
          "[routing]")
{
    ChainRig c;
    assign(c, 0, 2);
    c.stage->setHeadphoneVolume(127.0f);
    for (int b = 0; b < 5; ++b)
        c.dc(1);
    CHECK(c.port(OutPort::Main, 0) == c.b->master.l); // unity trim: the master itself
    CHECK(c.port(OutPort::Phones, 0)[0] == 0.5f);
    c.stage->setOutputTrim(512.0f);
    for (int b = 0; b < 4; ++b)
        c.dc(1);
    const float t = engine::mix::outputTrimGain(512);
    CHECK(c.port(OutPort::Main, 0)[0] == 0.5f * t);
    CHECK(c.port(OutPort::Out34, 0)[0] == 0.5f * t);
    CHECK(c.port(OutPort::Phones, 0)[0] == 0.5f * t);
    CHECK(c.stage->resampleTap(0)[0] == 0.5f);
    CHECK(c.port(OutPort::FilterSend, 0) == nullptr); // existing semantics: silent unless the AFS slot writes it
}

TEST_CASE("routing.chain: the MAIN pot follows the measured PHONES taper", "[routing]")
{
    ChainRig c;
    assign(c, 0, 2); // OUT 3-4
    c.stage->setHeadphoneVolume(127.0f);
    constexpr std::pair<int, int> measured[] = {
        {0, 0}, {3, 0}, {4, 206}, {20, 300}, {256, 1946}, {512, 6377}, {640, 8636},
        {768, 15171}, {875, 22861}, {1005, 32767}, {1023, 32767},
    };
    for (const auto& [index, gain] : measured)
    {
        INFO("pot position " << index);
        REQUIRE(c.stage->set(RoutingParam::MainKnob, base::Scope::project(), static_cast<float>(index)));
        for (int b = 0; b < 4; ++b)
            c.dc(1);
        const float expected = 0.5f * static_cast<float>(gain) / 32767.0f;
        CHECK(c.peak(OutPort::Phones) == Catch::Approx(expected).margin(1.0e-7));
        CHECK(c.peak(OutPort::Out34) == Catch::Approx(expected).margin(1.0e-7));
        CHECK(c.peak(OutPort::Main) == (gain == 0 ? 0.0f : 0.5f));
    }
}

TEST_CASE("routing.chain: the SP16 resample level follows the selected MAIN pair", "[routing][stock-playback]")
{
    ChainRig c;
    c.stage->setStockPlayback(true);
    c.dc(1);
    CHECK(c.stage->resampleTap(0)[0] == 0.25f);
    CHECK(c.port(OutPort::Main, 0)[0] == 0.5f);
    c.stage->set(RoutingParam::AssignMode, routingtest::sceneScope(0), 1.0f);
    assign(c, 1, 1); // the second track reaches OUT 1-2 in 8CH
    for (int i = 0; i < 6; ++i)
        c.dc(2);
    REQUIRE(c.port(OutPort::Main, 0) != nullptr);
    CHECK(c.stage->resampleTap(0)[0] == 0.5f * c.port(OutPort::Main, 0)[0]);
    c.stage->set(RoutingParam::MainKnob, base::Scope::project(), 0.0f);
    for (int i = 0; i < 3; ++i)
        c.dc(2);
    CHECK(c.stage->resampleTap(0)[0] == 0.0f);
    c.stage->setStockPlayback(false);
    c.dc(2);
    CHECK(c.stage->resampleTap(0) == c.b->master.l);
}

TEST_CASE("routing.chain: absent ports are not rendered; the headphones skip their work without the port", "[routing]")
{
    ChainRig c;
    c.stage->setTopology({0x01, 0, false}); // Main only
    assign(c, 0, 2);
    for (int b = 0; b < 5; ++b)
        c.dc(1);
    CHECK(c.port(OutPort::Out34, 0) == nullptr);
    CHECK(c.port(OutPort::Phones, 0) == nullptr);
    CHECK(c.port(OutPort::Main, 0)[0] == 0.5f);
}

TEST_CASE("routing.chain: an unavailable headphone cue falls back to MAIN and is restored with the port",
          "[routing][djs1000]")
{
    using engine::mix::Cue;
    ChainRig c;
    const auto ports = static_cast<std::uint8_t>(engine::bit(OutPort::Main) | engine::bit(OutPort::Phones));
    const auto cue = GENERATE(Cue::Out34, Cue::Mono4);
    c.stage->setTopology({ports, 0, false});
    c.stage->setHeadphoneVolume(127.0f);
    c.stage->set(RoutingParam::HeadphoneCue, routingtest::sceneScope(0), static_cast<float>(cue));
    for (int b = 0; b < 5; ++b)
        c.dc(1);
    CHECK(c.stage->headphones().audible() == Cue::Master);
    CHECK(c.port(OutPort::Phones, 0)[0] == 0.5f);

    c.stage->setTopology({static_cast<std::uint8_t>(ports | engine::bit(OutPort::Out34)), 0, false});
    for (int b = 0; b < 5; ++b)
        c.dc(1);
    CHECK(c.stage->headphones().audible() == cue);
    CHECK(c.port(OutPort::Phones, 0)[0] == 0.0f);
}

TEST_CASE("routing.chain: the input monitor feeds the master (before the fader) and the headphones (MIX-050)", "[routing]")
{
    ChainRig c;
    engine::StereoBlock in {};
    for (int i = 0; i < kN; ++i)
        in.l[i] = in.r[i] = 0.25f;
    c.b->inputL = in.l;
    c.b->inputR = in.r;
    c.stage->setHeadphoneVolume(127.0f);
    c.stage->set(RoutingParam::Monitor, base::Scope::project(), 1.0f);
    for (int b = 0; b < 4; ++b)
        c.dc(0);
    CHECK(c.port(OutPort::Main, 0)[0] == 0.25f);   // master = the monitor (no track plays)
    CHECK(c.port(OutPort::Phones, 0)[0] == 0.25f); // cue MASTER: once, not twice (the gate is closed)
    c.mixer->setGlobal(engine::mix::GlobalParam::MasterVolume, 50.0f);
    for (int b = 0; b < 4; ++b)
        c.dc(0);
    CHECK(c.port(OutPort::Main, 0)[0] == 0.25f * dsp::GainLaw::gain(50));
    c.stage->set(RoutingParam::HeadphoneCue, routingtest::sceneScope(0), 2.0f); // OUT 3-4 (silent) + the monitor at unity
    for (int b = 0; b < 5; ++b)
        c.dc(0);
    CHECK(c.port(OutPort::Phones, 0)[0] == 0.25f);
    c.stage->set(RoutingParam::MonitorLevel, base::Scope::project(), 0.0f);
    for (int b = 0; b < 4; ++b)
        c.dc(0);
    CHECK(c.port(OutPort::Phones, 0)[0] == 0.0f);
}

TEST_CASE("routing.chain: Thru BYPASS is kept per scene and track and reported once per change", "[routing]")
{
    ChainRig c;
    CHECK(c.stage->thruBypassChanged());
    CHECK_FALSE(c.stage->thruBypassChanged());
    c.stage->set(RoutingParam::ThruBypass, routingtest::trackScope(1, 2), 1.0f); // scene 2, track 3: not current
    CHECK(c.stage->thruBypassMask() == 0);
    CHECK_FALSE(c.stage->thruBypassChanged());
    c.stage->set(RoutingParam::ThruBypass, routingtest::trackScope(0, 5), 1.0f);
    CHECK(c.stage->thruBypassMask() == 1u << 5);
    CHECK(c.stage->thruBypassChanged());
    c.stage->setScene(1);
    CHECK(c.stage->thruBypassMask() == 1u << 2);
    CHECK(c.stage->thruBypassChanged());
}

TEST_CASE("routing.chain: a direct output takes a track off every other output while a device plays it, faded",
          "[routing][direct]")
{
    ChainRig c;
    const auto directChannel = [&](int n) { return c.b->port[static_cast<std::size_t>(engine::kDirectFirst + n)]; };
    const auto direct = [&](int track, int index)
    { c.stage->set(RoutingParam::DirectAssign, routingtest::trackScope(0, track), static_cast<float>(index)); };
    assign(c, 0, 2); // track 1 → OUT 3-4
    direct(0, 2);    // ... and direct 3-4
    direct(1, 7);    // track 2 → direct 3 (mono)
    for (int b = 0; b < 5; ++b)
        c.dc(0b111);
    // No device plays the direct outputs: the tracks keep their OUT ASSIGN (track 1 on OUT 3-4, all three in the
    // master).
    CHECK(directChannel(2) == nullptr);
    CHECK(c.port(OutPort::Main, 0)[0] == 1.5f);
    CHECK(c.port(OutPort::Out34, 0)[0] == 0.5f);

    c.stage->setTopology(
        {.outputs = 0x1F, .direct = 0b0000'0100}); // only direct 3: track 2 (mono 3) moves, track 1 (3-4) waits for 4
    CHECK(c.stage->directTracks() == 0b10u);
    c.stage->setTopology({.outputs = 0x1F, .direct = 0xFF});
    CHECK(c.stage->directTracks() == 0b11u);
    c.dc(0b111); // the first block: the master share fades out (64 of 128 frames)
    CHECK(c.port(OutPort::Main, 0)[kN - 1] > 0.5f);
    for (int b = 0; b < 5; ++b)
        c.dc(0b111);
    CHECK(c.port(OutPort::Main, 0)[0] == 0.5f); // only track 3 is left in the master
    CHECK(c.peak(OutPort::Out34) == 0.0f);      // track 1 left OUT 3-4 too
    REQUIRE(directChannel(2) != nullptr);
    CHECK(directChannel(2)[0] == 0.5f + 0.5f); // direct 3: track 1's left + track 2's mono (L + R) / 2
    CHECK(directChannel(3)[0] == 0.5f);        // direct 4: track 1's right
    CHECK(directChannel(0) == nullptr);
    // The same in 8CH: direct outputs do not follow the mode.
    c.stage->set(RoutingParam::AssignMode, routingtest::sceneScope(0), 1.0f);
    for (int b = 0; b < 5; ++b)
        c.dc(0b111);
    CHECK(directChannel(2)[0] == 1.0f);
    CHECK(c.port(OutPort::Main, 0)[0] == 0.5f); // track 3 ("--" = OUT 1-2)
    // The device goes away: back on their OUT ASSIGN.
    c.stage->setTopology({.outputs = 0x1F});
    for (int b = 0; b < 6; ++b)
        c.dc(0b111);
    CHECK(directChannel(2) == nullptr);
    CHECK(c.port(OutPort::Out34, 0)[0] == 0.5f);
    CHECK(c.stage->directTracks() == 0u);
}
