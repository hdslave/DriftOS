// MASTER TEMPO and SLICE through the whole engine and its bridge (ported from v1 test_stretch_engine and
// test_slice_engine): a sample installed per (scene, track) with TIME STRETCH = MASTER TEMPO plays at the transport
// tempo at its own pitch, a backend change is installed at a block start; the slice table travels as an install per
// scene × track, swaps in at a block start and retires the old one, and SLICE pad hits play the selected track's paged
// slice, with its own sound in every TIME STRETCH mode. Every block renders under the real-time contract.
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/scene/SceneImage.h"
#include "model/Pattern.h"
#include "model/Project.h"
#include "unit/engine/NoteRig.h"
#include "unit/engine/VoiceHarness.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <numbers>
#include <thread>
#include <vector>

using engine::Engine;
using engine::bridge::ControlId;
using engine::bridge::EngineBridge;
using engine::bridge::InstallKind;
using params::ParamId;

namespace
{
struct Out
{
    std::vector<float> l, r;
};

Out render(Engine& e, int frames, int period)
{
    Out o;
    std::vector<float> inL(static_cast<std::size_t>(period)), inR(static_cast<std::size_t>(period));
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(static_cast<std::size_t>(period)));
    std::array<float*, Engine::kOutputs> out {};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::array<const float*, 2> in {inL.data(), inR.data()};
    while (frames > 0)
    {
        const int n = std::min(frames, period);
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = n;
        {
            base::rt::ScopedRealtimeThread rt;
            e.process(io);
        }
        o.l.insert(o.l.end(), bufs[0].begin(), bufs[0].begin() + n);
        o.r.insert(o.r.end(), bufs[1].begin(), bufs[1].begin() + n);
        frames -= n;
    }
    return o;
}

float peak(const std::vector<float>& x)
{
    float p = 0.0f;
    for (float v : x)
        p = std::max(p, std::fabs(v));
    return p;
}

long lastAbove(const std::vector<float>& x, float level)
{
    for (std::size_t i = x.size(); i-- > 0;)
        if (std::fabs(x[i]) > level)
            return static_cast<long>(i);
    return -1;
}

engine::notes::LiveNote pad(int p, int track)
{
    engine::notes::LiveNote n;
    n.pad = static_cast<std::int8_t>(p);
    n.track = static_cast<std::uint8_t>(track);
    n.velocity = 127;
    return n;
}

base::Scope trackScope(int s, int t) { return base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t}); }

std::unique_ptr<model::slice::SliceTable> grid(int count, int window, std::int64_t frames)
{
    auto t = std::make_unique<model::slice::SliceTable>();
    t->slices = count;
    t->firstPadSlice = window * base::kPads;
    t->frames = frames;
    for (int i = 0; i <= count; ++i)
        t->points[static_cast<std::size_t>(i)] = frames * i / count;
    return t;
}
} // namespace

TEST_CASE("engine.stretch: a MASTER TEMPO pad hit follows the transport tempo at its own pitch", "[engine][stretch]")
{
    voicetest::TestBuffer buf(voicetest::sine(44100, 440.0, voicetest::kRate, 0.5f)); // 1 s at "120 BPM"
    {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig {});
        {
            EngineBridge b(*e);
            REQUIRE(b.installSample(0, 0, buf.get(), false, 120.0f));
            REQUIRE(b.setParam(ParamId::PlaybackStretch, trackScope(0, 0), 2.0f)); // MASTER TEMPO
            REQUIRE(b.setParam(ParamId::ProjectTempo, base::Scope::project(), 60.0f));
            CHECK(e->stretchBank().sampleTempo(0, 0) == 0.0f); // pending with the sample until the next block
            render(*e, 1024, 256);
            CHECK(e->stretchBank().sampleTempo(0, 0) == 120.0f);
            REQUIRE(b.postNote(pad(0, 0)));
            const auto out = render(*e, 3 * 44100, 256);
            CHECK(peak(out.l) > 0.1f);
            CHECK(std::fabs(voicetest::frequency(out.l, 4410, 80000) - 440.0) <= 1.0);
            const long end = lastAbove(out.l, 0.02f);
            INFO("end " << end);
            CHECK(std::fabs(static_cast<double>(end) - 88200.0) <= 1800.0); // 2 s (the release adds a little)

            // A backend change: built on this thread, installed by the audio thread at its next block.
            REQUIRE(e->stretchBank().select("pvoc"));
            REQUIRE(b.postNote(pad(0, 0)));
            const auto again = render(*e, 8192, 256);
            CHECK(e->stretchBank().installedName() == "pvoc");
            CHECK(e->sources().sample(0).voice().stretching());
            CHECK(std::fabs(voicetest::frequency(again.l, 2048, 8192) - 440.0) <= 2.0);
            e->stretchBank().collect();
            REQUIRE(b.installSample(0, 0, nullptr));
            render(*e, 16384, 256);
            CHECK(e->stretchBank().sampleTempo(0, 0) == 0.0f);
        }
    }
    CHECK(buf.refs() == 0);
}

