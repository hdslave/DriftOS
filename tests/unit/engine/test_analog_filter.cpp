// The analog filter slot (engine/afs/AnalogFilterSlot) in the whole engine: MASTER through the loop (the send carries
// the master, the return replaces MAIN), the pass-through without a loop, a track point that renders while its source
// is silent, the latency measurement over a simulated loop, and the stock settings' mapping (scene image).
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/scene/SceneImage.h"
#include "fx/EffectRegistryOrder.h"
#include "model/Scene.h"
#include "unit/engine/MixerTestUtil.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <vector>

using engine::AudioIO;
using engine::Engine;
using engine::kBlockFrames;
using engine::afs::AfsConfig;

namespace
{
constexpr float kReturn = 0.125f; // a constant return: the loop's output
float inputAt(std::int64_t f) { return 0.25f * std::sin(0.01f * static_cast<float>(f)) + 0.001f; }

std::unique_ptr<Engine> makeEngine(const AfsConfig& afs)
{
    auto e = std::make_unique<Engine>();
    e->prepare({});
    engine::scene::SceneImage im; // scene 1 with the analog filter's settings (the slot follows the current scene)
    im.afs = afs;
    e->installScene(im);
    return e;
}

void thru(Engine& e, int track)
{
    e.router().setTrackParam(0, track, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Thru));
    e.router().setTrackParam(0, track, engine::notes::TrackField::Input, static_cast<float>(model::input::kCodeLine));
}

struct Run
{
    std::vector<float> main, send;
};

// `frames` device frames in periods of `period`: LINE IN = inputAt, the return = kReturn when `loop` (with the FILTER
// SEND port), else no return input and no send port.
Run run(Engine& e, std::int64_t frames, int period, bool loop, bool transportHealthy = true,
        float returnValue = kReturn)
{
    Run out;
    std::vector<float> inL(static_cast<std::size_t>(period)), inR(inL), ret(inL.size(), returnValue);
    std::vector<float> oL(inL.size()), oR(inL.size()), sL(inL.size()), sR(inL.size());
    std::array<const float*, 4> in {inL.data(), inR.data(), ret.data(), ret.data()};
    std::array<float*, Engine::kOutputs> outs {};
    outs[0] = oL.data();
    outs[1] = oR.data();
    constexpr int fs = 2 * static_cast<int>(engine::OutPort::FilterSend);
    if (loop)
    {
        outs[fs] = sL.data();
        outs[fs + 1] = sR.data();
    }
    std::int64_t pos = 0;
    while (pos < frames)
    {
        const int n = static_cast<int>(std::min<std::int64_t>(frames - pos, period));
        for (int i = 0; i < n; ++i)
            inL[static_cast<std::size_t>(i)] = inR[static_cast<std::size_t>(i)] = inputAt(pos + i);
        AudioIO io;
        io.in = in.data();
        io.numIn = loop ? 4 : 2;
        io.out = outs.data();
        io.numOut = Engine::kOutputs;
        io.frames = n;
        io.filterTransportHealthy = transportHealthy;
        {
            base::rt::ScopedRealtimeThread rt;
            e.process(io);
        }
        out.main.insert(out.main.end(), oL.begin(), oL.begin() + n);
        out.send.insert(out.send.end(), sL.begin(), sL.begin() + n);
        pos += n;
    }
    return out;
}
} // namespace

TEST_CASE("afs: a bad POST FX insert is isolated before the physical filter send", "[afs][mixer]")
{
    struct Fault final : engine::mix::BusInsert
    {
        void process(float* l, float*) noexcept override { l[10] = std::numeric_limits<float>::infinity(); }
    } fx;
    mixertest::Rig rig;
    engine::afs::AnalogFilterSlot filter;
    std::array<float, kBlockFrames> ret{};
    ret.fill(kReturn);
    filter.setConfig({.active = true, .track = 0, .postFx = true});
    filter.beginBlock(true, ret.data(), ret.data());
    filter.prepare(base::kEngineRate);
    filter.beginBlock(true, ret.data(), ret.data());
    rig.hooks.insert[0] = &fx;
    REQUIRE(filter.wrapHooks(rig.hooks, rig.m()) == 1);
    rig.dc(3, 0.25f);
    CHECK(filter.loop().sendL()[9] == 0.25f);
    CHECK(filter.loop().sendL()[10] == 0.0f);
    CHECK(filter.loop().sendR()[10] == 0.25f);
    CHECK(rig.b->master.l[10] == 0.25f + kReturn);
    CHECK(rig.m().invalidSamples()[0] == 1);
}

TEST_CASE("afs.engine: MASTER through the loop: the send carries the master, the return replaces MAIN", "[engine][afs]")
{
    for (int period : {64, 256, 100})
    {
        INFO("period " << period);
        auto e = makeEngine({.active = true, .track = -1});
        thru(*e, 0);
        const auto r = run(*e, 20000, period, true);
        for (std::int64_t f = 8192; f < 20000; ++f)
        {
            REQUIRE(r.main[static_cast<std::size_t>(f)] == kReturn);
            REQUIRE(r.send[static_cast<std::size_t>(f)] == inputAt(f - kBlockFrames)); // LINE IN, one block late
        }
        const auto feed = e->uiFeed();
        CHECK(feed.afsLoop);
        CHECK(feed.afsLooping);
        CHECK(e->analogFilter().route() == engine::afs::Route::Master);
    }
}

TEST_CASE("afs.engine: transport loss fades to dry while the send continues, then re-primes", "[engine][afs]")
{
    for (int track : {-1, 0})
        for (bool post : {false, true})
        {
            auto e = makeEngine({.active = true, .track = static_cast<std::int8_t>(track), .postFx = post});
            thru(*e, 0);
            // A deliberately silent return with a live send must remain silent even after a long quiet passage.
            auto quiet = run(*e, 4096, 64, true, true, 0);
            REQUIRE(quiet.main.back() == 0);
            REQUIRE(std::abs(quiet.send.back()) > 0.001f);
            auto single = run(*e, 64, 64, true, false, 0);
            REQUIRE(single.main.back() == 0);
            run(*e, 64, 64, true, true, 0);
            auto loss = run(*e, 1024, 64, true, false, 0);
            REQUIRE(loss.main[64] == Catch::Approx(loss.send[64] / 128).margin(1e-6));
            for (std::size_t i = 256; i < loss.main.size(); ++i)
                REQUIRE(loss.main[i] == Catch::Approx(loss.send[i]).margin(1e-6));
            auto returning = run(*e, 8 * 64, 64, true, true, kReturn);
            REQUIRE(returning.main.back() == Catch::Approx(returning.send.back()).margin(1e-6));
            // A loss during the fill resets it. The wet signal enters only after a continuous clean window.
            run(*e, 64, 64, true, false, 0);
            returning = run(*e, 20 * 64, 64, true, true, kReturn);
            REQUIRE(returning.main[14 * 64] == Catch::Approx(returning.send[14 * 64]).margin(1e-6));
            REQUIRE(returning.main.back() == Catch::Approx(kReturn).margin(1e-6));

            e->setPatternMask(0, 0, false, 1); // mute the only dry source
            e->mixer().setPatternMuteSolo(1, 0);
            auto muted = run(*e, 1024, 64, true, false, 0);
            REQUIRE(std::all_of(muted.main.end() - 64, muted.main.end(), [](float x) { return x == 0; }));
        }
}

TEST_CASE("afs.engine: without a loop (no send port, no return) ACTIVE passes the master through", "[engine][afs]")
{
    auto e = makeEngine({.active = true, .track = -1});
    thru(*e, 0);
    const auto r = run(*e, 20000, 256, false);
    for (std::int64_t f = 8192; f < 20000; ++f)
        REQUIRE(r.main[static_cast<std::size_t>(f)] == inputAt(f - kBlockFrames));
    CHECK_FALSE(e->uiFeed().afsLoop);
    CHECK_FALSE(e->uiFeed().afsLooping);
    CHECK(e->analogFilter().active());
}

TEST_CASE("afs.engine: 8CH: MASTER filters OUT 1-2 (its tracks), not the master bus or another pair", "[engine][afs]")
{
    // In 8CH OUT 1-2 carries only the tracks assigned to it, never the master bus; the filter is wired to OUT 1-2, so
    // its MASTER point is OUT 1-2 there (issue #26: the filter did nothing on OUT 1-2 in 8CH).
    for (bool active : {true, false})
    {
        INFO("ACTIVE " << active);
        auto e = std::make_unique<Engine>();
        engine::EngineConfig cfg;
        cfg.topology.outputs = static_cast<std::uint8_t>(cfg.topology.outputs | engine::bit(engine::OutPort::Out34));
        e->prepare(cfg);
        engine::scene::SceneImage im;
        im.afs = {.active = active, .track = -1};
        im.assignMode = model::AssignMode::EightChannel;
        im.tracks[1].outAssign = 2; // TRACK 2 → OUT 3-4; TRACK 1 "--" = OUT 1-2
        e->installScene(im);
        thru(*e, 0);
        thru(*e, 1);
        constexpr int kN = kBlockFrames;
        std::vector<float> inL(kN), ret(kN, kReturn);
        std::array<std::vector<float>, Engine::kOutputs> o;
        for (auto& c : o)
            c.assign(kN, 0.0f);
        std::array<const float*, 4> in {inL.data(), inL.data(), ret.data(), ret.data()};
        std::array<float*, Engine::kOutputs> outs {};
        constexpr int fs = 2 * static_cast<int>(engine::OutPort::FilterSend);
        for (int c : {0, 1, 2, 3, fs, fs + 1})
            outs[static_cast<std::size_t>(c)] = o[static_cast<std::size_t>(c)].data();
        for (std::int64_t pos = 0; pos < 20000; pos += kN)
        {
            for (int i = 0; i < kN; ++i)
                inL[static_cast<std::size_t>(i)] = inputAt(pos + i);
            AudioIO io;
            io.in = in.data();
            io.numIn = 4;
            io.out = outs.data();
            io.numOut = Engine::kOutputs;
            io.frames = kN;
            {
                base::rt::ScopedRealtimeThread rt;
                e->process(io);
            }
            if (pos < 8192)
                continue;
            for (int i = 0; i < kN; ++i)
            {
                const float dry = inputAt(pos + i - kBlockFrames); // LINE IN, one block late
                REQUIRE(o[0][static_cast<std::size_t>(i)] == (active ? kReturn : dry)); // OUT 1-2: the filter's
                REQUIRE(o[2][static_cast<std::size_t>(i)] == dry);                      // OUT 3-4: dry
                if (active)
                    REQUIRE(o[fs][static_cast<std::size_t>(i)] == dry); // the send: OUT 1-2's track only
            }
        }
        CHECK(e->uiFeed().afsLooping == active);
    }
}

