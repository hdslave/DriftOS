// The engine skeleton (engine/Engine, plan §5.1): the period adapter (any period, inputs exactly one block late),
// a THRU track end to end (input stage → source → strip → master → output router → the logical MAIN port), the
// transport advancing through the block, the real-time contract, and dsp_threads = 1 ≡ dsp_threads = 0 on the
// whole engine.
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "fx/EffectRegistryOrder.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

using engine::AudioIO;
using engine::Engine;
using engine::kBlockFrames;

namespace
{
float inputAt(std::int64_t f) { return 0.25f * std::sin(0.01f * static_cast<float>(f)) + 0.001f; }

std::unique_ptr<Engine> makeEngine()
{
    auto e = std::make_unique<Engine>();
    engine::EngineConfig cfg;
    e->prepare(cfg);
    return e;
}

void thru(Engine& e, int track, int code = model::input::kCodeLine)
{
    e.router().setTrackParam(0, track, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Thru));
    e.router().setTrackParam(0, track, engine::notes::TrackField::Input, static_cast<float>(code));
}

// Runs `frames` device frames in periods of `period` with the LINE IN ramp; returns MAIN L.
std::vector<float> run(Engine& e, std::int64_t frames, int period, std::int64_t& pos)
{
    std::vector<float> outMain;
    std::vector<float> inL(static_cast<std::size_t>(period)), inR(static_cast<std::size_t>(period));
    std::vector<float> oL(static_cast<std::size_t>(period)), oR(static_cast<std::size_t>(period));
    std::vector<float> oPh(static_cast<std::size_t>(period));
    std::array<const float*, 2> in {inL.data(), inR.data()};
    std::array<float*, Engine::kOutputs> out {};
    out[0] = oL.data();
    out[1] = oR.data();
    while (frames > 0)
    {
        const int n = static_cast<int>(std::min<std::int64_t>(frames, period));
        for (int i = 0; i < n; ++i)
            inL[static_cast<std::size_t>(i)] = inR[static_cast<std::size_t>(i)] = inputAt(pos + i);
        AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = n;
        {
            base::rt::ScopedRealtimeThread rt;
            e.process(io);
        }
        outMain.insert(outMain.end(), oL.begin(), oL.begin() + n);
        pos += n;
        frames -= n;
    }
    return outMain;
}
} // namespace

TEST_CASE("engine.silence: a prepared engine is silent and real-time safe for every period", "[engine][skeleton]")
{
    auto e = makeEngine();
    for (int period : {1, 32, 64, 100, 256, 1000, Engine::kMaxPeriod})
    {
        std::vector<float> out(static_cast<std::size_t>(period), 1.0f);
        std::array<float*, Engine::kOutputs> outs {};
        outs[0] = out.data();
        AudioIO io;
        io.out = outs.data();
        io.numOut = Engine::kOutputs;
        io.frames = period;
        {
            base::rt::ScopedRealtimeThread rt;
            e->process(io);
        }
        INFO("period " << period);
        for (float v : out)
            REQUIRE(v == 0.0f);
    }
    CHECK(e->blocks() > 0);
}

TEST_CASE("engine.thru: LINE IN through a THRU track reaches MAIN exactly one block late, for any period",
          "[engine][skeleton]")
{
    for (int period : {64, 256, 100, 37, 2048})
    {
        INFO("period " << period);
        auto e = makeEngine();
        thru(*e, 0);
        std::int64_t pos = 0;
        const auto main = run(*e, 20000, period, pos);
        // After the THRU fade-in (88 samples) and the input latency: output frame f = input frame f − 64.
        for (std::int64_t f = 4096; f < 20000; ++f)
            REQUIRE(main[static_cast<std::size_t>(f)] == inputAt(f - kBlockFrames));
        CHECK((e->buffers().activeTracks & 1u) != 0);
    }
}

TEST_CASE("engine.thru: a channel returning mid-block leaves its missing frames silent", "[engine][skeleton]")
{
    auto e = makeEngine();
    thru(*e, 0);
    std::array<float, kBlockFrames> input {}, left {}, right {};
    input.fill(0.375f);
    std::array<const float*, 2> in {input.data(), input.data()};
    std::array<float*, 2> out {left.data(), right.data()};
    AudioIO io;
    io.in = in.data();
    io.numIn = 2;
    io.out = out.data();
    io.numOut = 2;
    auto render = [&](int frames, bool hasLeft) {
        io.frames = frames;
        in[0] = hasLeft ? input.data() : nullptr;
        base::rt::ScopedRealtimeThread rt;
        e->process(io);
    };

    // Fill both input buffers and let THRU finish fading in.
    for (int i = 0; i < 8; ++i)
        render(kBlockFrames, true);
    REQUIRE(left.front() == input.front());
    REQUIRE(right.front() == input.front());

    for (int gap : {1, kBlockFrames / 2, kBlockFrames - 1})
    {
        CAPTURE(gap);
        render(gap, false);
        render(kBlockFrames - gap, true);
        render(kBlockFrames, true); // MAIN plays the preceding block
        for (int i = 0; i < kBlockFrames; ++i)
        {
            CHECK(left[static_cast<std::size_t>(i)] == (i < gap ? 0.0f : input.front()));
            CHECK(right[static_cast<std::size_t>(i)] == input.front());
        }
        render(kBlockFrames, true); // refill the split block's buffer
    }
}

