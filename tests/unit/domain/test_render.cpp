// domain::render: the offline render on a private engine — a pattern's length × repeats at the scene tempo, a stem
// with only its track audible, the arrangement until the song stops and one track of it, the REMAINDER modes, the
// slices the tracks have and the tables their TIME STRETCH WAVE plays, the WAV encoding and the file names; the same
// job twice gives the same samples.
#include "domain/Render.h"

#include "domain/SliceEdits.h"
#include "domain/WaveSource.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "engine/voice/wave/WaveTable.h"
#include "model/LfoLaw.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace domain::render;
namespace fs = std::filesystem;

namespace
{
// A burst of `frames` at 0.5 (mono).
struct Burst
{
    explicit Burst(std::int64_t frames)
    {
        buffer = dsp::allocateSampleBuffer(frames, 1, 44100.0);
        float* c = dsp::writableChannel(buffer, 0);
        for (std::int64_t i = 0; i < frames; ++i)
            c[i] = 0.5f;
    }
    ~Burst() { dsp::freeSampleBuffer(buffer); }
    dsp::SampleBuffer* buffer = nullptr;
};

std::unique_ptr<model::Project> project()
{
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    auto& pat = p->scenes[0].patterns[0];
    pat.length = 16;
    for (int s = 0; s < 16; s += 4)
        pat.cells[0][static_cast<std::size_t>(s)].trig = model::Trig::Full;
    return p;
}

Rendered run(const model::Project& p, const Job& job, const Burst& b, float bpm = 0.0f)
{
    OfflineRender r(p, job, [&](int s, int t) { return RenderSample {s == 0 && t == 0 ? b.buffer : nullptr, bpm}; });
    int guard = 0;
    while (r.step(256) && ++guard < 100000)
    {
    }
    REQUIRE(r.done());
    return r.take();
}

float peak(const std::vector<float>& v, std::size_t from, std::size_t to)
{
    float m = 0;
    for (std::size_t i = from; i < std::min(to, v.size()); ++i)
        m = std::max(m, std::fabs(v[i]));
    return m;
}
} // namespace

TEST_CASE("render: a pattern for its length × repeats, deterministic")
{
    Burst b(2000);
    auto p = project();
    Job job;
    job.repeats = 2;
    const auto r = run(*p, job, b);
    CHECK(r.nominalFrames == 2 * 88200); // 2 × 16 steps at 120 BPM
    CHECK(r.left.size() == static_cast<std::size_t>(r.nominalFrames));
    CHECK(r.sixteenths == 32);
    CHECK(r.bpm == Catch::Approx(120.0));
    CHECK(peak(r.left, 0, 3000) > 0.05f);       // step 1
    CHECK(peak(r.left, 6000, 21000) < 1e-4f);    // between the hits
    CHECK(peak(r.left, 22050, 25000) > 0.05f);  // step 5
    CHECK(peak(r.left, 88200, 91000) > 0.05f);  // the second pass
    const auto again = run(*p, job, b);
    CHECK(again.left == r.left);

    p->scenes[0].bpm = 60.0; // the scene's tempo
    job.repeats = 1;
    CHECK(run(*p, job, b).nominalFrames == 2 * 88200);
    CHECK(nominalFrames(*p, job) == 2 * 88200);
    job.ignoreSceneBpm = true; // SCENE BPM = IGNORE: the project's
    const auto ignored = run(*p, job, b);
    CHECK(ignored.nominalFrames == 88200);
    CHECK(nominalFrames(*p, job) == 88200);
    CHECK(ignored.bpm == Catch::Approx(120.0));
    CHECK(peak(ignored.left, 22050, 25000) > 0.05f); // the steps play at it too
    CHECK(p->scenes[0].bpm == 60.0);
    CHECK(printTempo(*p, 0) == 60.0);
    CHECK(printTempo(*p, 0, true) == 120.0);
}

TEST_CASE("render: a stem hears only its track")
{
    Burst b(2000);
    auto p = project();
    p->scenes[0].tracks[0].mute = true; // a muted track still renders as its stem
    Job job;
    job.source = Source::Track;
    job.track = 0;
    CHECK(peak(run(*p, job, b).left, 0, 3000) > 0.05f);
    job.track = 1;
    CHECK(peak(run(*p, job, b).left, 0, 88200) < 1e-6f);
}

TEST_CASE("render: a muted track's stem repeats the same step LFO decisions", "[step-lfo]")
{
    Burst b(2000);
    auto p = project();
    auto& t = p->scenes[0].tracks[0];
    t.mute = true; // stem isolation overrides mixer mute, but keeps the sequencer's decisions
    t.seq.probability = 0;
    t.lfo.triggerMode = model::LfoTriggerMode::Free;
    t.lfo.sync = true;
    t.lfo.speed = static_cast<double>(model::lfo::syncDivisionKnob(8)); // eight steps
    t.lfo.shape = model::LfoShape::Square;
    t.lfo.destination = "track.mute";
    t.lfo.depth = 127;
    t.lfo.destination2 = "seq.probability";
    t.lfo.depth2 = -64;
    Job job;
    job.source = Source::Track;
    job.track = 0;
    const auto a = run(*p, job, b);
    CHECK(peak(a.left, 0, 3000) < 1e-4f);
    CHECK(peak(a.left, 22050, 25000) > 0.05f);
    CHECK(peak(a.left, 44100, 47000) < 1e-4f);
    CHECK(peak(a.left, 66150, 69000) > 0.05f);
    const auto again = run(*p, job, b);
    CHECK(a.left == again.left);
    CHECK(a.right == again.right);
}

TEST_CASE("render: a step plays the slice its track has, as the pads do", "[slice]")
{
    // The level of every frame tells where in the sample it was read.
    constexpr int kFrames = 16000;
    const auto levelAt = [](std::int64_t frame) { return 0.1f + 0.8f * static_cast<float>(frame) / kFrames; };
    Burst b(kFrames);
    auto* samples = dsp::writableChannel(b.buffer, 0);
    for (int i = 0; i < kFrames; ++i)
        samples[i] = levelAt(i);
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    auto& scene = p->scenes[0];
    scene.patterns[0].length = 16;
    scene.patterns[0].cells[0][0].trig = model::Trig::Full;
    auto& slices = scene.tracks[0].slices;
    // The pads' table is the reference (SampleHost installs the same one). The step starts on `from`.
    const auto check = [&](const Rendered& r, const model::SliceSettings& s, int slice, std::size_t from) {
        const auto region = domain::slice::buildTable(s, kFrames).region(slice);
        const auto length = static_cast<std::size_t>(region.end - region.start);
        REQUIRE(length > 200);
        REQUIRE(r.left.size() > from + length + 1000);
        CHECK(r.left[from + 100] == Catch::Approx(levelAt(region.start + 100)).margin(1e-5));
        CHECK(r.left[from + length - 100] == Catch::Approx(levelAt(region.end - 100)).margin(1e-5));
        CHECK(peak(r.left, from + length, from + length + 1000) < 1e-4f);
    };
    const auto lock = [](model::Pattern& pattern, int slice, std::uint8_t track = 0) {
        pattern.setLock({0, track, model::LockSlot::Slice, static_cast<double>(slice), model::LockChange::Revert});
    };
    Job job;

    SECTION("a grid of 4")
    {
        slices.gridCount = 4;
        lock(scene.patterns[0], 2);
        check(run(*p, job, b), slices, 2, 0);
        job.source = Source::Track; // a stem takes the same slices
        check(run(*p, job, b), slices, 2, 0);
    }
    SECTION("a slice past the sixteenth")
    {
        slices.gridCount = 32;
        lock(scene.patterns[0], 19);
        check(run(*p, job, b), slices, 19, 0);
    }
    SECTION("a moved cut and an added one")
    {
        slices.grids = {2, 3000, domain::slice::kAddedTag, 3700}; // slice 3 = 3000 … 3700
        lock(scene.patterns[0], 2);
        check(run(*p, job, b), slices, 2, 0);
    }
    SECTION("the song: every scene and track plays its own cuts")
    {
        slices.gridCount = 4;
        lock(scene.patterns[0], 1);
        auto& second = p->scenes[1]; // plays on track 6
        second.patterns[0].length = 16;
        second.patterns[0].cells[5][0].trig = model::Trig::Full;
        second.tracks[5].slices.gridCount = 8;
        lock(second.patterns[0], 1, 5);
        p->arrangement.sections.push_back({0, 0, 1, {}, {}});
        p->arrangement.sections.push_back({1, 0, 1, {}, {}});
        job.source = Source::Arrangement;
        OfflineRender r(*p, job, [&](int, int) { return RenderSample {b.buffer}; });
        while (r.step(256))
        {
        }
        const auto song = r.take();
        check(song, slices, 1, 0);
        check(song, second.tracks[5].slices, 1, 88200);
    }
}

