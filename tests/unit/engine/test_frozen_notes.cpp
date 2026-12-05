// A frozen track's note recordings (engine/sources/FrozenNotes), driven directly. A soft STOP releases each note as
// the live instrument does: a note whose recording ends at its Off (no tail) ends; one with a tail plays it.
#include "engine/sources/FrozenNotes.h"

#include "dsp/SampleBuffer.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <vector>

namespace
{
using engine::kBlockFrames;

constexpr int kNote = 4000;   // frames recorded
constexpr int kPhrase = 8000; // the pattern, in the print's frames

// One note recorded at a constant level, `tail` frames of it after its Off.
struct Take
{
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> buffer;
    std::vector<model::FrozenHit> hits;
    explicit Take(int tail) : buffer(dsp::allocateSampleBuffer(kNote, 2, 44100.0))
    {
        REQUIRE(buffer);
        for (int c = 0; c < 2; ++c)
            std::fill_n(dsp::writableChannel(buffer.get(), c), kNote, 0.5f);
        model::FrozenHit hit;
        hit.length = kNote;
        hit.release = kNote - tail;
        hits.push_back(hit);
    }
};

// Plays the take's note from the top for `blocks` blocks, then a soft STOP: the peak level of each block after it.
std::vector<float> afterStop(const Take& take, int blocks)
{
    engine::sources::FrozenNotes notes;
    std::array<float, kBlockFrames> l{}, r{};
    for (int b = 0; b < blocks; ++b)
    {
        notes.begin(take.hits, {}, take.buffer.get(), 0, kPhrase, static_cast<double>(b * kBlockFrames), 1.0, b == 0,
                    false);
        if (b == 0)
        {
            engine::notes::NoteEvent on;
            on.kind = engine::notes::NoteKind::On;
            on.source = engine::notes::NoteSource::Sequencer;
            on.noteId = 7;
            notes.event(on);
        }
        l.fill(0.5f); // the print: the same note
        r.fill(0.5f);
        notes.finish(l.data(), r.data());
    }
    REQUIRE(notes.release());
    std::vector<float> peaks;
    for (int b = 0; b < 8; ++b)
    {
        l.fill(0.0f); // the print stops at once
        r.fill(0.0f);
        notes.finish(l.data(), r.data());
        float m = 0.0f;
        for (const float v : l)
            m = std::max(m, std::abs(v));
        peaks.push_back(m);
    }
    return peaks;
}
} // namespace

TEST_CASE("frozen notes: a soft STOP ends a note recorded without a tail and plays a recorded one", "[engine][freeze]")
{
    // STOP 640 frames into the 4000-frame note.
    const auto bare = afterStop(Take(0), 10);
    CHECK(bare[0] > 0.0f);  // it fades over the cut fade (128 frames) ...
    CHECK(bare[2] == 0.0f); // ... and is over
    CHECK(bare.back() == 0.0f);
    const auto tailed = afterStop(Take(2000), 10);
    CHECK(tailed.back() == Catch::Approx(0.5f)); // its recorded release plays on
}

namespace
{
using engine::notes::NoteKind;
using engine::sources::FrozenNotes;
using Buffer = std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter>;

// A recording whose frame i reads level(i) on both channels.
template <class Level> Buffer recording(int frames, Level level)
{
    Buffer b(dsp::allocateSampleBuffer(frames, 2, 44100.0));
    REQUIRE(b);
    for (int c = 0; c < 2; ++c)
    {
        auto* d = dsp::writableChannel(b.get(), c);
        for (int i = 0; i < frames; ++i)
            d[i] = level(i);
    }
    return b;
}

model::FrozenHit hitOf(int offset, int start, int length, int release, int loop = 0)
{
    model::FrozenHit h;
    h.offset = offset;
    h.start = start;
    h.length = length;
    h.release = release;
    h.loop = loop;
    return h;
}

engine::notes::NoteEvent note(NoteKind kind, int frame, std::int32_t id = engine::notes::kNoNote)
{
    engine::notes::NoteEvent e;
    e.kind = kind;
    e.source = engine::notes::NoteSource::Sequencer;
    e.frame = static_cast<std::uint8_t>(frame);
    e.noteId = id;
    return e;
}

// A STOP STEPS mute of the step at `frame`: the mix stops holding what live would, so the recordings are heard.
engine::notes::NoteEvent mutedStep(int frame)
{
    auto e = note(NoteKind::On, frame);
    e.stepSuppressed = true;
    return e;
}

// One block's output (left) with the mix at `mix` under the recordings, appended to `out`.
void finish(FrozenNotes& notes, float mix, std::vector<float>& out)
{
    std::array<float, kBlockFrames> l{}, r{};
    l.fill(mix);
    r.fill(mix);
    notes.finish(l.data(), r.data());
    out.insert(out.end(), l.begin(), l.end());
}

double steepest(const std::vector<float>& x, std::size_t from)
{
    double m = 0;
    for (std::size_t i = from + 1; i < x.size(); ++i)
        m = std::max(m, std::abs(static_cast<double>(x[i]) - static_cast<double>(x[i - 1])));
    return m;
}
} // namespace

