// engine/mod/PressureFollow and its readers: AT ATTACK / AT RELEASE (model/AftertouchLaw.h) on the pressure of AT DEST
// (LfoStage), of the AT MAPPINGS places (Ribbon, a place's own RELEASE) and, through the engine, of the bridge's
// control messages. The defaults change nothing.
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/PressureFollow.h"
#include "engine/mod/Ribbon.h"
#include "model/AftertouchLaw.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>

using engine::mod::ModSource;
using engine::mod::PressureFollow;
using params::ParamId;

namespace
{
constexpr double kBlockMs = engine::kBlockFrames * 1000.0 / base::kEngineRate;

std::array<std::uint8_t, engine::kTracks> pressureOf(int track, int value)
{
    std::array<std::uint8_t, engine::kTracks> p {};
    p[static_cast<std::size_t>(track)] = static_cast<std::uint8_t>(value);
    return p;
}
} // namespace

TEST_CASE("pressure follow: ATTACK OFF and RELEASE AUTO pass the pressure through exactly", "[aftertouch]")
{
    PressureFollow f;
    CHECK_FALSE(f.eases());
    for (int v : {0, 1, 64, 127, 30, 0})
    {
        f.process(pressureOf(3, v));
        CHECK(f.dest()[3] == static_cast<float>(v) / 127.0f);
        CHECK(f.held()[3] == static_cast<float>(v) / 127.0f);
        CHECK(f.dest()[2] == 0.0f);
    }
    // The places keep their built-in fade (the step the ribbon used before AT RELEASE existed).
    const auto& times = f.mappingTimes();
    CHECK_FALSE(times.attack);
    CHECK(times.rise == 0.25f);
    for (std::size_t i = 0; i < times.fall.size(); ++i)
    {
        CHECK(times.fall[i] == static_cast<float>(engine::kBlockFrames / (0.06 * base::kEngineRate)));
        CHECK_FALSE(times.explicitRelease[i]);
    }
}

TEST_CASE("pressure follow: ATTACK eases a rise, RELEASE limits a fall and glides back after the lift", "[aftertouch]")
{
    PressureFollow f;
    f.setAttackMs(20.0f);
    f.setReleaseMs(100.0f);
    CHECK(f.eases());
    f.process(pressureOf(0, 127));
    const float first = f.dest()[0];
    CHECK(first > 0.0f);
    CHECK(first < 0.5f); // one block (1.45 ms) of a 20 ms time constant
    CHECK(f.held()[0] == first);
    for (int i = 0; i < 400; ++i) // 580 ms: 29 time constants
        f.process(pressureOf(0, 127));
    CHECK(f.dest()[0] == Catch::Approx(1.0f).margin(1e-4));

    f.process(pressureOf(0, 0)); // lifted: AT DEST glides back over 100 ms, the mappings see a lifted pad
    CHECK(f.dest()[0] == Catch::Approx(1.0 - kBlockMs / 100.0).margin(1e-3));
    CHECK(f.held()[0] == 0.0f);
    const int blocks = static_cast<int>(std::ceil(100.0 / kBlockMs));
    for (int i = 1; i < blocks; ++i)
        f.process(pressureOf(0, 0));
    CHECK(f.dest()[0] == 0.0f);

    f.setReleaseMs(0.0f); // INSTANT
    f.setAttackMs(0.0f);
    f.process(pressureOf(0, 100));
    f.process(pressureOf(0, 0));
    CHECK(f.dest()[0] == 0.0f);
}