TEST_CASE("render: TIME STRETCH WAVE plays the region its track has, as the pads do", "[wave]")
{
    // Segment k of the sample holds k + 1 cycles of a sine. Played as one WAVE cycle (256 frames at PITCH 0) it
    // sounds k + 1 times as high, so the pitch tells which region the table was built from.
    constexpr int kSegment = 2048, kSegments = 8, kCycle = 256;
    Burst b(kSegment * kSegments);
    auto* samples = dsp::writableChannel(b.buffer, 0);
    for (int i = 0; i < kSegment * kSegments; ++i)
        samples[i] = 0.5f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * (i / kSegment + 1) * i / kSegment));
    const auto play = [&](model::Track& track, int segment) {
        track.playback.start = segment * kSegment;
        track.playback.length = kSegment;
        track.playback.stretch = model::StretchMode::Wave;
        track.ampEnv.hold = 0.5; // 0.1 s: each note ends before the next one
    };
    // The cycles of the sound per WAVE cycle in the note that starts at frame `from`; 0 = silence.
    const auto cyclesAt = [&](const Rendered& r, std::size_t from) {
        const auto* v = r.left.data() + from + 400;
        int up = 0;
        for (int i = 0; i < 8 * kCycle; ++i)
            up += v[i] < 0.0f && v[i + 1] >= 0.0f ? 1 : 0;
        return peak(r.left, from + 400, from + 400 + 8 * kCycle) > 0.02f ? up / 8.0 : 0.0;
    };
    // Every track of every scene holds the sample.
    const auto render = [&](const model::Project& p, const Job& job) {
        OfflineRender r(p, job, [&](int, int) { return RenderSample {b.buffer}; });
        while (r.step(256))
        {
        }
        return r.take();
    };
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    auto& scene = p->scenes[0];
    scene.patterns[0].length = 16;
    scene.patterns[0].cells[0][0].trig = model::Trig::Full;
    auto& track = scene.tracks[0];
    Job job;

    SECTION("the mix and the track's stem")
    {
        play(track, 2);
        CHECK(cyclesAt(render(*p, job), 0) == 3.0);
        job.source = Source::Track;
        CHECK(cyclesAt(render(*p, job), 0) == 3.0);
    }
    SECTION("FRAME SIZE")
    {
        play(track, 3);
        track.playback.wave[engine::voice::wave::FrameSize] = 3; // 1024: half the segment's cycles in each frame
        CHECK(cyclesAt(render(*p, job), 0) == 2.0);
    }
    SECTION("a step lock of TIME STRETCH")
    {
        play(track, 4);
        track.playback.stretch = model::StretchMode::Off;
        scene.patterns[0].setLock({0, 0, model::LockSlot::Stretch, static_cast<double>(model::StretchMode::Wave),
                                   model::LockChange::Revert});
        CHECK(cyclesAt(render(*p, job), 0) == 5.0);
    }
    SECTION("two tracks that share a region")
    {
        play(track, 5);
        play(scene.tracks[7], 5);
        scene.patterns[0].cells[7][8].trig = model::Trig::Full;
        const auto mix = render(*p, job);
        CHECK(cyclesAt(mix, 0) == 6.0);
        CHECK(cyclesAt(mix, 44100) == 6.0);
    }
    SECTION("a table the live host has is played as it is, by every track of its region; the others are built")
    {
        namespace ew = engine::voice::wave;
        play(track, 2);
        play(scene.tracks[3], 2);
        play(scene.tracks[7], 5);
        scene.patterns[0].cells[3][4].trig = model::Trig::Full;
        scene.patterns[0].cells[7][8].trig = model::Trig::Full;
        // Built from another segment, so that its pitch tells it from one the render would have built.
        const std::shared_ptr<const ew::WaveTable> live = ew::build(b.buffer, 6 * kSegment, kSegment, 0);
        OfflineRender r(*p, job, [&](int, int) { return RenderSample {b.buffer}; }, {},
                        [&](const domain::wave::Source& s) {
                            const bool has = s.buffer == b.buffer && s.start == 2 * kSegment && s.length == kSegment;
                            return has ? live : nullptr;
                        });
        CHECK(r.waveTables() == 1);
        while (r.step(256))
        {
        }
        CHECK(live.use_count() == 1); // let go when the render is done
        const auto mix = r.take();
        CHECK(cyclesAt(mix, 0) == 7.0);
        CHECK(cyclesAt(mix, 22050) == 7.0);
        CHECK(cyclesAt(mix, 44100) == 6.0);
    }
    // Scene 2 plays its own region on track 6.
    auto& second = p->scenes[1];
    second.patterns[0].length = 16;
    second.patterns[0].cells[5][0].trig = model::Trig::Full;
    SECTION("the song: every scene and track plays its own region")
    {
        play(track, 1);
        play(second.tracks[5], 6);
        p->arrangement.sections.push_back({0, 0, 1, {}, {}});
        p->arrangement.sections.push_back({1, 0, 1, {}, {}});
        job.source = Source::Arrangement;
        const auto song = render(*p, job);
        CHECK(cyclesAt(song, 0) == 2.0);
        CHECK(cyclesAt(song, 88200) == 7.0);
    }
    SECTION("a FOLLOW ACTION to another scene")
    {
        play(track, 1);
        play(second.tracks[5], 6);
        scene.follow.action = model::FollowAction::Next;
        job.repeats = 2;
        const auto mix = render(*p, job);
        CHECK(cyclesAt(mix, 0) == 2.0);
        CHECK(cyclesAt(mix, 88200) == 7.0);
    }
}

