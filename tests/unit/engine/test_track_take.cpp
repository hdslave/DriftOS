// SOURCE TRACK 1 … 16 (model/InputCodes.h kCodeTrackFirst) through the whole engine: one track recorded while the
// whole song plays. Track 5 (the part to keep) and track 1 (the song) play from the pattern, the microphone is on LINE
// IN with the input monitor on. A take of track 5 is that track alone, sample for sample what it is with nothing else
// playing, from the bar's first frame, also with an insert FX that looks ahead; LIVE SAMPLING starts and ends it on the
// PATTERN QUANTIZE lines, RETRO takes the bar before, a muted track gives silence.
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxModel.h"
#include "engine/seq/PatternData.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "model/InputCodes.h"
#include "model/Pattern.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace cap = base::capture;
using engine::bridge::ControlId;

namespace
{
constexpr std::int64_t kBar = 88200; // 120 BPM at 44.1 kHz: 1378.125 blocks, so bar 2 begins mid-block
constexpr int kHit = 4000;           // the samples: shorter than a step pair, so each onset follows silence
constexpr int kPart = 4, kSong = 0;  // tracks 5 and 1
constexpr int kInto = 8;             // the take goes to track 9
constexpr int kPartCode = model::input::kCodeTrackFirst + kPart;

struct Session
{
    using Buf = std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter>;
    Buf part = hit(0.3f), song = hit(0.5f);
    std::unique_ptr<engine::Engine> eng = std::make_unique<engine::Engine>();
    std::unique_ptr<engine::bridge::EngineBridge> bridge;
    cap::CaptureHub* hub = new cap::CaptureHub();
    std::vector<std::vector<float>> outs {engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames)};
    std::vector<float> mic, silence = std::vector<float>(engine::kBlockFrames);
    std::int64_t frame = 0; // since PLAY

    explicit Session(bool everything, bool lookAhead = false)
        : mic(engine::kBlockFrames, everything ? 0.2f : 0.0f)
    {
        eng->prepare(engine::EngineConfig {});
        bridge = std::make_unique<engine::bridge::EngineBridge>(*eng);
        REQUIRE(bridge->installSample(0, kPart, part.get()));
        REQUIRE(bridge->installSample(0, kSong, song.get()));
        model::Pattern pattern;
        pattern.cells[kPart][0].trig = model::Trig::Full; // every bar's downbeat
        for (std::size_t s = 0; everything && s < 16; s += 2) // lint-ok: a 16-step pattern
            pattern.cells[kSong][s].trig = model::Trig::Full;
        REQUIRE(bridge->installRaw(engine::bridge::InstallKind::Pattern, 0, 0, engine::seq::buildPattern(pattern),
                                   &engine::seq::destroyPattern));
        eng->transport().setTempo(120.0);
        if (lookAhead)
        {
            auto& bank = eng->fx();
            const int slot = engine::fxbank::insertSlot(kPart, 0);
            const int comp = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "compressor");
            REQUIRE(comp >= 0);
            const auto* desc = fx::EffectRegistry::builtin().find("compressor");
            REQUIRE(desc != nullptr);
            bank.setType(slot, comp);
            bank.setOption(slot, comp, engine::fxbank::optionIndexOf(*desc, "compressor", "lookAhead"), 1);
        }
        REQUIRE(hub->ring.allocate(static_cast<std::int64_t>(12 * base::kEngineRate)));
        REQUIRE(bridge->control(ControlId::Monitor, 0, true)); // the player hears the microphone
        run(8);
        eng->sampling().install(hub);
        eng->sampling().setLiveMode(true);
        run(4);
    }
    ~Session()
    {
        eng->sampling().install(nullptr);
        hub->release();
    }
    Session(const Session&) = delete;
    Session& operator= (const Session&) = delete;

    static Buf hit(float level)
    {
        Buf b(dsp::allocateSampleBuffer(kHit, 1, base::kEngineRate));
        REQUIRE(b);
        std::fill_n(dsp::writableChannel(b.get(), 0), kHit, level);
        return b;
    }
    void run(std::int64_t blocks)
    {
        std::array<float*, engine::Engine::kOutputs> out {};
        for (std::size_t c = 0; c < out.size(); ++c)
            out[c] = outs[c].data();
        std::array<const float*, engine::Engine::kInputs> in {};
        in.fill(silence.data());
        in[model::input::kInLineL] = in[model::input::kInLineR] = mic.data();
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = engine::Engine::kInputs;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        for (std::int64_t i = 0; i < blocks; ++i)
        {
            base::rt::ScopedRealtimeThread rt;
            eng->process(io);
        }
    }
    void play() { REQUIRE(bridge->transport(engine::TransportCmd::Play)); }
    void to(double bars) // on to this bar position since PLAY
    {
        const auto want = static_cast<std::int64_t>(bars * static_cast<double>(kBar));
        run((want - frame) / engine::kBlockFrames);
        frame += (want - frame) / engine::kBlockFrames * engine::kBlockFrames;
    }
    engine::taps::LiveSampler& lane() { return eng->sampling().lane(kInto); }
    cap::LiveLaneStatus& status() { return hub->status.lane(kInto); }
    void arm(int code, int lengthIndex)
    {
        auto& s = eng->sampling();
        s.setLiveLength(lengthIndex);
        s.setLiveInput(kInto, code);
        s.liveArm(0, kInto, 0, false);
    }
    std::vector<float> read(std::int64_t from, std::int64_t n, bool right = false)
    {
        std::vector<float> l(static_cast<std::size_t>(n)), r(static_cast<std::size_t>(n));
        REQUIRE(hub->ring.read(from, static_cast<int>(n), l.data(), r.data()));
        return right ? r : l;
    }
};