TEST_CASE("frozen notes: an Off inside a sustain loop's crossfade releases after it, without a step",
          "[engine][freeze]")
{
    // A ramp, so any jump of the read position shows; down to 0 at its end, so the note ends without a step too.
    const auto take = recording(4000, [](int i) { return i < 3500 ? i / 4000.0f : (4000 - i) * 7 / 4000.0f; });
    const std::vector<model::FrozenHit> hits{hitOf(0, 0, 4000, 3000, 1000)};
    FrozenNotes notes;
    std::vector<float> out;
    for (int b = 0; b < 70; ++b)
    {
        // Half the recorded tempo: the gate is held past its recorded Off, so the note loops its sustain.
        notes.begin(hits, {}, take.get(), 0, 8000, b * kBlockFrames * 0.5, 0.5, b == 0, false);
        if (b == 0)
        {
            notes.event(note(NoteKind::On, 0, 7));
            notes.event(mutedStep(1)); // the recordings are heard
        }
        if (b == 45)
            notes.event(note(NoteKind::Off, 56, 7)); // frame 2936: halfway through the crossfade at 2872–3000
        finish(notes, 0.0f, out);
    }
    CHECK(out[2950] < out[2870] - 0.1f);                    // the loop jumped back (2872 → 1872)
    CHECK(out[3600] == Catch::Approx(0.7f).margin(0.002f)); // then on to the release: position 3600 at frame 3600
    CHECK(steepest(out, 2) < 0.005);                        // and never a step (a dropped crossfade steps 0.13)
    CHECK(out.back() == 0.0f);
}