TEST_CASE("render: WAVE tables are built for what the job plays, one a region, one a step", "[wave]")
{
    Burst b(8192);
    auto p = model::newProject();
    const auto play = [&](int scene, int track, std::int64_t start) {
        auto& playback = p->scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].playback;
        playback.stretch = model::StretchMode::Wave;
        playback.start = start;
        playback.length = 2048;
    };
    const auto tables = [&](const Job& job) {
        const OfflineRender r(*p, job, [&](int, int t) { return RenderSample {t < 8 ? b.buffer : nullptr}; });
        return r.waveTables();
    };
    Job job, stem;
    stem.source = Source::Track;
    stem.track = 1;
    CHECK(tables(job) == 0); // no WAVE
    play(0, 1, 0);
    play(0, 2, 0);
    play(0, 3, 4096);
    play(0, 9, 4096); // holds no sample
    CHECK(tables(job) == 2); // tracks 2 and 3 share one
    CHECK(tables(stem) == 1);
    stem.track = 4;
    CHECK(tables(stem) == 0);

    play(1, 0, 4096); // track 4's region of scene 1
    play(2, 0, 1000);
    CHECK(tables(job) == 2);
    p->scenes[0].follow.action = model::FollowAction::Next;
    CHECK(tables(job) == 2); // it acts after the only pass
    job.repeats = 2;
    CHECK(tables(job) == 3);
    p->arrangement.sections.push_back({1, 0, 1, {}, {}});
    p->arrangement.sections.push_back({2, 0, 1, {}, {}});
    job.source = Source::Arrangement;
    CHECK(tables(job) == 2);
    p->arrangement.sections.push_back({0, 0, 1, {}, {}});
    CHECK(tables(job) == 3);

    OfflineRender r(*p, job, [&](int, int) { return RenderSample {b.buffer}; });
    CHECK(r.step(256));
    CHECK(r.waveTables() == 2);
    r.cancel(); // without building the others
    CHECK_FALSE(r.step(256));
    CHECK(r.take().cancelled);
}

TEST_CASE("render: a physical output stem follows the scene's routing")
{
    Burst b(2000);
    auto p = project();
    auto& scene = p->scenes[0];
    scene.routing.assignMode = model::AssignMode::EightChannel;
    scene.tracks[0].output = model::OutputAssign::Out56;
    Job job;
    CHECK(peak(run(*p, job, b).left, 0, 3000) == 0.0f);
    job.output = Output::Out56;
    CHECK(peak(run(*p, job, b).left, 0, 3000) > 0.05f);
    CHECK(fileFor(".", "Kit", job).filename() == "Kit_01_01_OUT5-6_1.wav");
    job.output = Output::Out78;
    CHECK(peak(run(*p, job, b).left, 0, 3000) == 0.0f);
}

TEST_CASE("render: the arrangement until the song stops")
{
    Burst b(2000);
    auto p = project();
    p->arrangement.sections.push_back({0, 0, 1, {}, {}});
    p->arrangement.sections.push_back({0, 0, 2, {}, {}});
    Job job;
    job.source = Source::Arrangement;
    const auto r = run(*p, job, b);
    CHECK(r.sixteenths == 48);
    CHECK(std::llabs(r.nominalFrames - 3 * 88200) <= 2 * 64); // block-exact
    CHECK(peak(r.left, 2 * 88200, 2 * 88200 + 3000) > 0.05f); // row 2, pass 2
}

// Every row of a song at its place, whatever scene the project is on: a tone of its own for each scene.
TEST_CASE("render: a song of many scenes, patterns, repeats and tempos plays each row at its time", "[render][song]")
{
    constexpr int kUsed = 6;
    const auto hz = [](int scene) { return 400.0 + 200.0 * scene; };
    std::vector<std::unique_ptr<Burst>> tones;
    for (int s = 0; s < kUsed; ++s)
    {
        tones.push_back(std::make_unique<Burst>(8000));
        auto* c = dsp::writableChannel(tones.back()->buffer, 0);
        for (int i = 0; i < 8000; ++i)
            c[i] = 0.25f * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz(s) * i / 44100.0));
    }
    auto p = model::newProject();
    p->settings.currentScene = 4;
    p->settings.currentPattern = 2;
    for (auto& scene : p->scenes)
        for (int k = 0; k < 4; ++k)
        {
            auto& pattern = scene.patterns[static_cast<std::size_t>(k)];
            pattern.length = 16 * (1 + k % 2);
            for (int step = 0; step < pattern.length; step += 16)
                pattern.cells[0][static_cast<std::size_t>(step)].trig = model::Trig::Full;
        }
    struct Bar
    {
        double at;
        int scene;
    };
    std::vector<Bar> bars;
    double at = 0, tempo = p->settings.tempo;
    for (int r = 0; r < 14; ++r)
    {
        model::Section row;
        row.scene = (r * 5 + 3) % kUsed;
        row.pattern = r % 4;
        row.repeats = 1 + r % 3;
        if (r % 4 == 1)
            row.bpm = tempo = 140.0 + 5 * r;
        p->arrangement.sections.push_back(row);
        for (int bar = 0; bar < (1 + r % 4 % 2) * row.repeats; ++bar, at += 240.0 / tempo * 44100.0)
            bars.push_back({at, row.scene});
    }
    Job job;
    job.source = Source::Arrangement;
    OfflineRender o(*p, job, [&](int s, int t) {
        return RenderSample {t == 0 && s < kUsed ? tones[static_cast<std::size_t>(s)]->buffer : nullptr};
    });
    while (o.step(256))
    {
    }
    const auto r = o.take();
    CHECK(std::fabs(static_cast<double>(r.nominalFrames) - at) <= 2 * 64);
    CHECK(r.left.capacity() <= r.left.size() + 8 * 64); // reserved once, at the rows' own tempos
    const auto level = [&](std::int64_t from, double f) {
        double a = 0, b = 0;
        for (int i = 0; i < 4410; ++i)
        {
            const auto v = static_cast<double>(r.left.at(static_cast<std::size_t>(from + i)));
            const double w = 2.0 * std::numbers::pi * f * i / 44100.0;
            a += v * std::sin(w);
            b += v * std::cos(w);
        }
        return std::hypot(a, b) / 2205.0;
    };
    for (const auto& bar : bars)
    {
        CAPTURE(bar.at / 44100.0, bar.scene);
        for (int s = 0; s < kUsed; ++s)
            CHECK((level(static_cast<std::int64_t>(bar.at) + 300, hz(s)) > 0.05) == (s == bar.scene));
    }
}

TEST_CASE("render: a song's tail stays at its end, WRAP or not", "[render][song]")
{
    Burst b(20000); // the last hit rings past the end
    auto p = project();
    p->scenes[0].patterns[0].cells[0][15].trig = model::Trig::Full;
    p->arrangement.sections.push_back({0, 0, 2, {}, {}});
    Job job;
    job.source = Source::Arrangement;
    const auto cut = run(*p, job, b);
    job.remainder = Remainder::Leave;
    const auto leave = run(*p, job, b);
    REQUIRE(leave.left.size() > cut.left.size() + 5000);
    CHECK(peak(leave.left, cut.left.size() + 4000, cut.left.size() + 5000) > 0.05f);
    job.remainder = Remainder::Wrap;
    const auto wrap = run(*p, job, b);
    CHECK(wrap.left == leave.left);
    CHECK(leave.left.capacity() >= cut.left.size() + 10 * 44100); // the tail too: the song is never moved to grow
    CHECK(std::equal(cut.left.begin(), cut.left.begin() + 40000, wrap.left.begin()));
}

