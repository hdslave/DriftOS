// The heard VOLUME, PAN, SEND and PITCH the engine publishes once per period for the GUI's live marks
// (engine/mix/TrackLive.h): the mixer's applied strip and the sample voice's modulated pitch, per track, with a bit
// where they differ from the stored values. A modulation through the track sink (where LFO, ENV, AT, the touch strip
// and motion lanes all arrive), a step lock and a motion lane played through the matrix move them; a release brings
// back the stored values and clears the bits. The engine's feed carries them for every track.
#include "MixerTestUtil.h"
#include "NoteRig.h"

#include "base/rt/RealtimeContract.h"
#include "engine/BlockBuffers.h"
#include "engine/Engine.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/mix/TrackLive.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/MotionPlayer.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <vector>

using engine::mod::ModValue;
using params::ParamId;

namespace
{
std::uint16_t movedAny(const engine::mix::TrackLive& l) noexcept
{
    return static_cast<std::uint16_t>(l.movedVolume | l.movedPan | l.movedSend | l.movedPitch);
}
} // namespace

TEST_CASE("track live: the stored values until a modulation or a step lock moves them", "[engine][track-live]")
{
    auto rig = notetest::makeRig();
    engine::mod::TrackModSink sink;
    sink.attach(&rig->sources, &rig->mixer);
    engine::mix::TrackLive live;
    const auto publish = [&] { engine::mix::publishTrackLive(rig->mixer, rig->sources, live); };

    constexpr int t = 3;
    constexpr auto bit = static_cast<std::uint16_t>(1u << t);
    auto strip = rig->mixer.strip(0, t);
    strip.volume = 90;
    strip.pan = -10;
    strip.send = 20;
    rig->mixer.setStrip(0, t, strip, 0);
    rig->src(t).setPlayback(voicetest::playback(0, engine::voice::kWholeSample, false, 0, false, 300.0f)); // +3 st
    publish();
    CHECK(live.volume[t] == 90);
    CHECK(live.pan[t] == -10);
    CHECK(live.send[t] == 20);
    CHECK(live.pitch[t] == Catch::Approx(3.0f));
    CHECK(live.volume[0] == rig->mixer.strip(0, 0).volume);
    CHECK(movedAny(live) == 0); // nothing moves them

    ModValue lfo; // a quarter of each range up
    lfo.offset01 = 0.25f;
    for (const auto dest : {ParamId::TrackVolume, ParamId::TrackPan, ParamId::SendAmount, ParamId::PlaybackPitch})
        REQUIRE(sink.modulate(t, dest, lfo));
    publish();
    CHECK(live.volume[t] == rig->mixer.applied(t).volume);
    CHECK(live.volume[t] > 90);
    CHECK(live.pan[t] == rig->mixer.applied(t).pan);
    CHECK(live.pan[t] > -10);
    CHECK(live.send[t] == rig->mixer.applied(t).send);
    CHECK(live.send[t] > 20);
    CHECK(live.pitch[t] == Catch::Approx(3.0f + 0.25f * 48.0f)); // the voice's law: a quarter of ±24 st
    CHECK(live.movedVolume == bit);
    CHECK(live.movedPan == bit);
    CHECK(live.movedSend == bit);
    CHECK(live.movedPitch == bit);
    CHECK(rig->mixer.strip(0, t).volume == 90); // the stored values stay

    for (const auto dest : {ParamId::TrackVolume, ParamId::TrackPan, ParamId::SendAmount, ParamId::PlaybackPitch})
        sink.release(t, dest);
    publish();
    CHECK(live.volume[t] == 90);
    CHECK(live.pitch[t] == Catch::Approx(3.0f));
    CHECK(movedAny(live) == 0);

    // A step's lock: heard, not stored.
    float values[35] {};
    std::uint8_t change[35] {};
    mixertest::FakeLockSet locks;
    locks.values = values;
    locks.change = change;
    locks.mask = 1u << engine::mix::kLockVolume | 1u << engine::mix::kLockSend;
    values[engine::mix::kLockVolume] = 10.0f;
    values[engine::mix::kLockSend] = 127.0f;
    rig->mixer.applyLocks(t, &locks, 0);
    publish();
    CHECK(live.volume[t] == 10);
    CHECK(live.send[t] == 127);
    CHECK(live.movedVolume == bit);
    CHECK(live.movedSend == bit);
    CHECK(live.movedPan == 0);
    rig->mixer.applyLocks(t, static_cast<const mixertest::FakeLockSet*>(nullptr), 0);
    publish();
    CHECK(movedAny(live) == 0);
}

namespace
{
struct SetDeleter
{
    void operator() (const engine::mod::MotionSet* s) const noexcept { engine::mod::destroyMotion(s); }
};

model::MotionLane lane(const char* key, std::initializer_list<model::MotionPoint> pts)
{
    model::MotionLane l;
    l.param = key;
    l.pattern = 0;
    l.points = pts;
    return l;
}
} // namespace