TEST_CASE("engine.stretch: priming is granted in track order, the same with the fork-join", "[engine][stretch]")
{
    voicetest::TestBuffer buf(voicetest::sine(44100, 330.0, voicetest::kRate, 0.25f));
    auto run = [&](bool forkJoin) {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig {});
        engine::parallel::ForkJoin fj;
        std::thread helper;
        if (forkJoin)
        {
            helper = std::thread([&] { fj.workerLoop(); });
            e->setForkJoin(&fj);
        }
        std::vector<float> l;
        {
            EngineBridge b(*e);
            for (int t = 0; t < base::kTracks; ++t)
            {
                REQUIRE(b.installSample(0, t, buf.get(), false, 120.0f));
                // MASTER TEMPO and TWO BAND share the same two starts per block.
                const auto mode = t % 2 == 0 ? model::StretchMode::MasterTempo : model::StretchMode::TwoBand;
                REQUIRE(b.setParam(ParamId::PlaybackStretch, trackScope(0, t), static_cast<float>(mode)));
            }
            REQUIRE(b.setParam(ParamId::ProjectTempo, base::Scope::project(), 90.0f));
            render(*e, 256, 64);
            for (int t = base::kTracks; t-- > 0;) // all 16 in one block: 2 prime per block, the rest wait
                REQUIRE(b.postNote(pad(t, t)));
            l = render(*e, 64 * 16, 64).l;
            int stretching = 0;
            for (int t = 0; t < base::kTracks; ++t)
                stretching += e->sources().sample(t).voice().stretching() ? 1 : 0;
            CHECK(stretching == base::kTracks);
            REQUIRE(b.postNote(pad(0, 0)));
            const auto more = render(*e, 2048, 64).l;
            l.insert(l.end(), more.begin(), more.end());
            for (int t = 0; t < base::kTracks; ++t)
                REQUIRE(b.installSample(0, t, nullptr));
            render(*e, 4096, 64);
        }
        if (forkJoin)
        {
            e->setForkJoin(nullptr);
            fj.stop();
            helper.join();
        }
        return l;
    };
    const auto serial = run(false);
    const auto parallel = run(true);
    REQUIRE(serial.size() == parallel.size());
    CHECK(peak(serial) > 0.05f);
    CHECK(std::equal(serial.begin(), serial.end(), parallel.begin()));
    CHECK(buf.refs() == 0);
}