// With ARRANGEMENT chosen, INDIVIDUAL TRACKS rendered the pattern on the screen, not the song.
TEST_CASE("render: a track of a song plays all of it, silent where the song has it silent", "[render][song]")
{
    constexpr int kBar = 88200;
    std::vector<std::unique_ptr<Burst>> hits; // one length for each track
    for (const int frames : {1500, 2500, 3500})
        hits.push_back(std::make_unique<Burst>(frames));
    const auto lookup = [&](int, int t) {
        return RenderSample {t < 3 ? hits[static_cast<std::size_t>(t)]->buffer : nullptr};
    };
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    for (int s = 0; s < 2; ++s)
        for (int k = 0; k < 2; ++k)
        {
            auto& pattern = p->scenes[static_cast<std::size_t>(s)].patterns[static_cast<std::size_t>(k)];
            pattern.length = 16;
            for (int t = 0; t < 3; ++t) // apart from each other: track 1 on steps 1 and 9, track 2 on 3 and 11, …
                for (const int step : {2 * t, 8 + 2 * t})
                    pattern.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(step)].trig = model::Trig::Full;
        }
    p->scenes[0].patterns[1].trackMutes[0] = true; // row 2 has no track 1
    p->scenes[1].tracks[1].mute = true;            // rows 3 and 4 have no track 2 …
    // … but for a step
    p->scenes[1].patterns[0].setLock({10, 1, model::LockSlot::Mute, 0.0, model::LockChange::Revert});
    p->scenes[1].patterns[1].trackSolos[2] = true; // row 4 has only track 3
    for (const auto& [scene, pattern] : {std::pair {0, 0}, std::pair {0, 1}, std::pair {1, 0}, std::pair {1, 1}})
        p->arrangement.sections.push_back({scene, pattern, 1, {}, {}});
    const auto render = [&](const Job& job) {
        OfflineRender r(*p, job, lookup);
        while (r.step(256))
        {
        }
        return r.take();
    };
    Job job;
    job.scene = 5; // the page's scene and pattern do not matter
    job.pattern = 7;
    job.source = Source::Arrangement;
    const auto mix = render(job);
    REQUIRE(std::llabs(mix.nominalFrames - 4 * kBar) <= 2 * 64);
    CHECK(nominalFrames(*p, job) == 4 * kBar);
    job.source = Source::SongTrack;
    std::vector<Rendered> stems;
    for (job.track = 0; job.track < 4; ++job.track)
        stems.push_back(render(job));
    // A track's two hits in each row: x heard, - silent. A row's mutes fade in, so listen a little after each start.
    const auto heard = [&](int track) {
        const auto& v = stems[static_cast<std::size_t>(track)].left;
        std::string sounds;
        for (int row = 0; row < 4; ++row)
        {
            for (const int step : {2 * track, 8 + 2 * track})
            {
                const auto at = static_cast<std::size_t>(row * kBar + step * kBar / 16);
                sounds += peak(v, at + 400, at + kBar / 16) > 0.05f ? 'x' : '-';
            }
            sounds += ' ';
        }
        return sounds;
    };
    CHECK(heard(0) == "xx -- xx -- ");
    CHECK(heard(1) == "xx xx -x -- ");
    CHECK(heard(2) == "xx xx xx xx ");
    CHECK(peak(stems[3].left, 0, stems[3].left.size()) == 0.0f);
    float off = 0;
    for (std::size_t i = 0; i < mix.left.size(); ++i)
        off = std::max(off, std::fabs(mix.left[i] - stems[0].left.at(i) - stems[1].left.at(i) - stems[2].left.at(i)));
    CHECK(off < 1e-5f); // together they are the mix
    for (const auto& stem : stems)
    {
        CHECK(stem.nominalFrames == mix.nominalFrames);
        CHECK(stem.left.size() == mix.left.size());
        CHECK(stem.sixteenths == mix.sixteenths);
        CHECK(stem.bpm == mix.bpm);
    }

    // A tail stays at the end, as the mix's does.
    job.track = 2;
    p->scenes[1].patterns[1].cells[2][15].trig = model::Trig::Full;
    hits[2] = std::make_unique<Burst>(20000);
    const auto cut = render(job);
    job.remainder = Remainder::Leave;
    const auto leave = render(job);
    CHECK(leave.left.size() > cut.left.size() + 5000);
    CHECK(peak(leave.left, cut.left.size() + 4000, cut.left.size() + 5000) > 0.05f);
    job.remainder = Remainder::Wrap;
    CHECK(render(job).left == leave.left);

    // Its inserts and level, not where the scene sends it.
    job.remainder = Remainder::Cut;
    p->scenes[0].routing.assignMode = p->scenes[1].routing.assignMode = model::AssignMode::EightChannel;
    for (const auto output : {model::OutputAssign::Out56, model::OutputAssign::Mono3})
    {
        p->scenes[0].tracks[2].output = p->scenes[1].tracks[2].output = output;
        const auto sent = render(job);
        CHECK(sent.left == cut.left);
        CHECK(sent.right == cut.right);
    }
}

// The other tracks are not heard in a stem, but the track still answers to them, as it does in the mix.
TEST_CASE("render: a track of a song plays as it does beside the other tracks", "[render][song]")
{
    Burst tone(16000), hit(1500);
    const auto lookup = [&](int, int t) { return RenderSample {t == 0 ? tone.buffer : t == 1 ? hit.buffer : nullptr}; };
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    auto& scene = p->scenes[0];
    auto& pattern = scene.patterns[0];
    pattern.length = 16;
    p->arrangement.sections.push_back({0, 0, 1, {}, {}});
    SECTION("a choke group")
    {
        for (const int step : {0, 8})
            pattern.cells[0][static_cast<std::size_t>(step)].trig = model::Trig::Full;
        for (const int step : {1, 9})
            pattern.cells[1][static_cast<std::size_t>(step)].trig = model::Trig::Full;
        scene.tracks[0].chokeGroup = scene.tracks[1].chokeGroup = 1;
    }
    SECTION("a DUCKER that follows another track")
    {
        for (const int step : {0, 8})
            pattern.cells[0][static_cast<std::size_t>(step)].trig = model::Trig::Full;
        for (const int step : {1, 9})
            pattern.cells[1][static_cast<std::size_t>(step)].trig = model::Trig::Full;
        auto& duck = scene.tracks[0].insertFx[0];
        duck.type = model::EffectType::Ducker;
        duck.type1 = 1; // track 2
        duck.params = {0.0, 0.5, 0.3, 0.5, 0.0, 1.0};
    }
    SECTION("a generated part that makes room for a written one")
    {
        p->settings.swing = 150;
        auto& gen = scene.tracks[0].seq.gen;
        gen.enabled = gen.groove = true;
        gen.kitRole = model::kit::Perc;
        gen.woggle = 1;
        for (const int step : {3, 6, 11, 13})
            pattern.cells[1][static_cast<std::size_t>(step)].trig = model::Trig::Full;
    }
    const auto render = [&](Source source, int track) {
        Job job;
        job.source = source;
        job.track = track;
        OfflineRender r(*p, job, lookup);
        while (r.step(256))
        {
        }
        return r.take();
    };
    const auto mix = render(Source::Arrangement, 0);
    const auto stem = render(Source::SongTrack, 0), other = render(Source::SongTrack, 1);
    REQUIRE(peak(stem.left, 0, stem.left.size()) > 0.05f);
    REQUIRE(peak(other.left, 0, other.left.size()) > 0.05f);
    float off = 0;
    for (std::size_t i = 0; i < mix.left.size(); ++i)
        off = std::max(off, std::fabs(mix.left[i] - stem.left.at(i) - other.left.at(i)));
    CHECK(off < 1e-5f);
    scene.tracks[1].mute = true; // the other track did make a difference
    CHECK(render(Source::SongTrack, 0).left != stem.left);
}