TEST_CASE("track live: a motion lane's values are heard and published", "[engine][track-live][motion]")
{
    auto rig = notetest::makeRig();
    engine::mod::TrackModSink sink;
    sink.attach(&rig->sources, &rig->mixer);
    auto scene = std::make_unique<model::Scene>();
    scene->patterns[0].length = 16; // lint-ok: a 16-step pattern
    // track 2: VOLUME 0 at step 0 up to 127 at step 8; PITCH +12 st throughout
    scene->tracks[2].motion.push_back(lane("track.volume", {{0.0, 0.0, {}}, {8.0, 127.0, {}}}));
    scene->tracks[2].motion.push_back(lane("playback.pitch", {{0.0, 12.0, {}}}));
    std::unique_ptr<const engine::mod::MotionSet, SetDeleter> set {engine::mod::buildMotion(*scene, 0)};
    REQUIRE(set != nullptr);
    engine::mod::ModMatrix matrix;
    engine::mod::MotionPlayer player;
    player.install(0, 0, set.get());
    auto bank = std::make_unique<engine::fxbank::FxSlotBank>();
    engine::BlockBuffers::Timing timing;
    engine::BlockContext playing;
    playing.playing = true;
    playing.ppqStart = 1.0; // 4 steps into the pattern
    playing.ppqEnd = 1.01;
    engine::mix::TrackLive live;
    {
        base::rt::ScopedRealtimeThread rt;
        player.process(playing, timing, matrix);
        matrix.applyBlock(*bank, sink);
        engine::mix::publishTrackLive(rig->mixer, rig->sources, live);
    }
    CHECK(live.volume[2] == 64); // half way up the lane (63.5)
    CHECK(live.movedVolume == 1u << 2);
    CHECK(live.pitch[2] == Catch::Approx(12.0f));
    CHECK(live.movedPitch == 1u << 2);

    engine::BlockContext stopped; // the transport stops: the lanes let go
    player.process(stopped, timing, matrix);
    matrix.applyBlock(*bank, sink);
    engine::mix::publishTrackLive(rig->mixer, rig->sources, live);
    CHECK(live.volume[2] == rig->mixer.strip(0, 2).volume);
    CHECK(movedAny(live) == 0);
}

TEST_CASE("track live: the engine's feed carries every track's values", "[engine][track-live]")
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig {});
    std::vector<float> silence(engine::kBlockFrames), sink(engine::kBlockFrames);
    std::array<const float*, engine::Engine::kInputs> in {};
    in.fill(silence.data());
    std::array<float*, engine::Engine::kOutputs> out {};
    out.fill(sink.data()); // every output into one scratch buffer: only the feed is read
    engine::AudioIO io;
    io.in = in.data();
    io.numIn = engine::Engine::kInputs;
    io.out = out.data();
    io.numOut = engine::Engine::kOutputs;
    io.frames = engine::kBlockFrames;
    {
        base::rt::ScopedRealtimeThread rt;
        e->process(io);
    }
    const auto feed = e->uiFeed();
    for (int t = 0; t < engine::kTracks; ++t)
    {
        CHECK(feed.trackLive.volume[static_cast<std::size_t>(t)] == e->mixer().strip(0, t).volume);
        CHECK(feed.trackLive.pitch[static_cast<std::size_t>(t)] == 0.0f);
    }
    CHECK(feed.trackLive.volume[0] == 100); // the default strip
    CHECK(movedAny(feed.trackLive) == 0);
}

TEST_CASE("track live: retained marks follow edits, swaps, locks and pitch-only periods", "[engine][track-live]")
{
    auto rig = notetest::makeRig();
    auto& mixer = rig->mixer;
    engine::mix::TrackLive retained;
    const auto check = [&](bool changed) {
        const bool refresh = mixer.takeLevelChanges();
        CHECK(refresh == changed);
        engine::mix::publishTrackLive(mixer, rig->sources, retained, refresh);
        engine::mix::TrackLive reference;
        engine::mix::publishTrackLive(mixer, rig->sources, reference);
        CHECK(retained == reference);
    };
    check(true);
    check(false);
    auto strip = mixer.strip(0, 0);
    strip.volume = 77;
    mixer.setStrip(0, 0, strip, 0);
    check(true);
    float values[engine::mix::kLockVolume + 1] {65.0f};
    mixertest::FakeLockSet locks {1u << engine::mix::kLockVolume, values};
    mixer.applyLocks(0, &locks, 0);
    check(true);
    CHECK(retained.movedVolume == 1);
    strip.volume = 65; // only the stored value moved under the lock
    mixer.setStrip(0, 0, strip, 0);
    check(true);
    CHECK(retained.movedVolume == 0);
    mixer.applyLocks(0, static_cast<const mixertest::FakeLockSet*>(nullptr), 0);
    check(true);
    mixer.setModulation(0, engine::mix::Mixer::StripMod::Volume, 10.0f);
    check(true);
    rig->src(0).setPlayback(voicetest::playback(0, engine::voice::kWholeSample, false, 0, false, -350.0f));
    check(false);
    CHECK(retained.pitch[0] == -3.5f);
    mixer.exchangeTracks(0, 0, 15, true);
    check(true);
    check(false);
    mixer.setScene(1, 0);
    check(true);
    check(false);
}
