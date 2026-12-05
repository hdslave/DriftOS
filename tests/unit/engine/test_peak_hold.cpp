// engine::mix::PeakHold (freesp16, MIXER's peak readouts): a peak raises the hold at once, a hold not raised for 2 s
// falls 20 dB/s down to the period's peak; the engine publishes it in the UI feed over every period, so a transient
// between two UI frames is still read 2 s later.
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mix/PeakHold.h"

#include "base/rt/RealtimeContract.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace
{
float db(float lin) { return 20.0f * std::log10(lin); }
} // namespace

TEST_CASE("peak hold: held 2 s, then falling 20 dB/s to the steady peak, then silent", "[peakhold]")
{
    engine::mix::PeakHold h;
    h.setSampleRate(1000.0); // 1 frame = 1 ms: a 100-frame period = 100 ms
    float peak[engine::mix::kMeters][2] {};
    const auto period = [&](float v) {
        peak[3][0] = v;
        peak[3][1] = v / 2;
        h.period(peak, 100);
    };
    period(0.5f); // −6.02 dB
    CHECK(h.value(3, 0) == 0.5f);
    CHECK(h.value(3, 1) == 0.25f);
    for (int i = 0; i < 19; ++i) // 1.9 s of silence: held
        period(0.0f);
    CHECK(h.value(3, 0) == 0.5f);
    period(0.0f); // 2.0 s: the fall starts (one 100 ms period = 2 dB)
    CHECK(db(h.value(3, 0)) - db(0.5f) == Catch::Approx(-2.0).margin(0.01));
    period(0.0f);
    CHECK(db(h.value(3, 0)) - db(0.5f) == Catch::Approx(-4.0).margin(0.01));
    period(0.4f); // higher than the falling hold: raised, held again
    CHECK(h.value(3, 0) == 0.4f);
    for (int i = 0; i < 10; ++i)
        period(0.2f); // quieter but steady: the hold stays at its peak for 2 s …
    CHECK(h.value(3, 0) == 0.4f);
    for (int i = 0; i < 40; ++i)
        period(0.2f); // … then falls to the steady peak and stops there
    CHECK(h.value(3, 0) == 0.2f);
    for (int i = 0; i < 100; ++i) // 10 s of silence: back to nothing (−∞ on the readout)
        period(0.0f);
    CHECK(h.value(3, 0) == 0.0f);
    CHECK(h.value(0, 0) == 0.0f); // the other meters never moved
}

TEST_CASE("peak hold: the fall is exp() of the period's length at the sample rate, whatever came before", "[peakhold]")
{
    // The fall factor is kept while the period's length stays; a kept one must never serve another length or rate.
    using engine::mix::PeakHold;
    PeakHold h;
    float peak[engine::mix::kMeters][2] {};
    const auto fallOf = [](double perFrame, int frames)
    {
        volatile double x = perFrame * frames; // read at run time: the library's exp, not a folded constant
        return static_cast<float>(std::exp(x));
    };
    const auto floored = [](float v) { return v < 1e-6f ? 0.0f : v; }; // the readout's silence
    constexpr int kLong = 96000; // a period past every rate's hold time at once
    int checked = 0, falling = 0;
    std::uint32_t seed = 12345u;
    for (const double rate : {48000.0, 1000.0, 44100.0, 1000.0, 48000.0})
    {
        h.setSampleRate(rate);
        const double perFrame = -PeakHold::kFallDbPerSecond / 20.0 * 2.302585092994046 / rate;
        const int hold = static_cast<int>(PeakHold::kHoldSeconds * rate);
        // The length the last period had before the rate changed: its factor belongs to the old rate.
        peak[5][0] = 0.75f;
        h.period(peak, kLong);
        peak[5][0] = 0.0f;
        h.period(peak, kLong);
        REQUIRE(h.value(5, 0) == floored(0.75f * fallOf(perFrame, kLong)));
        for (int i = 0; i < 600; ++i)
        {
            seed = seed * 1664525u + 1013904223u;
            const int frames = 1 + static_cast<int>((seed >> 8) % 4096u);
            peak[5][0] = 0.75f;
            h.period(peak, 64); // raised
            peak[5][0] = 0.0f;
            h.period(peak, hold); // a hold time later: the first fall
            const float first = floored(0.75f * fallOf(perFrame, hold));
            REQUIRE(h.value(5, 0) == first);
            h.period(peak, frames);
            const float second = floored(first * fallOf(perFrame, frames));
            REQUIRE(h.value(5, 0) == second);
            h.period(peak, frames); // the same length again: the kept factor
            const float third = floored(second * fallOf(perFrame, frames));
            REQUIRE(h.value(5, 0) == third);
            ++checked;
            falling += third > 0.0f ? 1 : 0;
        }
        h.period(peak, kLong); // the next rate starts from this length
    }
    CHECK(checked == 3000);
    CHECK(falling > 2000); // most cases end above the readout's silence: the factors themselves were compared
}

TEST_CASE("peak hold: the engine's UI feed holds a peak after the period's peak is gone", "[peakhold]")
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig {});
    auto b = std::make_unique<engine::bridge::EngineBridge>(*e);
    auto* buf = dsp::allocateSampleBuffer(44100, 2, 44100.0);
    for (int c = 0; c < 2; ++c)
    {
        float* x = dsp::writableChannel(buf, c);
        for (int i = 0; i < 44100; ++i)
            x[i] = 0.25f * std::sin(0.031f * static_cast<float>(i));
    }
    const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0});
    b->installSample(0, 0, buf);
    b->setParam(params::ParamId::PlaybackLoop, scope, 1.0f);
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    const auto run = [&](double seconds) {
        const int blocks = static_cast<int>(seconds * 44100.0 / engine::kBlockFrames);
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            base::rt::ScopedRealtimeThread rt;
            e->process(io);
        }
    };
    run(0.01);
    engine::notes::LiveNote n;
    n.pad = 0;
    n.track = 0;
    n.velocity = 127;
    b->postNote(n);
    run(0.3);
    const float held = e->uiFeed().peakHold[0][0];
    REQUIRE(held > 0.05f);
    b->setParam(params::ParamId::TrackVolume, scope, 0.0f); // the fader down: silence
    run(1.5);
    CHECK(e->uiFeed().peak[0][0] < 1e-4f);                         // the period's peak is gone …
    CHECK(e->uiFeed().peakHold[0][0] == Catch::Approx(held).epsilon(0.05)); // … the readout holds it
    run(2.5); // 4 s after: 2 s held, then 2 s × 20 dB/s ≈ −40 dB
    CHECK(e->uiFeed().peakHold[0][0] < held * 0.02f);
    b.reset();
    e.reset();
    dsp::freeSampleBuffer(buf);
}