TEST_CASE("afs.engine: a track point (POST FX) renders the return while the track's source is silent", "[engine][afs]")
{
    auto e = makeEngine({.active = true, .track = 2, .postFx = true}); // TRACK 3: a sample track without a sample
    const auto r = run(*e, 20000, 256, true);
    for (std::int64_t f = 8192; f < 20000; ++f)
    {
        REQUIRE(r.main[static_cast<std::size_t>(f)] == kReturn); // the track's strip: centre, volume 100 (unity)
        REQUIRE(r.send[static_cast<std::size_t>(f)] == 0.0f);   // the track itself is silent
    }
    CHECK((e->buffers().activeTracks & (1u << 2)) != 0);
    CHECK(e->analogFilter().route() == engine::afs::Route::TrackPostFx);
}

TEST_CASE("afs.engine: a scene switch follows the scene's settings; ACTIVE off is bit-transparent", "[engine][afs]")
{
    auto e = makeEngine({});
    thru(*e, 0);
    const auto r = run(*e, 8192, 256, true);
    for (std::int64_t f = 4096; f < 8192; ++f)
    {
        REQUIRE(r.main[static_cast<std::size_t>(f)] == inputAt(f - kBlockFrames));
        REQUIRE(r.send[static_cast<std::size_t>(f)] == 0.0f);
    }
    CHECK_FALSE(e->uiFeed().afsLooping);
    engine::scene::SceneImage im; // the current scene's settings change: the slot dips to the loop
    im.afs = {.active = true, .track = -1};
    e->installScene(im);
    thru(*e, 0);
    const auto after = run(*e, 8192, 256, true);
    CHECK(after.main.back() == kReturn);
    CHECK(e->uiFeed().afsLooping);
}

TEST_CASE("afs.loop: MEASURE finds the loop's latency (its own plus the engine's input block)", "[engine][afs]")
{
    constexpr int kDelay = 300; // the loop's own latency in frames
    auto e = makeEngine({.active = true, .track = -1});
    std::vector<float> sentL, ret(kBlockFrames), sL(kBlockFrames), sR(kBlockFrames), oL(kBlockFrames), oR(kBlockFrames);
    std::array<float*, Engine::kOutputs> outs {};
    outs[0] = oL.data();
    outs[1] = oR.data();
    constexpr int fs = 2 * static_cast<int>(engine::OutPort::FilterSend);
    outs[fs] = sL.data();
    outs[fs + 1] = sR.data();
    std::array<const float*, 4> in {nullptr, nullptr, ret.data(), ret.data()};
    const auto block = [&] {
        const auto at = static_cast<std::int64_t>(sentL.size());
        for (int i = 0; i < kBlockFrames; ++i) // the return of device frame f is what was sent at f − kDelay
        {
            const std::int64_t src = at + i - kDelay;
            ret[static_cast<std::size_t>(i)] = src >= 0 ? sentL[static_cast<std::size_t>(src)] : 0.0f;
        }
        AudioIO io;
        io.in = in.data();
        io.numIn = 4;
        io.out = outs.data();
        io.numOut = Engine::kOutputs;
        io.frames = kBlockFrames;
        e->process(io);
        sentL.insert(sentL.end(), sL.begin(), sL.end());
    };
    for (int b = 0; b < 16; ++b)
        block();
    REQUIRE(e->uiFeed().afsLooping);
    e->analogFilter().ping();
    for (int b = 0; b < 400 && e->uiFeed().afsPings == 0; ++b)
        block();
    REQUIRE(e->uiFeed().afsPings == 1);
    CHECK(e->uiFeed().afsLatency == kDelay + kBlockFrames);

    // No return: the measurement fails.
    auto dry = makeEngine({.active = true, .track = -1});
    dry->processBlock();
    dry->analogFilter().ping();
    dry->processBlock();
    CHECK(dry->analogFilter().measuredLatency() == -1);
}

TEST_CASE("afs.loop: a constant return without the click fails MEASURE", "[engine][afs]")
{
    auto e = makeEngine({.active = true});
    run(*e, 1024, kBlockFrames, true);
    REQUIRE(e->analogFilter().looping());

    e->analogFilter().ping();
    run(*e, 16384, kBlockFrames, true); // the return stays at kReturn, with no copy of the click
    CHECK(e->analogFilter().pingCount() == 1);
    CHECK(e->analogFilter().measuredLatency() == -1);
}

TEST_CASE("afs.scene: the stock DaveSmith settings resolve to the slot's point", "[engine][afs]")
{
    using model::AfsRouteMode;
    const auto of = [](bool on, AfsRouteMode route, int sendMode, int track) {
        model::AfsSettings a;
        a.enabled = on;
        a.routeMode = route;
        a.sendMode = sendMode;
        a.sendTrack = track;
        return engine::scene::afsConfigOf(a);
    };
    CHECK(of(true, AfsRouteMode::Master, 1, 4) == AfsConfig {.active = true, .track = -1});
    CHECK(of(true, AfsRouteMode::Off, 0, -1) == AfsConfig {.active = true, .track = -1});
    CHECK(of(true, AfsRouteMode::Pre, 1, 4) == AfsConfig {.active = true, .track = 4, .postFx = false});
    CHECK(of(false, AfsRouteMode::Post, 0, 4) == AfsConfig {.active = false, .track = 4, .postFx = true});
    CHECK(of(true, AfsRouteMode::Off, 1, 15) == AfsConfig {.active = true, .track = -1}); // never set = MASTER
    CHECK(of(true, AfsRouteMode::Pre, 0, 16) == AfsConfig {.active = true, .track = -1});                // out of range
}

TEST_CASE("afs.loop: setInvertReturn phase-inverts both L and R return buffers (RED-01)", "[engine][afs]")
{
    constexpr float kRetL = 0.125f;
    constexpr float kRetR = -0.375f;
    auto e = makeEngine({.active = true, .track = -1});
    thru(*e, 0);

    std::vector<float> inL(kBlockFrames, 0.25f), inR(kBlockFrames, -0.25f);
    std::vector<float> retL(kBlockFrames, kRetL), retR(kBlockFrames, kRetR);
    std::vector<float> oL(kBlockFrames), oR(kBlockFrames), sL(kBlockFrames), sR(kBlockFrames);
    std::array<const float*, 4> in {inL.data(), inR.data(), retL.data(), retR.data()};
    std::array<float*, Engine::kOutputs> outs {};
    outs[0] = oL.data();
    outs[1] = oR.data();
    constexpr int fs = 2 * static_cast<int>(engine::OutPort::FilterSend);
    outs[fs] = sL.data();
    outs[fs + 1] = sR.data();

    const auto stepBlock = [&] {
        AudioIO io;
        io.in = in.data();
        io.numIn = 4;
        io.out = outs.data();
        io.numOut = Engine::kOutputs;
        io.frames = kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e->process(io);
    };

    // Settle any initial loop ramp; default invertReturn is false (+return).
    for (int b = 0; b < 16; ++b)
        stepBlock();
    for (int i = 0; i < kBlockFrames; ++i)
    {
        REQUIRE(oL[static_cast<std::size_t>(i)] == kRetL);
        REQUIRE(oR[static_cast<std::size_t>(i)] == kRetR);
    }

    // Enable 180-degree phase inversion on both return channels.
    e->analogFilter().setInvertReturn(true);
    stepBlock();
    for (int i = 0; i < kBlockFrames; ++i)
    {
        REQUIRE(oL[static_cast<std::size_t>(i)] == -kRetL);
        REQUIRE(oR[static_cast<std::size_t>(i)] == -kRetR);
    }

    // Disabling inversion restores +return.
    e->analogFilter().setInvertReturn(false);
    stepBlock();
    for (int i = 0; i < kBlockFrames; ++i)
    {
        REQUIRE(oL[static_cast<std::size_t>(i)] == kRetL);
        REQUIRE(oR[static_cast<std::size_t>(i)] == kRetR);
    }
}

namespace
{
constexpr int kProphetLoopLatency = 804;
constexpr std::size_t kDelayRingFrames = 2048;

struct InvertingDelayLoopRig
{
    std::unique_ptr<Engine> engine;
    std::array<float, kDelayRingFrames> ringL {}, ringR {};
    std::size_t writeIdx = 0;
    std::int64_t framePos = 0;
    bool returnPort = true; // false: the engine gets no return inputs (the loop is gone)
    bool rests = false;     // silence on the return while the engine leaves the loop unused
    float hiss = 0.0f;      // a level the board adds to the return

    int deviceLag;

    explicit InvertingDelayLoopRig(int latencyFrames = kProphetLoopLatency, int deviceLagFrames = kProphetLoopLatency)
        : deviceLag(deviceLagFrames)
    {
        engine = std::make_unique<Engine>();
        engine::EngineConfig cfg;
        cfg.sampleRate = 44100.0;
        cfg.topology = engine::AudioTopology {
            .outputs = engine::bit(engine::OutPort::Main) | engine::bit(engine::OutPort::FilterSend),
            .inputs = 0x3u,
            .analogLoop = true,
            .invertAnalogReturn = true,
            .analogLoopLatencyFrames = latencyFrames,
        };
        engine->prepare(cfg);
        thru(*engine, 0);
    }