TEST_CASE("engine.slice: the table swaps in at a block start; SLICE pad hits play the paged slice", "[engine][slice]")
{
    constexpr int frames = 64 * 256; // 64 slices of 256 frames
    voicetest::TestBuffer buf(voicetest::sine(frames, 330.0, voicetest::kRate, 0.5f));
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    {
        EngineBridge b(*e);
        REQUIRE(b.installSample(0, 2, buf.get()));
        REQUIRE(b.control(ControlId::SelectedTrack, 0.0f, false, 2));
        REQUIRE(b.control(ControlId::PadMode, static_cast<float>(engine::notes::PadMode::Slice)));
        auto t64 = grid(64, 1, frames);
        const auto* table = t64.get();
        REQUIRE(b.install(InstallKind::SliceMap, 0, 2, std::move(t64)));
        CHECK(e->sliceMap(0, 2) == nullptr); // nothing before the next block
        render(*e, 64, 64);
        CHECK(e->sliceMap(0, 2) == table);

        REQUIRE(b.postNote(pad(3, 3))); // pad 4 → slice 16·1 + 3 = slice 20
        render(*e, 128, 64);
        const auto& src = e->sources().sample(2);
        CHECK(src.playingSlice() == 19);
        CHECK(src.voice().position() >= 19 * 256);
        CHECK(src.voice().position() < 20 * 256);
        CHECK_FALSE(e->sources().sample(3).voice().active()); // the pad's own track stays silent
        render(*e, 512, 64);
        CHECK_FALSE(src.voice().mainActive()); // the slice ended at its end (256 frames)

        // A re-slice: the new table replaces the old one at the next block start; the old one retires.
        auto t8 = grid(8, 0, frames);
        const auto* next = t8.get();
        REQUIRE(b.install(InstallKind::SliceMap, 0, 2, std::move(t8)));
        render(*e, 64, 64);
        CHECK(e->sliceMap(0, 2) == next);
        render(*e, 256, 64);
        CHECK(b.collect() == 1); // the 64-slice table
        REQUIRE(b.postNote(pad(12, 12))); // pad 13: an 8-slice grid has none
        render(*e, 128, 64);
        CHECK_FALSE(src.voice().active());
        REQUIRE(b.postNote(pad(7, 7))); // pad 8 = slice 8 of 8
        render(*e, 128, 64);
        CHECK(src.playingSlice() == 7);
        CHECK(src.voice().position() >= 7 * frames / 8);
        REQUIRE(b.installSample(0, 2, nullptr));
        render(*e, 1024, 64);
    }
    e.reset();
    CHECK(buf.refs() == 0);
}

TEST_CASE("engine.slice: each scene × track has its own table, applied with its scene", "[engine][slice]")
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    EngineBridge b(*e);
    auto t = grid(32, 0, 1000);
    const auto* other = t.get();
    REQUIRE(b.install(InstallKind::SliceMap, 5, 0, std::move(t)));
    render(*e, 64, 64);
    CHECK(e->sliceMap(5, 0) == other);
    CHECK(e->sliceMap(0, 0) == nullptr);
}

TEST_CASE("step LFO: a live pad rings through a suppressed step and its mixer locks", "[engine][step-lfo]")
{
    voicetest::TestBuffer buf(voicetest::sine(22050, 330.0, voicetest::kRate, 0.4f));
    auto play = [&](bool withStep) {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig {});
        EngineBridge b(*e);
        REQUIRE(b.installSample(0, 0, buf.get()));
        model::Pattern pattern;
        if (withStep)
        {
            pattern.cells[0][1].trig = model::Trig::Full;
            pattern.setLock({1, 0, model::LockSlot::Mute, 1.0});
            pattern.setLock({1, 0, model::LockSlot::Velocity, 0.0});
            pattern.cells[0][1].retrig = 4;
        }
        REQUIRE(b.installRaw(InstallKind::Pattern, 0, 0, engine::seq::buildPattern(pattern),
                             &engine::seq::destroyPattern));
        engine::mod::LfoParams p;
        p.shape = model::LfoShape::Square;
        p.mode = model::LfoTriggerMode::Free;
        p.sync = true; // the default division stays positive across the first two hits
        p.destination = ParamId::TrackMute;
        e->lfos().setParams(0, 0, p);
        e->transport().setTempo(120.0);
        b.transport(engine::TransportCmd::Play);
        REQUIRE(b.postNote(pad(0, 0)));
        return render(*e, 12000, 256);
    };
    const auto reference = play(false);
    REQUIRE(lastAbove(reference.l, 0.05f) > 11000);
    const auto muted = play(true);
    CHECK(muted.l == reference.l);
    CHECK(muted.r == reference.r);
    CHECK(buf.refs() == 0);
}