TEST_CASE("frozen notes: recordings heard in place of the mix fade out when the track stops playing the print",
          "[engine][freeze]")
{
    const auto take = recording(4000, [](int) { return 0.5f; });
    const std::vector<model::FrozenHit> hits{hitOf(0, 0, 4000, 4000)};
    FrozenNotes notes;
    std::vector<float> out;
    SECTION("heard: they fade out over the cut fade, from the frame it happens")
    {
        for (int b = 0; b < 4; ++b)
        {
            notes.begin(hits, {}, take.get(), 0, 8000, b * 64.0, 1.0, b == 0, false);
            if (b == 0)
            {
                notes.event(note(NoteKind::On, 0, 7));
                notes.event(mutedStep(1));
            }
            if (b == 3)
                CHECK(notes.fadeOut(20)); // a live pad's one-shot at frame 20: the caller stops the mix at once
            finish(notes, 0.0f, out);     // the mix is silent
        }
        for (int b = 0; b < 3; ++b)
        {
            CHECK(notes.ringing() == (b < 2)); // the fade (129 frames from frame 20) runs into two more blocks
            finish(notes, 0.0f, out);
        }
        const std::size_t at = 3 * 64 + 20;
        CHECK(out[at - 1] == 0.5f); // before it, the recording
        CHECK(out[at] == 0.5f);     // from it, a fade
        CHECK(out[at + 64] == Catch::Approx(0.25f));
        CHECK(out[at + 128] == 0.0f);
        CHECK(steepest(out, 2) <= 0.5 / 128 + 1e-6);
    }
    SECTION("heard with nothing sounding (tails the mix holds from the top): the frames before it are theirs")
    {
        const std::vector<model::FrozenHit> late{hitOf(7000, 0, 4000, 4000)}; // its tail runs 3000 frames past the end
        notes.begin(late, {}, take.get(), 0, 8000, 0.0, 1.0, true, false);
        finish(notes, 0.3f, out);
        notes.begin(late, {}, take.get(), 0, 8000, 64.0, 1.0, false, false);
        CHECK(notes.fadeOut(20)); // the caller stops the mix at once
        CHECK(notes.ringing());   // and still has finish() put the recordings before frame 20
        finish(notes, 0.3f, out);
        CHECK(std::all_of(out.begin(), out.begin() + 64 + 20, [](float v) { return v == 0.0f; }));
        CHECK(out[64 + 20] == 0.3f); // from it, what the caller plays
        CHECK_FALSE(notes.ringing());
    }
    SECTION("heard from a recorded choke that did not come earlier in the block: they fade out too")
    {
        const std::vector<int> chokes{3 * 64 + 10};
        for (int b = 0; b < 4; ++b)
        {
            notes.begin(hits, chokes, take.get(), 0, 8000, b * 64.0, 1.0, b == 0, false);
            if (b == 0)
                notes.event(note(NoteKind::On, 0, 7));
            if (b == 3)
                CHECK(notes.fadeOut(20));
            finish(notes, 0.0f, out); // the mix chokes the note at frame 10 of block 3
        }
        finish(notes, 0.0f, out);
        finish(notes, 0.0f, out);
        const std::size_t at = 3 * 64 + 20;
        CHECK(out[3 * 64 + 9] == 0.0f);  // the mix
        CHECK(out[3 * 64 + 10] == 0.5f); // the note live still plays, from its recording
        CHECK(out[at] == 0.5f);          // from the pad, a fade
        CHECK(out[at + 64] == Catch::Approx(0.25f));
        CHECK(out[at + 128] == 0.0f);
    }
    SECTION("not heard (the mix holds the same notes): nothing changes and the caller fades the mix")
    {
        for (int b = 0; b < 4; ++b)
        {
            notes.begin(hits, {}, take.get(), 0, 8000, b * 64.0, 1.0, b == 0, false);
            if (b == 0)
                notes.event(note(NoteKind::On, 0, 7));
            if (b == 3)
                CHECK_FALSE(notes.fadeOut(20));
            finish(notes, 0.3f, out);
        }
        CHECK_FALSE(notes.ringing());
        CHECK(std::all_of(out.begin(), out.end(), [](float v) { return v == 0.3f; }));
    }
}

TEST_CASE("frozen notes: blocks without a finish still age the mix's held notes", "[engine][freeze]")
{
    // A note whose recording reaches 3000 frames past the loop's end: from the top the mix holds its tail, which the
    // live instrument does not, so the (silent) recordings are heard until it is over.
    const auto take = recording(4000, [](int) { return 0.5f; });
    const std::vector<model::FrozenHit> hits{hitOf(7000, 0, 4000, 4000)};
    FrozenNotes notes;
    std::vector<float> out;
    for (int b = 0; b < 60; ++b) // 3840 frames in which the track's print and recordings are silent (no finish)
    {
        notes.begin(hits, {}, take.get(), 0, 8000, b * 64.0, 1.0, b == 0, false);
        notes.idle();
    }
    for (int b = 60; b < 63; ++b)
    {
        notes.begin(hits, {}, take.get(), 0, 8000, b * 64.0, 1.0, false, false);
        finish(notes, 0.3f, out);
    }
    CHECK(std::all_of(out.begin(), out.end(), [](float v) { return v == 0.3f; })); // the mix: its tail is over
}