    template <class Gen>
    Run stepBlocks(int blocks, Gen&& gen)
    {
        Run out;
        out.main.reserve(static_cast<std::size_t>(blocks * kBlockFrames));
        out.send.reserve(static_cast<std::size_t>(blocks * kBlockFrames));
        std::array<float, kBlockFrames> inL {}, inR {}, retL {}, retR {}, oL {}, oR {}, sL {}, sR {};
        std::array<const float*, 4> in {inL.data(), inR.data(), retL.data(), retR.data()};
        std::array<float*, Engine::kOutputs> outs {};
        outs[0] = oL.data();
        outs[1] = oR.data();
        constexpr int fs = 2 * static_cast<int>(engine::OutPort::FilterSend);
        outs[fs] = sL.data();
        outs[fs + 1] = sR.data();

        for (int b = 0; b < blocks; ++b)
        {
            const std::size_t readBase =
                (writeIdx + kDelayRingFrames - static_cast<std::size_t>(deviceLag)) % kDelayRingFrames;
            const bool resting = rests && ! engine->analogFilter().loopInUse();
            for (int i = 0; i < kBlockFrames; ++i)
            {
                const float x = gen(framePos + i);
                inL[static_cast<std::size_t>(i)] = x;
                inR[static_cast<std::size_t>(i)] = x;
                // Simulated device round trip with inverted polarity.
                const std::size_t idx = (readBase + static_cast<std::size_t>(i)) % kDelayRingFrames;
                retL[static_cast<std::size_t>(i)] = resting ? 0.0f : hiss - ringL[idx];
                retR[static_cast<std::size_t>(i)] = resting ? 0.0f : hiss - ringR[idx];
            }
            AudioIO io;
            io.in = in.data();
            io.numIn = returnPort ? 4 : 2;
            io.out = outs.data();
            io.numOut = Engine::kOutputs;
            io.frames = kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                engine->process(io);
            }
            for (int i = 0; i < kBlockFrames; ++i)
            {
                const std::size_t wIdx = (writeIdx + static_cast<std::size_t>(i)) % kDelayRingFrames;
                ringL[wIdx] = sL[static_cast<std::size_t>(i)];
                ringR[wIdx] = sR[static_cast<std::size_t>(i)];
            }
            writeIdx = (writeIdx + kBlockFrames) % kDelayRingFrames;
            framePos += kBlockFrames;
            out.main.insert(out.main.end(), oL.begin(), oL.end());
            out.send.insert(out.send.end(), sL.begin(), sL.end());
        }
        return out;
    }
};

float blockRms(const std::vector<float>& buf, int block)
{
    double sumSq = 0.0;
    const std::size_t base = static_cast<std::size_t>(block * kBlockFrames);
    for (int i = 0; i < kBlockFrames; ++i)
    {
        const double v = static_cast<double>(buf[base + static_cast<std::size_t>(i)]);
        sumSq += v * v;
    }
    return static_cast<float>(std::sqrt(sumSq / static_cast<double>(kBlockFrames)));
}

float maxSampleStep(const std::vector<float>& buf, float prevSample)
{
    float maxStep = 0.0f;
    float prev = prevSample;
    for (float y : buf)
    {
        maxStep = std::max(maxStep, std::fabs(y - prev));
        prev = y;
    }
    return maxStep;
}
} // namespace

TEST_CASE("afs.crossfade: primed ACTIVE OFF -> ON -> OFF with 804-frame inverting loop has no dropout or click",
          "[engine][afs]")
{
    constexpr float kTwoPi = 6.28318530717958647692f;
    const auto sine100 = [](std::int64_t f) {
        return 0.25f * std::sin(kTwoPi * 100.0f / 44100.0f * static_cast<float>(f));
    };

    InvertingDelayLoopRig rig;
    REQUIRE(rig.engine->analogFilter().loopLatencyFrames() == kProphetLoopLatency);

    // Warm up with ACTIVE off to establish steady-state dry signal and measure clean slope / RMS bounds.
    const auto warmup = rig.stepBlocks(20, sine100);
    float cleanMinRms = 1.0f;
    for (int b = 4; b < 20; ++b)
        cleanMinRms = std::min(cleanMinRms, blockRms(warmup.main, b));
    REQUIRE(cleanMinRms > 0.05f);
    const std::vector<float> cleanTail(warmup.main.begin() + 4 * kBlockFrames, warmup.main.end());
    const float cleanMaxStep = maxSampleStep(cleanTail, warmup.main[static_cast<std::size_t>(4 * kBlockFrames - 1)]);
    REQUIRE(cleanMaxStep > 0.0f);
    REQUIRE(cleanMaxStep < 0.005f);

    // 1. Toggle OFF -> ON: 16 Prime blocks + 4 CrossfadeIn blocks + 4 steady ON blocks.
    rig.engine->analogFilter().setConfig({.active = true, .track = -1});
    CHECK(rig.engine->analogFilter().crossfading());
    CHECK(rig.engine->analogFilter().priming());

    const auto engage = rig.stepBlocks(24, sine100);
    for (int b = 0; b < 24; ++b)
    {
        INFO("engage block " << b);
        CHECK(blockRms(engage.main, b) >= 0.5f * cleanMinRms);
    }
    const float engageMaxStep = maxSampleStep(engage.main, warmup.main.back());
    CHECK(engageMaxStep <= 1.5f * cleanMaxStep + 1e-4f);

    // FilterSend ramps smoothly in over the first 128 samples of Prime without an impulse jump.
    float prevGain = 0.0f;
    const std::int64_t engageStartFrame = 20 * kBlockFrames;
    for (int i = 0; i < engine::afs::ExternalLoop::kSendFade; ++i)
    {
        const float dry = sine100(engageStartFrame + i - kBlockFrames);
        if (std::fabs(dry) > 0.05f)
        {
            const float g = engage.send[static_cast<std::size_t>(i)] / dry;
            CHECK(g >= prevGain - 1e-4f);
            CHECK(g <= 1.0f + 1e-4f);
            prevGain = g;
        }
    }
    CHECK(prevGain > 0.85f);
    CHECK(rig.engine->analogFilter().active());
    CHECK(rig.engine->analogFilter().looping());
    CHECK_FALSE(rig.engine->analogFilter().crossfading());
    CHECK_FALSE(rig.engine->analogFilter().dipping());

    // 2. Toggle ON -> OFF: 4 CrossfadeOut blocks + settle + steady OFF blocks.
    rig.engine->analogFilter().setConfig({.active = false, .track = -1});
    CHECK(rig.engine->analogFilter().crossfading());
    CHECK_FALSE(rig.engine->analogFilter().priming());

    const auto bypass = rig.stepBlocks(10, sine100);
    for (int b = 0; b < 10; ++b)
    {
        INFO("bypass block " << b);
        CHECK(blockRms(bypass.main, b) >= 0.5f * cleanMinRms);
    }
    const float bypassMaxStep = maxSampleStep(bypass.main, engage.main.back());
    CHECK(bypassMaxStep <= 1.5f * cleanMaxStep + 1e-4f);

    // FilterSend stays live through the blend, then ramps down smoothly.
    const std::int64_t bypassStartFrame = (20 + 24) * kBlockFrames;
    float prevOutGain = 1.0f;
    for (int i = engine::afs::kCrossfadeSamples;
         i < engine::afs::kCrossfadeSamples + engine::afs::ExternalLoop::kSendFade; ++i)
    {
        const float dry = sine100(bypassStartFrame + i - kBlockFrames);
        if (std::fabs(dry) > 0.05f)
        {
            const float g = bypass.send[static_cast<std::size_t>(i)] / dry;
            CHECK(g <= prevOutGain + 1e-4f);
            CHECK(g >= -1e-4f);
            prevOutGain = g;
        }
    }
    for (std::size_t i = engine::afs::kCrossfadeSamples + engine::afs::ExternalLoop::kSendFade; i < bypass.send.size(); ++i)
        CHECK(bypass.send[i] == 0.0f);

    CHECK_FALSE(rig.engine->analogFilter().active());
    CHECK_FALSE(rig.engine->analogFilter().crossfading());
    CHECK_FALSE(rig.engine->analogFilter().dipping());
}

TEST_CASE("afs.crossfade: FilterSend exact ramp and rapid mid-prime ON -> OFF reversal stays dry without dipping",
          "[engine][afs]")
{
    constexpr float kLevel = 0.25f;
    const auto dc = [](std::int64_t) { return kLevel; };

    InvertingDelayLoopRig rig;
    const auto warm = rig.stepBlocks(4, dc);
    REQUIRE(warm.main.back() == kLevel);

    // Engage: verify exact monotonic FilterSend fade-in (1/128 .. 128/128) and flat dry main during Prime + CrossfadeIn.
    rig.engine->analogFilter().setConfig({.active = true, .track = -1});
    const auto primeHead = rig.stepBlocks(2, dc);
    for (int i = 0; i < engine::afs::ExternalLoop::kSendFade; ++i)
    {
        const float expectedSend = kLevel * static_cast<float>(i + 1) / 128.0f;
        CHECK(primeHead.send[static_cast<std::size_t>(i)] == Catch::Approx(expectedSend).margin(1e-6f));
        CHECK(primeHead.main[static_cast<std::size_t>(i)] == kLevel);
    }

    const auto finishEngage = rig.stepBlocks(20, dc);
    for (float y : finishEngage.main)
        CHECK(y == Catch::Approx(kLevel).margin(1e-5f));
    CHECK(rig.engine->analogFilter().active());
    CHECK_FALSE(rig.engine->analogFilter().crossfading());

    // Feed the loop until the audible blend completes, then ramp the send down before clearing it.
    rig.engine->analogFilter().setConfig({.active = false, .track = -1});
    const auto bypass = rig.stepBlocks(7, dc);
    for (int i = 0; i < engine::afs::kCrossfadeSamples; ++i)
        CHECK(bypass.send[static_cast<std::size_t>(i)] == kLevel);
    for (int i = 0; i < engine::afs::ExternalLoop::kSendFade; ++i)
    {
        const float expectedSend = kLevel * static_cast<float>(127 - i) / 128.0f;
        CHECK(bypass.send[static_cast<std::size_t>(i + engine::afs::kCrossfadeSamples)] ==
              Catch::Approx(expectedSend).margin(1e-6f));
    }
    for (std::size_t i = engine::afs::kCrossfadeSamples + engine::afs::ExternalLoop::kSendFade; i < bypass.send.size(); ++i)
        CHECK(bypass.send[i] == 0.0f);
    for (float y : bypass.main)
        CHECK(y == Catch::Approx(kLevel).margin(1e-5f));
    CHECK_FALSE(rig.engine->analogFilter().active());
    CHECK_FALSE(rig.engine->analogFilter().crossfading());

    // Rapid reversal mid-prime: OFF -> ON, run 4 blocks (still priming), then ON -> OFF mid-prime.
    rig.engine->analogFilter().setConfig({.active = true, .track = -1});
    const auto midPrime = rig.stepBlocks(4, dc);
    REQUIRE(rig.engine->analogFilter().priming());
    REQUIRE_FALSE(rig.engine->analogFilter().active());
    for (float y : midPrime.main)
        CHECK(y == kLevel);

    rig.engine->analogFilter().setConfig({.active = false, .track = -1});
    CHECK(rig.engine->analogFilter().crossfading());
    CHECK_FALSE(rig.engine->analogFilter().priming());

    const auto reversed = rig.stepBlocks(6, dc);
    for (float y : reversed.main)
        CHECK(y == kLevel); // wet weight stayed 0: output remains dry and uninterrupted
    for (int i = 0; i < engine::afs::ExternalLoop::kSendFade; ++i)
    {
        const float expectedSend = kLevel * static_cast<float>(127 - i) / 128.0f;
        CHECK(reversed.send[static_cast<std::size_t>(i)] == Catch::Approx(expectedSend).margin(1e-6f));
    }
    for (std::size_t i = engine::afs::ExternalLoop::kSendFade; i < reversed.send.size(); ++i)
        CHECK(reversed.send[i] == 0.0f);
    CHECK_FALSE(rig.engine->analogFilter().active());
    CHECK_FALSE(rig.engine->analogFilter().crossfading());
    CHECK_FALSE(rig.engine->analogFilter().dipping());
}

