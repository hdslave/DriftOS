// Slice playback through the note router and the sample sources (ported from v1 test_slice_playback) (SLC-003/004/005, PLY-042): SLICE pad
// mode pads play the selected track's slices (a slice-number lock, the pad adapter), sample-accurately and bit for bit
// at pitch 0 with a neutral envelope; N = 64 pages with the window; moved points move the region; sequencer steps
// with a slice lock and repeat hits play slices; pads without a slice are silent; a retrigger inside a slice hands the
// old slice to the 2 ms tail.
#include "NoteRig.h"

#include "engine/voice/SlicePadLocks.h"
#include "model/PlaybackGrid.h"
#include "model/SliceTable.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <algorithm>
#include <cmath>

using namespace notetest;

namespace
{
constexpr int kSliceFrames = 640; // 10 blocks: every slice ends at a block end
constexpr int kFrames = 16 * kSliceFrames; // lint-ok: the default 16-slice grid

std::vector<float> noise(int frames, std::uint32_t seed = 12345)
{
    std::vector<float> v(static_cast<std::size_t>(frames));
    for (auto& x : v)
    {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        x = static_cast<float>(seed >> 8) / 16777216.0f - 0.5f;
    }
    return v;
}

// The slice table of a grid of `count` equal slices (the edit layer's SlicePoints for a new sample), with slice
// `moved.first` starting at frame `moved.second` when given; `window` = AREA.
struct Grid
{
    int count = 16, window = 0;
    int movedSlice = -1;
    std::int64_t movedFrame = 0;
};
model::slice::SliceTable buildTable(const Grid& g, std::int64_t frames)
{
    model::slice::SliceTable t {};
    t.slices = g.count;
    t.firstPadSlice = g.window * base::kPads;
    t.frames = frames;
    for (int i = 0; i < g.count; ++i)
        t.points[static_cast<std::size_t>(i)] = model::playback::gridFrame(i + 1, g.count, frames);
    if (g.movedSlice >= 0)
        t.points[static_cast<std::size_t>(g.movedSlice)] = g.movedFrame;
    t.points[static_cast<std::size_t>(g.count)] = frames;
    return t;
}

struct SliceRig
{
    std::unique_ptr<Rig> r = makeRig();
    engine::voice::SlicePadLocks pads;
    model::slice::SliceTable table {};

    explicit SliceRig(int track = 3)
    {
        r->router.setSlicePads(&pads);
        // The envelope out of the way: attack 0, hold INFINITY, level 127 = unity, velocity off — unity from the first
        // frame. (BYPASS itself is not neutral: ENV-009 ramps it in over 2 ms at every start.)
        engine::mod::AmpEnvParams env;
        env.velocity = 127;
        env.velocitySensitive = false;
        r->env(track, env);
        r->router.setSelected(track);
        r->router.setPadMode(PadMode::Slice);
    }
    void install(int track, const Grid& g, std::int64_t frames)
    {
        table = buildTable(g, frames);
        r->src(track).setSliceMap(&table);
        pads.setMap(track, &table);
    }
    void hitPad(int pad) { REQUIRE(r->router.pushLive(live(pad, 127, 60, pad))); }
};
} // namespace

TEST_CASE("slice.playback: 16 pads in SLICE mode play the sample's equal sixteenths bit for bit", "[slice]")
{
    const auto audio = noise(kFrames);
    TestBuffer buf(audio);
    SliceRig s;
    s.r->src(3).setSample(buf.get());
    s.install(3, Grid {}, kFrames); // a new sample: 16 equal slices
    // Pads in reverse order, each hit when the previous slice has just ended.
    for (int n = 0; n < 16; ++n)
    {
        s.hitPad(15 - n);
        s.r->blocks(kSliceFrames / kBlockFrames);
    }
    s.r->blocks(2);
    const auto& out = s.r->history[3];
    REQUIRE(out.size() >= static_cast<std::size_t>(kFrames));
    int mismatches = 0;
    for (int n = 0; n < 16; ++n)
        for (int i = 0; i < kSliceFrames; ++i)
            if (out[static_cast<std::size_t>(n * kSliceFrames + i)] != audio[static_cast<std::size_t>((15 - n) * kSliceFrames + i)])
                ++mismatches;
    CHECK(mismatches == 0);
    for (std::size_t i = kFrames; i < out.size(); ++i)
        REQUIRE(out[i] == 0.0f); // slice 1 played last: nothing after its end
    for (int t = 0; t < kTracks; ++t)
        if (t != 3)
            CHECK(s.r->src(t).voice().active() == false); // only the selected track
}