// The live engine starts at most two stretched notes a block and stretches cheaper, or not at all, under load. A render
// has no deadline: were it held to that, a track would start later in the mix than alone, or sound different.
TEST_CASE("render: a song's tracks add up to its mix however many stretch", "[render][song][stretch]")
{
    constexpr int kFirst = 9, kLast = 11; // the tracks to hear; the silent ones before them take the first starts
    Burst tone(33075), silent(33075);
    float* wave = dsp::writableChannel(tone.buffer, 0);
    for (int i = 0; i < tone.buffer->frames; ++i)
        wave[i] = 0.3f * std::sin(static_cast<float>(i) * 0.02f);
    std::fill_n(dsp::writableChannel(silent.buffer, 0), silent.buffer->frames, 0.0f);
    const auto lookup = [&](int, int t) {
        return RenderSample {t < kFirst ? silent.buffer : t <= kLast ? tone.buffer : nullptr, 150.0f};
    };
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    for (int s = 0; s < 2; ++s)
    {
        auto& scene = p->scenes[static_cast<std::size_t>(s)];
        for (int t = 0; t <= kLast; ++t)
        {
            auto& track = scene.tracks[static_cast<std::size_t>(t)];
            track.playback.stretch = t % 2 == 0 ? model::StretchMode::TwoBand : model::StretchMode::MasterTempo;
            track.insertFx[0].type = model::EffectType::Distortion;
            track.insertFx[0].params.fill(0.4);
            for (auto* pattern : {&scene.patterns[0], &scene.patterns[1]})
                for (const std::size_t step : {0, 4})
                    pattern->cells[static_cast<std::size_t>(t)][step].trig = model::Trig::Full;
        }
        scene.patterns[0].length = scene.patterns[1].length = 8;
        scene.tracks[9].lfo.destination = "track.pan";
        scene.tracks[9].playback.pitchCents = 300;
        scene.tracks[10].seq.probability = 50;
        scene.tracks[11].seq.retriggerCount = 3;
    }
    p->arrangement.sections.push_back({0, 0, 1, {}, {}});
    p->arrangement.sections.push_back({0, 1, 1, 140.0, {}});
    p->arrangement.sections.push_back({1, 0, 1, {}, {}}); // still at 140
    const auto render = [&](Source source, int track) {
        Job job;
        job.source = source;
        job.track = track;
        OfflineRender r(*p, job, lookup);
        while (r.step(256))
        {
        }
        return r.take();
    };
    const auto mix = render(Source::Arrangement, 0);
    std::vector<float> left(mix.left.size()), right(mix.right.size());
    for (int t = kFirst; t <= kLast; ++t)
    {
        const auto stem = render(Source::SongTrack, t);
        REQUIRE(stem.left.size() == mix.left.size());
        CHECK(peak(stem.left, 0, stem.left.size()) > 0.05f);
        for (std::size_t i = 0; i < left.size(); ++i)
            left[i] += stem.left[i], right[i] += stem.right[i];
    }
    float off = 0;
    for (std::size_t i = 0; i < left.size(); ++i)
        off = std::max({off, std::fabs(mix.left[i] - left[i]), std::fabs(mix.right[i] - right[i])});
    CHECK(off < 1e-5f);
}

TEST_CASE("render: a stem has none of the SEND and MASTER effects", "[render][song]")
{
    Burst b(3000);
    auto p = project();
    p->arrangement.sections.push_back({0, 0, 1, {}, {}});
    Job song, stem;
    SECTION("of a pattern") { stem.source = Source::Track; }
    SECTION("of a song")
    {
        song.source = Source::Arrangement;
        stem.source = Source::SongTrack;
    }
    const auto dryMix = run(*p, song, b), dryStem = run(*p, stem, b);
    auto& scene = p->scenes[0];
    model::EffectSlot fx;
    fx.type = model::EffectType::Distortion;
    fx.params.fill(0.8);
    const auto check = [&] {
        CHECK(run(*p, song, b).left != dryMix.left);
        CHECK(run(*p, stem, b).left == dryStem.left);
    };
    scene.masterFx = fx;
    check();
    scene.masterFx = {};
    scene.masterFxExtra[0] = fx;
    check();
    scene.masterFxExtra[0] = {};
    scene.tracks[0].send.amount = 100;
    scene.patterns[0].setLock({4, 0, model::LockSlot::SendAmount, 127.0, model::LockChange::Revert});
    scene.sendFx = fx;
    check();
    scene.sendFx = {};
    scene.sendFxExtra[0] = fx;
    check();
}

// MUTE MODE = STEPS leaves the strip open, and the repeats of a step it drops still play.
TEST_CASE("render: a stem hears no repeats of a track whose MUTE stops its steps", "[render]")
{
    Burst b(2000);
    auto p = project();
    p->scenes[0].tracks[0].muteMode = model::MuteMode::Steps;
    for (int s = 0; s < 16; s += 4)
        p->scenes[0].patterns[0].cells[0][static_cast<std::size_t>(s)].retrig = 4;
    Job job;
    job.source = Source::Track;
    job.track = 2;
    const auto stem = run(*p, job, b);
    CHECK(peak(stem.left, 0, stem.left.size()) == 0.0f);
}

// Only the pattern's own scene was cleared of the other tracks: a FOLLOW ACTION to another scene brought them in.
TEST_CASE("render: a pattern's stem hears only its track after a FOLLOW ACTION to another scene", "[render][song]")
{
    Burst b(2000);
    auto p = project();
    p->scenes[0].follow.action = model::FollowAction::Next;
    p->scenes[1].patterns[0].length = 16;
    p->scenes[1].patterns[0].cells[5][0].trig = model::Trig::Full;
    p->scenes[1].patterns[0].cells[0][8].trig = model::Trig::Full;
    p->scenes[1].tracks[0].mute = p->scenes[1].tracks[5].solo = true; // a pattern's stem plays all the same
    Job job;
    job.source = Source::Track;
    job.repeats = 2;
    OfflineRender r(*p, job, [&](int, int) { return RenderSample {b.buffer}; });
    while (r.step(256))
    {
    }
    const auto stem = r.take();
    CHECK(peak(stem.left, 0, 3000) > 0.05f);
    CHECK(peak(stem.left, 88200, 88200 + 3000) == 0.0f);   // scene 2's track 6
    CHECK(peak(stem.left, 132300, 132300 + 3000) > 0.05f); // scene 2's track 1
}