TEST_CASE("afs.crossfade: measuring a short internal loop enables the same-route blend", "[engine][afs]")
{
    constexpr int kDeviceLag = 80;
    constexpr float kLevel = 0.25f;
    const auto dc = [](std::int64_t) { return kLevel; };
    InvertingDelayLoopRig rig(0, kDeviceLag);
    auto& afs = rig.engine->analogFilter();
    rig.stepBlocks(4, dc);

    afs.setConfig({.active = true});
    CHECK(afs.dipping()); // before calibration
    rig.stepBlocks(12, dc);
    REQUIRE(afs.looping());
    afs.ping();
    rig.stepBlocks(160, dc);
    REQUIRE(afs.measuredLatency() == kDeviceLag + kBlockFrames);

    afs.setConfig({.active = false});
    REQUIRE(afs.crossfading());
    CHECK_FALSE(afs.dipping());
    const auto bypass = rig.stepBlocks(8, dc);
    for (float y : bypass.main)
        CHECK(y == Catch::Approx(kLevel).margin(1e-5f));
    CHECK_FALSE(afs.active());

    afs.ping(); // a failed re-measurement while OFF leaves the previous calibration usable
    REQUIRE(afs.measuredLatency() == -1);
    afs.setConfig({.active = true});
    REQUIRE(afs.priming());
    const auto engage = rig.stepBlocks(12, dc);
    for (float y : engage.main)
        CHECK(y == Catch::Approx(kLevel).margin(1e-5f));
    REQUIRE(afs.active());

    afs.setConfig({.active = false});
    rig.stepBlocks(1, dc);
    REQUIRE(afs.wetGain() == 0.75f);
    afs.setConfig({.active = true});
    CHECK_FALSE(afs.priming()); // the send was held at full level throughout the blend
    rig.stepBlocks(1, dc);
    CHECK(afs.wetGain() == 1.0f);

    // Losing the ports invalidates the session's calibration, even when the filter is later reconnected.
    run(*rig.engine, 1024, kBlockFrames, false);
    CHECK(afs.measuredLatency() == 0);
    rig.stepBlocks(12, dc);
    afs.setConfig({.active = false});
    CHECK(afs.dipping());
}

TEST_CASE("afs.engine: an unused loop carries silence, and what its return holds is never heard", "[engine][afs]")
{
    const auto tone = [](std::int64_t f) { return inputAt(f); };
    for (const int configuredLag : {0, 240})
    {
        INFO("configured lag " << configuredLag);
        InvertingDelayLoopRig served(configuredLag, 240), rested(configuredLag, 240);
        rested.rests = true;
        served.hiss = rested.hiss = 0.01f;
        std::uint32_t seed = 7;
        const auto roll = [&seed](std::uint32_t n)
        {
            seed = seed * 1664525u + 1013904223u;
            return (seed >> 16) % n;
        };
        int unused = 0, switches = 0;
        for (int b = 0; b < 6000; ++b)
        {
            if (b >= 1500 && roll(40) == 0) // the quiet calibration is over by then
            {
                AfsConfig config;
                config.active = roll(2) != 0;
                config.track = roll(3) == 0 ? 0 : -1;
                config.postFx = roll(2) != 0;
                for (auto* rig : {&served, &rested})
                    rig->engine->analogFilter().setConfig(config);
                ++switches;
            }
            const auto a = served.stepBlocks(1, tone), z = rested.stepBlocks(1, tone);
            REQUIRE(a.main == z.main);
            REQUIRE(a.send == z.send);
            if (rested.engine->analogFilter().loopInUse())
                continue;
            ++unused;
            REQUIRE(std::all_of(z.send.begin(), z.send.end(), [](float x) { return x == 0.0f; }));
        }
        CHECK(unused > 1000);
        CHECK(switches > 50);
    }
}

TEST_CASE("afs.engine: the loop stays in use until its delay is measured", "[engine][afs]")
{
    const auto silence = [](std::int64_t) { return 0.0f; };
    InvertingDelayLoopRig rig(0, 80);
    int blocks = 0;
    for (; blocks < 2000 && (blocks < 4 || rig.engine->analogFilter().loopInUse()); ++blocks)
        rig.stepBlocks(1, silence);
    CHECK(blocks > 690); // the wait before the first try
    CHECK(blocks < 1500);
    rig.engine->analogFilter().setConfig({.active = true});
    CHECK(rig.engine->analogFilter().loopInUse());
    CHECK(rig.engine->analogFilter().crossfading()); // it knows the delay: no dip
}

TEST_CASE("afs.crossfade: a route change keeps the previous source out of the new route", "[engine][afs]")
{
    constexpr float kLevel = 0.125f;
    const auto dc = [](std::int64_t) { return kLevel; };
    InvertingDelayLoopRig rig;
    auto& afs = rig.engine->analogFilter();
    rig.stepBlocks(4, dc);
    afs.setConfig({.active = true}); // MASTER carries the LINE IN track
    rig.stepBlocks(24, dc);
    REQUIRE(afs.looping());

    afs.setConfig({.active = true, .track = 1}); // move to a silent track with the old return still in flight
    rig.stepBlocks(2, dc); // dip-down at the old point
    const auto transition = rig.stepBlocks(10, dc);
    REQUIRE(afs.route() == engine::afs::Route::TrackPreFx);
    REQUIRE(afs.priming());
    for (std::size_t i = 2 * kBlockFrames; i < transition.main.size(); ++i)
        CHECK(transition.main[i] == Catch::Approx(kLevel).margin(1e-5f));

    const auto settled = rig.stepBlocks(24, dc);
    CHECK(afs.looping());
    CHECK(settled.main.back() == Catch::Approx(kLevel).margin(1e-5f));
}

TEST_CASE("afs.crossfade: a route change with ACTIVE on keeps the driven level through the prime", "[engine][afs]")
{
    // LINE IN plays on track 0; the filter moves between MASTER and track 0 with ACTIVE on and DRIVE at maximum. After
    // the dip the new point primes its loop: its dry is the driven signal, so the level is ACTIVE on's all along.
    const int from = GENERATE(-1, 0);
    const int to = from < 0 ? 0 : -1;
    CAPTURE(from, to);
    constexpr float kLevel = 0.125f, kDriven = 4.0f * kLevel;
    const auto dc = [](std::int64_t) { return kLevel; };
    InvertingDelayLoopRig rig;
    auto& afs = rig.engine->analogFilter();
    afs.setDrive(1023);
    afs.setConfig({.active = true, .track = static_cast<std::int8_t>(from)});
    const auto before = rig.stepBlocks(40, dc);
    REQUIRE(afs.looping());
    REQUIRE_FALSE(afs.crossfading());
    CHECK(before.main.back() == Catch::Approx(kDriven).margin(1e-5f));

    afs.setConfig({.active = true, .track = static_cast<std::int8_t>(to)});
    const auto dip = rig.stepBlocks(4, dc); // 128 samples down, the switch, 128 up
    REQUIRE(afs.priming());
    // Both paths dip. The PRE FX point (track 0) moves from its input to the driven signal with the gain g before its
    // FX; the MASTER point needs no such blend (nothing between it and its dip): the return, or the primed driven
    // master, times the dip.
    constexpr int kDip = engine::afs::kDipSamples;
    for (int k = 0; k < 2 * kDip; ++k)
    {
        const bool down = k < kDip;
        const float g = static_cast<float>(down ? kDip - 1 - k : k - kDip + 1) / static_cast<float>(kDip);
        const float pre = (kLevel * (1.0f - g) + kDriven * g) * g * g;
        const float master = kDriven * (down ? g : g * g); // down: the return; up: the track's dipped input, driven
        CHECK(dip.main[static_cast<std::size_t>(k)] == Catch::Approx(down == (from < 0) ? master : pre).margin(1e-6f));
    }
    CHECK(dip.main.back() == Catch::Approx(kDriven).margin(1e-5f)); // up at ACTIVE on's level
    const auto after = rig.stepBlocks(30, dc); // the prime, then the blend to the return
    for (float y : after.main)
        CHECK(y == Catch::Approx(kDriven).margin(1e-5f));
    CHECK(afs.looping());
    CHECK_FALSE(afs.crossfading());

    // Once the prime has ended, an ACTIVE toggle at the new point crossfades again (no dip).
    afs.setConfig({.active = false, .track = static_cast<std::int8_t>(to)});
    CHECK(afs.crossfading());
    CHECK_FALSE(afs.dipping());
}

