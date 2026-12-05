// A frozen track's print (engine/sources/SampleInstrument), driven directly. The print bypasses the track's amp
// envelope; when the track stops playing it (STOP, a soft STOP, Unfreeze, the track's own pad) its head fades out as a
// note's does, from the level it was heard at, and a print heard muted stops at once.
#include "NoteRig.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <vector>

namespace
{
using engine::kBlockFrames;
using notetest::Rig;

constexpr int kTrack = 0;
constexpr int kPrint = 100000; // frames of the print at 0.5; the track's own region after it is silent

struct Print
{
    std::unique_ptr<Rig> rig = notetest::makeRig();
    notetest::TestBuffer buffer {[]
                                 {
                                     auto v = notetest::dc(2 * kPrint);
                                     std::fill(v.begin() + kPrint, v.end(), 0.0f);
                                     return v;
                                 }()};
    engine::voice::PlaybackParams params;

    engine::sources::SampleInstrument& source() { return rig->src(kTrack); }
    Print()
    {
        source().setSample(buffer.get());
        params.printed = true;
        params.region.start = kPrint; // a pad plays the selected region: silence
        params.region.loopStart = kPrint;
        params.region.length = kPrint;
        source().setPlayback(params);
        source().startPrint(0, kPrint, 0, 0, false, 120.0f, 120.0, false);
        rig->blocks(4);
    }
    std::vector<float> block(int track = kTrack)
    {
        const auto from = rig->history[static_cast<std::size_t>(track)].size();
        rig->block();
        const auto& h = rig->history[static_cast<std::size_t>(track)];
        return {h.begin() + static_cast<std::ptrdiff_t>(from), h.end()};
    }
};

// A 2 ms fade (88 frames) from about `level` at the next block's first frame, over into the block after it.
void fadesFrom(Print& p, float level, int track = kTrack)
{
    auto b = p.block(track);
    const auto next = p.block(track);
    b.insert(b.end(), next.begin(), next.end());
    CHECK(b[0] == Catch::Approx(level).margin(0.02));
    for (std::size_t i = 1; i < b.size(); ++i)
        CHECK(b[i] <= b[i - 1] + 1e-6f);
    CHECK(b[80] > 0.01f);
    CHECK(b[100] == 0.0f);
}
} // namespace

TEST_CASE("frozen print: leaving the print fades its head from the level it was heard at; muted, it stops at once",
          "[engine][frozen]")
{
    Print p;
    REQUIRE(p.rig->history[kTrack].back() == Catch::Approx(0.5f).margin(1e-4));
    SECTION("STOP")
    {
        p.source().stop();
        fadesFrom(p, 0.5f);
    }
    SECTION("a soft STOP with no recording heard")
    {
        p.source().releasePrint();
        fadesFrom(p, 0.5f);
    }
    SECTION("Unfreeze")
    {
        p.params.printed = false;
        p.source().setPlayback(p.params);
        fadesFrom(p, 0.5f);
    }
    SECTION("the track's own pad: the print plays up to it, then fades out under it")
    {
        p.source().push(Rig::event(kTrack, engine::notes::NoteKind::On, 32, engine::notes::NoteSource::Pad));
        const auto b = p.block();
        for (int i = 0; i < 32; ++i)
            CHECK(b[static_cast<std::size_t>(i)] == Catch::Approx(0.5f).margin(1e-4));
        CHECK(b[32] == Catch::Approx(0.5f).margin(0.02));
        CHECK(b[kBlockFrames - 1] > 0.05f);
        CHECK(b[kBlockFrames - 1] < b[32]);
    }
    SECTION("the track's own pad at a block's first frame: the print fades out under it from its level")
    {
        p.source().push(Rig::event(kTrack, engine::notes::NoteKind::On, 0, engine::notes::NoteSource::Pad));
        const auto b = p.block();
        CHECK(b[0] == Catch::Approx(0.5f).margin(0.02));
        CHECK(b[kBlockFrames - 1] > 0.05f);
    }
    SECTION("a print heard muted (a suppressed step) stops at once")
    {
        auto e = Rig::event(kTrack, engine::notes::NoteKind::On, 0);
        e.stepSuppressed = true;
        p.source().push(e);
        for (const float v : p.block())
            REQUIRE(v == 0.0f);
        SECTION("STOP")
        {
            p.source().stop();
        }
        SECTION("a soft STOP")
        {
            p.source().releasePrint();
        }
        for (const float v : p.block())
            CHECK(v == 0.0f);
    }
}

