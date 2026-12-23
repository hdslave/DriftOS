// engine::mix::PeakHold (freesp16, MIXER's peak readouts): a peak raises the hold at once, a hold not raised for 2 s
// falls 20 dB/s down to the period's peak; the engine publishes it in the UI feed over every period, so a transient
// between two UI frames is still read 2 s later.
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mix/PeakCarry.h"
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

TEST_CASE("peak carry: every peak is in the next snapshot the UI takes, and in no later one", "[peakhold]")
{
    engine::mix::PeakCarry<2> carry;
    carry.setSampleRate(44100.0);
    std::uint32_t seed = 4242u;
    const auto random = [&seed]
    {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / 16777216.0f;
    };
    bool taken = false;
    float highest = 0.0f;
    int looks = 0;
    for (int period = 0; period < 20000; ++period)
    {
        const float in = random() * random();
        float peak[2][2] {{in, 0.5f * in}, {0.0f, 0.0f}};
        carry.period(peak, taken, 64);
        highest = taken ? in : std::max(highest, in);
        REQUIRE(peak[0][0] == highest); // since the last look, the period after it first
        REQUIRE(peak[0][1] == 0.5f * highest);
        REQUIRE(peak[1][0] == 0.0f);
        taken = period % 11 == 10; // 16 ms of 64-frame periods
        looks += taken ? 1 : 0;
    }
    CHECK(looks > 1800);
    // Nobody looks for longer than a quarter of a second: the sound of then is forgotten.
    float loud[2][2] {{0.9f, 0.9f}, {0.9f, 0.9f}};
    carry.period(loud, true, 64);
    for (int i = 0; i < 11025 / 64 + 2; ++i)
    {
        float quiet[2][2] {{0.1f, 0.1f}, {0.1f, 0.1f}};
        carry.period(quiet, false, 64);
        loud[0][0] = quiet[0][0];
    }
    CHECK(loud[0][0] == 0.1f);
}

TEST_CASE("peak carry: the engine's bars miss no peak between two UI frames", "[peakhold]")
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig {});
    auto b = std::make_unique<engine::bridge::EngineBridge>(*e);
    auto* buf = dsp::allocateSampleBuffer(44100, 2, 44100.0);
    for (int c = 0; c < 2; ++c) // a click every 2000 frames, each its own height, silence between them
        for (int i = 0; i < 44100; ++i)
            dsp::writableChannel(buf, c)[i] = i % 2000 == 900 ? 0.2f + 0.03f * static_cast<float>(i / 2000) : 0.0f;
    const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0});
    b->installSample(0, 0, buf);
    b->setParam(params::ParamId::PlaybackLoop, scope, 1.0f);
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    const auto block = [&]
    {
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames; // the unit's period
        base::rt::ScopedRealtimeThread rt;
        e->process(io);
        float peak = 0.0f;
        for (const float x : bufs[0])
            peak = std::max(peak, std::abs(x));
        return peak;
    };
    engine::notes::LiveNote n;
    n.velocity = 127;
    b->postNote(n);
    float heard = 0.0f, missed = 0.0f;
    int clicks = 0;
    for (int period = 1; period <= 6000; ++period)
    {
        heard = std::max(heard, block());
        if (period % 11 != 0)
            continue;
        const auto feed = e->uiFeed(); // a UI frame
        e->peaksTaken(feed);
        const float shown = feed.peak[engine::mix::kMeterMaster][0];
        clicks += heard > 0.1f ? 1 : 0;
        missed = std::max(missed, std::abs(shown - heard));
        heard = 0.0f;
    }
    CHECK(clicks > 100);
    CHECK(missed < 1e-4f);
    b.reset();
    e.reset();
    dsp::freeSampleBuffer(buf);
}