TEST_CASE("slice.playback: a step on a slice the grid does not have leaves a full block of notes alone", "[slice]")
{
    // Eight notes fill what a block can start; the ninth's slice does not exist.
    constexpr int track = 3;
    const TestBuffer buf(noise(kFrames));
    std::array<float, model::kLockSlotCount> values {};
    values[static_cast<std::size_t>(model::LockSlot::Slice)] = 63.0f;
    const engine::notes::LockSet missing {std::uint64_t {1} << static_cast<int>(model::LockSlot::Slice), values.data(),
                                          nullptr};
    const auto play = [&](bool ninth) {
        SliceRig s(track);
        s.r->src(track).setSample(buf.get());
        s.install(track, Grid {}, kFrames);
        for (int i = 0; i < engine::sources::SampleInstrument::kMaxStarts; ++i)
            REQUIRE(s.r->router.push(Rig::event(track, NoteKind::On, 6 * i)));
        if (ninth)
        {
            auto e = Rig::event(track, NoteKind::On, 60);
            e.locks = &missing;
            REQUIRE(s.r->router.push(e));
        }
        s.r->blocks(4);
        return s.r->history[track];
    };
    const auto eight = play(false);
    CHECK(play(true) == eight);
    CHECK(*std::max_element(eight.begin() + 64, eight.end()) > 0.0f);
}

TEST_CASE("slice.playback: a note without frame locks follows the knobs, whatever the note before it locked", "[slice]")
{
    constexpr int track = 3;
    const TestBuffer buf(noise(kFrames));
    std::array<float, model::kLockSlotCount> values {};
    values[static_cast<std::size_t>(model::LockSlot::Length)] = static_cast<float>(kFrames / 2);
    const engine::notes::LockSet locked {std::uint64_t {1} << static_cast<int>(model::LockSlot::Length), values.data(),
                                         nullptr};
    const auto play = [&](bool lockFirst) {
        SliceRig s(track);
        s.r->src(track).setSample(buf.get());
        auto first = Rig::event(track, NoteKind::On, 0);
        first.locks = lockFirst ? &locked : nullptr;
        REQUIRE(s.r->router.push(first));
        s.r->blocks(4);
        REQUIRE(s.r->router.push(Rig::event(track, NoteKind::On, 0)));
        s.r->blocks(4); // the first note has faded out
        engine::voice::PlaybackParams shorter;
        shorter.region.length = 6 * kBlockFrames;
        s.r->src(track).setPlayback(shorter);
        s.r->blocks(6);
        const auto& out = s.r->history[track];
        return std::vector<float>(out.begin() + 7 * kBlockFrames, out.end());
    };
    const auto plain = play(false);
    CHECK(plain[kBlockFrames - 1] != 0.0f);
    CHECK(std::all_of(plain.begin() + 4 * kBlockFrames, plain.end(), [](float x) { return x == 0.0f; }));
    CHECK(play(true) == plain);
}

TEST_CASE("slice.playback: LFO START and LENGTH stay inside the triggered slice", "[slice][sample-region-lfo]")
{
    constexpr int track = 3;
    constexpr int slice = 5;
    const auto audio = noise(kFrames);
    TestBuffer buf(audio);
    SliceRig s(track);
    auto& source = s.r->src(track);
    source.setSample(buf.get());
    s.install(track, Grid {}, kFrames);

    const bool grow = GENERATE(false, true);
    source.setRegionModulation(true, {.offset01 = 0.5f});
    source.setRegionModulation(false, {.offset01 = grow ? 1.0f : -0.75f});
    s.hitPad(slice);
    s.r->blocks(kSliceFrames / kBlockFrames);
    const auto& out = s.r->history[track];
    const int start = slice * kSliceFrames + kSliceFrames / 2;
    const int audibleFrames = grow ? kSliceFrames / 2 : kSliceFrames / 4;
    CHECK(std::equal(out.begin(), out.begin() + audibleFrames, audio.begin() + start));
    CHECK(std::all_of(out.begin() + audibleFrames, out.end(), [](float v) { return v == 0.0f; }));
}