TEST_CASE("engine: Sample LFO START and LENGTH set each note's region at its onset", "[engine][sample-region-lfo]")
{
    constexpr int frames = 6144;
    constexpr int baseStart = 256;
    constexpr int startDepth = 21;
    constexpr int modStart = baseStart + (frames * startDepth + 63) / 127;
    constexpr int modLength = frames - baseStart - frames / 2;
    const bool mode2000 = GENERATE(false, true);
    const bool reverse = GENERATE(false, true);
    voicetest::TestBuffer buf(voicetest::sine(frames, 440.0, voicetest::kRate, 0.5f));
    const auto play = [&](bool modulate) {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig {});
        EngineBridge b(*e);
        auto project = model::newProject();
        auto& track = project->scenes[0].tracks[0];
        track.playback.start = modulate ? baseStart : modStart;
        track.playback.length = modulate ? 0 : modLength; // default LENGTH uses the remainder of the file
        track.playback.reverse = reverse;
        if (modulate)
        {
            track.lfo.shape = model::LfoShape::Square;
            track.lfo.destination = "playback.start";
            track.lfo.depth = startDepth; // positive depth over the full 0–127 range at phase zero
            track.lfo.destination2 = "playback.length";
            track.lfo.depth2 = -32; // −1/2 of the sample
        }
        REQUIRE(b.install(InstallKind::Scene, 0, 0, engine::scene::buildSceneImage(*project, 0, e->fx())));
        REQUIRE(b.setParam(ParamId::ProjectMode2000, base::Scope::project(), mode2000 ? 1.0f : 0.0f));
        REQUIRE(b.installSample(0, 0, buf.get()));
        render(*e, 64, 64);
        REQUIRE(b.postNote(pad(0, 0)));
        auto audio = render(*e, 64, 64).l;

        // The running voice keeps its region when the LFO is bypassed and another marker is edited.
        REQUIRE(b.setParam(ParamId::LfoBypass, trackScope(0, 0), 1.0f));
        REQUIRE(b.setParam(ParamId::PlaybackLoopStart, trackScope(0, 0), 64.0f));
        const auto tail = render(*e, frames - 64, 64).l;
        audio.insert(audio.end(), tail.begin(), tail.end());
        CHECK_FALSE(e->sources().sample(0).voice().mainActive());
        if (modulate)
        {
            REQUIRE(b.postNote(pad(0, 0)));
            render(*e, 64, 64);
            const auto position = e->sources().sample(0).voice().position();
            if (reverse)
                CHECK(position > frames - 128);
            else
                CHECK(position == baseStart + 64);
        }
        return audio;
    };
    const auto reference = play(false);
    REQUIRE(peak(reference) > 0.1f);
    CHECK(play(true) == reference);
}

TEST_CASE("engine feed: waveform marks appear, clear at voice end and stay clear on idle periods",
          "[engine][stretch][idle]")
{
    voicetest::TestBuffer buf(voicetest::sine(44100, 440.0, voicetest::kRate, 0.5f));
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    EngineBridge b(*e);
    REQUIRE(b.installSample(0, 0, buf.get(), false, 120.0f));
    REQUIRE(b.setParam(ParamId::PlaybackStretch, trackScope(0, 0), 3.0f)); // GRAIN
    render(*e, 256, 256);
    CHECK(e->uiFeed().resynth[0].head < 0.0f);
    REQUIRE(b.postNote(pad(0, 0)));
    render(*e, 4096, 256);
    REQUIRE(e->uiFeed().resynth[0].head >= 0.0f);
    REQUIRE(b.installSample(0, 0, nullptr));
    render(*e, 4096, 256);
    const auto cleared = e->uiFeed();
    CHECK(cleared.resynth[0].head < 0.0f);
    CHECK(cleared.resynth[0].count == 0);
    render(*e, 256, 256);
    const auto idle = e->uiFeed();
    CHECK(idle.publishes == cleared.publishes + 1);
    CHECK(idle.resynth[0].head < 0.0f);
    CHECK(idle.resynth[0].count == 0);
}