TEST_CASE("afs.crossfade: ACTIVE off during the crossfade after a route change dips to the undriven level",
          "[engine][afs]")
{
    const int blocks = GENERATE(6, 20); // while it primes, then during the blend to the return
    CAPTURE(blocks);
    constexpr float kLevel = 0.125f, kDriven = 4.0f * kLevel;
    // The dip down with the point's output falling back: kLevel·(g + 3g²) for the dip gain g, whose slope is at most
    // (2·kDriven − kLevel) per unit of g.
    constexpr float kStep = (2.0f * kDriven - kLevel) / static_cast<float>(engine::afs::kDipSamples) + 1e-5f;
    const auto dc = [](std::int64_t) { return kLevel; };
    InvertingDelayLoopRig rig;
    auto& afs = rig.engine->analogFilter();
    afs.setDrive(1023);
    afs.setConfig({.active = true, .track = -1});
    rig.stepBlocks(40, dc);
    REQUIRE(afs.looping());
    afs.setConfig({.active = true, .track = 0});
    const auto on = rig.stepBlocks(blocks, dc);
    REQUIRE(afs.crossfading());
    CHECK(on.main.back() == Catch::Approx(kDriven).margin(1e-5f));

    afs.setConfig({.active = false, .track = 0});
    REQUIRE(afs.dipping());
    const auto off = rig.stepBlocks(20, dc);
    CHECK_FALSE(afs.crossfading());
    CHECK_FALSE(afs.active());
    constexpr int kDip = engine::afs::kDipSamples;
    for (int j = 0; j < kDip; ++j) // down: the point's whole output (dry and wet) falls back to the undriven level
    {
        const float g = static_cast<float>(kDip - 1 - j) / static_cast<float>(kDip);
        const float point = kLevel * (1.0f - g) + kDriven * g;
        CHECK(off.main[static_cast<std::size_t>(j)] == Catch::Approx(point * g).margin(1e-6f));
    }
    float previous = on.main.back(), lowest = previous;
    for (float y : off.main)
    {
        CHECK(std::abs(y - previous) <= kStep);
        CHECK(y <= kDriven + 1e-5f);
        lowest = std::min(lowest, y);
        previous = y;
    }
    CHECK(lowest == 0.0f); // the dip's switch
    CHECK(off.main.back() == kLevel);
}

TEST_CASE("afs.crossfade: ACTIVE off during a route change's own up ramp turns the dip back without a step",
          "[engine][afs]")
{
    // MASTER → track 0 with ACTIVE on: both paths are dipped. One block after the switch (dip gain 0.5) ACTIVE goes
    // off: the dip turns down from there, the point's output falling back with it to the undriven level.
    constexpr float kLevel = 0.125f, kDriven = 4.0f * kLevel;
    const auto dc = [](std::int64_t) { return kLevel; };
    InvertingDelayLoopRig rig;
    auto& afs = rig.engine->analogFilter();
    afs.setDrive(1023);
    afs.setConfig({.active = true, .track = -1});
    rig.stepBlocks(40, dc);
    REQUIRE(afs.looping());
    afs.setConfig({.active = true, .track = 0});
    const auto on = rig.stepBlocks(3, dc);
    REQUIRE(afs.priming());
    const auto point = [](float g) { return kLevel * (1.0f - g) + kDriven * g; };
    for (int j = 2 * kBlockFrames; j < 3 * kBlockFrames; ++j)
    {
        const float g = static_cast<float>(j - 2 * kBlockFrames + 1) / static_cast<float>(engine::afs::kDipSamples);
        CHECK(on.main[static_cast<std::size_t>(j)] == Catch::Approx(point(g) * g * g).margin(1e-6f));
    }

    afs.setConfig({.active = false, .track = 0});
    REQUIRE(afs.dipping());
    const auto off = rig.stepBlocks(20, dc);
    CHECK_FALSE(afs.active());
    for (int j = 0; j < 3 * kBlockFrames; ++j)
    {
        const bool down = j < kBlockFrames;
        const float g = static_cast<float>(down ? kBlockFrames - 1 - j : j - kBlockFrames + 1) /
                        static_cast<float>(engine::afs::kDipSamples);
        const float expected = (down ? point(g) : kLevel) * g * g;
        CHECK(off.main[static_cast<std::size_t>(j)] == Catch::Approx(expected).margin(1e-6f));
    }
    CHECK(maxSampleStep(off.main, on.main.back()) < 0.004f);
    CHECK(off.main.back() == kLevel);
}

TEST_CASE("afs.crossfade: two changes a block apart during a prime after a dip move the point's output without a step",
          "[engine][afs]")
{
    // POST FX → PRE FX on the LINE IN track with ACTIVE on (one path, dipped after the FX), then two changes one
    // block apart while it primes. The point's output (main over the dip's gain) moves from the point's input to what
    // the slot makes of it with the dip's gain, whatever the second change turns that into: ACTIVE off then on again
    // comes back to the driven level, the loop going then ACTIVE off ends at the undriven one.
    const bool portsGo = GENERATE(false, true);
    CAPTURE(portsGo);
    constexpr float kLevel = 0.125f, kDriven = 4.0f * kLevel;
    constexpr int kDip = engine::afs::kDipSamples;
    constexpr float kStep = 7.0f * kLevel / static_cast<float>(kDip) + 1e-5f;
    const auto dc = [](std::int64_t) { return kLevel; };
    InvertingDelayLoopRig rig;
    auto& afs = rig.engine->analogFilter();
    afs.setDrive(1023);
    afs.setConfig({.active = true, .track = 0, .postFx = true});
    rig.stepBlocks(40, dc);
    afs.setConfig({.active = true, .track = 0, .postFx = false});
    const auto before = rig.stepBlocks(6, dc);
    REQUIRE(afs.priming());

    Run run;
    if (portsGo)
    {
        rig.returnPort = false; // reaches the slot a block later: the dip starts in the second block
        run = rig.stepBlocks(2, dc);
        REQUIRE(afs.dipping());
        afs.setConfig({.active = false, .track = 0, .postFx = false});
    }
    else
    {
        afs.setConfig({.active = false, .track = 0, .postFx = false});
        run = rig.stepBlocks(1, dc);
        afs.setConfig({.active = true, .track = 0, .postFx = false});
    }
    const auto rest = rig.stepBlocks(30, dc);
    run.main.insert(run.main.end(), rest.main.begin(), rest.main.end());

    const int start = portsGo ? kBlockFrames : 0; // the dip's first sample
    for (int j = 0; j < start; ++j)
        CHECK(run.main[static_cast<std::size_t>(j)] == Catch::Approx(kDriven).margin(1e-6f));
    for (int k = 0; k < 2 * kDip; ++k)
    {
        const bool down = k < kDip;
        const float g = static_cast<float>(down ? kDip - 1 - k : k - kDip + 1) / static_cast<float>(kDip);
        // Down the slot still primes (its output the driven dry; the loop's going only shows at the switch); up it
        // primes again after ACTIVE off then on, or passes the input untouched with ACTIVE off.
        const float pointOut = down || ! portsGo ? kLevel * (1.0f - g) + kDriven * g : kLevel;
        CHECK(run.main[static_cast<std::size_t>(start + k)] == Catch::Approx(pointOut * g).margin(1e-6f));
    }
    CHECK(maxSampleStep(run.main, before.main.back()) <= kStep);
    CHECK(run.main.back() == Catch::Approx(portsGo ? kLevel : kDriven).margin(1e-5f));
    CHECK(afs.active() == ! portsGo);
}

TEST_CASE("afs.crossfade: a PRE FX point's blend under a dip needs nothing kept while its track was skipped",
          "[engine][afs]")
{
    // POST FX → PRE FX on the LINE IN track with ACTIVE on, muting it at once: the mute closes over the dip and the
    // switch's first up block (which the point still runs), then the track is skipped. In the block it sounds again the
    // loop's ports go (a dip to the driven signal passing through). Its main is the dip's gain times the point's output
    // (its input blended with the driven signal by that gain) times the mute's ramp, which the same run without the
    // ports going shows (it primes from the driven signal all along).
    constexpr float kLevel = 0.125f, kDriven = 4.0f * kLevel;
    constexpr int kDip = engine::afs::kDipSamples;
    const auto dc = [](std::int64_t) { return kLevel; };
    const auto run = [&](bool portsGo) {
        InvertingDelayLoopRig rig;
        auto& afs = rig.engine->analogFilter();
        afs.setDrive(1023);
        afs.setConfig({.active = true, .track = 0, .postFx = true});
        rig.stepBlocks(40, dc);
        afs.setConfig({.active = true, .track = 0, .postFx = false});
        rig.engine->mixer().setPatternMuteSolo(1u, 0u); // 128 samples, then a block of zeros, then closed
        rig.stepBlocks(5, dc);
        REQUIRE(afs.priming());
        rig.returnPort = ! portsGo; // reaches the slot a block later, with the unmute
        rig.stepBlocks(1, dc);
        rig.engine->mixer().setPatternMuteSolo(0u, 0u);
        const auto out = rig.stepBlocks(6, dc);
        CHECK_FALSE(afs.dipping());
        CHECK(afs.crossfading() == ! portsGo); // still priming, or passing the driven signal through
        return out;
    };
    const auto kept = run(false);
    const auto gone = run(true);
    REQUIRE(kept.main.back() > 0.0f); // the track sounds again
    for (int j = 0; j < 2 * kDip; ++j)
    {
        const float g = static_cast<float>(j < kDip ? kDip - 1 - j : j - kDip + 1) / static_cast<float>(kDip);
        const float ramp = kept.main[static_cast<std::size_t>(j)] / kDriven;
        const float point = kLevel * (1.0f - g) + kDriven * g;
        CHECK(gone.main[static_cast<std::size_t>(j)] == Catch::Approx(g * point * ramp).margin(1e-6f));
    }
}