TEST_CASE("pressure follow: a place's own RELEASE overrides the project's; PROJECT and AUTO follow it", "[aftertouch]")
{
    PressureFollow f;
    f.setReleaseMs(200.0f);
    f.setPlaceReleaseMs(1, 0.0f);    // INSTANT
    f.setPlaceReleaseMs(2, 1000.0f); // its own
    const auto& t = f.mappingTimes();
    CHECK(t.explicitRelease[0]);
    CHECK(t.fall[0] == Catch::Approx(kBlockMs / 200.0));
    CHECK(t.fall[1] == 1.0f);
    CHECK(t.fall[2] == Catch::Approx(kBlockMs / 1000.0));
    f.setReleaseMs(-1.0f); // AUTO: PROJECT places take the built-in fade again
    CHECK_FALSE(t.explicitRelease[0]);
    CHECK(t.fall[0] == static_cast<float>(engine::kBlockFrames / (0.06 * base::kEngineRate)));
    CHECK(t.explicitRelease[2]);
}

TEST_CASE("ribbon: an AFTERTOUCH SETTING place fades over its own RELEASE", "[aftertouch][ribbon]")
{
    engine::mod::Ribbon ribbon;
    engine::mod::ModMatrix matrix;
    ribbon.prepare(base::kEngineRate);
    constexpr auto bank = model::kAftertouchMappings;
    constexpr auto source = ModSource::AftertouchMappings;
    ribbon.setItem(bank, 0, {ParamId::TrackPan, 0.0f, 1.0f});
    ribbon.setItem(bank, 1, {ParamId::TrackVolume, 0.0f, 1.0f});
    PressureFollow f;
    f.setPlaceReleaseMs(0, 0.0f);     // INSTANT
    f.setPlaceReleaseMs(1, 200.0f);   // slow
    const auto step = [&](int value) {
        f.process(pressureOf(0, value));
        ribbon.publishPadMappings(matrix, f.held(), 1, f.mappingTimes());
    };
    for (int i = 0; i < 40; ++i)
        step(127);
    REQUIRE(matrix.contribution(0, ParamId::TrackPan, source) == Catch::Approx(1.0f).margin(1e-3));
    REQUIRE(matrix.modulated(0, ParamId::TrackVolume));
    step(0); // lifted: place 1 lets go at once, place 2 still holds most of its weight
    CHECK_FALSE(matrix.modulated(0, ParamId::TrackPan));
    REQUIRE(matrix.modulated(0, ParamId::TrackVolume));
    CHECK(matrix.value(0, ParamId::TrackVolume).apply(0.0f) == Catch::Approx(1.0 - kBlockMs / 200.0).margin(1e-3));
    for (int i = 0; i < 30; ++i)
        step(0);
    CHECK(matrix.modulated(0, ParamId::TrackVolume)); // 31 blocks ≈ 45 ms of 200
    for (int i = 0; i < 120; ++i)                      // ≈ 219 ms in all
        step(0);
    CHECK_FALSE(matrix.modulated(0, ParamId::TrackVolume));

    // Pressed again during a chosen fade: the weight comes back at the rise rate, not at once.
    for (int i = 0; i < 40; ++i)
        step(127);
    for (int i = 0; i < 20; ++i)
        step(0);
    const float faded = matrix.value(0, ParamId::TrackVolume).apply(0.0f);
    step(127);
    const float back = matrix.value(0, ParamId::TrackVolume).apply(0.0f);
    CHECK(back > faded);
    CHECK(back < 0.999f);
}

TEST_CASE("lfo stage: AT DEST follows the followed pressure (RELEASE glides it back)", "[aftertouch]")
{
    engine::mod::LfoStage lfos;
    lfos.prepare(base::kEngineRate);
    engine::mod::ModMatrix matrix;
    matrix.prepare();
    engine::mod::LfoParams p;
    p.aftertouchDestination = ParamId::TrackPan;
    p.aftertouchDepth = 63;
    lfos.setParams(0, 0, p);
    PressureFollow f;
    f.setReleaseMs(50.0f);
    engine::BlockContext ctx {};
    ctx.frames = engine::kBlockFrames;
    ctx.bpm = 120.0;
    const auto step = [&](int value) {
        f.process(pressureOf(0, value));
        lfos.process(ctx, 0, {}, matrix, nullptr, f.dest());
    };
    step(127);
    CHECK(matrix.contribution(0, ParamId::TrackPan, ModSource::Aftertouch) == Catch::Approx(1.0f));
    step(0);
    const float gliding = matrix.contribution(0, ParamId::TrackPan, ModSource::Aftertouch);
    CHECK(gliding > 0.9f);
    CHECK(gliding < 1.0f);
    for (int i = 0; i < 40; ++i) // ≈ 60 ms after the lift
        step(0);
    CHECK_FALSE(matrix.modulated(0, ParamId::TrackPan));
}