TEST_CASE("render: the tracks whose samples a job plays", "[render][song]")
{
    auto p = model::newProject();
    for (const auto& [s, t] : {std::pair {0, 0}, std::pair {0, 5}, std::pair {2, 1}, std::pair {7, 3}})
        p->scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)].playback.sample = "sha256:x";
    p->samples.push_back({"sha256:x", "$Lib/x.wav", "x", {}});
    p->scenes[2].tracks[4].playback.sample = "sha256:x"; // left from before it became a MIDI track
    p->scenes[2].tracks[7].playback.sample = "sha256:lost"; // not in the project's pool: the page shows no sample there
    p->scenes[2].tracks[4].type = model::TrackType::Midi;
    p->scenes[2].tracks[6].type = model::TrackType::Plugin;
    p->scenes[2].tracks[6].plugin.frozen.emplace();
    REQUIRE(p->scenes[2].tracks[6].isFrozen());
    p->arrangement.sections.push_back({2, 0, 1, {}, {}});
    p->arrangement.sections.push_back({0, 3, 1, {}, {}});
    const auto step = [&](int scene, int pattern, int track, int at, model::Trig trig) {
        p->scenes[static_cast<std::size_t>(scene)].patterns[static_cast<std::size_t>(pattern)]
            .cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(at)].trig = trig;
    };
    p->scenes[0].patterns[0].length = 16;
    step(0, 0, 0, 4, model::Trig::Half);
    step(0, 0, 5, 16, model::Trig::Full); // past the pattern's end
    step(0, 0, 5, 3, model::Trig::Param); // a lock plays nothing
    step(0, 3, 5, 0, model::Trig::Full);
    step(7, 9, 3, 0, model::Trig::Full);
    using Tracks = std::vector<SampleTrack>;
    Job job;
    CHECK(sampleTracksOf(*p, job) == Tracks {{0, 0, true}, {0, 5, false}});
    job.source = Source::Track;
    job.track = 5;
    CHECK(sampleTracksOf(*p, job) == Tracks {{0, 5, false}});
    job.source = Source::Arrangement;
    CHECK(sampleTracksOf(*p, job) == Tracks {{0, 0, false}, {0, 5, true}, {2, 1, false}, {2, 6, true}, {2, 7, false}});
    job.source = Source::SongTrack; // track 6, in every scene of the song
    CHECK(sampleTracksOf(*p, job) == Tracks {{0, 5, true}});
    p->scenes[2].tracks[9].type = model::TrackType::Deck; // its song plays from a file: no stem of it
    CHECK(songTracks(*p) == 0b0111'0011);                 // scenes 1 and 3, not track 4 of scene 8
    CHECK(songTracks(*model::newProject()) == 0);
    job.source = Source::Pattern;
    p->scenes[0].follow.action = model::FollowAction::Next;
    CHECK(sampleTracksOf(*p, job).size() == 2); // one pass: nowhere to go
    job.repeats = 2;
    CHECK(sampleTracksOf(*p, job) ==
          Tracks {{0, 0, true}, {0, 5, true}, {2, 1, false}, {2, 6, true}, {2, 7, false}, {7, 3, true}});
}

TEST_CASE("render: REMAINDER CUT / LEAVE / WRAP")
{
    Burst b(20000); // longer than a step: the last hit rings past the end
    auto p = project();
    p->scenes[0].patterns[0].cells[0][15].trig = model::Trig::Full;
    Job job;
    const auto cut = run(*p, job, b);
    job.remainder = Remainder::Leave;
    const auto leave = run(*p, job, b);
    CHECK(leave.nominalFrames == 88200);
    CHECK(leave.left.size() > cut.left.size() + 5000);
    CHECK(leave.left.size() < cut.left.size() + 44100);
    job.remainder = Remainder::Wrap;
    const auto wrap = run(*p, job, b);
    CHECK(wrap.left.size() == cut.left.size());
    CHECK(peak(wrap.left, 3000, 5000) > peak(cut.left, 3000, 5000) + 0.05f); // the tail lands on the start
}

TEST_CASE("render: a print joins each stereo loop to its own lead-in and keeps its WAV identity", "[pluginfreeze]")
{
    std::vector<Rendered> passes;
    Rendered expected;
    for (const int frames : {71, 241, 3})
    {
        auto& pass = passes.emplace_back();
        for (std::size_t i = 0; i < kPrintSeamFrames + static_cast<std::size_t>(frames); ++i)
        {
            pass.left.push_back(static_cast<float>(i) / static_cast<float>(frames));
            pass.right.push_back(-static_cast<float>(frames) / static_cast<float>(1 + i));
        }
        const auto append = [&](std::vector<float>& channel, const std::vector<float>& take) {
            const auto fade = std::min(kPrintSeamFrames, static_cast<std::size_t>(frames));
            channel.insert(channel.end(), take.end() - frames, take.end());
            for (std::size_t i = 0; i < fade; ++i)
            {
                const auto u = static_cast<float>(i + 1) / static_cast<float>(fade);
                auto& end = channel[channel.size() - fade + i];
                end = std::lerp(end, take[kPrintSeamFrames - fade + i], u);
            }
        };
        append(expected.left, pass.left);
        append(expected.right, pass.right);
    }
    double peak = 0;
    const auto reference = encodeWav(expected, 32, false, peak);
    const auto wav = encodePrintWav(std::move(passes));
    REQUIRE(wav);
    CHECK(wav.value() == reference);

    CHECK_FALSE(encodePrintWav({}));
    Rendered shortPass;
    shortPass.left.resize(kPrintSeamFrames);
    shortPass.right = shortPass.left;
    CHECK_FALSE(encodePrintWav({shortPass}));
    shortPass.left.push_back(1.0f);
    CHECK_FALSE(encodePrintWav({shortPass}));
}

TEST_CASE("render: WAV encoding and file names")
{
    Rendered r;
    r.left = {0.5f, -0.25f};
    r.right = {0.0f, 1.0f};
    double peakDb = 0;
    auto wav = encodeWav(r, 16, false, peakDb);
    REQUIRE(wav.size() == 44 + 2 * 2 * 2);
    CHECK(std::memcmp(wav.data(), "RIFF", 4) == 0);
    CHECK(std::memcmp(wav.data() + 8, "WAVE", 4) == 0);
    const auto s16 = [&](std::size_t at) {
        return static_cast<std::int16_t>(static_cast<unsigned>(wav[at]) | static_cast<unsigned>(wav[at + 1]) << 8);
    };
    CHECK(s16(44) == 16384);  // 0.5
    CHECK(s16(46) == 0);
    CHECK(s16(50) == 32767);  // 1.0
    CHECK(peakDb == Catch::Approx(0.0).margin(1e-6));
    // A 16-bit sample that plays at unity is written as it was.
    Rendered codes;
    for (int v = -32768; v < 32768; ++v)
        codes.left.push_back(static_cast<float>(v) / 32768.0f);
    codes.right = codes.left;
    double ignored = 0;
    wav = encodeWav(codes, 16, false, ignored);
    int changed = 0;
    for (int v = -32768; v < 32768; ++v)
        changed += s16(44 + 4 * static_cast<std::size_t>(v + 32768)) == v ? 0 : 1;
    CHECK(changed == 0);
    CHECK(encodeWav(r, 24, false, peakDb).size() == 44 + 2 * 2 * 3);
    CHECK(encodeWav(r, 32, false, peakDb).size() == 44 + 2 * 2 * 4);
    encodeWav(r, 24, true, peakDb);
    CHECK(peakDb == Catch::Approx(-1.0).margin(1e-6));

    const auto dir = fs::path(APP_ARTIFACT_DIR) / "domain" / "render-files";
    fs::remove_all(dir);
    Job job;
    job.scene = 1;
    job.pattern = 2;
    const auto f = fileFor(dir, "My Song", job);
    CHECK(f.filename() == "My Song_02_03_1.wav");
    WavStream stream(f, 16, false);
    REQUIRE(stream.add(r.left, r.right));
    REQUIRE(stream.commit(f, r.sampleRate, peakDb));
    CHECK(fs::file_size(f) == 52);
    CHECK(fileFor(dir, "My Song", job).filename() == "My Song_02_03_2.wav");
    job.source = Source::Arrangement;
    CHECK(fileFor(dir, "My Song", job).filename() == "My Song_ARR_1.wav");
    job.source = Source::Track;
    job.track = 4;
    CHECK(fileFor(dir, "My Song", job).filename() == "My Song_02_03_T05_1.wav");
    job.source = Source::SongTrack;
    CHECK(fileFor(dir, "My Song", job).filename() == "My Song_ARR_T05_1.wav");
}