TEST_CASE("slice.playback: without a table the pads play 16 equal slices; a hit selects no other track", "[slice]")
{
    const auto audio = noise(kFrames, 7);
    TestBuffer buf(audio);
    SliceRig s;
    s.r->src(3).setSample(buf.get());
    s.hitPad(4);
    s.r->blocks(12);
    const auto& out = s.r->history[3];
    for (int i = 0; i < kSliceFrames; ++i)
        REQUIRE(out[static_cast<std::size_t>(i)] == audio[static_cast<std::size_t>(4 * kSliceFrames + i)]);
    CHECK(out[static_cast<std::size_t>(kSliceFrames + 5)] == 0.0f); // the region ends at slice 6's start
    CHECK_FALSE(s.r->src(4).voice().active()); // the pad's own track stays silent
}

TEST_CASE("slice.playback: N = 64 pages with the window; pads beyond an 8-slice grid are silent", "[slice]")
{
    constexpr int frames = 64 * 128;
    const auto audio = noise(frames, 99);
    TestBuffer buf(audio);
    SliceRig s;
    s.r->src(3).setSample(buf.get());
    Grid set;
    set.count = 64;
    set.window = 3; // pads = slices 49–64
    s.install(3, set, frames);
    s.hitPad(0);
    s.r->blocks(3);
    for (int i = 0; i < 128; ++i)
        REQUIRE(s.r->history[3][static_cast<std::size_t>(i)] == audio[static_cast<std::size_t>(48 * 128 + i)]);
    CHECK(s.r->history[3][130] == 0.0f);

    set.count = 8;
    set.window = 0;
    s.install(3, set, frames);
    s.hitPad(9);
    s.r->block();
    CHECK(s.r->router.blockEvents().empty()); // no slice on pad 10: nothing routed
    CHECK_FALSE(s.r->src(3).voice().active());
}

TEST_CASE("slice.playback: a moved point moves the slice's region; loop runs inside the slice (SLC-002/004)", "[slice]")
{
    const auto audio = noise(kFrames, 3);
    TestBuffer buf(audio);
    SliceRig s;
    s.r->src(3).setSample(buf.get());
    Grid set; // 16 × 640
    set.movedSlice = 2; // slice 3 starts 64 frames later; slice 2 is 64 frames longer
    set.movedFrame = 2 * kSliceFrames + 64;
    s.install(3, set, kFrames);
    s.hitPad(1);
    s.r->blocks(12);
    const auto& out = s.r->history[3];
    for (int i = 0; i < kSliceFrames + 64; ++i)
        REQUIRE(out[static_cast<std::size_t>(i)] == audio[static_cast<std::size_t>(kSliceFrames + i)]);
    CHECK(out[static_cast<std::size_t>(kSliceFrames + 64)] == 0.0f);

    // LOOP on: the slice loops (its own start → its end), never reading the next slice.
    engine::voice::PlaybackParams p;
    p.region.loop = true;
    s.r->src(3).setPlayback(p);
    s.hitPad(5);
    s.r->blocks(30);
    CHECK(s.r->src(3).voice().mainActive());
    const auto pos = s.r->src(3).voice().position();
    CHECK(pos >= 5 * kSliceFrames);
    CHECK(pos < 6 * kSliceFrames);
    CHECK(s.r->src(3).playingSlice() == 5);
    // A knob change of the region while the slice sounds keeps the slice's region.
    p.region.start = 0;
    p.region.length = 100;
    s.r->src(3).setPlayback(p);
    s.r->blocks(3);
    CHECK(s.r->src(3).voice().position() >= 5 * kSliceFrames);
}

TEST_CASE("slice.playback: a sequencer step's slice lock plays that slice at its frame; Hold keeps it", "[slice]")
{
    const auto audio = noise(kFrames, 5);
    TestBuffer buf(audio);
    SliceRig s;
    s.r->router.setPadMode(PadMode::Play); // SLICE mode is not needed to replay
    s.r->src(3).setSample(buf.get());
    float values[model::kLockSlotCount] {};
    std::uint8_t change[model::kLockSlotCount] {};
    values[engine::voice::kLockSlotSlice] = 9.0f;
    LockSet locks {std::uint64_t {1} << engine::voice::kLockSlotSlice, values, change};
    auto e = Rig::event(3, NoteKind::On, 17);
    e.locks = &locks;
    REQUIRE(s.r->router.push(e));
    s.r->blocks(12);
    const auto& out = s.r->history[3];
    for (int i = 0; i < 17; ++i)
        REQUIRE(out[static_cast<std::size_t>(i)] == 0.0f);
    for (int i = 0; i < kSliceFrames; ++i)
        REQUIRE(out[static_cast<std::size_t>(17 + i)] == audio[static_cast<std::size_t>(9 * kSliceFrames + i)]);

    // Revert: the next unlocked step plays the whole region again.
    REQUIRE(s.r->router.push(Rig::event(3, NoteKind::On, 0)));
    s.r->block();
    const std::size_t b = out.size() - kBlockFrames;
    CHECK(out[b] == audio[0]);
    // Hold: the slice stays for the following unlocked steps (SEQ-021).
    change[engine::voice::kLockSlotSlice] = 1;
    values[engine::voice::kLockSlotSlice] = 2.0f;
    REQUIRE(s.r->router.push(e));
    s.r->block();
    REQUIRE(s.r->router.push(Rig::event(3, NoteKind::On, 0)));
    s.r->block();
    CHECK(s.r->src(3).playingSlice() == 2);
    CHECK(s.r->src(3).voice().position() == 2 * kSliceFrames + kBlockFrames);
}