TEST_CASE("frozen print: a track exchange takes the print's fades with the track", "[engine][frozen]")
{
    Print p;
    SECTION("the fade-out after STOP")
    {
        p.source().stop();
        p.rig->sources.exchangeTracks(kTrack, 1);
        fadesFrom(p, 0.5f, 1);
    }
    SECTION("the raw loop's fade-in back at the recorded tempo")
    {
        p.source().startPrint(0, kPrint, 0, 0, false, 120.0f, 100.0, false); // stretched
        p.rig->blocks(40);
        p.source().startPrint(0, kPrint, 0, 32, false, 120.0f, 120.0, true); // its downbeat at the recorded tempo
        auto b = p.block();
        p.rig->sources.exchangeTracks(kTrack, 1);
        const auto next = p.block(1);
        b.insert(b.end(), next.begin(), next.end());
        for (std::size_t i = 0; i < b.size(); ++i)
        {
            CAPTURE(i);
            CHECK(b[i] == Catch::Approx(0.5f).margin(0.05));
        }
    }
}

TEST_CASE("frozen print: a note's Off reaches its recording while the track does not play the print",
          "[engine][frozen]")
{
    // Recordings after the print: 4000 frames at 0.25. A note's recording: a 500-frame sustain loop before its Off at
    // 1000, then its release to 2000. A slower tempo than the print's: a gate held past its recorded Off loops.
    std::unique_ptr<Rig> rig = notetest::makeRig();
    auto levels = notetest::dc(3 * kPrint);
    std::fill(levels.begin() + kPrint, levels.end(), 0.0f);
    std::fill(levels.begin() + kPrint, levels.begin() + kPrint + 4000, 0.25f);
    notetest::TestBuffer buffer(levels);
    auto& s = rig->src(kTrack);
    s.setSample(buffer.get());
    engine::voice::PlaybackParams params;
    params.printed = true;
    params.region.start = params.region.loopStart = 2 * kPrint; // a pad plays the selected region: silence
    params.region.length = kPrint;
    s.setPlayback(params);
    std::vector<model::FrozenHit> hits(2);
    for (int i = 0; i < 2; ++i)
    {
        auto& h = hits[static_cast<std::size_t>(i)];
        h.offset = 96 * i;
        h.start = kPrint;
        h.length = 2000;
        h.release = 1000;
        h.loop = 500;
    }
    int b = 0;
    const auto block = [&](auto&& events)
    {
        s.frozenNotes().begin(hits, {}, buffer.get(), 0, kPrint, 0.75 * b * kBlockFrames, 0.75, b == 0, false);
        events();
        rig->block();
        ++b;
    };
    const auto none = [] {};
    const auto seq = [&](engine::notes::NoteKind kind, std::int32_t id)
    {
        auto e = Rig::event(kTrack, kind, 0);
        e.noteId = id;
        s.push(e);
    };
    block([&] { s.startPrint(0, kPrint, 0, 0, false, 120.0f, 120.0, false); });
    block([&] { s.push(Rig::event(kTrack, engine::notes::NoteKind::On, 0, engine::notes::NoteSource::Pad)); });
    block([&] { seq(engine::notes::NoteKind::On, 9); }); // the second hit's step, the print still stopped
    block(none);
    block([&] { seq(engine::notes::NoteKind::Off, 9); });
    while (b < 100) // the note and its release are long over, live
        block(none);
    s.releasePrint(); // a soft STOP: what is still held rings out
    const auto from = rig->history[kTrack].size();
    rig->blocks(4);
    const auto& h = rig->history[kTrack];
    for (auto i = from; i < h.size(); ++i)
        CHECK(h[i] == 0.0f);
}