TEST_CASE("render: TO TRACK puts the files on the free SAMPLE tracks, one undo step")
{
    auto p = model::newProject();
    p->samples.push_back(model::SampleRef {"sha256:kick", "$Lib/Samples/kick.wav", "kick", {}});
    p->scenes[1].tracks[0].playback.sample = "sha256:kick";
    p->scenes[1].tracks[1].type = model::TrackType::Midi;
    edit::CommandBus bus(std::move(p));
    const auto original = bus.project();

    const auto free = freeTracks(bus.project(), 1);
    REQUIRE(free.size() == static_cast<std::size_t>(base::kTracks - 2));
    CHECK(free.front() == 2);
    CHECK(freeTracks(bus.project(), -1).empty());

    const std::vector<model::SampleRef> refs {
        {"sha256:mix", "$Lib/RenderedAudio/a_1.wav", "a_1", {}},
        {"sha256:kick", "$Lib/RenderedAudio/a_T01_1.wav", "a_T01_1", {}}, // the same bytes as a pool sample
    };
    CHECK_FALSE(placeOnTracks(bus.project(), 1, {}));
    auto cmd = placeOnTracks(bus.project(), 1, refs);
    REQUIRE(cmd);
    bus.execute(std::move(cmd));
    const auto& sc = bus.project().scenes[1];
    CHECK(sc.tracks[2].playback.sample == "sha256:mix");
    CHECK(sc.tracks[3].playback.sample == "sha256:kick");
    CHECK(bus.project().samples.size() == 2); // the known id is reused
    REQUIRE(bus.project().sample("sha256:mix") != nullptr);
    CHECK(bus.project().sample("sha256:mix")->path == "$Lib/RenderedAudio/a_1.wav");
    REQUIRE(bus.undo());
    CHECK(bus.project() == original);

    // A track whose sample was unloaded keeps that sample's settings: the file plays whole and as rendered all the same.
    auto used = std::make_unique<model::Project>(bus.project());
    auto& left = used->scenes[1].tracks[2];
    left.playback.start = 20000;
    left.playback.length = 1000;
    left.playback.loopStart = 500;
    left.playback.loop = left.playback.reverse = true;
    left.playback.pitchCents = -700;
    left.playback.stretch = model::StretchMode::Grain;
    left.playback.sourceBpm = 90;
    left.slices.gridCount = 8;
    left.slices.gridStart = 300;
    left.volume = 60;
    bus.replaceProject(std::move(used));
    bus.execute(placeOnTracks(bus.project(), 1, refs));
    CHECK(bus.project().scenes[1].tracks[2].playback == model::Playback {.sample = "sha256:mix"});
    CHECK(bus.project().scenes[1].tracks[2].slices == model::SliceSettings {});
    CHECK(bus.project().scenes[1].tracks[2].volume == 60); // the mixer's is not the sample's
    REQUIRE(bus.undo());

    // A track that steps or GENERATE play is not free, whatever pattern they are in.
    auto stepped = std::make_unique<model::Project>(bus.project());
    stepped->scenes[1].patterns[6].cells[2][5].trig = model::Trig::Full;
    stepped->scenes[0].patterns[0].cells[3][0].trig = model::Trig::Full; // another scene's
    stepped->scenes[1].tracks[4].seq.gen.enabled = true;
    const auto after = freeTracks(*stepped, 1);
    CHECK(after.size() == free.size() - 2);
    CHECK(after.front() == 3);
    CHECK(std::ranges::count(after, 4) == 0);

    // Not enough free tracks: refused.
    std::vector<model::SampleRef> many(free.size() + 1, refs[0]);
    CHECK_FALSE(placeOnTracks(bus.project(), 1, many));
}

// Steps on a track without a sample still choke: a song may cut a sound off with them, so TO TRACK leaves them alone.
TEST_CASE("render: a song plays the same after its render went TO TRACK", "[render][song]")
{
    Burst b(60000); // longer than the choke lets it ring
    auto p = project();
    auto& scene = p->scenes[0];
    p->samples.push_back(model::SampleRef {"sha256:hit", "$Lib/Samples/hit.wav", "hit", {}});
    scene.tracks[0].playback.sample = "sha256:hit";
    scene.tracks[0].chokeGroup = scene.tracks[5].chokeGroup = 3;
    for (int t = 1; t < base::kTracks; ++t)
        if (t != 5 && t != 8)
            scene.tracks[static_cast<std::size_t>(t)].type = model::TrackType::Midi; // tracks 6 and 9 are empty
    for (int s = 0; s < 16; ++s)
        scene.patterns[0].cells[0][static_cast<std::size_t>(s)].trig = s % 8 == 0 ? model::Trig::Full : model::Trig::Off;
    scene.patterns[0].cells[5][2].trig = model::Trig::Full;
    p->arrangement.sections.push_back({0, 0, 2, {}, {}});
    edit::CommandBus bus(std::move(p));
    Job job;
    job.source = Source::Arrangement;
    const auto play = [&](const model::Project& from) { // every track with a sample plays the burst
        OfflineRender r(from, job, [&](int s, int t) {
            const auto& track = from.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
            return RenderSample {track.playback.sample.empty() ? nullptr : b.buffer, 0.0f};
        });
        for (int guard = 0; r.step(256) && guard < 100000; ++guard)
        {
        }
        REQUIRE(r.done());
        return r.take();
    };
    const auto first = play(bus.project());
    constexpr std::size_t kStep = 5512; // a sixteenth at 120 BPM
    CHECK(peak(first.left, kStep, 2 * kStep) > 0.05f);
    CHECK(peak(first.left, 3 * kStep, 7 * kStep) < 0.001f); // the silent step cut it off

    CHECK(freeTracks(bus.project(), 0) == std::vector<int> {8});
    const model::SampleRef song {"sha256:song", "$Lib/RenderedAudio/song_1.wav", "song_1", {}};
    CHECK_FALSE(placeOnTracks(bus.project(), 0, {song, song}));
    bus.execute(placeOnTracks(bus.project(), 0, {song}));
    CHECK(bus.project().scenes[0].tracks[5].playback.sample.empty());
    CHECK(bus.project().scenes[0].tracks[8].playback.sample == "sha256:song");
    const auto second = play(bus.project());
    CHECK(second.left == first.left);
    CHECK(second.right == first.right);
}

TEST_CASE("render: STRETCH ENGINE applies to MASTER TEMPO, TWO BAND stays per track", "[stretch]")
{
    Burst b(33075);
    auto* samples = dsp::writableChannel(b.buffer, 0);
    for (int i = 0; i < b.buffer->frames; ++i)
        samples[i] = 0.5f * std::sin(static_cast<float>(i) * 0.01f);
    auto p = project();
    p->scenes[0].patterns[0].length = 4;
    auto& playback = p->scenes[0].tracks[0].playback;
    playback.stretch = model::StretchMode::MasterTempo;
    playback.pitchCents = 700;
    Job job;
    job.stretchBackend = "two-band";
    const auto global = run(*p, job, b);
    CHECK(peak(global.left, 1000, 15000) > 0.05f);
    job.stretchBackend = "none";
    const auto resampled = run(*p, job, b);
    CHECK_FALSE(global.left == resampled.left);
    playback.stretch = model::StretchMode::TwoBand;
    CHECK((run(*p, job, b).left == global.left));
}