TEST_CASE("slice.playback: the live hit carries the slice lock the recorder sees; it replays the same slice", "[slice]")
{
    struct Sink final : LiveHitSink
    {
        int hits = 0;
        float slice = -1.0f;
        void onLiveHit(const NoteEvent& e, bool) noexcept override
        {
            ++hits;
            if (e.locks != nullptr)
                e.locks->get(engine::voice::kLockSlotSlice, slice);
        }
    } sink;
    const auto audio = noise(kFrames, 11);
    TestBuffer buf(audio);
    SliceRig s;
    s.r->router.setLiveHitSink(&sink);
    s.r->src(3).setSample(buf.get());
    s.install(3, Grid {}, kFrames);
    s.hitPad(12);
    s.r->block();
    CHECK(sink.hits == 1);
    CHECK(sink.slice == 12.0f);
    s.r->blocks(12);
    // Replay as a recorded step: the slice-number lock the recorder wrote.
    float values[model::kLockSlotCount] {};
    values[engine::voice::kLockSlotSlice] = sink.slice;
    const LockSet locks {std::uint64_t {1} << engine::voice::kLockSlotSlice, values, nullptr};
    auto e = Rig::event(3, NoteKind::On, 0);
    e.locks = &locks;
    const std::size_t from = s.r->history[3].size();
    REQUIRE(s.r->router.push(e));
    s.r->blocks(11);
    for (int i = 0; i < kSliceFrames; ++i)
        REQUIRE(s.r->history[3][from + static_cast<std::size_t>(i)] == s.r->history[3][static_cast<std::size_t>(i)]);
}

TEST_CASE("slice.playback: a pad whose slice goes to a held step sounds and is not recorded", "[slice]")
{
    struct Sink final : LiveHitSink
    {
        int hits = 0;
        void onLiveHit(const NoteEvent&, bool) noexcept override { ++hits; }
    } sink;
    TestBuffer buf(dc(kFrames, 0.5f));
    SliceRig s;
    s.r->router.setLiveHitSink(&sink);
    s.r->src(3).setSample(buf.get());
    s.install(3, Grid {}, kFrames);
    s.r->router.setPadMode(PadMode::Slice, false, true);
    s.hitPad(4);
    s.r->block();
    CHECK(s.r->src(3).playingSlice() == 4);
    auto roll = Rig::event(3, NoteKind::On, 0, NoteSource::Repeat);
    roll.toStep = true; // REPEAT of that pad (Ribbon keeps the mark)
    REQUIRE(s.r->router.push(roll));
    s.r->block();
    CHECK(sink.hits == 0);
    REQUIRE(s.r->router.push(Rig::event(3, NoteKind::On, 0, NoteSource::Midi)));   // a MIDI key brings no slice
    REQUIRE(s.r->router.push(Rig::event(3, NoteKind::On, 0, NoteSource::Repeat))); // a roll from before the hold
    s.r->block();
    CHECK(sink.hits == 2);
    s.hitPad(6); // struck while the step was held, heard after it was let go
    s.r->router.setPadMode(PadMode::Slice);
    REQUIRE(s.r->router.push(roll)); // the first pad's roll goes on
    s.r->block();
    CHECK(sink.hits == 2);
    s.hitPad(5);
    s.r->router.setPadMode(PadMode::Slice, false, true); // a step goes down after the strike
    s.r->block();
    CHECK(sink.hits == 3);
}