TEST_CASE("A pitched sample wakes from idle for all eight strummed pitches and releases them together",
          "[engine][chord-mode][idle]")
{
    voicetest::TestBuffer buf(voicetest::sine(88200, 440.0, voicetest::kRate, 0.25f));
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    EngineBridge b(*e);
    REQUIRE(b.installSample(0, 0, buf.get()));
    REQUIRE(b.setParam(ParamId::PlaybackStretch, trackScope(0, 0), 0.0f));
    render(*e, 4096, 256);
    REQUIRE(e->sources().renderIdle());
    const auto resting = buf.refs();
    engine::notes::Preview p;
    p.type = model::TrackType::Sample;
    p.count = base::kMidiNotesPerStep;
    p.pitches = {48, 52, 55, 59, 62, 65, 69, 72};
    p.strum = -model::kMaxStrum;
    REQUIRE(b.post(p));
    const auto start = render(*e, 9216, 256);
    REQUIRE(peak(start.l) > 0.001f);
    CHECK_FALSE(e->sources().renderIdle());
    CHECK(buf.refs() == resting + p.count);

    // Measure the audio after the last onset, independently of the voice bookkeeping.
    const auto chord = render(*e, 4096, 256);
    for (int key : p.pitches)
    {
        const double hz = 440.0 * std::exp2((key - 60) / 12.0);
        double x = 0.0, y = 0.0;
        for (std::size_t i = 0; i < chord.l.size(); ++i)
        {
            const double phase = 2.0 * std::numbers::pi * hz * static_cast<double>(i) / voicetest::kRate;
            x += static_cast<double>(chord.l[i]) * std::cos(phase);
            y += static_cast<double>(chord.l[i]) * std::sin(phase);
        }
        CAPTURE(key);
        CHECK(std::hypot(x, y) / static_cast<double>(chord.l.size()) > 0.001);
    }
    REQUIRE(b.post(engine::notes::Preview{}));
    render(*e, 16384, 256);
    CHECK(e->sources().renderIdle());
    CHECK(buf.refs() == resting);
    CHECK(peak(render(*e, 256, 256).l) == 0.0f);
}

TEST_CASE("A strummed sample chord drops the pitches still to come at its own Off, never at another note's",
          "[engine][chord-mode]")
{
    auto rig = notetest::makeRig();
    voicetest::TestBuffer buf(voicetest::sine(88200, 440.0, voicetest::kRate, 0.25f));
    auto& track = rig->src(0);
    track.setSample(buf.get());
    engine::voice::PlaybackParams playback;
    playback.stretch = model::StretchMode::Off;
    track.setPlayback(playback);
    rig->blocks(2);
    const auto resting = buf.refs();

    engine::notes::PluginPlay chord;
    chord.keys = {60, 64, 67, 71, -1, -1, -1, -1};
    chord.strum = model::kMaxStrum;
    auto on = notetest::Rig::event(0, engine::notes::NoteKind::On, 9);
    on.noteId = 41;
    track.pushChord(on, &chord);
    rig->blocks(4); // the root sounds, the other three wait for their turn
    REQUIRE(buf.refs() == resting + 4);

    auto off = notetest::Rig::event(0, engine::notes::NoteKind::Off, 5);
    off.noteId = 40;
    track.push(off);
    rig->block();
    CHECK(buf.refs() == resting + 4);
    off.noteId = 41;
    track.push(off);
    rig->block();
    CHECK(buf.refs() == resting + 1);
}