TEST_CASE("render: TWO BAND uses the source tempo with the sample", "[stretch]")
{
    Burst b(22050);
    auto p = project();
    auto& scene = p->scenes[0];
    scene.patterns[0].length = 12;
    for (int step : {4, 8})
        scene.patterns[0].cells[0][static_cast<std::size_t>(step)].trig = model::Trig::Off;
    scene.tracks[0].playback.stretch = model::StretchMode::TwoBand;
    // At 120 BPM a half-second source tagged 180 lasts 0.75 s. Tagged 90 it lasts 0.375 s.
    const auto longer = run(*p, Job {}, b, 180.0f);
    const auto shorter = run(*p, Job {}, b, 90.0f);
    CHECK(peak(longer.left, 24000, 30000) > 0.05f);
    CHECK(peak(shorter.left, 24000, 30000) < 0.001f);
}

TEST_CASE("render: SP-16 STOCK uses the stock playback gain in the offline engine", "[render][stock-playback]")
{
    Burst b(2000);
    auto p = project();
    p->scenes[0].tracks[0].playback.pitchCents = -1200;
    Job job;
    const float normal = peak(run(*p, job, b).left, 512, 1024);
    REQUIRE(normal > 0.05f);
    p->settings.stockPlayback = true;
    const float stock = peak(run(*p, job, b).left, 512, 1024);
    CHECK(stock / normal == Catch::Approx(0.867f).margin(0.002f));
}

namespace
{
std::vector<std::byte> bytesOf(const fs::path& f)
{
    std::ifstream in(f, std::ios::binary);
    std::vector<std::byte> all(static_cast<std::size_t>(fs::file_size(f)));
    in.read(reinterpret_cast<char*>(all.data()), static_cast<std::streamsize>(all.size()));
    return all;
}
std::size_t filesIn(const fs::path& dir)
{
    return static_cast<std::size_t>(std::distance(fs::directory_iterator(dir), fs::directory_iterator()));
}
} // namespace

// A whole song used to be in memory, with its file beside it at the end: some twenty minutes ended the program.
TEST_CASE("render: a file written while its audio is made is the one made afterwards, byte for byte", "[render][stream]")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "domain" / "render-stream";
    fs::remove_all(dir);
    Burst b(20000); // the last hit rings past the end
    auto p = project();
    p->settings.tempo = 121.7; // no whole number of blocks
    p->scenes[0].patterns[0].cells[0][15].trig = model::Trig::Full;
    p->arrangement.sections.push_back({0, 0, 2, {}, {}});
    p->arrangement.sections.push_back({1, 0, 1, {}, {}});
    const auto lookup = [&](int s, int t) { return RenderSample {s == 0 && t == 0 ? b.buffer : nullptr}; };
    for (const auto source : {Source::Pattern, Source::Track, Source::Arrangement, Source::SongTrack})
        for (const auto remainder : {Remainder::Cut, Remainder::Leave, Remainder::Wrap})
            for (const int depth : {16, 24, 32})
                for (const bool normalize : {false, true})
                {
                    CAPTURE(static_cast<int>(source), static_cast<int>(remainder), depth, normalize);
                    Job job;
                    job.source = source;
                    job.remainder = remainder;
                    const auto whole = run(*p, job, b);
                    double wholeDb = 0, streamDb = 0;
                    const auto expected = encodeWav(whole, depth, normalize, wholeDb);

                    const auto file = dir / "x.wav";
                    WavStream wav(file, depth, normalize);
                    std::size_t most = 0, calls = 0;
                    OfflineRender r(*p, job, lookup, {}, {}, [&](std::span<const float> l, std::span<const float> right) {
                        most = std::max(most, l.size());
                        ++calls;
                        return wav.add(l, right);
                    });
                    while (r.step(8))
                    {
                    }
                    const auto rest = r.take();
                    CHECK(rest.left.empty());
                    CHECK_FALSE(rest.cancelled);
                    CHECK(rest.nominalFrames == whole.nominalFrames);
                    CHECK(rest.tailFrames == whole.tailFrames);
                    CHECK(rest.bpm == whole.bpm);
                    const bool wraps = remainder == Remainder::Wrap && ! playsSong(source);
                    CHECK(most <= (wraps ? whole.left.size() : 8 * 64 + 2205 + 64)); // LEAVE holds its silence back
                    CHECK(calls > (wraps ? 0u : 50u));

                    CHECK_FALSE(fs::exists(file)); // it has its name once it is whole
                    CHECK(filesIn(dir) == 1);
                    REQUIRE(wav.commit(file, rest.sampleRate, streamDb));
                    CHECK(filesIn(dir) == 1);
                    CHECK(bytesOf(file) == expected);
                    CHECK(streamDb == wholeDb);
                    CHECK(WavStream::bytesFor(static_cast<std::int64_t>(whole.left.size()), depth) == expected.size());
                    fs::remove(file);
                }
}

TEST_CASE("render: a file that is not completed leaves nothing", "[render][stream]")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "domain" / "render-stream-gone";
    fs::remove_all(dir);
    const std::vector<float> tone(5000, 0.5f);
    {
        WavStream wav(dir / "x.wav", 24, false);
        REQUIRE(wav.add(tone, tone));
        CHECK(filesIn(dir) == 1);
    }
    CHECK(filesIn(dir) == 0);

    Burst b(2000);
    const auto p = project();
    OfflineRender r(*p, {}, [&](int, int) { return RenderSample {b.buffer}; }, {}, {},
                    [](std::span<const float>, std::span<const float>) { return false; });
    int steps = 0;
    while (r.step(4) && steps < 1000)
        ++steps;
    CHECK(steps < 20); // the first frames it is offered end the job
    CHECK(r.take().cancelled);
}

// The render's engine makes the effects that the job's scenes have and no others. One that is missing would be silent.
TEST_CASE("render: every effect of every scene a job plays is heard", "[render][song]")
{
    Burst b(12000);
    const auto dry = [&](const model::Project& p, const Job& job) {
        OfflineRender r(p, job, [&](int, int t) { return RenderSample {t == 0 ? b.buffer : nullptr}; });
        while (r.step(256))
        {
        }
        return r.take();
    };
    auto p = project();
    p->scenes[1].patterns[0] = p->scenes[0].patterns[0];
    p->scenes[0].tracks[0].playback = p->scenes[1].tracks[0].playback;
    p->arrangement.sections.push_back({0, 0, 1, {}, {}});
    p->arrangement.sections.push_back({1, 0, 1, {}, {}});
    Job job;
    job.source = Source::Arrangement;
    job.scene = 5; // the one on the screen, in no row
    const auto reference = dry(*p, job);
    const auto half = reference.left.size() / 2;
    const auto differs = [&](const Rendered& r) {
        REQUIRE(r.left.size() == reference.left.size());
        CHECK(std::equal(r.left.begin(), r.left.begin() + static_cast<std::ptrdiff_t>(half) - 64, reference.left.begin()));
        return ! std::equal(r.left.begin() + static_cast<std::ptrdiff_t>(half), r.left.end(),
                            reference.left.begin() + static_cast<std::ptrdiff_t>(half));
    };
    using T = model::EffectType;
    for (const auto type : {T::Distortion, T::Tremolo, T::RingMod, T::PlateReverb, T::PingPong})
    {
        CAPTURE(static_cast<int>(type));
        model::EffectSlot fx;
        fx.type = type;
        fx.params.fill(0.8);
        auto& scene = p->scenes[1];
        for (auto* slot : {&scene.tracks[0].insertFx[0], &scene.tracks[0].insertFx[1], &scene.masterFx, &scene.masterFxExtra[0]})
        {
            *slot = fx;
            CHECK(differs(dry(*p, job)));
            *slot = {};
        }
    }
}