TEST_CASE("ui feed: a block in which half the rack starts a note leaves its feed to the next one, and loses nothing",
          "[peakhold]")
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig {});
    auto b = std::make_unique<engine::bridge::EngineBridge>(*e);
    auto* buf = dsp::allocateSampleBuffer(48, 2, 44100.0); // shorter than a block: only the first block sounds
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < 48; ++i)
            dsp::writableChannel(buf, c)[i] = i == 20 ? 0.05f : 0.0f;
    for (int t = 0; t < engine::kTracks; ++t)
        b->installSample(0, t, buf);
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(4 * engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    // One period of `frames` in which `notes` tracks start a note; its peak.
    const auto period = [&](int notes, int frames = engine::kBlockFrames)
    {
        for (int t = 0; t < notes; ++t)
        {
            engine::notes::LiveNote n;
            n.track = static_cast<std::uint8_t>(t);
            n.velocity = 127;
            b->postNote(n);
        }
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = frames;
        {
            base::rt::ScopedRealtimeThread rt;
            e->process(io);
        }
        float peak = 0.0f;
        for (int i = 0; i < frames; ++i)
            peak = std::max(peak, std::abs(bufs[0][static_cast<std::size_t>(i)]));
        return peak;
    };
    for (int i = 0; i < 4; ++i)
        period(0);
    const auto quiet = e->uiFeed();
    e->peaksTaken(quiet);

    const float loud = period(8);
    REQUIRE(loud > 0.1f);
    CHECK(e->uiFeed().publishes == quiet.publishes); // held
    CHECK(e->uiFeed().blocks == quiet.blocks);
    const float after = period(0);
    REQUIRE(after < loud);
    const auto both = e->uiFeed();
    CHECK(both.publishes == quiet.publishes + 1);
    CHECK(both.blocks == quiet.blocks + 2);
    CHECK(both.peak[engine::mix::kMeterMaster][0] == Catch::Approx(loud).margin(1e-6f));
    for (int t = 0; t < engine::kTracks; ++t)
        CHECK(static_cast<std::uint16_t>(both.trackHits[static_cast<std::size_t>(t)] -
                                         quiet.trackHits[static_cast<std::size_t>(t)]) == (t < 8 ? 1 : 0));

    period(7); // not half the rack
    CHECK(e->uiFeed().publishes == both.publishes + 1);
    for (int i = 0; i < 6; ++i) // crowded blocks in a row: every other one publishes
    {
        const auto before = e->uiFeed().publishes;
        period(engine::kTracks);
        CHECK(e->uiFeed().publishes == before + (i % 2 == 0 ? 0u : 1u));
    }
    const auto longer = e->uiFeed().publishes;
    period(engine::kTracks, 4 * engine::kBlockFrames); // a longer device period always publishes
    CHECK(e->uiFeed().publishes == longer + 1);
    // Half a block at a time: the call that renders the crowded block holds, the next one publishes without a block.
    period(0, engine::kBlockFrames / 2);
    period(0, engine::kBlockFrames / 2);
    const auto half = e->uiFeed().publishes;
    period(engine::kTracks, engine::kBlockFrames / 2);
    CHECK(e->uiFeed().publishes == half);
    period(0, engine::kBlockFrames / 2);
    CHECK(e->uiFeed().publishes == half + 1);
    b.reset();
    e.reset();
    dsp::freeSampleBuffer(buf);
}

TEST_CASE("idle mixer ages the empty collection window before the first peak", "[peakhold][idle]")
{
    engine::mix::PeakCarry<1> c;
    c.setSampleRate(1000.0);
    float peaks[1][2] {};
    for (int i = 0; i < 3; ++i)
        c.period(peaks, false, 64, true);
    peaks[0][0] = 0.5f;
    c.period(peaks, false, 64);
    REQUIRE(peaks[0][0] == 0.5f);
    peaks[0][0] = 0.0f;
    c.period(peaks, false, 64); // 256 frames since the start of the 250-frame window
    CHECK(peaks[0][0] == 0.0f);
}

TEST_CASE("idle UI publishes meter controls and the final closed snapshot", "[peakhold][idle]")
{
    using Field = engine::mix::MasterMeterField;
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig {});
    const auto period = [&] {
        engine::AudioIO io {};
        io.frames = engine::kBlockFrames;
        e->process(io);
        return e->uiFeed();
    };
    auto& meter = e->masterMeter();
    const auto start = period();
    for (int i = 0; i < 32; ++i)
        period();
    meter.setField(Field::Pause, 1.0f);
    meter.setField(Field::Reset, 1.0f);
    const auto changed = period();
    REQUIRE(changed.meter.paused);
    REQUIRE(changed.meter.resets == start.meter.resets + 1);
    CHECK(changed.blocks == start.blocks + 33);
    CHECK(changed.publishes == start.publishes + 33);
    meter.setField(Field::Active, 1.0f);
    REQUIRE(period().meter.active);
    meter.setField(Field::Active, 0.0f);
    CHECK_FALSE(period().meter.active);
    CHECK_FALSE(period().meter.active);
    CHECK(period().meter.paused);
}