TEST_CASE("frozen notes: a print with nothing to play releases the held notes", "[engine][freeze]")
{
    // Gate at 0.5, the recorded release after frame 1000 at 0.2.
    const auto take = recording(4000, [](int i) { return i < 1000 ? 0.5f : 0.2f; });
    const std::vector<model::FrozenHit> hits{hitOf(0, 0, 4000, 1000, 500)};
    FrozenNotes notes;
    std::vector<float> out;
    for (int b = 0; b < 70; ++b)
    {
        if (b < 5)
            notes.begin(hits, {}, take.get(), 0, 8000, b * 32.0, 0.5, b == 0, false);
        else // switched to a pattern whose print is empty (legacy data): no Off will reach the held note
            notes.begin({}, {}, take.get(), 9000, 0, 0.0, 0.0, false, false);
        if (b == 0)
            notes.event(note(NoteKind::On, 0, 7));
        finish(notes, 0.0f, out);
    }
    CHECK(out[319] == 0.0f);                           // the mix held it until then
    CHECK(out[640] == Catch::Approx(0.2f));            // from frame 320 its release plays from the recording
    CHECK(out[320 + 3000 - 1] == Catch::Approx(0.2f)); // to its end
    CHECK(out[320 + 3000] == 0.0f);
    CHECK_FALSE(notes.ringing());
}

TEST_CASE("frozen notes: a recorded choke matches the live one a frame across the block edge", "[engine][freeze]")
{
    // No note sounds; the mix plays at 0.3. A choke the recording lacks, or one it has that does not come, hands the
    // track to the (here silent) recordings. The phrase position runs 0.4 frames ahead of the block grid.
    const auto take = recording(4000, [](int) { return 0.5f; });
    const std::vector<model::FrozenHit> hits{hitOf(100, 0, 4000, 4000)};
    int recorded = 0, live = -1; // live: the absolute frame of the live choke, -1 = none
    SECTION("recorded at block frame 63.6 (rounds to the next block), live at frame 63")
    {
        recorded = 3 * 64 + 64;
        live = 3 * 64 + 63;
    }
    SECTION("recorded at block frame 62.6 (rounds to 63), live at the next block's frame 0")
    {
        recorded = 3 * 64 + 63;
        live = 4 * 64;
    }
    SECTION("recorded at block frame 62.6, no live choke: the recordings take over from frame 63")
    {
        recorded = 3 * 64 + 63;
    }
    const std::vector<int> chokes{recorded};
    FrozenNotes notes;
    std::vector<float> out;
    for (int b = 0; b < 8; ++b)
    {
        notes.begin(hits, chokes, take.get(), 0, 8000, b * 64.0 + 0.4, 1.0, b == 0, false);
        if (live >= 0 && live / 64 == b)
            notes.event(note(NoteKind::Choke, live % 64));
        finish(notes, 0.3f, out);
    }
    CAPTURE(recorded, live);
    // Frame 63 of block 3, where a choke recorded there does not come: live still sounds its notes, so the recordings
    // replace the mix's frame; a choke at the next frame 0 is that one, and the mix plays on. With none there, the
    // recordings play that block too, and as nothing sounds that the mix lacks, it comes back at the next block over
    // the cut fade (128 frames).
    const bool late = recorded == 3 * 64 + 63;
    for (std::size_t i = 0; i < out.size(); ++i)
    {
        CAPTURE(i);
        float expected = late && i == 255 ? 0.0f : 0.3f;
        if (late && live < 0 && i > 255)
            expected = i < 320 ? 0.0f : 0.3f * std::min(1.0f, static_cast<float>(i - 320) / 128.0f);
        CHECK(out[i] == Catch::Approx(expected).margin(1e-6));
    }
}

TEST_CASE("frozen notes: a recorded choke at a block's last frame that comes a frame late, or not, leaves no gap",
          "[engine][freeze]")
{
    // A note (0.5) sounds from frame 100; the mix chokes it at once at its recorded choke, frame 255 (62.6 + 0.4).
    const auto take = recording(4000, [](int) { return 0.5f; });
    const std::vector<model::FrozenHit> hits{hitOf(100, 0, 4000, 4000)};
    const std::vector<int> chokes{3 * 64 + 63};
    const bool comes = GENERATE(true, false); // the live choke at the next block's frame 0, or none (a muted peer)
    FrozenNotes notes;
    std::vector<float> out;
    for (int b = 0; b < 8; ++b)
    {
        notes.begin(hits, chokes, take.get(), 0, 8000, b * 64.0 + 0.4, 1.0, b == 0, false);
        if (b == 1)
            notes.event(note(NoteKind::On, 36));
        if (comes && b == 4)
            notes.event(note(NoteKind::Choke, 0));
        std::array<float, kBlockFrames> l{}, r{};
        for (int i = 0; i < kBlockFrames; ++i)
            l[i] = r[i] = b * 64 + i >= 100 && b * 64 + i < 255 ? 0.5f : 0.0f;
        notes.finish(l.data(), r.data());
        out.insert(out.end(), l.begin(), l.end());
    }
    CAPTURE(comes);
    CHECK(out[254] == 0.5f);
    CHECK(out[255] == 0.5f); // live has not choked it yet
    if (comes)
        CHECK(std::all_of(out.begin() + 256, out.end(), [](float v) { return v == 0.0f; })); // the mix, as recorded
    else
        CHECK(std::all_of(out.begin() + 256, out.end(), [](float v) { return v == 0.5f; })); // on, from its recording
}

