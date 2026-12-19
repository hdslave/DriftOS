// A frozen track's print (engine/sources/SampleInstrument), driven directly. The print bypasses the track's amp
// envelope; when the track stops playing it (a STOP or soft STOP, Unfreeze, the track's own pad) its head fades out as
// a note's does, from the level it was heard at, and a print heard muted stops at once. A STOP STEPS mute or a choke
// fades it out over the choke fade where its read head goes on, until the track's next note opens it again at once.
// A new start of the print it plays goes on from its loop's end, and crossfades anywhere else.
#include "NoteRig.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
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
        p.rig->blocks(2); // past the gate's fade
        REQUIRE(p.rig->history[kTrack].back() == 0.0f);
        SECTION("STOP")
        {
            p.source().stop();
            for (const float v : p.block())
                CHECK(v == 0.0f);
        }
        SECTION("the track's own pad (its region is silent): no fade of the print opens with the pad's gate")
        {
            p.source().push(Rig::event(kTrack, engine::notes::NoteKind::On, 32, engine::notes::NoteSource::Pad));
            for (int b = 0; b < 2; ++b)
                for (const float v : p.block())
                    CHECK(v == 0.0f);
        }
    }
}

TEST_CASE("frozen print: a start of the print it plays continues it at the loop's end, and crossfades elsewhere",
          "[engine][frozen]")
{
    // A RESTART switch to a pattern that shares the print is a new run to the sequencer (no wrap). At the pass end the
    // raw head is at its loop's end: the new start goes on from it at full level, as the loop's own downbeat does.
    // Mid-pass the new read fades in as the old one fades out. The print is a steep ramp of 650 frames (10 blocks and
    // 10 frames): its level says where its head is.
    static constexpr int kLoop = 650;
    static constexpr float kFrom = 0.25f, kSlope = 1e-3f;
    const auto take = [](int startBlock, int startFrame)
    {
        std::unique_ptr<Rig> rig = notetest::makeRig();
        auto levels = voicetest::ramp(2 * kLoop, kFrom, kSlope);
        std::fill(levels.begin() + kLoop, levels.end(), 0.0f);
        notetest::TestBuffer buffer(levels);
        auto& s = rig->src(kTrack);
        s.setSample(buffer.get());
        engine::voice::PlaybackParams params;
        params.printed = true;
        params.region.start = params.region.loopStart = kLoop; // a pad plays the selected region: silence
        params.region.length = kLoop;
        s.setPlayback(params);
        for (int b = 0; b < 14; ++b)
        {
            if (b == 0)
                s.startPrint(0, kLoop, 0, 0, false, 120.0f, 120.0, false);
            if (b == startBlock)
                s.startPrint(0, kLoop, 0, startFrame, false, 120.0f, 120.0, false);
            s.voice().setTempo(120.0, s.playbackTempo(0.0f)); // as the engine does each block, after the starts
            rig->block();
        }
        return rig->history[kTrack];
    };
    const auto ramp = [](int at) { return kFrom + static_cast<float>(at) * kSlope; };
    SECTION("at the loop's end")
    {
        const auto out = take(kLoop / kBlockFrames, kLoop % kBlockFrames);
        REQUIRE(out[kLoop - 1] == Catch::Approx(ramp(kLoop - 1)).margin(1e-4));
        for (int k = 0; k < 200; ++k)
        {
            CAPTURE(k);
            CHECK(out[static_cast<std::size_t>(kLoop + k)] == Catch::Approx(ramp(k)).margin(1e-4));
        }
    }
    SECTION("mid-pass")
    {
        constexpr int at = 6 * kBlockFrames + 20;
        const auto out = take(6, 20);
        REQUIRE(out[at - 1] - ramp(0) > 0.3f); // the two reads are far apart
        for (int k = 0; k < 200; ++k)
        {
            CAPTURE(k);
            const auto i = static_cast<std::size_t>(at + k);
            CHECK(std::abs(out[i] - out[i - 1]) < 0.02f); // no step: the crossfade's (0.4 / 88) and the ramp's own
            if (k >= 100)
                CHECK(out[i] == Catch::Approx(ramp(k)).margin(1e-4)); // past the fade: the new read alone
        }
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

TEST_CASE("frozen print: a pad after the raw loop took over from a stretched head starts at once, as any other",
          "[engine][frozen]")
{
    // The raw loop's downbeat back at the recorded tempo fades in; a later note in the same start slot does not.
    const auto attack = [](bool stretched)
    {
        std::unique_ptr<Rig> rig = notetest::makeRig();
        notetest::TestBuffer buffer {notetest::dc(2 * kPrint)};
        auto& s = rig->src(kTrack);
        s.setSample(buffer.get());
        engine::voice::PlaybackParams params;
        params.printed = true;
        params.region.start = params.region.loopStart = 0; // a pad plays the print's region (0.5)
        params.region.length = kPrint;
        s.setPlayback(params);
        s.startPrint(0, kPrint, 0, 0, false, 120.0f, 120.0, false);
        rig->blocks(4);
        s.startPrint(0, kPrint, 0, 0, false, 120.0f, stretched ? 100.0 : 120.0, false);
        rig->blocks(40);
        s.startPrint(0, kPrint, 0, 32, false, 120.0f, 120.0, true); // its downbeat at the recorded tempo
        rig->blocks(2);
        s.stop();
        rig->blocks(20);
        const auto from = rig->history[kTrack].size();
        s.push(Rig::event(kTrack, engine::notes::NoteKind::On, 0, engine::notes::NoteSource::Pad));
        rig->blocks(2);
        const auto& h = rig->history[kTrack];
        return std::vector<float>(h.begin() + static_cast<std::ptrdiff_t>(from), h.end());
    };
    const auto plain = attack(false), after = attack(true);
    REQUIRE(plain.size() == after.size());
    REQUIRE(plain[0] == Catch::Approx(0.5f).margin(1e-4)); // a pad of the print's region starts at its level
    for (std::size_t i = 0; i < plain.size(); ++i)
    {
        CAPTURE(i);
        CHECK(after[i] == Catch::Approx(plain[i]).margin(1e-4));
    }
}

TEST_CASE("frozen print: a stretched print playing without a stretcher starts again on its downbeat, crossfaded",
          "[engine][frozen]")
{
    // The rig has no stretcher, so a print away from its recorded tempo plays resampled, as under the governor's hold
    // or with none to be had. Its downbeat puts it where the transport is (and would take a stretcher if one were
    // free), fading in as the old read fades out: two reads of one place sum to one.
    const auto play = [](float step, int downbeatOffset)
    {
        std::unique_ptr<Rig> rig = notetest::makeRig();
        auto levels = step > 0.0f ? voicetest::ramp(2 * kPrint, 0.0f, step) : notetest::dc(2 * kPrint);
        std::fill(levels.begin() + kPrint, levels.end(), 0.0f);
        notetest::TestBuffer buffer(levels);
        auto& s = rig->src(kTrack);
        s.setSample(buffer.get());
        engine::voice::PlaybackParams params;
        params.printed = true;
        params.region.start = params.region.loopStart = kPrint;
        params.region.length = kPrint;
        s.setPlayback(params);
        const auto blocks = [&](int n)
        {
            for (int i = 0; i < n; ++i)
            {
                s.voice().setTempo(125.0, s.playbackTempo(0.0f)); // as the engine sets it before each block
                rig->block();
            }
        };
        s.startPrint(0, kPrint, 0, 0, false, 120.0f, 125.0, false);
        blocks(4);
        REQUIRE(s.voice().mainActive());
        REQUIRE_FALSE(s.voice().stretching());
        const auto from = rig->history[kTrack].size();
        s.startPrint(0, kPrint, downbeatOffset, 0, false, 120.0f, 125.0, true);
        blocks(4);
        const auto& h = rig->history[kTrack];
        return std::vector<float>(h.begin() + static_cast<std::ptrdiff_t>(from), h.end());
    };
    SECTION("back where the transport is")
    {
        // A 1e-4 ramp: the level reads the frame. The head was 267 frames in; the downbeat says 1000.
        const auto out = play(1e-4f, 1000);
        for (int i : {100, 200, 255})
        {
            CAPTURE(i);
            CHECK(out[static_cast<std::size_t>(i)] ==
                  Catch::Approx((1000.0 + i * 125.0 / 120.0) * 1e-4).margin(2e-4)); // within two frames
        }
    }
    SECTION("no doubling where the two reads meet")
    {
        const auto out = play(0.0f, 267); // 0.5 everywhere: the old read is about there
        for (std::size_t i = 0; i < out.size(); ++i)
        {
            CAPTURE(i);
            CHECK(out[i] == Catch::Approx(0.5f).margin(0.01));
        }
    }
}

TEST_CASE("frozen print: a print chased where it already plays does not double", "[engine][frozen]")
{
    // A tempo change starts the playing print again from the transport's place in it, away from its downbeat: the
    // place its head already reads. The new read fades in as the old one fades out (the rig has no stretcher, so the
    // stretched print starts resampled, at full level at once).
    for (const double bpm : {125.0, 120.0})
    {
        INFO("chased at " << bpm << " BPM");
        Print p;
        p.source().startPrint(0, kPrint, 256, 0, false, 120.0f, bpm, false); // 4 blocks in, where the head is
        for (int b = 0; b < 4; ++b)
        {
            p.source().voice().setTempo(bpm, p.source().playbackTempo(0.0f));
            const auto out = p.block();
            for (std::size_t i = 0; i < out.size(); ++i)
            {
                CAPTURE(b, i);
                CHECK(out[i] == Catch::Approx(0.5f).margin(0.01));
            }
        }
    }
}

TEST_CASE("frozen print: a stock zero velocity lock's fade passes a playing print by: the print holds the step",
          "[engine][frozen]")
{
    Print p;
    engine::mod::AmpEnvParams env;
    env.stockTiming = true;
    p.rig->env(kTrack, env);
    std::array<float, model::kLockSlotCount> values {};
    engine::notes::LockSet locks;
    locks.values = values.data();
    locks.set(static_cast<int>(model::LockSlot::Velocity));
    p.source().fadeBeforeZeroLock(52, &locks);
    for (int i = 0; i < 2; ++i)
    {
        const auto b = p.block();
        CHECK(std::all_of(b.begin(), b.end(), [](float x) { return x == Catch::Approx(0.5f).margin(1e-6); }));
    }
}

TEST_CASE("frozen print: under stock timing a pad starts at once, so the print's downbeat just after it takes over",
          "[engine][frozen]")
{
    const auto after = [](bool stock)
    {
        Print p; // the pad plays the track's silent region
        engine::mod::AmpEnvParams env;
        env.stockTiming = stock;
        p.rig->env(kTrack, env);
        p.source().stop();
        p.rig->blocks(20);
        p.source().push(Rig::event(kTrack, engine::notes::NoteKind::On, 0, engine::notes::NoteSource::Pad));
        p.source().startPrint(0, kPrint, 0, 20, false, 120.0f, 120.0, false); // within the stock onset's 1 ms
        p.rig->blocks(4);
        return p.rig->history[kTrack].back();
    };
    CHECK(after(false) == Catch::Approx(0.5f).margin(1e-4));
    CHECK(after(true) == Catch::Approx(0.5f).margin(1e-4));
}

TEST_CASE("frozen print: a STOP STEPS mute or a choke fades the print out; the next note opens it again at once",
          "[engine][frozen]")
{
    // The print is a ramp: its level says where its head is. Each take plays it for ten blocks; the gate closes at
    // block 4, frame 10, and the next note comes at block `openBlock`, frame `openFrame`. The reference take has no
    // gate: its head is where the gated take's must be.
    using engine::notes::NoteKind;
    using engine::notes::NoteSource;
    const auto take = [](auto&& close, int openBlock, int openFrame, NoteSource openSource)
    {
        std::unique_ptr<Rig> rig = notetest::makeRig();
        auto levels = voicetest::ramp(2 * kPrint, 0.25f, 1e-5f);
        std::fill(levels.begin() + kPrint, levels.end(), 0.0f);
        notetest::TestBuffer buffer(levels);
        auto& s = rig->src(kTrack);
        s.setSample(buffer.get());
        engine::voice::PlaybackParams params;
        params.printed = true;
        params.region.start = params.region.loopStart = kPrint; // a pad plays the selected region: silence
        params.region.length = kPrint;
        s.setPlayback(params);
        for (int b = 0; b < 10; ++b)
        {
            if (b == 0)
                s.startPrint(0, kPrint, 0, 0, false, 120.0f, 120.0, false);
            if (b == 4)
                close(s);
            if (b == openBlock)
                s.push(Rig::event(kTrack, NoteKind::On, openFrame, openSource));
            s.voice().setTempo(120.0, s.playbackTempo(0.0f)); // as the engine does each block, after the starts
            rig->block();
        }
        return rig->history[kTrack];
    };
    const auto none = [](engine::sources::SampleInstrument&) {};
    const auto check = [&](auto&& close, int openBlock, int openFrame, NoteSource openSource)
    {
        const auto ref = take(none, openBlock, openFrame, openSource);
        const auto out = take(close, openBlock, openFrame, openSource);
        REQUIRE(out.size() == ref.size());
        const int fade = notetest::makeRig()->src(kTrack).voice().fadeFrames();
        REQUIRE(fade > kBlockFrames); // the fade runs into the next block
        const int closed = 4 * kBlockFrames + 10, opened = openBlock * kBlockFrames + openFrame;
        REQUIRE(opened > closed + fade);
        REQUIRE(ref[static_cast<std::size_t>(closed)] > 0.25f);
        for (int i = 0; i < static_cast<int>(out.size()); ++i)
        {
            CAPTURE(i);
            const auto k = static_cast<std::size_t>(i);
            float g = 1.0f; // open before the gate closes and from the note on
            if (i >= closed && i < opened)
                g = std::max(0.0f, 1.0f - static_cast<float>(i - closed + 1) / static_cast<float>(fade));
            if (g == 0.0f)
                CHECK(out[k] == 0.0f);
            else
                CHECK(out[k] == Catch::Approx(ref[k] * g).margin(1e-6));
        }
    };
    SECTION("a STOP STEPS mute (a suppressed step)")
    {
        check(
            [](auto& s)
            {
                auto e = Rig::event(kTrack, NoteKind::On, 10);
                e.stepSuppressed = true;
                s.push(e);
            },
            9, 30, NoteSource::Sequencer);
    }
    SECTION("a sequenced choke")
    {
        check([](auto& s) { s.push(Rig::event(kTrack, NoteKind::Choke, 10)); }, 9, 30, NoteSource::Sequencer);
    }
    SECTION("a pad's choke")
    {
        check([](auto& s) { s.push(Rig::event(kTrack, NoteKind::Choke, 10, NoteSource::Pad)); }, 9, 30,
              NoteSource::Sequencer);
    }
    SECTION("a ratchet repeat opens it too")
    {
        check([](auto& s) { s.push(Rig::event(kTrack, NoteKind::Choke, 10)); }, 6, 40, NoteSource::Retrigger);
    }
}

TEST_CASE("frozen transport prints bypass sample sound modes at recorded and changed tempos",
          "[frozen][stock-playback][mode2000]")
{
    const voicetest::TestBuffer buf(voicetest::sine(4096, 5312));
    const auto play = [&](bool stock, bool mpc, double tempo)
    {
        auto r = notetest::makeRig();
        r->sources.setMode2000(mpc);
        r->sources.setStockPlayback(stock);
        auto& s = r->src(0);
        s.setSample(buf.get());
        engine::voice::PlaybackParams p;
        p.printed = true;
        s.setPlayback(p);
        s.voice().setTempo(tempo, 120.0f);
        s.startPrint(0, 4096, 0, 0, false, 120.0f, tempo, false);
        r->blocks(8);
        return r->history[0];
    };
    for (double tempo : {120.0, 100.0})
    {
        CAPTURE(tempo);
        const auto drift = play(false, false, tempo);
        REQUIRE(std::any_of(drift.begin(), drift.end(), [](float s) { return std::abs(s) > 0.1f; }));
        CHECK(play(true, false, tempo) == drift);
        CHECK(play(false, true, tempo) == drift);
    }
}