TEST_CASE("frozen print: the track frozen in its scene is a landing; a switch to its scene or a thaw is not",
          "[engine][frozen]")
{
    auto rig = notetest::makeRig();
    auto& sources = rig->sources;
    const auto landing = [&] { return sources.sample(kTrack).frozenNotes().landing(); };
    sources.freezeState(0, kTrack, false, true); // live
    CHECK_FALSE(landing());
    sources.freezeState(0, kTrack, true, false); // frozen in its scene
    CHECK(landing());
    sources.freezeState(0, kTrack, true, false); // the scene installed again (another edit)
    CHECK(landing());
    sources.freezeState(1, kTrack, true, false); // a switch to a scene where it is frozen
    CHECK_FALSE(landing());
    sources.freezeState(1, kTrack, false, true); // thawed
    sources.freezeState(1, kTrack, true, false);
    CHECK(landing());
    sources.freezeState(1, kTrack, false, true);
    CHECK_FALSE(landing());
}

TEST_CASE("frozen print: a choke the print holds plays its recorded fade; one it lacks mutes it", "[engine][frozen]")
{
    // The print: 0.5 until its recorded choke at block 20, frame 20, then the instrument's choke fade over 128 frames,
    // then silence.
    constexpr int kChoke = 20 * kBlockFrames + 20;
    std::unique_ptr<Rig> rig = notetest::makeRig();
    auto levels = notetest::dc(kPrint);
    for (int i = kChoke; i < kPrint; ++i)
        levels[static_cast<std::size_t>(i)] =
            i < kChoke + 128 ? 0.5f * static_cast<float>(kChoke + 128 - i) / 128.0f : 0.0f;
    notetest::TestBuffer buffer(levels);
    auto& s = rig->src(kTrack);
    s.setSample(buffer.get());
    engine::voice::PlaybackParams params;
    params.printed = true;
    s.setPlayback(params);
    const std::vector<int> chokes {kChoke};
    std::vector<model::FrozenHit> hits; // (the notes' recordings: none, or one short note)
    int b = 0;
    const auto block = [&](auto&& events)
    {
        s.voice().setTempo(120.0, 120.0f); // as the engine does each block: the print plays at its recorded tempo
        s.frozenNotes().begin(hits, chokes, buffer.get(), 0, kPrint, static_cast<double>(b * kBlockFrames), 1.0, b == 0,
                              false);
        events();
        const auto from = rig->history[kTrack].size();
        rig->block();
        ++b;
        const auto& h = rig->history[kTrack];
        return std::vector<float>(h.begin() + static_cast<std::ptrdiff_t>(from), h.end());
    };
    const auto choke = [&](int frame) { s.push(Rig::event(kTrack, engine::notes::NoteKind::Choke, frame)); };
    block([&] { s.startPrint(0, kPrint, 0, 0, false, 120.0f, 120.0, false); });
    block([] {});
    SECTION("the recorded choke")
    {
        while (b < 20)
            block([] {});
        const auto out = block([&] { choke(20); });
        for (int i = 20; i < kBlockFrames; ++i)
            CHECK(out[static_cast<std::size_t>(i)] ==
                  Catch::Approx(levels[static_cast<std::size_t>(kChoke - 20 + i)]).margin(1e-4));
        CHECK(out[kBlockFrames - 1] > 0.3f);
    }
    SECTION("a choke the print lacks: silent until the next note, after the recordings in its place end too")
    {
        model::FrozenHit hit; // a 100-frame note at the pattern's start: what the mix holds when the choke comes
        hit.start = kPrint - 200;
        hit.length = hit.release = 100;
        hits = {hit};
        auto out = block([&] { choke(10); });
        for (int i = 0; i < 8; ++i)
        {
            const auto next = block([] {});
            out.insert(out.end(), next.begin(), next.end());
        }
        for (std::size_t i = 10; i < out.size(); ++i)
            CHECK(out[i] == 0.0f);
    }
}