namespace
{
void compareStereo(engine::mix::TrackSlots::HelperSplit split, model::StretchMode mode)
{
    using Buffer = std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter>;
    std::array<Buffer, base::kTracks> buffers;
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& buf = buffers[static_cast<std::size_t>(t)];
        buf.reset(dsp::allocateSampleBuffer(783 + t, 2, voicetest::kRate,
                                            t & 2 ? dsp::SampleFormat::Int16 : dsp::SampleFormat::Float32));
        REQUIRE(buf);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < buf->frames; ++i)
            {
                const auto x = static_cast<std::int16_t>((i * (13 + t + 7 * c)) % 7000 - 3500);
                if (t & 2)
                    dsp::writableInt16(buf.get(), c)[i] = x;
                else
                    dsp::writableChannel(buf.get(), c)[i] = dsp::toFloat(x);
            }
    }

    auto play = [&](bool parallel) {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig {});
        EngineBridge b(*e);
        for (int t = 0; t < base::kTracks; ++t)
        {
            REQUIRE(b.installSample(0, t, buffers[static_cast<std::size_t>(t)].get(), false, 96.0f + 4.0f * static_cast<float>(t)));
            REQUIRE(b.setParam(ParamId::PlaybackLoop, trackScope(0, t), 1.0f));
            REQUIRE(b.setParam(ParamId::PlaybackStretch, trackScope(0, t), static_cast<float>(mode)));
            REQUIRE(b.setParam(ParamId::PlaybackPitch, trackScope(0, t), -13.7f + 0.82f * static_cast<float>(t)));
        }
        REQUIRE(b.setParam(ParamId::ProjectTempo, base::Scope::project(), 100.0f));
        render(*e, engine::kBlockFrames, engine::kBlockFrames);
        for (int t = 0; t < base::kTracks; ++t)
            REQUIRE(b.postNote(pad(t, t)));
        engine::parallel::ForkJoin fj;
        std::thread helper;
        if (parallel)
        {
            helper = std::thread([&] { fj.workerLoop(); });
            while (! fj.hasWorker())
                std::this_thread::yield();
            e->setForkJoin(&fj, split);
        }
        Out out = render(*e, 2048, engine::kBlockFrames);
        CHECK(b.setParam(ParamId::ProjectTempo, base::Scope::project(), 143.0f));
        CHECK(b.setParam(ParamId::PlaybackPitch, trackScope(0, 1), 12.0f));
        CHECK(b.postNote(pad(2, 2)));
        const auto more = render(*e, 2048, engine::kBlockFrames);
        if (parallel)
        {
            e->setForkJoin(nullptr);
            fj.stop();
            helper.join();
            CHECK(fj.forks() > 0);
        }
        out.l.insert(out.l.end(), more.l.begin(), more.l.end());
        out.r.insert(out.r.end(), more.r.begin(), more.r.end());
        return out;
    };
    const auto serial = play(false);
    const auto parallel = play(true);
    CHECK(peak(serial.l) > 0.01f);
    CHECK(serial.l != serial.r);
    REQUIRE(serial.l.size() == parallel.l.size());
    REQUIRE(serial.r.size() == parallel.r.size());
    CHECK(std::memcmp(serial.l.data(), parallel.l.data(), serial.l.size() * sizeof(float)) == 0);
    CHECK(std::memcmp(serial.r.data(), parallel.r.data(), serial.r.size() * sizeof(float)) == 0);
}
} // namespace

TEST_CASE("engine.stretch: independent stereo voices match serial through pitch and tempo edits",
          "[engine][stretch][forkjoin]")
{
    using Split = engine::mix::TrackSlots::HelperSplit;
    for (auto split : {Split::Alternating, Split::Adaptive})
        for (auto mode : {model::StretchMode::Off, model::StretchMode::Resample})
        {
            CAPTURE(static_cast<int>(split), static_cast<int>(mode));
            compareStereo(split, mode);
        }
}

namespace
{
// A chopped sample on the selected track, its pads in SLICE mode, behind the engine's bridge.
struct SliceEngine
{
    static constexpr int frames = 4 * 22050; // two seconds in four slices
    voicetest::TestBuffer buf {tone(330.0), tone(441.0)};
    std::unique_ptr<Engine> e = std::make_unique<Engine>();
    std::unique_ptr<EngineBridge> bridge;
    model::slice::SliceTable table = *grid(4, 0, frames);