TEST_CASE("engine.transport: PLAY advances the block PPQ at the tempo", "[engine][skeleton]")
{
    auto e = makeEngine();
    e->transport().setTempo(120.0);
    e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    for (int i = 0; i < 100; ++i)
        e->processBlock();
    CHECK(e->context().playing);
    const double expect = 99.0 * kBlockFrames * 120.0 / 60.0 / 44100.0;
    CHECK(e->context().ppqStart == Catch::Approx(expect).margin(1e-9));
    e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 0.0});
    e->processBlock();
    e->processBlock();
    CHECK_FALSE(e->context().playing);
}

TEST_CASE("engine.forkjoin: the whole engine renders bit-identically with a dsp helper", "[engine][skeleton][forkjoin]")
{
    auto a = makeEngine();
    auto b = makeEngine();
    engine::parallel::ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    b->setForkJoin(&fj);
    for (auto* e : {a.get(), b.get()})
        for (int t = 0; t < engine::kTracks; t += 3)
        {
            thru(*e, t, t % 2 == 0 ? model::input::kCodeLine : model::input::kCodeLineL);
            engine::mix::StripParams p;
            p.volume = static_cast<std::uint8_t>(50 + 4 * t);
            p.pan = static_cast<std::int8_t>(7 * t - 50);
            e->mixer().setStrip(0, t, p, 0);
        }
    std::int64_t pa = 0, pb = 0;
    const auto oa = run(*a, 30000, 256, pa);
    const auto ob = run(*b, 30000, 256, pb);
    fj.stop();
    helper.join();
    REQUIRE(oa.size() == ob.size());
    CHECK(std::memcmp(oa.data(), ob.data(), sizeof(float) * oa.size()) == 0);
    CHECK(fj.forks() > 0);
    float peak = 0.0f;
    for (float v : oa)
        peak = std::max(peak, std::fabs(v));
    CHECK(peak > 0.1f);
}