TEST_CASE("slice.playback: a retrigger inside a slice hands the old slice to the 2 ms tail (PLY-042)", "[slice]")
{
    TestBuffer buf(dc(kFrames, 0.5f));
    SliceRig s;
    s.r->src(3).setSample(buf.get());
    s.hitPad(0);
    s.r->blocks(2);
    s.hitPad(8);
    s.r->block();
    // The new slice starts at frame 0 at full level; the old one fades out on top over 88 frames (sum ≤ 2 × 0.5).
    const auto& out = s.r->history[3];
    const std::size_t b = 2 * kBlockFrames;
    CHECK(out[b] > 0.5f);
    CHECK(out[b + 63] > 0.5f);
    s.r->block();
    CHECK(out[b + 64 + 40] == 0.5f); // tail gone after 2 ms (88 frames)
    CHECK(s.r->src(3).playingSlice() == 8);
}

TEST_CASE("slice.playback: REPEAT hits replay the held pad's slice", "[slice]")
{
    const auto audio = noise(kFrames, 21);
    TestBuffer buf(audio);
    SliceRig s;
    s.r->src(3).setSample(buf.get());
    s.hitPad(6);
    s.r->blocks(12);
    const std::size_t from = s.r->history[3].size();
    REQUIRE(s.r->router.push(Rig::event(3, NoteKind::On, 0, NoteSource::Repeat)));
    s.r->block();
    CHECK(s.r->history[3][from + 1] == audio[6 * kSliceFrames + 1]);
}

TEST_CASE("slice.playback: a moved slice 1 start: pad 1 and a slice 1 lock play from it, never the frames before", "[slice]")
{
    const auto audio = noise(kFrames, 11);
    TestBuffer buf(audio);
    SliceRig s;
    s.r->src(3).setSample(buf.get());
    Grid set; // 16 × 640, slice 1 starting 200 frames in
    set.movedSlice = 0;
    set.movedFrame = 200;
    s.install(3, set, kFrames);
    s.hitPad(0);
    s.r->blocks(12);
    const auto& out = s.r->history[3];
    for (int i = 0; i < kSliceFrames - 200; ++i)
        REQUIRE(out[static_cast<std::size_t>(i)] == audio[static_cast<std::size_t>(200 + i)]);
    CHECK(out[static_cast<std::size_t>(kSliceFrames - 200)] == 0.0f);

    // A sequencer step's slice lock on slice 1 plays the same region.
    float values[model::kLockSlotCount] {};
    std::uint8_t change[model::kLockSlotCount] {};
    LockSet locks {std::uint64_t {1} << engine::voice::kLockSlotSlice, values, change};
    auto e = Rig::event(3, NoteKind::On, 0);
    e.locks = &locks;
    const auto from = out.size();
    REQUIRE(s.r->router.push(e));
    s.r->blocks(12);
    for (int i = 0; i < kSliceFrames - 200; ++i)
        REQUIRE(out[from + static_cast<std::size_t>(i)] == audio[static_cast<std::size_t>(200 + i)]);
    CHECK(out[from + static_cast<std::size_t>(kSliceFrames - 200)] == 0.0f);
}