    // Louder towards the end, so the direction shows in the level too.
    static std::vector<float> tone(double hz)
    {
        auto x = voicetest::sine(frames, hz, voicetest::kRate, 0.5f);
        for (std::size_t i = 0; i < x.size(); ++i)
            x[i] *= static_cast<float>(i % 22050) / 22050.0f;
        return x;
    }
    explicit SliceEngine(model::StretchMode mode, float pitch = 0.0f, bool loop = false)
    {
        e->prepare(engine::EngineConfig {});
        bridge = std::make_unique<EngineBridge>(*e);
        REQUIRE(bridge->installSample(0, 2, buf.get(), false, 100.0f));
        REQUIRE(bridge->control(ControlId::SelectedTrack, 0.0f, false, 2));
        REQUIRE(bridge->control(ControlId::PadMode, static_cast<float>(engine::notes::PadMode::Slice)));
        REQUIRE(bridge->setParam(ParamId::PlaybackStretch, trackScope(0, 2), static_cast<float>(mode)));
        REQUIRE(bridge->setParam(ParamId::PlaybackPitch, trackScope(0, 2), pitch));
        REQUIRE(bridge->setParam(ParamId::PlaybackLoop, trackScope(0, 2), loop ? 1.0f : 0.0f));
        REQUIRE(bridge->setParam(ParamId::ProjectTempo, base::Scope::project(), 125.0f));
        install();
    }
    ~SliceEngine()
    {
        CHECK(bridge->installSample(0, 2, nullptr));
        render(*e, 4096, 64);
        bridge.reset();
        e.reset();
        CHECK(buf.refs() == 0);
    }
    void install(int scene = 0)
    {
        REQUIRE(bridge->install(InstallKind::SliceMap, scene, 2, std::make_unique<model::slice::SliceTable>(table)));
        render(*e, 64, 64);
    }
    std::vector<float> hit(int slice, int length)
    {
        REQUIRE(bridge->postNote(pad(slice, slice)));
        return render(*e, length, 64).l;
    }
    const engine::voice::TrackVoice& voice() const { return e->sources().sample(2).voice(); }
};
} // namespace

TEST_CASE("engine.slice: a slice's PITCH is the track's PITCH in every TIME STRETCH mode", "[engine][slice][slice-sound][stretch]")
{
    using model::StretchMode;
    const auto mode = GENERATE(StretchMode::Off, StretchMode::Resample, StretchMode::MasterTempo, StretchMode::Grain,
                               StretchMode::TwoBand);
    INFO("mode " << static_cast<int>(mode));
    constexpr int length = 3 * 22050;
    const auto play = [&](float track, int own)
    {
        SliceEngine s(mode, track);
        s.table.cents[1] = static_cast<std::int16_t>(own);
        s.install();
        return s.hit(1, length);
    };
    const auto plain = play(0, 0), shifted = play(0, 700);
    CHECK(shifted == play(7, 0));
    CHECK(shifted == play(-5, 1200));
    CHECK((shifted == plain) == (mode == StretchMode::Resample)); // PITCH does nothing there
    CHECK(play(0, 0) == plain);
    if (model::usesMasterTempo(mode)) // the slice keeps its length
        CHECK(std::abs(lastAbove(shifted, 0.02f) - lastAbove(plain, 0.02f)) < 900);
    if (mode == StretchMode::Off)
        CHECK(lastAbove(shifted, 0.02f) < 0.7 * static_cast<double>(lastAbove(plain, 0.02f)));
}

TEST_CASE("engine.slice: REVERSE plays the slice from its end in the stretched modes too", "[engine][slice][slice-sound][stretch]")
{
    using model::StretchMode;
    const auto mode = GENERATE(StretchMode::Off, StretchMode::Resample, StretchMode::MasterTempo, StretchMode::Grain,
                               StretchMode::TwoBand);
    INFO("mode " << static_cast<int>(mode));
    SliceEngine s(mode);
    const auto early = [&] { const auto x = s.hit(1, 4096); render(*s.e, 32768, 64); return peak(x); };
    const float forwards = early();
    s.table.reversed = 1u << 1;
    s.install();
    CHECK(early() > 2.0f * forwards); // its loud end comes first
    REQUIRE(s.bridge->setParam(ParamId::PlaybackReverse, trackScope(0, 2), 1.0f));
    render(*s.e, 64, 64);
    CHECK(early() == Catch::Approx(forwards).epsilon(0.05)); // both: forwards again
}