TEST_CASE("frozen notes: a note struck just before a pattern switch plays from its recording", "[engine][freeze]")
{
    // The outgoing pattern's note (0.5) at its position 3018; the new pattern's (0.25) at its position 100. The switch
    // lands at frame 20 of block 3, a RESTART to another print: the new mix does not hold the outgoing note.
    const auto take = recording(8000, [](int i) { return i < 4000 ? 0.5f : 0.25f; });
    const std::vector<model::FrozenHit> before{hitOf(3018, 0, 4000, 4000)}, after{hitOf(100, 4000, 4000, 4000)};
    FrozenNotes notes;
    std::vector<float> out;
    for (int b = 0; b < 8; ++b)
    {
        if (b < 3)
            notes.begin(before, {}, take.get(), 0, 8000, 2816 + b * 64.0, 1.0, b == 0, false);
        else if (b == 3)
            notes.begin(after, {}, take.get(), 9000, 8000, -20.0, 1.0, false, false,
                        {before, {}, 8000, 3008.0, 1.0, 20});
        else
            notes.begin(after, {}, take.get(), 9000, 8000, -20.0 + (b - 3) * 64.0, 1.0, false, false);
        if (b == 3)
            notes.event(note(NoteKind::On, 10, 9)); // the outgoing pattern's step, 10 frames before the switch
        if (b == 4)
            notes.event(note(NoteKind::On, 56, 11)); // the new pattern's, at its position 100
        finish(notes, 0.3f, out);
    }
    CHECK(out[3 * 64 + 9] == 0.3f);                  // the mix until then
    CHECK(out[3 * 64 + 10] == 0.5f);                 // the outgoing note, from its recording
    CHECK(out[4 * 64 + 55] == 0.5f);                 // on past the switch, which the new mix does not hold
    CHECK(out[4 * 64 + 60] == Catch::Approx(0.75f)); // and the new pattern's note with it
}

TEST_CASE("frozen notes: a step's repeats after a pattern switch play as its note until the track's next step",
          "[engine][freeze]")
{
    // As above; the outgoing step (0.5, 1000 frames) repeats at frame 30 of block 3 (after the switch at 20) and at
    // frame 0 of block 4. The new pattern's step at its position 100 (block 4, frame 56; 0.25) ends them: its own
    // repeat at block 5's frame 10 has no recording here, so it adds nothing.
    const auto take = recording(8000, [](int i) { return i < 4000 ? 0.5f : 0.25f; });
    const std::vector<model::FrozenHit> before{hitOf(3018, 0, 1000, 1000)}, after{hitOf(100, 4000, 4000, 4000)};
    const auto repeat = [](int frame)
    {
        auto e = note(NoteKind::On, frame);
        e.source = engine::notes::NoteSource::Retrigger;
        return e;
    };
    FrozenNotes notes;
    std::vector<float> out;
    for (int b = 0; b < 8; ++b)
    {
        if (b < 3)
            notes.begin(before, {}, take.get(), 0, 8000, 2816 + b * 64.0, 1.0, b == 0, false);
        else if (b == 3)
            notes.begin(after, {}, take.get(), 9000, 8000, -20.0, 1.0, false, false,
                        {before, {}, 8000, 3008.0, 1.0, 20});
        else
            notes.begin(after, {}, take.get(), 9000, 8000, -20.0 + (b - 3) * 64.0, 1.0, false, false);
        if (b == 3)
        {
            notes.event(note(NoteKind::On, 10)); // the outgoing step
            notes.event(repeat(30));
        }
        if (b == 4)
        {
            notes.event(repeat(0));
            notes.event(note(NoteKind::On, 56)); // the new pattern's step
        }
        if (b == 5)
            notes.event(repeat(10));
        finish(notes, 0.3f, out);
    }
    CHECK(out[3 * 64 + 29] == 0.5f);                 // the step
    CHECK(out[3 * 64 + 30] == 1.0f);                 // and its repeat
    CHECK(out[4 * 64] == 1.5f);                      // and the next one
    CHECK(out[4 * 64 + 56] == Catch::Approx(1.75f)); // with the new step
    CHECK(out[5 * 64 + 10] == Catch::Approx(1.75f)); // a repeat of the new step: no recording here
}