float loudest(const std::vector<float>& x, std::int64_t from, std::int64_t to)
{
    float m = 0.0f;
    for (auto i = from; i < to; ++i)
        m = std::max(m, std::abs(x[static_cast<std::size_t>(i)]));
    return m;
}

// The first frame that sounds, -1 = none.
std::int64_t onset(const std::vector<float>& x)
{
    const auto it = std::find_if(x.begin(), x.end(), [](float v) { return std::abs(v) > 1e-4f; });
    return it == x.end() ? -1 : it - x.begin();
}

constexpr int kOneBar = 4; // kLiveBeats: 4 beats
} // namespace

TEST_CASE("track take: SOURCE TRACK 5 records that track alone while the song and the microphone play",
          "[engine][taps][track-source]")
{
    const bool lookAhead = GENERATE(false, true);
    CAPTURE(lookAhead);
    const auto take = [&](bool everything, int code) {
        Session s(everything, lookAhead);
        s.play();
        s.to(0.5);
        s.arm(code, kOneBar);
        s.to(2.6);
        REQUIRE(s.lane().state() == cap::LiveState::Done);
        CHECK(s.lane().take().length == kBar);
        CHECK(s.eng->fx().insertLatency(kPart) == s.hub->status.latency.load());
        CHECK((s.eng->fx().insertLatency(kPart) > 0) == lookAhead);
        auto l = s.read(s.lane().take().start, kBar);
        CHECK(l == s.read(s.lane().take().start, kBar, true)); // centred: both sides
        CHECK(loudest(s.read(s.lane().take().start - 64, 64), 0, 64) < 1e-4f); // nothing before the bar
        return l;
    };
    const auto alone = take(false, kPartCode);
    const auto inSong = take(true, kPartCode);
    CHECK(onset(alone) == 0); // the bar's first frame, the insert's look-ahead compensated
    CHECK(loudest(alone, 100, kHit - 100) > 0.05f);
    CHECK(inSong == alone); // sample for sample: no song, no microphone
}

TEST_CASE("track take: RESAMPLE of the same bar has the song and the microphone in it", "[engine][taps][track-source]")
{
    Session s(true);
    s.play();
    s.to(0.5);
    s.arm(model::input::kCodeSpecial, kOneBar);
    s.to(2.6);
    REQUIRE(s.lane().state() == cap::LiveState::Done);
    const auto l = s.read(s.lane().take().start, kBar);
    CHECK(loudest(l, kHit + 1000, kBar / 8 - 100) > 0.05f); // where both samples are silent: the monitored microphone
}

TEST_CASE("track take: LIVE SAMPLING begins and ends a take on the bar lines, wherever the pad is pressed",
          "[engine][taps][track-source][live-stop]")
{
    const double press = GENERATE(2.05, 2.5, 2.95); // into the take's second bar
    const int length = GENERATE(engine::taps::kLiveManual, 7); // MANUAL, 32 BEATS
    CAPTURE(press, length);
    Session s(true);
    s.play();
    s.to(0.4);
    s.arm(kPartCode, length);
    s.to(press);
    REQUIRE(s.lane().state() == cap::LiveState::Recording);
    s.eng->sampling().liveDisarm(kInto, false);
    s.run(2);
    s.frame += 2 * engine::kBlockFrames;
    CHECK(s.lane().state() == cap::LiveState::Recording); // on to the line
    CHECK(s.status().liveStopping.load() == 1);
    s.to(3.1);
    REQUIRE(s.lane().state() == cap::LiveState::Done);
    CHECK(s.status().liveStopping.load() == 0);
    CHECK(s.lane().take().length == 2 * kBar);
    CHECK(s.status().liveBars.load() == 2.0f);
    const auto l = s.read(s.lane().take().start, 2 * kBar);
    CHECK(onset(l) == 0);                                  // begins with a bar …
    CHECK(loudest(l, kBar - 64, kBar) < 1e-4f);            // … its second bar where a loop of it expects it …
    CHECK(std::abs(l[static_cast<std::size_t>(kBar) + 200]) > 0.05f);
    CHECK(onset(s.read(s.lane().take().start + 2 * kBar, 256)) == 0); // … and ends where the next begins
}

TEST_CASE("track take: RETRO keeps the track's bar that just played", "[engine][taps][track-source]")
{
    Session s(true);
    auto& smp = s.eng->sampling();
    smp.setLiveRetro(true);
    smp.setSource(kPartCode); // the screen's track's SOURCE: the ring fills from it
    s.play();
    s.to(2.5);
    s.arm(kPartCode, kOneBar);
    s.run(2);
    REQUIRE(s.lane().state() == cap::LiveState::Done);
    CHECK(s.lane().take().length == kBar);
    const auto l = s.read(s.lane().take().start, kBar);
    CHECK(onset(l) == 0);
    CHECK(loudest(l, kHit + 1000, kBar) < 1e-4f); // no song, no microphone
}

TEST_CASE("track take: a muted track records silence, not its last block", "[engine][taps][track-source]")
{
    Session s(true);
    const auto scope = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {kPart});
    s.play();
    s.to(1.02); // inside track 5's sample
    REQUIRE(s.bridge->setParam(params::ParamId::TrackMute, scope, 1.0f));
    s.arm(kPartCode, kOneBar);
    s.to(3.1);
    REQUIRE(s.lane().state() == cap::LiveState::Done);
    CHECK(loudest(s.read(s.lane().take().start, kBar), 0, kBar) == 0.0f);
}