TEST_CASE("engine.slice: LEVEL is the slice's gain in the stretched modes too", "[engine][slice][slice-sound][stretch]")
{
    using model::StretchMode;
    const auto mode = GENERATE(StretchMode::MasterTempo, StretchMode::TwoBand);
    INFO("mode " << static_cast<int>(mode));
    const auto play = [&](float gain)
    {
        SliceEngine s(mode, 3.0f);
        s.table.gain[1] = s.table.gain[2] = gain;
        s.install();
        auto out = s.hit(1, 5000); // cut by the next hit: the tail too
        for (const int slice : {2, 1})
            REQUIRE(s.bridge->postNote(pad(slice, slice)));
        const auto cut = s.hit(2, 64);
        CHECK(s.voice().deferred()); // the third start in a block waits for the next one
        const auto more = render(*s.e, 9024, 64).l;
        out.insert(out.end(), cut.begin(), cut.end());
        out.insert(out.end(), more.begin(), more.end());
        return out;
    };
    const auto full = play(1.0f), quarter = play(0.25f);
    float off = 0.0f;
    for (std::size_t i = 0; i < full.size(); ++i)
        off = std::max(off, std::abs(quarter[i] - 0.25f * full[i]));
    CHECK(off < 1e-6f);
    CHECK(peak(full) > 0.05f);
}

TEST_CASE("engine.slice: an installed edit reaches the sounding slice, MASTER TEMPO's direction from the next hit",
          "[engine][slice][slice-sound][stretch]")
{
    using model::StretchMode;
    const auto mode = GENERATE(StretchMode::Off, StretchMode::MasterTempo);
    INFO("mode " << static_cast<int>(mode));
    SliceEngine s(mode, 0.0f, true);
    s.hit(1, 6400);
    REQUIRE(s.voice().stretching() == (mode == StretchMode::MasterTempo));
    const auto moves = [&]
    {
        const auto before = s.voice().position();
        render(*s.e, 1280, 64);
        return s.voice().position() - before;
    };
    CHECK(moves() > 0);
    s.table.reversed = 1u << 1;
    s.table.cents[1] = 700;
    s.table.gain[1] = 0.25f;
    s.install(1); // another scene's table
    CHECK(moves() > 0);
    CHECK(s.voice().modCents(0) == 0.0f);
    s.install();
    CHECK(s.voice().modCents(0) == 700.0f);
    CHECK((moves() > 0) == (mode == StretchMode::MasterTempo));
    // The next edits do not turn a note that kept its direction, and the next hit plays the slice as it is.
    s.table.cents[1] = 0;
    s.install();
    CHECK((moves() > 0) == (mode == StretchMode::MasterTempo));
    s.hit(1, 640);
    CHECK(moves() < 0);
    if (mode == StretchMode::Off)
        return;
    // A loop with a SOURCE BPM leaves MASTER TEMPO as it plays: the track's REVERSE then turns the direction it has, not
    // the one its next hit would have.
    s.table.reversed = 0;
    s.install();
    REQUIRE(s.bridge->setParam(ParamId::PlaybackSourceBpm, trackScope(0, 2), 100.0f));
    REQUIRE(s.bridge->setParam(ParamId::PlaybackStretch, trackScope(0, 2), 0.0f));
    render(*s.e, 64, 64);
    CHECK(s.voice().playMode() == StretchMode::Off);
    CHECK(moves() < 0);
    REQUIRE(s.bridge->setParam(ParamId::PlaybackReverse, trackScope(0, 2), 1.0f));
    render(*s.e, 64, 64);
    CHECK(moves() > 0);
}

TEST_CASE("engine.slice: slices without a sound of their own play as if none had one", "[engine][slice][slice-sound][stretch]")
{
    using model::StretchMode;
    const auto mode = GENERATE(StretchMode::MasterTempo, StretchMode::TwoBand);
    const int profile = GENERATE(0, 1, 2); // DriftOS, SP16, 2000
    INFO("mode " << static_cast<int>(mode) << ", profile " << profile);
    const auto play = [&](bool others)
    {
        SliceEngine s(mode, 3.0f);
        s.e->setStockPlayback(profile == 1);
        s.e->setMode2000(profile == 2);
        if (others)
        {
            s.table.reversed = 0b1100;
            s.table.cents[2] = 500;
            s.table.gain[3] = 0.3f;
            s.install();
        }
        else
            render(*s.e, 64, 64);
        auto out = s.hit(0, 5000);
        for (const int slice : {1, 0, 1})
        {
            const auto more = s.hit(slice, 7000);
            out.insert(out.end(), more.begin(), more.end());
        }
        return out;
    };
    const auto plain = play(false);
    CHECK(plain == play(true));
    CHECK(peak(plain) > 0.05f);
}