TEST_CASE("afs.crossfade: entering a PRE FX point, its output rises with the dip from the undriven to the driven level",
          "[engine][afs]")
{
    // POST FX → PRE FX on the LINE IN track with ACTIVE on: one path, dipped after the track's FX. The FX (none here)
    // see the point's output, so it must start from ACTIVE off's level at the switch, not jump to the driven one.
    constexpr float kLevel = 0.125f;
    const auto dc = [](std::int64_t) { return kLevel; };
    InvertingDelayLoopRig rig;
    auto& afs = rig.engine->analogFilter();
    afs.setDrive(1023);
    afs.setConfig({.active = true, .track = 0, .postFx = true});
    rig.stepBlocks(40, dc);
    REQUIRE(afs.looping());
    REQUIRE(afs.route() == engine::afs::Route::TrackPostFx);

    afs.setConfig({.active = true, .track = 0, .postFx = false});
    const auto dip = rig.stepBlocks(4, dc); // 128 samples down, the switch, 128 up
    REQUIRE(afs.route() == engine::afs::Route::TrackPreFx);
    REQUIRE(afs.priming());
    constexpr int kDip = engine::afs::kDipSamples;
    for (int j = kDip; j < 2 * kDip; ++j)
    {
        const float g = static_cast<float>(j - kDip + 1) / static_cast<float>(kDip);
        const float point = kLevel + (4.0f * kLevel - kLevel) * g; // the point's output, before the FX
        CHECK(dip.main[static_cast<std::size_t>(j)] == Catch::Approx(point * g).margin(1e-6f));
    }
}

TEST_CASE("afs.crossfade: the loop going and coming back at an ACTIVE PRE FX point passes its input at each switch",
          "[engine][afs]")
{
    // A PRE FX point on the LINE IN track (one path, dipped after the FX). The driven signal sounds there on both sides
    // of each switch, but the FX after the point see its input there (as at any switch of a PRE FX point): the point's
    // output moves from the input to the driven signal with the dip's gain.
    constexpr float kLevel = 0.125f, kDriven = 4.0f * kLevel;
    constexpr int kDip = engine::afs::kDipSamples;
    const auto dc = [](std::int64_t) { return kLevel; };
    const auto dipGain = [](int j) {
        return static_cast<float>(j < kDip ? kDip - 1 - j : j - kDip + 1) / static_cast<float>(kDip);
    };
    InvertingDelayLoopRig rig;
    auto& afs = rig.engine->analogFilter();
    afs.setDrive(1023);
    afs.setConfig({.active = true, .track = 0, .postFx = true});
    rig.stepBlocks(40, dc);
    afs.setConfig({.active = true, .track = 0, .postFx = false});
    rig.stepBlocks(6, dc);
    REQUIRE(afs.priming()); // a prime after a dip, from the undriven signal (the point was after the FX)

    // The ports reach the slot with the engine's inputs, one block late: the first block runs as before, then the dip.
    const auto checkDip = [&](const Run& run) {
        for (int j = 0; j < kBlockFrames; ++j)
            CHECK(run.main[static_cast<std::size_t>(j)] == Catch::Approx(kDriven).margin(1e-6f));
        for (int j = 0; j < 2 * kDip; ++j)
        {
            const float g = dipGain(j);
            CHECK(run.main[static_cast<std::size_t>(kBlockFrames + j)] ==
                  Catch::Approx((kLevel * (1.0f - g) + kDriven * g) * g).margin(1e-6f));
        }
    };
    rig.returnPort = false; // the loop goes while it primes: ACTIVE passes the driven signal through
    const auto gone = rig.stepBlocks(5, dc);
    CHECK(afs.active());
    CHECK_FALSE(afs.looping());
    checkDip(gone);

    rig.returnPort = true; // it comes back: a prime from the driven signal
    const auto back = rig.stepBlocks(5, dc);
    REQUIRE(afs.priming());
    checkDip(back);
    const auto settled = rig.stepBlocks(30, dc);
    for (float y : settled.main)
        CHECK(y == Catch::Approx(kDriven).margin(1e-5f));
    CHECK(afs.looping());
    CHECK_FALSE(afs.crossfading());
}

TEST_CASE("afs.crossfade: a delay after a PRE FX point replays no step from the switch", "[engine][afs]")
{
    // LINE IN (a 440 Hz sine) on track 0 with a wet-only DELAY of 248 ms as its FX1, the filter at the PRE FX point
    // before it. The dip comes after the DELAY, so what the DELAY hears at the switch comes back one delay time later,
    // after the dip, at full level. ACTIVE off and on with the loop's lag unknown (dips; on, the return starts from
    // silence), and a move to POST FX with the lag known (a dip, then a prime there).
    const int change = GENERATE(0, 1, 2);
    CAPTURE(change);
    constexpr float kAmp = 0.25f;
    const auto sine = [](std::int64_t n) {
        return kAmp * static_cast<float>(std::sin(2.0 * 3.141592653589793 * 440.0 * static_cast<double>(n) / 44100.0));
    };
    InvertingDelayLoopRig rig(change == 2 ? kProphetLoopLatency : 0);
    auto& bank = rig.engine->fx();
    const int type = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "delay");
    REQUIRE(type >= 0);
    constexpr int slot = engine::fxbank::insertSlot(0, 0);
    rig.engine->setFxType(0, slot, type);
    rig.engine->setFxKnob(0, slot, type, 0, 0.24f); // TIME: rint(10 + 990 v) = 248 ms
    rig.engine->setFxKnob(0, slot, type, 1, 0.0f);  // FEEDBACK off: one echo
    rig.engine->setFxKnob(0, slot, type, 2, 1.0f);  // HI CUT at its top
    rig.engine->setFxKnob(0, slot, type, 5, 1.0f);  // MIX: wet only
    auto& afs = rig.engine->analogFilter();
    afs.setConfig({.active = change != 1, .track = 0});
    const auto before = rig.stepBlocks(250, sine); // the loop and the echo run steadily
    REQUIRE(afs.looping() == (change != 1));
    REQUIRE(afs.route() == engine::afs::Route::TrackPreFx);
    if (change == 0)
        afs.setConfig({.active = false, .track = 0});
    else if (change == 1)
        afs.setConfig({.active = true, .track = 0});
    else
        afs.setConfig({.active = true, .track = 0, .postFx = true});
    REQUIRE(afs.dipping());
    const auto after = rig.stepBlocks(200, sine); // past the echo of the dip (171 blocks later)
    // The sine's own largest step plus the point's move between its input and the return (each within ±kAmp) over the
    // dip's 128 samples.
    const float kStep = kAmp * 2.0f * 3.1415927f * 440.0f / 44100.0f + 2.0f * kAmp / 128.0f + 1e-4f;
    CHECK(maxSampleStep(after.main, before.main.back()) <= kStep);
    CHECK_FALSE(afs.dipping());
}

TEST_CASE("afs.dip: a track joining a running dip ramps down from its own level", "[engine][afs]")
{
    // LINE IN on tracks 0, 1 and 2, the filter ACTIVE (DRIVE at unity) at track 0 POST FX with a flat loop. It moves to
    // track 1, then `late` blocks later, while that dip runs, to track 2: tracks 0 and 1 are halfway down (1), at 0
    // waiting for the switch (2), or rising again (3: the dip turns back). Track 2 ramps down from its full level, and
    // the switch waits for it.
    const int late = GENERATE(1, 2, 3);
    CAPTURE(late);
    constexpr int kDip = engine::afs::kDipSamples;
    const auto dc = [](std::int64_t) { return 0.125f; };
    InvertingDelayLoopRig rig;
    thru(*rig.engine, 1);
    thru(*rig.engine, 2);
    auto& afs = rig.engine->analogFilter();
    afs.setConfig({.active = true, .track = 0, .postFx = true});
    const auto before = rig.stepBlocks(40, dc);
    REQUIRE(afs.looping());
    const float level = before.main.back(); // three tracks
    afs.setConfig({.active = true, .track = 1, .postFx = true});
    auto run = rig.stepBlocks(late, dc);
    afs.setConfig({.active = true, .track = 2, .postFx = true});
    const auto rest = rig.stepBlocks(40, dc);
    run.main.insert(run.main.end(), rest.main.begin(), rest.main.end());
    CHECK(maxSampleStep(run.main, level) <= level / static_cast<float>(kDip) + 1e-5f);
    CHECK(*std::min_element(run.main.begin(), run.main.end()) == 0.0f); // every path silent at the switch
    CHECK(afs.track() == 2);
    CHECK(afs.looping());
    CHECK(run.main.back() == Catch::Approx(level).margin(1e-5f));
}

TEST_CASE("afs.dip: a PRE FX point blends with its own track's dip while another track joins", "[engine][afs]")
{
    // LINE IN on tracks 0, 1 and 2, the filter ACTIVE at track 0 PRE FX with DRIVE at maximum and the lag known. It
    // moves to track 1, and a block later to track 2. Track 2 joins from its full level while tracks 0 and 1 are halfway;
    // they wait at 0 while track 2 finishes, then all rise. Track 0's output (the point) moves from its input to the
    // return with its own track's gain; after the switch track 2 primes from the driven signal the same way.
    constexpr float kLevel = 0.125f, kDriven = 4.0f * kLevel;
    constexpr int kDip = engine::afs::kDipSamples;
    const auto dc = [](std::int64_t) { return kLevel; };
    InvertingDelayLoopRig rig;
    thru(*rig.engine, 1);
    thru(*rig.engine, 2);
    auto& afs = rig.engine->analogFilter();
    afs.setDrive(1023);
    afs.setConfig({.active = true, .track = 0});
    const auto before = rig.stepBlocks(40, dc);
    REQUIRE(afs.looping());
    REQUIRE(before.main.back() == Catch::Approx(kDriven + 2.0f * kLevel).margin(1e-6f));
    afs.setConfig({.active = true, .track = 1});
    auto run = rig.stepBlocks(1, dc);
    afs.setConfig({.active = true, .track = 2});
    const auto rest = rig.stepBlocks(6, dc);
    run.main.insert(run.main.end(), rest.main.begin(), rest.main.end());
    REQUIRE(afs.track() == 2);
    const auto point = [](float g) { return (kLevel * (1.0f - g) + kDriven * g) * g; }; // a PRE FX point, then its dip
    const auto ramp = [](int n) {
        constexpr int full = engine::afs::kDipSamples;
        return static_cast<float>(std::clamp(n, 0, full)) / static_cast<float>(full);
    };
    for (int k = 0; k < 6 * kBlockFrames; ++k)
    {
        float expected = 0.0f;
        if (k < 3 * kBlockFrames) // down: tracks 0 and 1 from the first change, track 2 from the second
        {
            const float g01 = ramp(kDip - 1 - k);
            const float g2 = ramp(k < kBlockFrames ? kDip : kBlockFrames + kDip - 1 - k);
            expected = point(g01) + kLevel * g01 + kLevel * g2;
        }
        else if (k < 5 * kBlockFrames) // the switch when all three are at 0, then up together
        {
            const float g = ramp(k - 3 * kBlockFrames + 1);
            expected = kLevel * g + kLevel * g + point(g);
        }
        else
            expected = 2.0f * kLevel + kDriven;
        CHECK(run.main[static_cast<std::size_t>(k)] == Catch::Approx(expected).margin(1e-6f));
    }
}