TEST_CASE("slice.playback: a frame-locked slice survives a param step (stock imports, LockOnly/Half)",
          "[slice][stock-import]")
{
    // The 32-bar vocal report: stock 1.60 stores a slice hit as START / LOOP START / LENGTH frame locks
    // (Importer.cpp), NOT a Slice lock, so noteSlice_ stays −1. A following Param (LockOnly) step with any lock
    // resolved against the track's default region and overwrote the head's stop with base_.region.end() — before
    // the playhead. Keep the sounding note's onset frame locks through a step that does not replace them.
    const auto audio = noise(kFrames, 31);
    TestBuffer buf(audio);
    SliceRig s;
    s.r->router.setPadMode(PadMode::Play);
    s.r->src(3).setSample(buf.get());
    engine::voice::PlaybackParams defaults;
    defaults.region.length = kSliceFrames; // the track's end is before the imported slice
    s.r->src(3).setPlayback(defaults);
    float values[model::kLockSlotCount] {};
    std::uint8_t change[model::kLockSlotCount] {}; // all Revert, as stock imports write them
    const int startSlot = static_cast<int>(model::LockSlot::Start);
    const int loopSlot = static_cast<int>(model::LockSlot::LoopStart);
    const int lenSlot = static_cast<int>(model::LockSlot::Length);
    const int pitchSlot = static_cast<int>(model::LockSlot::Pitch);
    values[startSlot] = static_cast<float>(9 * kSliceFrames);
    values[loopSlot] = static_cast<float>(9 * kSliceFrames);
    values[lenSlot] = static_cast<float>(kSliceFrames);
    LockSet frameLocks;
    frameLocks.values = values;
    frameLocks.change = change;
    frameLocks.mask = (std::uint64_t {1} << startSlot) | (std::uint64_t {1} << loopSlot) | (std::uint64_t {1} << lenSlot);
    auto on = Rig::event(3, NoteKind::On, 0);
    on.locks = &frameLocks;
    REQUIRE(s.r->router.push(on));
    s.r->blocks(3); // a few blocks into the frame-locked slice
    const auto& out = s.r->history[3];
    for (int i = 0; i < 3 * kBlockFrames; ++i)
        REQUIRE(out[static_cast<std::size_t>(i)] == audio[static_cast<std::size_t>(9 * kSliceFrames + i)]);

    // A Param step locking only PITCH: the slice must keep sounding from its own region.
    values[pitchSlot] = 0.0f; // pitch 0: still bit-exact noise at rate 1
    LockSet pitchLocks;
    pitchLocks.values = values;
    pitchLocks.change = change;
    pitchLocks.mask = std::uint64_t {1} << pitchSlot;
    auto param = Rig::event(3, NoteKind::LockOnly, 0);
    param.locks = &pitchLocks;
    const std::size_t at = out.size();
    REQUIRE(s.r->router.push(param));
    s.r->blocks(3);
    for (int i = 0; i < 3 * kBlockFrames; ++i)
        REQUIRE(out[at + static_cast<std::size_t>(i)] ==
                audio[static_cast<std::size_t>(9 * kSliceFrames + 3 * kBlockFrames + i)]);
    CHECK(s.r->src(3).voice().mainActive());

    // A Half step locking only PITCH likewise keeps the region (and restarts the envelope).
    auto half = Rig::event(3, NoteKind::Half, 0);
    half.locks = &pitchLocks;
    const std::size_t atHalf = out.size();
    REQUIRE(s.r->router.push(half));
    s.r->blocks(2);
    for (int i = 0; i < 2 * kBlockFrames; ++i)
        REQUIRE(out[atHalf + static_cast<std::size_t>(i)] ==
                audio[static_cast<std::size_t>(9 * kSliceFrames + 6 * kBlockFrames + i)]);

    // But a param step that DOES lock LENGTH moves the end: the head stops at the new end.
    values[lenSlot] = static_cast<float>(kBlockFrames); // ends 64 frames after the slice start: already past
    LockSet lenLocks;
    lenLocks.values = values;
    lenLocks.change = change;
    lenLocks.mask = std::uint64_t {1} << lenSlot;
    auto shorten = Rig::event(3, NoteKind::LockOnly, 0);
    shorten.locks = &lenLocks;
    const std::size_t atLen = out.size();
    REQUIRE(s.r->router.push(shorten));
    s.r->blocks(2);
    for (int i = 0; i < 2 * kBlockFrames; ++i)
        CHECK(out[atLen + static_cast<std::size_t>(i)] == 0.0f);
}

TEST_CASE("slice.playback: a live length edit reaches an unlocked field on a sounding note", "[slice]")
{
    const bool lockStart = GENERATE(false, true);
    const auto audio = noise(kFrames);
    TestBuffer buf(audio);
    SliceRig s;
    s.r->src(3).setSample(buf.get());

    const int start = lockStart ? 2 * kSliceFrames : 0;
    float values[model::kLockSlotCount] {};
    values[engine::voice::lockslot::Start] = static_cast<float>(start);
    LockSet startLock;
    startLock.values = values;
    startLock.mask = std::uint64_t {1} << engine::voice::lockslot::Start;
    auto on = Rig::event(3, NoteKind::On, 0);
    on.locks = lockStart ? &startLock : nullptr;
    REQUIRE(s.r->router.push(on));
    s.r->block();
    REQUIRE(s.r->src(3).voice().mainActive());
    CHECK(s.r->history[3].front() == audio[static_cast<std::size_t>(start)]);

    engine::voice::PlaybackParams edit;
    edit.region.length = 2 * kBlockFrames;
    s.r->src(3).setPlayback(edit);
    s.r->block();
    CHECK(s.r->history[3][kBlockFrames] == audio[static_cast<std::size_t>(start + kBlockFrames)]);
    s.r->block();
    CHECK_FALSE(s.r->src(3).voice().mainActive());
}