TEST_CASE("engine: the AT ATTACK / RELEASE controls reach the follower", "[aftertouch][bridge]")
{
    engine::Engine e;
    e.prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge bridge(e);
    using engine::bridge::ControlId;
    REQUIRE(bridge.control(ControlId::AftertouchAttack, 35.0f));
    REQUIRE(bridge.control(ControlId::AftertouchRelease, 500.0f));
    REQUIRE(bridge.control(ControlId::AftertouchPlaceRelease, 0.0f, false, 0, 3));
    e.processBlock();
    CHECK(e.pressureFollow().attackMs() == 35.0f);
    CHECK(e.pressureFollow().releaseMs() == 500.0f);
    CHECK(e.pressureFollow().placeReleaseMs(3) == 0.0f);
    CHECK(e.pressureFollow().placeReleaseMs(2) == -1.0f);
    CHECK(model::aftertouch::releaseMs(0) == -1);
    CHECK(model::aftertouch::releaseIndexNear(60) == 4); // 50 ms, the nearest choice
    CHECK(model::aftertouch::releaseIndexNear(0) == 1);  // INSTANT
}

TEST_CASE("ribbon: swapping and disabling a fading pad clears its routes before the next press", "[aftertouch][ribbon]")
{
    engine::mod::Ribbon ribbon;
    engine::mod::ModMatrix matrix;
    PressureFollow follow;
    ribbon.prepare(base::kEngineRate);
    follow.setReleaseMs(200.0f);
    constexpr int last = engine::kTracks - 1;
    constexpr std::uint16_t high = 1u << last;
    constexpr auto bank = model::kAftertouchMappings;
    const auto step = [&](int pressure, std::uint16_t enabled) {
        follow.process(pressureOf(last, pressure));
        ribbon.publishPadMappings(matrix, follow.held(), enabled, follow.mappingTimes());
    };

    ribbon.setItem(bank, 0, {ParamId::TrackPan, 0.0f, 1.0f});
    step(127, high);
    step(0, high);
    REQUIRE(matrix.modulated(last, ParamId::TrackPan));
    ribbon.exchangeTracks(0, last);
    matrix.exchangeTracks(0, last);
    follow.exchangeTracks(0, last);
    step(0, high);
    CHECK_FALSE(matrix.modulated(0, ParamId::TrackPan));
    CHECK_FALSE(matrix.modulated(last, ParamId::TrackPan));
    CHECK(follow.dest()[0] > 0.0f);
    CHECK(follow.held()[0] == 0.0f);

    ribbon.setItem(bank, 0, {ParamId::TrackVolume, 0.0f, 1.0f});
    step(127, 0);
    CHECK_FALSE(matrix.modulated(last, ParamId::TrackVolume));
    step(127, high);
    CHECK(matrix.value(last, ParamId::TrackVolume).apply(0.0f) == Catch::Approx(0.25f));
    step(0, 0);
    CHECK_FALSE(matrix.modulated(last, ParamId::TrackVolume));
    for (int i = 0; i < 150; ++i)
        step(0, high);
    CHECK(follow.dest()[0] == 0.0f);
    CHECK(follow.dest()[last] == 0.0f);
    step(127, high);
    CHECK(matrix.value(last, ParamId::TrackVolume).apply(0.0f) == Catch::Approx(0.25f));
}