TEST_CASE("afs.crossfade: leaving a PRE FX point for POST FX, the POST FX point rises at the driven level",
          "[engine][afs]")
{
    // PRE FX → POST FX on the LINE IN track with ACTIVE on and DRIVE at maximum (one path). Down the PRE FX point moves
    // from its input to the return with the dip's gain (its FX follow); after the switch the POST FX point primes from
    // the driven signal, and only the dip shapes it (nothing comes between it and the dip).
    constexpr float kLevel = 0.125f, kDriven = 4.0f * kLevel;
    constexpr int kDip = engine::afs::kDipSamples;
    const auto dc = [](std::int64_t) { return kLevel; };
    InvertingDelayLoopRig rig;
    auto& afs = rig.engine->analogFilter();
    afs.setDrive(1023);
    afs.setConfig({.active = true, .track = 0});
    rig.stepBlocks(40, dc);
    REQUIRE(afs.looping());
    afs.setConfig({.active = true, .track = 0, .postFx = true});
    const auto dip = rig.stepBlocks(4, dc);
    REQUIRE(afs.route() == engine::afs::Route::TrackPostFx);
    REQUIRE(afs.priming());
    for (int k = 0; k < 2 * kDip; ++k)
    {
        const bool down = k < kDip;
        const float g = static_cast<float>(down ? kDip - 1 - k : k - kDip + 1) / static_cast<float>(kDip);
        const float pointOut = down ? kLevel * (1.0f - g) + kDriven * g : kDriven;
        CHECK(dip.main[static_cast<std::size_t>(k)] == Catch::Approx(pointOut * g).margin(1e-6f));
    }
}

TEST_CASE("afs.dip: a track whose sound does not change at the switch does not dip", "[engine][afs]")
{
    // LINE IN on tracks 0, 1 and 2, ACTIVE at track 1 POST FX with the loop's lag unknown. ACTIVE off there dips track
    // 1; `late` blocks later (down, or after the switch while it rises) INSERT TRACK moves to track 2 with ACTIVE still
    // off: nothing sounds through the slot at track 2 before or after, so track 2 (and track 0) pass untouched while
    // track 1's dip runs its course once.
    const int late = GENERATE(1, 3);
    CAPTURE(late);
    constexpr int kDip = engine::afs::kDipSamples;
    const auto dc = [](std::int64_t) { return 0.125f; };
    InvertingDelayLoopRig rig(0);
    thru(*rig.engine, 1);
    thru(*rig.engine, 2);
    auto& afs = rig.engine->analogFilter();
    afs.setConfig({.active = true, .track = 1, .postFx = true});
    const auto before = rig.stepBlocks(40, dc);
    REQUIRE(afs.looping());
    const float track = before.main.back() / 3.0f;
    afs.setConfig({.active = false, .track = 1, .postFx = true});
    auto run = rig.stepBlocks(late, dc);
    afs.setConfig({.active = false, .track = 2, .postFx = true});
    const auto rest = rig.stepBlocks(5, dc);
    run.main.insert(run.main.end(), rest.main.begin(), rest.main.end());
    for (int j = 0; j < 2 * kDip; ++j)
    {
        const float g = static_cast<float>(j < kDip ? kDip - 1 - j : j - kDip + 1) / static_cast<float>(kDip);
        CHECK(run.main[static_cast<std::size_t>(j)] == Catch::Approx(track * (2.0f + g)).margin(1e-6f));
    }
    CHECK(afs.track() == 2);
    CHECK_FALSE(afs.dipping());
}

TEST_CASE("afs.dip: a track exchange during a dip moves the dip with the track", "[engine][afs]")
{
    // LINE IN on tracks 0, 1 and 2, ACTIVE at track 1 POST FX with the loop's lag unknown. ACTIVE off dips track 1;
    // halfway down tracks 1 and 2 exchange lanes (the same source on both, so only the slot's lanes move): the dip goes
    // on at lane 2 from where it was, lane 1 sounds in full.
    constexpr int kDip = engine::afs::kDipSamples;
    const auto dc = [](std::int64_t) { return 0.125f; };
    InvertingDelayLoopRig rig(0);
    thru(*rig.engine, 1);
    thru(*rig.engine, 2);
    auto& afs = rig.engine->analogFilter();
    afs.setConfig({.active = true, .track = 1, .postFx = true});
    const auto before = rig.stepBlocks(40, dc);
    REQUIRE(afs.looping());
    const float track = before.main.back() / 3.0f;
    afs.setConfig({.active = false, .track = 1, .postFx = true});
    auto run = rig.stepBlocks(1, dc);
    afs.exchangeTracks(1, 2);
    const auto rest = rig.stepBlocks(5, dc);
    run.main.insert(run.main.end(), rest.main.begin(), rest.main.end());
    for (int j = 0; j < 2 * kDip; ++j)
    {
        const float g = static_cast<float>(j < kDip ? kDip - 1 - j : j - kDip + 1) / static_cast<float>(kDip);
        CHECK(run.main[static_cast<std::size_t>(j)] == Catch::Approx(track * (2.0f + g)).margin(1e-6f));
    }
    CHECK(afs.track() == 2);
    CHECK_FALSE(afs.active());
}

TEST_CASE("afs.engine: with ACTIVE off DRIVE leaves the master at unity and OVER watches the undriven master",
          "[engine][afs]")
{
    // The report: with the filter off, a loud master lit OVER and the DRIVE pot added drive. ACTIVE off bypasses the
    // whole section, DRIVE included; OVER still warns of a master that is hot by itself, whatever the point.
    const int point = GENERATE(-1, 0); // MASTER, then the LINE IN track
    CAPTURE(point);
    InvertingDelayLoopRig rig;
    auto& afs = rig.engine->analogFilter();
    afs.setConfig({.active = false, .track = static_cast<std::int8_t>(point)});
    afs.setDrive(1023); // x4 (+6 dBFS here) if it reached the master
    constexpr float kLoud = 0.5f;
    const auto loud = rig.stepBlocks(16, [](std::int64_t) { return kLoud; });
    for (std::size_t i = 4 * kBlockFrames; i < loud.main.size(); ++i)
        REQUIRE(loud.main[i] == kLoud);
    CHECK(afs.overLevel() == kLoud);
    CHECK_FALSE(afs.over());

    constexpr float kHot = 2.0f; // above +5.1 dBFS by itself (an XY FX FILTER resonance upstream, say)
    rig.stepBlocks(8, [](std::int64_t) { return kHot; });
    CHECK(afs.overLevel() == kHot);
    CHECK(afs.over());
}

TEST_CASE("afs.master: shared peaks follow either channel, hold through silence and respect trim", "[engine][afs]")
{
    mixertest::Rig rig;
    auto& m = rig.m();
    auto& b = *rig.b;
    const bool trim = GENERATE(false, true);
    m.setTrimInMaster(trim);
    m.setGlobal(engine::mix::GlobalParam::OutputTrim, 0.0f);
    m.prepare(44100.0, kBlockFrames, engine::mix::MeterDetail::Peaks);
    auto slot = std::make_unique<engine::afs::AnalogFilterSlot>();
    slot->prepare(44100.0);
    const auto block = [&](float left, float right) {
        m.beginTracks(b);
        b.mainBus.l[0] = left;
        b.mainBus.r[kBlockFrames - 1] = right;
        m.processMaster(b, rig.hooks);
        slot->beginBlock(false, nullptr, nullptr);
        slot->processMaster(b, m.masterOutputPeaks());
        slot->endBlock();
        return slot->overLevel();
    };
    CHECK(block(0.25f, -0.5f) == (trim ? 0.0f : 0.5f));
    CHECK((m.masterOutputPeaks() == nullptr) == trim);
    CHECK(block(-2.0f, 0.125f) == (trim ? 0.0f : 2.0f));
    CHECK(slot->over() == ! trim);
    CHECK(block(0.0f, 0.0f) == (trim ? 0.0f : 2.0f));
    for (int i = 0; i < 350; ++i)
        block(0.0f, 0.0f);
    CHECK(slot->overLevel() == 0.0f);
}

TEST_CASE("afs.engine: with ACTIVE on OVER watches the driven filter input", "[engine][afs]")
{
    const int point = GENERATE(-1, 0); // MASTER, then the LINE IN track
    CAPTURE(point);
    InvertingDelayLoopRig rig;
    auto& afs = rig.engine->analogFilter();
    afs.setDrive(1023); // x4
    afs.setConfig({.active = true, .track = static_cast<std::int8_t>(point)});
    rig.stepBlocks(40, [](std::int64_t) { return 0.25f; });
    REQUIRE(afs.looping());
    CHECK(afs.overLevel() == 1.0f); // 0.25 driven to 1.0: below +5.1 dBFS
    CHECK_FALSE(afs.over());

    rig.stepBlocks(8, [](std::int64_t) { return 0.5f; });
    CHECK(afs.overLevel() == 2.0f); // 0.5 driven to 2.0
    CHECK(afs.over());
}

TEST_CASE("afs.crossfade: a track send follows the DRIVE ramp while the master stays at unity", "[engine][afs]")
{
    constexpr float kLevel = 0.125f;
    const auto dc = [](std::int64_t) { return kLevel; };
    InvertingDelayLoopRig rig;
    auto& afs = rig.engine->analogFilter();
    afs.setConfig({.track = 0}); // the LINE IN track
    rig.stepBlocks(4, dc);
    afs.setDrive(1023);
    afs.setConfig({.active = true, .track = 0});

    const auto prime = rig.stepBlocks(2, dc);
    REQUIRE(afs.priming());
    for (int i = 0; i < engine::afs::ExternalLoop::kSendFade; ++i)
    {
        const float drive = 1.0f + 3.0f * static_cast<float>(std::min(i + 1, 100)) / 100.0f;
        const float sendRamp = static_cast<float>(i + 1) / engine::afs::ExternalLoop::kSendFade;
        CHECK(prime.send[static_cast<std::size_t>(i)] == Catch::Approx(kLevel * drive * sendRamp).margin(1e-5f));
        CHECK(prime.main[static_cast<std::size_t>(i)] == kLevel); // dry: the undriven track, the master at unity
    }
}