TEST_CASE("frozen notes: repeats after a pattern switch of a step without a recording add nothing", "[engine][freeze]")
{
    // A recorded step (block 1, frame 5), then maybe a step the print has no recording for (block 2, frame 20); a
    // pattern switch at block 3's frame 20; repeats at block 3's frame 30 and block 4's frame 0. They repeat the
    // last step: the recorded one plays again, the other adds nothing.
    const auto take = recording(8000, [](int i) { return i < 4000 ? 0.5f : 0.25f; });
    const std::vector<model::FrozenHit> before{hitOf(2885, 0, 1000, 1000)}, after{hitOf(100, 4000, 4000, 4000)};
    const auto run = [&](bool unrecorded, bool repeats)
    {
        const auto repeat = [](int frame)
        {
            auto e = note(NoteKind::On, frame);
            e.source = engine::notes::NoteSource::Retrigger;
            return e;
        };
        FrozenNotes notes;
        std::vector<float> out;
        for (int b = 0; b < 6; ++b)
        {
            if (b < 3)
                notes.begin(before, {}, take.get(), 0, 8000, 2816 + b * 64.0, 1.0, b == 0, false);
            else if (b == 3)
                notes.begin(after, {}, take.get(), 9000, 8000, -20.0, 1.0, false, false,
                            {before, {}, 8000, 3008.0, 1.0, 20});
            else
                notes.begin(after, {}, take.get(), 9000, 8000, -20.0 + (b - 3) * 64.0, 1.0, false, false);
            if (b == 1)
                notes.event(note(NoteKind::On, 5)); // the recorded step
            if (b == 2 && unrecorded)
                notes.event(note(NoteKind::On, 20)); // a step without a recording
            if (b == 3 && repeats)
                notes.event(repeat(30));
            if (b == 4 && repeats)
                notes.event(repeat(0));
            finish(notes, 0.3f, out);
        }
        return out;
    };
    const auto differs = [](const std::vector<float>& a, const std::vector<float>& b)
    {
        for (std::size_t i = 0; i < a.size(); ++i)
            if (a[i] != b[i])
                return static_cast<int>(i);
        return -1;
    };
    CHECK(differs(run(false, true), run(false, false)) == 3 * 64 + 30); // the recorded step's repeat plays
    CHECK(differs(run(true, true), run(true, false)) == -1);            // the other's adds nothing
}

TEST_CASE("frozen notes: only a print the track was frozen into while playing rebuilds the notes its mix holds",
          "[engine][freeze]")
{
    // At the pass's start the mix holds the last pass's note, struck 2000 frames before and ringing 2000 more.
    const auto take = recording(4000, [](int) { return 0.25f; });
    const std::vector<model::FrozenHit> hits {hitOf(6000, 0, 4000, 4000)};
    const auto first = [&](FrozenNotes& notes)
    {
        notes.begin(hits, {}, take.get(), 0, kPhrase, 0.0, 1.0, false, false);
        std::vector<float> out;
        finish(notes, 0.5f, out);
        return out[0];
    };
    FrozenNotes notes;
    notes.land(true);
    notes.reset();                              // (a sample the track's scene gets meanwhile)
    CHECK(first(notes) == Catch::Approx(0.5f)); // the mix: it holds the note the live instrument was sounding
    CHECK_FALSE(notes.landing());
    notes.reset();
    CHECK(first(notes) == 0.0f); // a switch to its scene: the instrument there held nothing, nor do the recordings
}