TEST_CASE("engine.heard: a pad hit's heard frame is the device clock's frame less the output latency",
          "[engine][skeleton]")
{
    auto e = makeEngine();
    CHECK(e->heardOffset(123456789) == 0); // no device clock yet (synthetic time): no compensation
    constexpr int kPeriod = 256, kLatency = 1024;
    constexpr std::int64_t kStart = 5'000'000'000;
    const double nsPerFrame = 1e9 / 44100.0;
    std::vector<float> l(kPeriod), r(kPeriod);
    std::array<float*, Engine::kOutputs> outs {};
    outs[0] = l.data();
    outs[1] = r.data();
    std::int64_t lastWake = 0;
    for (int p = 0; p < 64; ++p)
    {
        AudioIO io;
        io.out = outs.data();
        io.numOut = Engine::kOutputs;
        io.frames = kPeriod;
        io.timeNs = lastWake = kStart + std::llround(p * kPeriod * nsPerFrame);
        io.outputLatencyFrames = kLatency;
        e->process(io);
    }
    // Now (the next block starts the next period): the frame heard is the latency back.
    CHECK(e->heardOffset(0) == -kLatency);
    // A hit at the last callback's wake-up: one period earlier still.
    CHECK(std::abs(e->heardOffset(lastWake) - (-kLatency - kPeriod)) <= 1);
    CHECK(e->heardOffset(lastWake - 2'000'000'000) == -Engine::kMaxHeardLag); // 2 s back: clamped
}

TEST_CASE("engine.direct: whole aligned blocks written straight to the device equal the copied path, every output",
          "[engine][skeleton]")
{
    // The same THRU set-up run in 64-frame periods (every block direct), in 37-frame periods (never direct) and in a
    // mixed sequence that drops in and out of alignment; with some outputs absent (null) and fewer than kOutputs.
    struct Outputs
    {
        std::vector<std::vector<float>> all = std::vector<std::vector<float>>(Engine::kOutputs);
    };
    auto runAll = [](const std::vector<int>& periods, int numOut, bool someNull)
    {
        auto e = makeEngine();
        for (int t = 0; t < engine::kTracks; t += 2)
        {
            thru(*e, t, t % 4 == 0 ? model::input::kCodeLine : model::input::kCodeLineL);
            e->outputs().set(engine::mix::RoutingParam::DirectAssign,
                             base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {t}),
                             static_cast<float>(1 + t / 2));
        }
        Outputs got;
        std::vector<std::vector<float>> buf(Engine::kOutputs, std::vector<float>(Engine::kMaxPeriod, 9.0f));
        std::vector<float> inL(Engine::kMaxPeriod), inR(Engine::kMaxPeriod);
        std::array<const float*, 2> in {inL.data(), inR.data()};
        std::int64_t pos = 0;
        std::size_t k = 0;
        while (pos < 12000)
        {
            const int n = periods[k++ % periods.size()];
            for (int i = 0; i < n; ++i)
                inL[static_cast<std::size_t>(i)] = inR[static_cast<std::size_t>(i)] = inputAt(pos + i);
            std::array<float*, Engine::kOutputs> out {};
            for (int c = 0; c < Engine::kOutputs; ++c)
            {
                auto& b = buf[static_cast<std::size_t>(c)];
                std::fill(b.begin(), b.end(), 9.0f); // every frame handed out must be written
                out[static_cast<std::size_t>(c)] = someNull && c % 3 == 2 ? nullptr : b.data();
            }
            AudioIO io;
            io.in = in.data();
            io.numIn = 2;
            io.out = out.data();
            io.numOut = numOut;
            io.frames = n;
            {
                base::rt::ScopedRealtimeThread rt;
                e->process(io);
            }
            for (int c = 0; c < numOut; ++c)
                if (out[static_cast<std::size_t>(c)] != nullptr)
                {
                    auto& b = buf[static_cast<std::size_t>(c)];
                    got.all[static_cast<std::size_t>(c)].insert(got.all[static_cast<std::size_t>(c)].end(), b.begin(),
                                                                b.begin() + n);
                }
            pos += n;
        }
        return got;
    };
    for (const bool someNull : {false, true})
        for (const int numOut : {Engine::kOutputs, 2})
        {
            INFO("numOut " << numOut << " someNull " << someNull);
            const auto direct = runAll({64}, numOut, someNull);
            const auto copied = runAll({37}, numOut, someNull);
            const auto mixed = runAll({64, 37, 27, 128, 100, 64, 192, 1}, numOut, someNull);
            bool heard = false, heardDirect = false;
            for (int c = 0; c < numOut; ++c)
            {
                if (someNull && c % 3 == 2)
                    continue; // absent: nothing recorded
                INFO("output " << c);
                const auto& d = direct.all[static_cast<std::size_t>(c)];
                const auto& p = copied.all[static_cast<std::size_t>(c)];
                const auto& m = mixed.all[static_cast<std::size_t>(c)];
                const auto len = std::min({d.size(), p.size(), m.size()});
                REQUIRE(len >= 12000);
                CHECK(std::memcmp(d.data(), p.data(), sizeof(float) * len) == 0);
                CHECK(std::memcmp(d.data(), m.data(), sizeof(float) * len) == 0);
                const bool channelHeard = std::any_of(d.begin(), d.begin() + static_cast<std::ptrdiff_t>(len),
                                                      [](float sample) { return sample != 0.0f; });
                heard |= channelHeard;
                heardDirect |= c >= engine::kDirectFirst && channelHeard;
            }
            CHECK(heard);
            CHECK(heardDirect == (numOut == Engine::kOutputs));
        }
}

TEST_CASE("engine.synth_audio_in: an EXTERNAL MIDI track plays LINE IN through its strip; its inserts stay on",
          "[engine][synthInput]")
{
    auto e = makeEngine();
    e->router().setTrackParam(0, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::As1));
    e->router().setTrackParam(0, 0, engine::notes::TrackField::SynthInput,
                              static_cast<float>(model::input::kSynthInputStereo));
    e->router().setTrackParam(0, 1, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Midi));
    const int delay = ::fx::typeIndexOf(e->fx().types(::fx::SlotKind::Insert), "delay");
    REQUIRE(delay >= 0);
    std::int64_t pos = 0;
    run(*e, 4096, kBlockFrames, pos);
    // The synth's audio reaches MAIN one block late, as a THRU track's does.
    const auto main = run(*e, 4096, kBlockFrames, pos);
    for (std::int64_t f = 0; f < 4096; ++f)
        REQUIRE(main[static_cast<std::size_t>(f)] == inputAt(4096 + f - kBlockFrames));
    // An insert on it runs (DEVICE CHAIN); a MIDI track's stays disabled (FX-002).
    e->fx().setType(engine::fxbank::insertSlot(0, 0), delay);
    e->fx().setType(engine::fxbank::insertSlot(1, 0), delay);
    run(*e, 1024, kBlockFrames, pos);
    CHECK_FALSE(e->fx().slot(engine::fxbank::insertSlot(0, 0)).disabled());
    CHECK(e->fx().slot(engine::fxbank::insertSlot(1, 0)).disabled());
    // And the delay is heard on the synth's audio, with its knobs up: MAIN is no longer the plain input.
    for (int k = 0; k < 6; ++k)
        e->fx().setKnob(engine::fxbank::insertSlot(0, 0), delay, k, 0.7f);
    const auto start = pos;
    const auto wet = run(*e, 48000, kBlockFrames, pos);
    std::int64_t changed = 0;
    for (std::int64_t f = 0; f < 48000; ++f)
        changed += wet[static_cast<std::size_t>(f)] != inputAt(start + f - kBlockFrames) ? 1 : 0;
    CHECK(changed > 1000);
}