TEST_CASE("afs.crossfade: DRIVE turned while ACTIVE is off has reached its value when ACTIVE engages",
          "[engine][afs]")
{
    const int point = GENERATE(-1, 0); // MASTER, then the LINE IN track
    CAPTURE(point);
    const auto track = static_cast<std::int8_t>(point);
    constexpr float kLevel = 0.125f;
    const auto dc = [](std::int64_t) { return kLevel; };
    InvertingDelayLoopRig rig;
    auto& afs = rig.engine->analogFilter();
    afs.setConfig({.track = track});
    rig.stepBlocks(4, dc);
    afs.setDrive(1023); // the 100-sample ramp keeps time while nothing is driven
    const auto off = rig.stepBlocks(4, dc);
    CHECK(off.main.back() == kLevel);
    afs.setConfig({.active = true, .track = track});

    const auto prime = rig.stepBlocks(2, dc);
    REQUIRE(afs.priming());
    for (int i = 0; i < engine::afs::ExternalLoop::kSendFade; ++i)
    {
        const float sendRamp = static_cast<float>(i + 1) / engine::afs::ExternalLoop::kSendFade;
        CHECK(prime.send[static_cast<std::size_t>(i)] == Catch::Approx(4.0f * kLevel * sendRamp).margin(1e-5f));
        CHECK(prime.main[static_cast<std::size_t>(i)] == kLevel); // dry
    }
}

TEST_CASE("afs.crossfade: the master stays at unity while a silent track's point crossfades", "[engine][afs]")
{
    // LINE IN plays on track 0; the filter's point is the silent track 1, so the master carries only track 0.
    constexpr float kLevel = 0.125f;
    const auto dc = [](std::int64_t) { return kLevel; };
    InvertingDelayLoopRig rig;
    auto& afs = rig.engine->analogFilter();
    afs.setConfig({.track = 1});
    afs.setDrive(1023);
    const auto off = rig.stepBlocks(6, dc);
    CHECK(off.main.back() == kLevel);

    afs.setConfig({.active = true, .track = 1});
    REQUIRE(afs.crossfading());
    const auto engage = rig.stepBlocks(24, dc);
    REQUIRE(afs.looping());
    for (float y : engage.main)
        REQUIRE(y == kLevel);

    afs.setConfig({.active = false, .track = 1});
    REQUIRE(afs.crossfading());
    const auto bypass = rig.stepBlocks(8, dc);
    CHECK_FALSE(afs.active());
    for (float y : bypass.main)
        REQUIRE(y == kLevel);
}

TEST_CASE("afs.crossfade: at maximum DRIVE, ACTIVE blends between the dry and driven levels without a step",
          "[engine][afs]")
{
    const int point = GENERATE(-1, 0); // MASTER, then the LINE IN track
    CAPTURE(point);
    const auto track = static_cast<std::int8_t>(point);
    constexpr float kLevel = 0.125f, kDriven = 4.0f * kLevel;
    // The blend's largest step: the level difference over the 256-sample wet ramp.
    constexpr float kStep = (kDriven - kLevel) / static_cast<float>(engine::afs::kCrossfadeSamples) + 1e-5f;
    const auto dc = [](std::int64_t) { return kLevel; };
    InvertingDelayLoopRig rig;
    auto& afs = rig.engine->analogFilter();
    afs.setConfig({.track = track});
    afs.setDrive(1023);
    const auto off = rig.stepBlocks(6, dc);
    CHECK(off.main.back() == kLevel); // ACTIVE off: DRIVE leaves the output at unity
    afs.setConfig({.active = true, .track = track});
    REQUIRE(afs.crossfading());

    const auto engage = rig.stepBlocks(24, dc);
    REQUIRE(afs.looping());
    float previous = kLevel;
    for (float y : engage.main)
    {
        CHECK(y >= previous - 1e-5f); // the wet weight only rises
        CHECK(y - previous <= kStep);
        CHECK(y <= kDriven + 1e-5f);
        previous = y;
    }
    CHECK(engage.main.back() == Catch::Approx(kDriven).margin(1e-5f));

    afs.setConfig({.active = false, .track = track});
    REQUIRE(afs.crossfading());
    const auto bypass = rig.stepBlocks(8, dc);
    CHECK_FALSE(afs.active());
    previous = kDriven;
    for (float y : bypass.main)
    {
        CHECK(y <= previous + 1e-5f);
        CHECK(previous - y <= kStep);
        CHECK(y >= kLevel - 1e-5f);
        previous = y;
    }
    CHECK(bypass.main.back() == kLevel);
}

TEST_CASE("afs.controller: a silent track controls the board and restores panel settings on bypass", "[engine][afs-control]")
{
    auto e = makeEngine({.active = false});
    thru(*e, 0);
    auto& fx = e->fx();
    const int type = fx::typeIndexOf(fx.types(fx::SlotKind::Insert), "afsControl");
    REQUIRE(type >= 0);
    constexpr int slot = engine::fxbank::insertSlot(3, 2);
    e->setFxType(0, slot, type);
    e->setFxKnob(0, slot, type, 0, 0.25f);
    e->setFxKnob(0, slot, type, 1, 1.0f);
    e->setFxKnob(0, slot, type, 2, 1.0f);
    const auto wet = run(*e, 2048, 64, true);
    CHECK(e->analogFxHighpass() == 256);
    CHECK(e->uiFeed().afsFx.drive == 1023);
    CHECK(e->uiFeed().afsLooping);
    CHECK(wet.main.back() == kReturn);
    CHECK(wet.send.back() == Catch::Approx(4.0f * inputAt(2047 - kBlockFrames)));

    // The panel can move while the insert owns the board. Bypass exposes its latest value: the scene's ACTIVE is off,
    // so DRIVE leaves the master at unity, and engaging the filter sends the master driven by the panel's 512.
    e->analogFilter().setDrive(512);
    e->setFxBypass(0, slot, true);
    const auto dry = run(*e, 2048, 64, true);
    CHECK(e->analogFxHighpass() == -1);
    CHECK_FALSE(e->uiFeed().afsLooping);
    CHECK(dry.main.back() == inputAt(2047 - kBlockFrames));
    e->analogFilter().setConfig({.active = true});
    const auto panel = run(*e, 2048, 64, true);
    CHECK(panel.send.back() == Catch::Approx(engine::afs::driveGain(512) * inputAt(2047 - kBlockFrames)));
    e->analogFilter().setConfig({.active = false});
    run(*e, 2048, 64, true);

    // Restore the insert and run the real track LFO through the FX modulation matrix on all three knobs.
    e->setFxBypass(0, slot, false);
    for (int k = 0; k < 3; ++k)
    {
        e->setFxKnob(0, slot, type, k, 0.5f);
        engine::mod::LfoParams lfo;
        lfo.destination = params::fxParamId(2, k);
        lfo.depth = 127;
        lfo.speed = 0; // the fastest, 16 Hz: both halves of the square within the 93 ms below
        lfo.shape = model::LfoShape::Square;
        e->lfos().setParams(0, 3, lfo);
        bool low = false, high = false;
        for (int i = 0; i < 64; ++i)
        {
            run(*e, 64, 64, true);
            const auto c = e->uiFeed().afsFx;
            const int value = k == 0 ? c.highpass : (k == 1 ? c.drive : static_cast<int>(c.active));
            low |= value == 0;
            high |= value == (k == 2 ? 1 : 1023);
        }
        CAPTURE(k);
        CHECK(low);
        CHECK(high);
    }
    e->setFxType(0, slot, -1);
    run(*e, 512, 64, true);
    CHECK(e->analogFxHighpass() == -1);
    CHECK_FALSE(e->uiFeed().afsLooping);
}

TEST_CASE("afs.controller: one insert owns the board across locks, track swaps and scene changes", "[engine][afs-control]")
{
    auto e = makeEngine({});
    auto& bank = e->fx();
    const int type = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "afsControl");
    REQUIRE(type >= 0);
    const int first = engine::fxbank::insertSlot(1, 1), second = engine::fxbank::insertSlot(2, 1);
    for (int slot : {second, first})
        bank.setType(slot, type);
    bank.setKnob(first, type, 0, 0.25f);
    bank.setKnob(second, type, 0, 1.0f);
    CHECK(bank.analogFilterControls().highpass == 256);
    CHECK(bank.analogFilterControls().slot == first);
    CHECK(bank.insertIdle(1)); // a control-only track needs no audio work, including for silent steps
    CHECK(bank.insertIdle(2));
    engine::fxbank::FxStepLocks locks;
    locks.type[1] = static_cast<std::int8_t>(type);
    locks.mask[1] = 1;
    locks.value[1][0] = 0.5f;
    bank.applyStepLocks(1, locks);
    CHECK(bank.analogFilterControls().highpass == 512);
    bank.exchangeInserts(1, 2);
    CHECK(bank.analogFilterControls().highpass == 1023);
    bank.setBypass(first, true);
    CHECK(bank.analogFilterControls().highpass == 512);
    CHECK(bank.analogFilterControls().slot == second);
    // The old controller has no audio tail. Replacing it must let a real effect start.
    const int filter = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "filter");
    REQUIRE(filter >= 0);
    bank.setType(second, filter);
    run(*e, 2048, 64, true);
    CHECK(bank.slot(second).current() == filter);
    CHECK(bank.analogFilterControls().highpass == -1);
    bank.setType(second, type);
    run(*e, 2048, 64, true);
    CHECK(bank.slot(second).current() == type);
    CHECK(bank.insertIdle(2));
    engine::scene::SceneImage next;
    next.scene = 1;
    e->installScene(next);
    e->activateScene(1);
    CHECK(bank.analogFilterControls().highpass == -1);
}
