// NoteRouter + SourceBank (TRK-010/011/020, SEQ-011/015, PAD-001/004; ported from v1 test_router): frame order,
// choke groups with the 2 ms fade, GATE release at the event frame, sequencer events ignoring GATE, pad routing by
// pad mode, MIDI notes, Thru pass-through without an envelope, live-hit sink, ducks flags.
#include "NoteRig.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

using namespace notetest;

namespace
{
constexpr int kFade = 88; // 2 ms at 44.1 kHz (TrackVoice::fadeFrames)

float at(const Rig& r, int track, int block, int frame)
{
    return r.history[static_cast<std::size_t>(track)][static_cast<std::size_t>(block * kBlockFrames + frame)];
}

void fillMidiHolds(Rig& r, int used)
{
    for (int key = 0; key < used; ++key)
    {
        if (key == NoteRouter::kMaxLiveEvents)
            r.block();
        REQUIRE(r.router.pushMidi(1, 0, static_cast<std::uint8_t>(key), 1, 0, 100, 0));
    }
    r.block();
}

struct Sink final : LiveHitSink
{
    int hits = 0;
    NoteEvent last {};
    bool pitched = false;
    void onLiveHit(const NoteEvent& e, bool p) noexcept override
    {
        ++hits;
        last = e;
        pitched = p;
    }
};
} // namespace

TEST_CASE("notes.router: pad 5 in PLAY mode starts track 5 at the block's frame 0", "[notes]")
{
    TestBuffer buf(dc(20000));
    auto r = makeRig();
    r->src(4).setSample(buf.get());
    REQUIRE(r->router.pushLive(live(4, 100, 60, 4)));
    const auto active = r->block();
    CHECK(active == 1u << 4);
    CHECK(at(*r, 4, 0, 0) > 0.0f); // sounding from frame 0
    REQUIRE(r->router.blockEvents().size() == 1);
    const auto& e = r->router.blockEvents()[0];
    CHECK(e.track == 4);
    CHECK(e.frame == 0);
    CHECK(e.kind == NoteKind::On);
    CHECK(e.source == NoteSource::Pad);
    CHECK(e.ducks);
    CHECK((r->router.duckMask() & (1u << 4)) != 0);
    CHECK(r->src(4).voice().mainActive());
}

TEST_CASE("notes.source: a late stereo retrigger fades across blocks without replaying stale tails", "[notes]")
{
    TestBuffer old(dc(2048, 0.75f), dc(2048, -0.25f));
    TestBuffer next(dc(2048, -0.0f), dc(2048, -0.0f));
    auto r = makeRig();
    r->src(0).setSample(old.get());
    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 0)));
    r->blocks(2);
    REQUIRE(r->bank().currentGain(0) == 1.0f);

    // Leave three frames in the start block. The last partial tail leaves nonzero
    // samples in its scratch buffer when the following block has no tail at all.
    constexpr int frame = kBlockFrames - 3;
    r->src(0).setSample(next.get(), true);
    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, frame)));
    for (int block = 0; block < 4; ++block)
    {
        REQUIRE(r->block() == 1u);
        for (int i = 0; i < kBlockFrames; ++i)
        {
            const int elapsed = block * kBlockFrames + i - frame;
            const float g = elapsed < 0 ? 1.0f : elapsed < kFade ? (kFade - 1 - elapsed) * (1.0f / kFade) : 0.0f;
            CAPTURE(block, i);
            CHECK(r->out[0].l[i] == 0.75f * g);
            CHECK(r->out[0].r[i] == -0.25f * g);
            if (elapsed >= kFade)
            {
                CHECK_FALSE(std::signbit(r->out[0].l[i]));
                CHECK_FALSE(std::signbit(r->out[0].r[i]));
            }
        }
    }
}

TEST_CASE("notes.router: the stock sample onset crosses a block without consuming the envelope", "[notes]")
{
    TestBuffer buf(dc(10000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    engine::mod::AmpEnvParams params;
    params.stockTiming = true;
    r->env(0, params);

    std::array<float, model::kLockSlotCount> values{};
    constexpr auto attack = static_cast<int>(model::LockSlot::Attack);
    values[attack] = 20.0f;
    LockSet locks;
    locks.values = values.data();
    locks.set(attack);
    auto on = Rig::event(0, NoteKind::On, 55);
    on.locks = &locks;
    REQUIRE(r->router.push(on));
    CHECK(r->block() == 0);
    values[attack] = 0.0f; // the producer may reuse the previous block's lock storage
    r->block();
    CHECK(at(*r, 0, 1, 34) == 0.0f);
    CHECK(at(*r, 0, 1, 35) == Catch::Approx(0.5f / 5512.0f));
    CHECK(at(*r, 0, 1, 36) == Catch::Approx(1.0f / 5512.0f));

    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 12)));
    r->block();
    const float before = at(*r, 0, 2, 11);
    CHECK(before < 0.01f);
    // Without the lock's ATTACK the new note is at its peak right at the retrigger frame, over the old one's tail.
    CHECK(at(*r, 0, 2, 12) == Catch::Approx(0.5f + before).margin(1e-3));
}

TEST_CASE("notes.source: a hit over a sounding one fades in from silence while the old one fades out (stock)", "[notes]")
{
    // The old note is 0.75, the next one −0.5: the sum tells how much of the two is heard, frame by frame.
    TestBuffer old(dc(4096, 0.75f));
    TestBuffer next(dc(4096, -0.5f));
    constexpr int kAttack = 40;
    const double frames = model::ampenv::envSecondsExact(model::ampenv::EnvStage::Attack, kAttack, false, 120) * 44100.0;
    REQUIRE(frames > 4 * kFade);
    REQUIRE(frames < 20 * kBlockFrames);
    for (const auto source : {NoteSource::Sequencer, NoteSource::Pad, NoteSource::Retrigger})
    {
        CAPTURE(static_cast<int>(source));
        auto r = makeRig();
        r->src(0).setSample(old.get());
        engine::mod::AmpEnvParams params;
        params.attack = kAttack;
        r->env(0, params);
        REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 0)));
        r->blocks(20);
        REQUIRE(r->bank().currentGain(0) == 1.0f);
        r->src(0).setSample(next.get(), true);
        constexpr int frame = 60, start = 20 * kBlockFrames + frame;
        REQUIRE(r->router.push(Rig::event(0, NoteKind::On, frame, source)));
        r->blocks(24);
        const auto& out = r->history[0];
        const auto heard = [&](int i) { return static_cast<double>(out[static_cast<std::size_t>(start + i)]); };
        CHECK(heard(-1) == 0.75);
        for (int i = 0; i < kFade; ++i)
        {
            CAPTURE(i); // the old note fades from the level it had, the new one climbs from silence
            CHECK(heard(i) == Catch::Approx(0.75 * (kFade - 1 - i) / kFade - 0.5 * (i + 1) / frames).margin(1e-4));
        }
        double step = 0.0;
        for (int i = 0; i < 20 * kBlockFrames; ++i)
            step = std::max(step, std::abs(heard(i) - heard(i - 1)));
        CHECK(step <= 0.75 / kFade + 0.5 / frames + 1e-6); // never a click
        CHECK(heard(20 * kBlockFrames) == -0.5);
    }
}

TEST_CASE("notes.source: HALF with an ATTACK closes the sample over 1 ms, then fades it in again (stock)", "[notes]")
{
    TestBuffer buf(dc(8192));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    engine::mod::AmpEnvParams params;
    params.attack = 6;
    params.retrigger = true;
    r->env(0, params);
    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 0)));
    r->blocks(8);
    const auto position = r->src(0).voice().position();
    REQUIRE(r->router.push(Rig::event(0, NoteKind::Half, 30)));
    r->blocks(8);
    CHECK(r->src(0).voice().position() == position + 8 * kBlockFrames); // the sample goes on
    CHECK(at(*r, 0, 8, 29) == 0.5f);
    CHECK(at(*r, 0, 8, 30) == Catch::Approx(0.5f * 43 / 44));
    CHECK(at(*r, 0, 9, 30 + 43 - kBlockFrames) == 0.0f);
    CHECK(at(*r, 0, 9, 30 + 44 - kBlockFrames) == Catch::Approx(at(*r, 0, 0, 0)));
    CHECK(at(*r, 0, 9, 30 + 54 - kBlockFrames) == Catch::Approx(at(*r, 0, 0, 10)));
    CHECK(at(*r, 0, 15, 0) == 0.5f);
    // Its repeats go on from the level they find: here the peak, so nothing is heard of them.
    REQUIRE(r->router.push(Rig::event(0, NoteKind::Half, 5, NoteSource::Retrigger)));
    r->blocks(2);
    for (int i = 0; i < kBlockFrames; ++i)
        CHECK(at(*r, 0, 16, i) == 0.5f);
}

TEST_CASE("notes.source: SP16 closes the old hit for 44 frames before the new envelope", "[notes][stock-playback]")
{
    TestBuffer old(dc(2048, 0.75f));
    TestBuffer next(dc(2048, -0.5f));
    auto r = makeRig();
    r->src(0).voice().setStockPlayback(true);
    r->src(0).setSample(old.get());
    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 0)));
    r->blocks(2);
    REQUIRE(r->bank().currentGain(0) == 1.0f);
    r->src(0).setSample(next.get(), true);
    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 60)));
    r->blocks(2);
    CHECK(at(*r, 0, 2, 59) == 0.75f);
    CHECK(at(*r, 0, 2, 60) == Catch::Approx(0.75f * 43.0f / 44.0f));
    CHECK(at(*r, 0, 3, 38) == Catch::Approx(0.75f / 44.0f));
    CHECK(at(*r, 0, 3, 39) == 0.0f);
    CHECK(at(*r, 0, 3, 40) == -0.5f);
}

TEST_CASE("notes.source: under BYPASS an SP16 hit is at full level after the old one's close, wherever it falls",
          "[notes][stock-playback]")
{
    TestBuffer buf(dc(8192));
    engine::mod::AmpEnvParams params;
    params.bypass = true;
    for (const int frame : {0, 1, 19, 20, 21, 40, 63}) // from 20 on the close ends the block or crosses into the next
    {
        CAPTURE(frame);
        auto r = makeRig();
        r->sources.setStockPlayback(true);
        r->src(0).setSample(buf.get());
        r->env(0, params);
        REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 0)));
        r->blocks(6);
        REQUIRE(r->bank().currentGain(0) == 1.0f);
        const auto level = r->history[0].back();
        REQUIRE(level > 0.0f);
        REQUIRE(r->router.push(Rig::event(0, NoteKind::On, frame)));
        r->blocks(3);
        const auto at = static_cast<std::size_t>(6 * kBlockFrames + frame);
        CHECK(r->history[0][at + 43] == 0.0f);
        CHECK(std::all_of(r->history[0].begin() + static_cast<std::ptrdiff_t>(at + 44), r->history[0].end(),
                          [level](float v) { return v == level; }));
    }
}

TEST_CASE("notes.source: a hit that a choke cancels leaves the old note's fade alone", "[notes]")
{
    // Two tracks of a choke group on one step: the first one's new hit never sounds, and its old note fades out as if
    // the hit had not been there, whatever its level and ATTACK.
    TestBuffer buf(dc(60000));
    for (const int attack : {0, 50})
        for (const bool releasing : {false, true})
            for (const int gap : {0, 25})
            {
                CAPTURE(attack, releasing, gap);
                const auto play = [&](bool hit) {
                    auto r = makeRig();
                    r->src(0).setSample(buf.get());
                    engine::mod::AmpEnvParams params;
                    params.attack = static_cast<std::uint8_t>(attack);
                    params.hold = releasing ? 0 : 128;
                    params.release = 100;
                    r->env(0, params);
                    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 0)));
                    r->blocks(130);
                    REQUIRE((r->bank().stage(0) == engine::mod::AmpEnvStage::Release) == releasing);
                    if (hit)
                        REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 10)));
                    REQUIRE(r->router.push(Rig::event(0, NoteKind::Choke, 10 + gap)));
                    r->blocks(4);
                    CHECK_FALSE(r->src(0).voice().active());
                    CHECK(r->bank().finished(0));
                    // The next hit is a first hit again.
                    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 5)));
                    r->blocks(4);
                    return r->history[0];
                };
                CHECK(play(true) == play(false));
            }

    // So does a stop.
    const auto stopped = [&](bool hit) {
        auto r = makeRig();
        r->src(0).setSample(buf.get());
        engine::mod::AmpEnvParams params;
        params.attack = 50;
        r->env(0, params);
        REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 0)));
        r->blocks(130);
        if (hit)
            r->src(0).push(Rig::event(0, NoteKind::On, 10));
        r->src(0).stop();
        r->blocks(4);
        return r->history[0];
    };
    CHECK(stopped(true) == stopped(false));

    // A hit after the choke in the same block still sounds, from its own start.
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    r->env(0, {});
    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 0)));
    r->blocks(2);
    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 3)));
    REQUIRE(r->router.push(Rig::event(0, NoteKind::Choke, 10)));
    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 40)));
    r->blocks(4);
    CHECK(at(*r, 0, 2, 39) == Catch::Approx(0.5f * (kFade - 30) / kFade).margin(1e-6));
    CHECK(r->history[0].back() == 0.5f);
}

TEST_CASE("notes.router: a stock zero velocity lock ends its fade at the step", "[notes]")
{
    TestBuffer buf(dc(10000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    engine::mod::AmpEnvParams params;
    params.stockTiming = true;
    r->env(0, params);

    std::array<float, model::kLockSlotCount> values {};
    LockSet locks;
    locks.values = values.data();
    locks.set(static_cast<int>(model::LockSlot::Velocity));
    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 0)));
    r->block();
    const bool previewed = GENERATE(true, false);
    if (previewed)
        r->src(0).fadeBeforeZeroLock(52, &locks);
    r->block();
    CHECK(at(*r, 0, 1, 51) == 0.5f);
    CHECK(at(*r, 0, 1, 52) == Catch::Approx(previewed ? 0.5f * 43 / 44 : 0.5f));

    auto silent = Rig::event(0, NoteKind::On, 31);
    silent.source = NoteSource::Sequencer;
    silent.locks = &locks;
    REQUIRE(r->router.push(silent));
    r->block();
    if (previewed)
    {
        CHECK(at(*r, 0, 2, 30) == Catch::Approx(0.5f / 44));
        for (int frame = silent.frame; frame < kBlockFrames; ++frame)
            CHECK(at(*r, 0, 2, frame) == 0.0f);
    }
    else
    {
        // A hit known too late to pre-fade still fades the outgoing voice, with no signal from the new note.
        CHECK(at(*r, 0, 2, 30) == 0.5f);
        CHECK(at(*r, 0, 2, 31) == Catch::Approx(0.5f * (kFade - 1) / kFade));
        r->block();
        CHECK(at(*r, 0, 3, 54) == 0.0f);
    }
}

TEST_CASE("notes.router: cancel a pending stock sample hit before its onset", "[notes]")
{
    TestBuffer buf(dc(10000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    engine::mod::AmpEnvParams params;
    params.stockTiming = true;
    r->env(0, params);

    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 60)));
    CHECK(r->block() == 0);
    CHECK(r->src(0).hasPendingStarts());
    r->src(0).choke(10);
    CHECK(r->block() == 0);
    CHECK_FALSE(r->src(0).hasPendingStarts());

    r->param(0, TrackField::TriggerMode, 1.0f);
    REQUIRE(r->router.pushLive(live(0, 127, 60, 0)));
    REQUIRE(r->router.pushLive(live(0, 0, 60, 0)));
    CHECK(r->block() == 0);
    CHECK_FALSE(r->src(0).hasPendingStarts());
}

TEST_CASE("notes.router: a replacement stock sample hit gets a full lead-in", "[notes]")
{
    TestBuffer buf(dc(10000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    engine::mod::AmpEnvParams params;
    params.stockTiming = true;
    r->env(0, params);

    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 60)));
    CHECK(r->block() == 0);
    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 8)));
    r->block();
    CHECK(at(*r, 0, 1, 40) == 0.0f); // discarded hit's former onset
    CHECK(at(*r, 0, 1, 51) == 0.0f);
    CHECK(at(*r, 0, 1, 52) == 0.5f);
}

TEST_CASE("notes.router: a live sample swap keeps the sounding voice and clears the pending stock onset", "[notes]")
{
    TestBuffer first(dc(10000)), next(dc(10500));
    auto r = makeRig();
    auto& source = r->src(0);
    source.setSample(first.get());
    engine::mod::AmpEnvParams params;
    params.stockTiming = true;
    r->env(0, params);

    SECTION("the sounding voice continues until the next trigger")
    {
        REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 0)));
        r->block();
        REQUIRE(source.voice().mainActive());
        const auto position = source.voice().position();
        source.setSample(next.get(), true);
        CHECK(source.voice().sample() == next.get());
        r->block();
        CHECK(source.voice().mainActive());
        CHECK(source.voice().position() > position);
    }
    SECTION("an onset waiting for the old sample is discarded")
    {
        REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 60)));
        CHECK(r->block() == 0);
        REQUIRE(source.hasPendingStarts());
        source.setSample(next.get(), true);
        CHECK_FALSE(source.hasPendingStarts());
        CHECK(r->block() == 0);
    }
}

TEST_CASE("notes.router: pressure belongs to the press and follows the strongest held pad", "[notes][mod-routes]")
{
    auto r = makeRig();
    r->router.setPadMode(engine::notes::PadMode::Scale);
    r->router.setSelected(3);
    REQUIRE(r->router.pushLive(live(0, 100, 60, 0)));
    REQUIRE(r->router.pushLive(live(1, 100, 60, 1)));
    r->block();
    r->router.setSelected(5);
    auto first = live(0, 95, 60, 0);
    auto second = live(1, 62, 60, 1);
    first.pressure = second.pressure = true;
    REQUIRE(r->router.pushLive(first));
    REQUIRE(r->router.pushLive(second));
    r->block();
    CHECK(r->router.padPressure()[3] == 95);
    CHECK(r->router.padPressure()[5] == 0);
    REQUIRE(r->router.blockEvents().size() == 2);
    CHECK(r->router.blockEvents()[0].kind == NoteKind::Pressure);
    REQUIRE(r->router.pushLive(live(0, 0, 60, 0)));
    CHECK(r->router.padPressure()[3] == 62);
    REQUIRE(r->router.pushLive(live(1, 0, 60, 1)));
    CHECK(r->router.padPressure()[3] == 0);
    REQUIRE(r->router.pushLive(second));
    CHECK(r->router.padPressure()[3] == 0);
}

TEST_CASE("notes.router: events are applied in frame order (stable), whatever order they arrive in", "[notes]")
{
    auto r = makeRig();
    REQUIRE(r->router.push(Rig::event(3, NoteKind::On, 40)));
    REQUIRE(r->router.push(Rig::event(1, NoteKind::On, 5)));
    REQUIRE(r->router.push(Rig::event(2, NoteKind::On, 40)));
    REQUIRE(r->router.push(Rig::event(0, NoteKind::On, 0)));
    r->block();
    const auto ev = r->router.blockEvents();
    REQUIRE(ev.size() == 4);
    CHECK(ev[0].track == 0);
    CHECK(ev[1].track == 1);
    CHECK(ev[2].track == 3); // same frame: arrival order kept
    CHECK(ev[3].track == 2);
    CHECK(r->router.duckFrame(3) == 40);
    // 64 per block, then refused (and counted).
    for (int i = 0; i < NoteRouter::kMaxEvents; ++i)
        REQUIRE(r->router.push(Rig::event(i & 15, NoteKind::On, 63 - i)));
    CHECK_FALSE(r->router.push(Rig::event(0, NoteKind::On, 0)));
    CHECK(r->router.dropped() == 1);
    r->block();
    for (std::size_t i = 1; i < r->router.blockEvents().size(); ++i)
        CHECK(r->router.blockEvents()[i - 1].frame <= r->router.blockEvents()[i].frame);
}

TEST_CASE("notes.router: choke group 1 on tracks 1-3 leaves exactly one sounding, with a 2 ms fade", "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    for (int t = 0; t < 3; ++t)
    {
        r->src(t).setSample(buf.get());
        r->param(t, TrackField::ChokeGroup, 1.0f);
    }
    CHECK(r->router.chokeMask(0, 1) == 0b111);
    r->router.push(Rig::event(0, NoteKind::On, 0));
    r->blocks(2);
    const float level = at(*r, 0, 1, 10);
    REQUIRE(level > 0.0f);
    r->router.push(Rig::event(1, NoteKind::On, 10)); // block 2, frame 10
    r->blocks(3);
    CHECK(at(*r, 0, 2, 9) == Catch::Approx(level));          // untouched before the choke frame
    CHECK(at(*r, 0, 2, 10 + kFade / 2) < 0.75f * level);       // fading …
    CHECK(at(*r, 0, 2, 10 + kFade / 2) > 0.25f * level);       // … linearly, not cut
    CHECK(at(*r, 0, 3, 10 + kFade - kBlockFrames) == 0.0f);    // silent 2 ms after the choke
    CHECK(at(*r, 1, 2, 10) > 0.0f);                            // the new hit sounds from its frame
    CHECK(at(*r, 1, 2, 9) == 0.0f);
    r->router.push(Rig::event(2, NoteKind::On, 0));
    r->blocks(4);
    int sounding = 0;
    for (int t = 0; t < 3; ++t)
        sounding += r->src(t).voice().active() ? 1 : 0;
    CHECK(sounding == 1);
    CHECK(r->src(2).voice().mainActive());
    // A track outside the group keeps playing; group "--" chokes nothing.
    r->src(5).setSample(buf.get());
    r->router.push(Rig::event(5, NoteKind::On, 0));
    r->blocks(1);
    r->router.push(Rig::event(1, NoteKind::On, 0));
    r->blocks(4);
    CHECK(r->src(5).voice().mainActive());
    CHECK(r->src(1).voice().mainActive());
    CHECK_FALSE(r->src(2).voice().active());
    // Leaving the group removes the track from the mask.
    r->param(2, TrackField::ChokeGroup, 0.0f);
    CHECK(r->router.chokeMask(0, 1) == 0b011);
}

TEST_CASE("notes.router: overlapping plug-in keys release in order across a note ID rollover", "[notes]")
{
    auto r = makeRig();
    r->param(0, TrackField::Type, static_cast<float>(TrackType::Plugin));
    auto& router = r->router;
    constexpr auto last = std::numeric_limits<std::int32_t>::max();
    const bool wrap = GENERATE(false, true);
    router.countNoteIdsFrom(wrap ? last - 1 : 0);
    const auto first = wrap ? last : 1;
    const auto second = wrap ? 1 : 2;
    REQUIRE(router.pushMidi(0, 0, 60, 0, 0, 100, 0));
    CHECK(router.lastNoteId() == first);
    REQUIRE(router.pushMidi(0, 1, 60, 0, 0, 80, 0));
    CHECK(router.lastNoteId() == second);
    r->block();
    const auto lift = [&](std::int32_t id, std::uint8_t velocity) {
        router.midiOff(0, 60, 0, 0, velocity);
        r->block();
        REQUIRE(router.blockEvents().size() == 1);
        CHECK(router.blockEvents()[0].kind == NoteKind::Off);
        CHECK(router.blockEvents()[0].noteId == id);
        CHECK(router.blockEvents()[0].velocity == velocity);
    };
    lift(first, 31);
    REQUIRE(router.pushMidi(0, 0, 60, 0, 0, 90, 0)); // reuse the first slot ahead of the older strike
    r->block();
    lift(second, 47);
    lift(second + 1, 63);
}

TEST_CASE("notes.router: GATE release enters the envelope's release at the event frame", "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    engine::mod::AmpEnvParams p;
    p.release = 80; // ≈ 0.1 s
    r->env(0, p);
    r->param(0, TrackField::TriggerMode, 1.0f); // GATE
    REQUIRE(r->router.pushLive(live(0, 127, 60, 0)));
    r->blocks(3);
    const float held = at(*r, 0, 2, 63);
    REQUIRE(held > 0.0f);
    // Pad up arrives at frame 0 of the next block (live); a frame-accurate release (e.g. MIDI) at frame 20.
    r->router.push(Rig::event(0, NoteKind::Off, 20, NoteSource::Midi, 0));
    r->block();
    CHECK(at(*r, 0, 3, 19) == Catch::Approx(held));
    CHECK(at(*r, 0, 3, 20) <= held);
    CHECK(at(*r, 0, 3, 40) < held);
    CHECK(r->bank().stage(0) == engine::mod::AmpEnvStage::Release);
}

TEST_CASE("notes.router: a sequencer-sourced event ignores GATE (SEQ-015)", "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    engine::mod::AmpEnvParams p;
    p.release = 80;
    r->env(0, p);
    r->param(0, TrackField::TriggerMode, 1.0f); // GATE
    r->router.push(Rig::event(0, NoteKind::On, 0, NoteSource::Sequencer));
    r->blocks(2);
    const float held = at(*r, 0, 1, 63);
    r->router.push(Rig::event(0, NoteKind::Off, 20, NoteSource::Pad, 0));
    r->block();
    CHECK(at(*r, 0, 2, 40) == Catch::Approx(held)); // One Shot: the hold (INFINITY) continues
    CHECK(r->bank().stage(0) == engine::mod::AmpEnvStage::Hold);
    // The same track's pad hit is gated.
    r->router.pushLive(live(0, 127, 60, 0));
    r->blocks(2);
    r->router.pushLive(live(0, 0, 60, 0));
    r->block();
    CHECK(r->bank().stage(0) == engine::mod::AmpEnvStage::Release);
}

TEST_CASE("notes.router: HALF restarts the envelope only on a sounding voice and never restarts the sample", "[notes]")
{
    TestBuffer buf(voicetest::ramp(100000, 0.0f, 1e-5f));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    r->router.push(Rig::event(1, NoteKind::Half, 0)); // idle track 2: nothing starts (SEQ-011)
    r->block();
    CHECK((r->active & 2u) == 0);
    r->router.push(Rig::event(0, NoteKind::On, 0));
    r->blocks(4);
    const auto before = r->src(0).voice().position();
    r->router.push(Rig::event(0, NoteKind::Half, 0));
    r->block();
    CHECK(r->src(0).voice().position() == before + kBlockFrames); // the sample continues
}

TEST_CASE("notes.router: a SCALE pad struck for a held step sounds and is not recorded", "[notes][step-scale]")
{
    auto r = makeRig();
    Sink sink;
    r->router.setLiveHitSink(&sink);
    r->router.setSelected(6);
    r->router.setPadMode(PadMode::Scale, false, true);
    r->router.pushLive(live(7, 90, 60, 7));
    r->router.setPadMode(PadMode::Scale); // the step goes up before the pad sounds
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].kind == NoteKind::On);
    CHECK(r->router.blockEvents()[0].toStep); // REPEAT keeps the mark (Ribbon)
    CHECK(sink.hits == 0);
    r->router.pushLive(live(3, 90, 60, 3));
    r->router.setPadMode(PadMode::Scale, false, true); // a step goes down after the strike
    r->block();
    CHECK(sink.hits == 1);
    r->router.setPadMode(PadMode::Play, false, true); // a pad that plays its own track goes to no step
    r->router.pushLive(live(2, 90, 60, 2));
    r->block();
    CHECK(sink.hits == 2);
}

TEST_CASE("notes.router: pad modes route pad hits (PAD-001/004), releases follow their press", "[notes]")
{
    auto r = makeRig();
    Sink sink;
    r->router.setLiveHitSink(&sink);
    r->router.setSelected(6);

    r->router.setPadMode(PadMode::Track);
    r->router.pushLive(live(2, 100, 60, 2));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].track == 2);
    CHECK(r->router.blockEvents()[0].kind == NoteKind::On);
    r->router.setPadMode(PadMode::Track, true);
    r->router.pushLive(live(2, 0, 60, 2));
    r->router.pushLive(live(3, 100, 60, 3));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].track == 2);
    CHECK(r->router.blockEvents()[0].kind == NoteKind::Off); // capture suppresses new presses, not lifts
    r->router.setPadMode(PadMode::Mute);
    r->router.pushLive(live(2, 100, 60, 2));
    r->block();
    CHECK(r->router.blockEvents().empty()); // MUTE: no sound

    r->router.setPadMode(PadMode::Scale);
    r->param(6, TrackField::ScaleType, 1.0f);      // IONIAN (major) on the selected track
    r->router.pushLive(live(7, 90, 60, 7)); // pad 8 = degree 7 = the octave
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].track == 6);
    CHECK(r->router.blockEvents()[0].semitones == 12);
    CHECK(sink.hits == 2);
    CHECK(sink.last.track == 6);
    CHECK(sink.pitched); // a SCALE pad: the recorder keeps its semitones

    // The mode changes while pad 8 is held: its release still goes to track 7 (index 6), with its pitch.
    r->router.setPadMode(PadMode::Play);
    r->router.pushLive(live(7, 0, 60, 7));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].kind == NoteKind::Off);
    CHECK(r->router.blockEvents()[0].track == 6);
    CHECK(sink.hits == 2); // releases are not live hits
    r->router.pushLive(live(7, 0, 60, 7)); // a second release (no press held): nothing
    r->block();
    CHECK(r->router.blockEvents().empty());

    r->router.setPadMode(PadMode::Slice);
    r->router.pushLive(live(3, 90, 60, 3));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].track == 6); // SLICE plays the selected track (the slice lock picks the slice)

    r->router.setPadMode(PadMode::Play);
    r->router.setShift(true);
    r->router.pushLive(live(3, 90, 60, 3));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1); // SHIFT + pad pauses that track (A p.89), no new note
    CHECK(r->router.blockEvents()[0].kind == NoteKind::Choke);
    CHECK(r->router.blockEvents()[0].track == 3);
}

TEST_CASE("notes.router: SCALE pads of a MIDI track play SET SCALE (MIDI) from its root over NOTE 1 (PAD-020)",
          "[notes]")
{
    auto r = makeRig();
    Sink sink;
    r->router.setLiveHitSink(&sink);
    r->router.setSelected(3);
    r->router.setPadMode(PadMode::Scale);
    r->param(3, TrackField::ScaleType, 1.0f);       // SET SCALE (Sample) IONIAN: not used by a MIDI track
    r->param(3, TrackField::Type, 2.0f);            // MIDI
    r->param(3, TrackField::MidiScaleType, 6.0f);   // AEOLIAN (C D Eb F G Ab Bb)
    r->param(3, TrackField::MidiScaleRoot, 62.0f);  // D4
    r->param(3, TrackField::MidiNote1, 60.0f);     // NOTE 1 = C4
    r->router.pushLive(live(2, 100, 60, 2)); // pad 3 = degree 2 = a minor third over the root: F4 (65)
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].track == 3);
    CHECK(r->router.blockEvents()[0].semitones == 65 - 60); // NOTE 1 (C4) + 5 = F4; harmony notes follow
    CHECK(sink.pitched);

    r->param(3, TrackField::MidiScaleArea, 1.0f);   // window 1: pad 1 = degree 16 = two octaves + a 3rd
    r->router.pushLive(live(0, 100, 60, 0));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].semitones == 62 + 24 + 3 - 60);

    r->param(3, TrackField::Type, 0.0f);            // back to SAMPLE: SET SCALE (Sample) again
    r->router.pushLive(live(7, 100, 60, 7)); // MAJOR, pad 8 = the octave
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].semitones == 12);
}

TEST_CASE("notes.router: SLICE pads are silent on a MIDI or AS-1 track (the manual: no SLICE mode there)",
          "[notes]")
{
    auto r = makeRig();
    r->router.setSelected(5);
    r->router.setPadMode(PadMode::Slice);
    for (const float type : {2.0f, 3.0f}) // MIDI, AS-1
    {
        r->param(5, TrackField::Type, type);
        r->router.pushLive(live(1, 100, 60, 1));
        r->block();
        CHECK(r->router.blockEvents().empty());
    }
    r->param(5, TrackField::Type, 0.0f); // a Sample track plays its slices
    r->router.pushLive(live(1, 100, 60, 1));
    r->block();
    CHECK(r->router.blockEvents().size() == 1);
}

TEST_CASE("notes.router: MIDI notes (pad -1) play their track; note offset and note off", "[notes]")
{
    auto r = makeRig();
    Sink sink;
    r->router.setLiveHitSink(&sink);
    r->router.pushLive(live(9, 80, 67, -1));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    const auto e = r->router.blockEvents()[0];
    CHECK(e.track == 9);
    CHECK(e.source == NoteSource::Midi);
    CHECK(e.semitones == 7);
    CHECK(e.velocity == 80);
    CHECK(sink.hits == 1);
    CHECK(sink.pitched); // a MIDI note: the recorder keeps its semitones
    r->router.pushLive(live(9, 0, 67, -1));
    r->block();
    REQUIRE(r->router.blockEvents().size() == 1);
    CHECK(r->router.blockEvents()[0].kind == NoteKind::Off);
}

TEST_CASE("notes.router: muted tracks do not duck; mixer locks are applied per trigger", "[notes]")
{
    auto r = makeRig();
    engine::mix::StripParams sp;
    sp.mute = true;
    r->mixer.setStrip(0, 3, sp, 0);
    r->router.push(Rig::event(3, NoteKind::On, 0));
    r->router.push(Rig::event(4, NoteKind::On, 0));
    r->router.push(Rig::event(4, NoteKind::LockOnly, 1));
    r->block();
    const auto ev = r->router.blockEvents();
    REQUIRE(ev.size() == 3);
    CHECK_FALSE(ev[0].ducks);
    CHECK(ev[1].ducks);
    CHECK_FALSE(ev[2].ducks);
}

TEST_CASE("notes.source: Thru passes the input through bit-exactly with no envelope; type changes fade", "[notes]")
{
    auto r = makeRig();
    alignas(16) float inL[kBlockFrames], inR[kBlockFrames];
    for (int i = 0; i < kBlockFrames; ++i)
    {
        inL[i] = 0.3f * std::sin(0.1f * static_cast<float>(i));
        inR[i] = -0.2f;
    }
    r->param(2, TrackField::Type, 1.0f); // THRU
    r->block(inL, inR); // fade in (2 ms)
    r->block(inL, inR);
    r->block(inL, inR);
    REQUIRE((r->active & 4u) != 0);
    for (int i = 0; i < kBlockFrames; ++i)
    {
        REQUIRE(r->out[2].l[i] == inL[i]);
        REQUIRE(r->out[2].r[i] == inR[i]);
    }
    CHECK(r->bank().finished(2)); // no envelope runs on a Thru track
    // Triggers do not gate a Thru track.
    r->router.push(Rig::event(2, NoteKind::On, 0));
    r->block(inL, inR);
    CHECK(r->out[2].l[10] == inL[10]);
    // INPUT SOURCE L: the left channel on both sides.
    r->param(2, TrackField::Input, 1.0f);
    r->block(inL, inR);
    CHECK(r->out[2].r[0] == inR[0]); // old input on the first frame of the crossfade
    r->block(inL, inR);
    CHECK(r->out[2].r[63] == inL[63]);
    // Back to SAMPLE: the input fades out over 2 ms, then the track is silent.
    r->param(2, TrackField::Type, 0.0f);
    r->block(inL, inR);
    CHECK(std::fabs(r->out[2].l[63]) < std::fabs(inL[63]) + 1e-6f);
    r->block(inL, inR);
    r->block(inL, inR);
    CHECK((r->active & 4u) == 0);
}

TEST_CASE("notes.source: THRU retargets from its audible mix and fades to an absent input", "[notes]")
{
    engine::sources::ThruSource thru;
    thru.setActive(true);
    thru.setInput(model::input::kCodeLineL);
    thru.prepare(base::kEngineRate);
    std::array<float, kBlockFrames> left, right, l, r;
    left.fill(0.5f);
    right.fill(-0.5f);
    const float* inputs[] = {left.data(), right.data()};
    const auto render = [&] { return thru.render(inputs, 2, l.data(), r.data(), false); };
    REQUIRE(render());
    thru.setInput(model::input::kCodeLineR);
    REQUIRE(render());
    CHECK(l.front() == 0.5f);
    const float previous = l.back();
    REQUIRE(previous < 0.0f);
    thru.setInput(model::input::kCodeUsbFirst);
    REQUIRE(render());
    CHECK(l.front() == previous);
    REQUIRE(render());
    CHECK(l.back() == 0.0f);
    CHECK_FALSE(render());
    thru.setInput(model::input::kCodeLineL);
    REQUIRE(render());
    CHECK(l.front() == 0.0f);
    REQUIRE(render());
    CHECK(l.back() == 0.5f);
}

TEST_CASE("notes.source: changing the type stops a sounding sample with a 2 ms fade (TRK-002)", "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    r->router.push(Rig::event(0, NoteKind::On, 0));
    r->blocks(2);
    const float level = at(*r, 0, 1, 63);
    r->param(0, TrackField::Type, 2.0f); // MIDI
    r->blocks(2);
    CHECK(at(*r, 0, 2, 0) == Catch::Approx(level).epsilon(0.05));
    CHECK(at(*r, 0, 2, kFade / 2) < level);
    CHECK(at(*r, 0, 3, kFade - kBlockFrames) == 0.0f);
    CHECK_FALSE(r->src(0).voice().active());
    r->router.push(Rig::event(0, NoteKind::On, 0)); // MIDI track: no audio source
    r->block();
    CHECK((r->active & 1u) == 0);
}

TEST_CASE("notes.source: the voice ends with a non-looping sample, its envelope is reset", "[notes]")
{
    TestBuffer buf(dc(100));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    r->router.push(Rig::event(0, NoteKind::On, 0));
    r->blocks(4);
    CHECK_FALSE(r->src(0).voice().active());
    CHECK(r->bank().finished(0));
    CHECK((r->active & 1u) == 0);
}

TEST_CASE("notes.router: MUTE MODE STOP STEPS skips a muted track's steps; pads still sound", "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    engine::mix::StripParams muted;
    muted.mute = true;
    r->mixer.setStrip(0, 0, muted, 0);
    // STOP SOUND (default): the step starts the voice (the mixer's gate silences the strip).
    CHECK_FALSE(r->mixer.stepsMuted(0));
    r->router.push(Rig::event(0, NoteKind::On, 0, NoteSource::Sequencer));
    CHECK((r->block() & 1u) != 0);
    r->src(0).choke(0);
    r->blocks(4);
    // STOP STEPS (this track's own mode): the muted track's sequencer step does nothing; a pad hit on it plays, and
    // its strip stays open.
    muted.stopSteps = true;
    r->mixer.setStrip(0, 0, muted, 0);
    CHECK(r->mixer.stepsMuted(0));
    CHECK_FALSE(r->mixer.stepsMuted(1));
    CHECK((r->mixer.audibleMask() & 1u) != 0);
    r->router.push(Rig::event(0, NoteKind::On, 0, NoteSource::Sequencer));
    CHECK((r->block() & 1u) == 0);
    r->router.pushLive(live(0, 127, 60, 0));
    CHECK((r->block() & 1u) != 0);
    // Unmuted: the steps play again.
    engine::mix::StripParams open;
    open.stopSteps = true;
    r->mixer.setStrip(0, 0, open, 0);
    CHECK_FALSE(r->mixer.stepsMuted(0));
}

// The pad-flash feed (PlayheadFeed::trackHits): every Full / Half trigger a track takes counts, from any source; a
// release, a lock-only event and a muted track's skipped step (STOP STEPS) do not.
TEST_CASE("notes.router: hits(t) counts each track's applied hits for the pad flashes", "[notes]")
{
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    r->src(1).setSample(buf.get());
    CHECK(r->router.hits(0) == 0);
    r->router.push(Rig::event(0, NoteKind::On, 0, NoteSource::Sequencer));
    r->router.push(Rig::event(0, NoteKind::Half, 32, NoteSource::Sequencer));
    r->router.push(Rig::event(1, NoteKind::LockOnly, 10, NoteSource::Sequencer));
    r->block();
    CHECK(r->router.hits(0) == 2);
    CHECK(r->router.hits(1) == 0);
    REQUIRE(r->router.pushLive(live(1, 100, 60, 1))); // a pad
    r->block();
    CHECK(r->router.hits(1) == 1);
    REQUIRE(r->router.pushLive(live(1, 0, 60, 1))); // its release
    r->block();
    CHECK(r->router.hits(1) == 1);
    engine::mix::StripParams muted;
    muted.mute = true;
    muted.stopSteps = true; // STOP STEPS: the step is skipped
    r->mixer.setStrip(0, 0, muted, 0);
    r->router.push(Rig::event(0, NoteKind::On, 0, NoteSource::Sequencer));
    r->block();
    CHECK(r->router.hits(0) == 2);
    // A live track exchange (TRACK SETTING) keeps each slot's count: the panel would read swapped counts as a hit on
    // both pads (PAD TRIG FLASH).
    r->router.exchangeTracks(0, 0, 1, true);
    CHECK(r->router.hits(0) == 2);
    CHECK(r->router.hits(1) == 1);
}

TEST_CASE("mixer: MUTE MODE is per track — STOP SOUND and STOP STEPS tracks side by side, under mute and solo",
          "[notes][mixer]")
{
    engine::mix::Mixer m;
    engine::mix::StripParams sound, steps;
    steps.stopSteps = true;
    // Track 1 STOP SOUND muted: gated, steps run. Track 2 STOP STEPS muted: open, steps skipped.
    sound.mute = steps.mute = true;
    m.setStrip(0, 0, sound, 0);
    m.setStrip(0, 1, steps, 0);
    CHECK((m.audibleMask() & 0b11u) == 0b10u);
    CHECK_FALSE(m.stepsMuted(0));
    CHECK(m.stepsMuted(1));
    // Unmuted, track 3 soloed: track 1 (STOP SOUND) gated, track 2 (STOP STEPS) sounds with its steps skipped.
    sound.mute = steps.mute = false;
    m.setStrip(0, 0, sound, 0);
    m.setStrip(0, 1, steps, 0);
    engine::mix::StripParams solo;
    solo.solo = true;
    m.setStrip(0, 2, solo, 0);
    CHECK((m.audibleMask() & 0b111u) == 0b110u);
    CHECK_FALSE(m.stepsMuted(0));
    CHECK(m.stepsMuted(1));
    CHECK_FALSE(m.stepsMuted(2));
}

TEST_CASE("notes.router: a full MIDI hold table cannot strand a gated sample", "[notes]")
{
    const int used = GENERATE(NoteRouter::kMaxHeldMidi - 1, NoteRouter::kMaxHeldMidi);
    CAPTURE(used);
    TestBuffer buf(dc(100000));
    auto r = makeRig();
    r->src(0).setSample(buf.get());
    r->param(0, TrackField::TriggerMode, static_cast<float>(model::TriggerMode::Gate));
    auto& router = r->router;
    fillMidiHolds(*r, used);
    const bool accepted = router.pushMidi(0, 0, 60, 0, 0, 127, 0);
    r->blocks(3);
    const float start = r->history[0].back();
    router.midiOff(0, 60, 0, 0, 0);
    r->blocks(120);
    CAPTURE(accepted, start, r->history[0].back());
    CHECK(r->history[0].back() == 0.0f);
    CHECK(accepted == (used < NoteRouter::kMaxHeldMidi));
    CHECK((start > 0.0f) == accepted);
    router.midiOff(0, 0, 1, 0, 0);
    r->block();
    REQUIRE(router.pushMidi(0, 0, 60, 0, 0, 127, 0));
    r->blocks(3);
    CHECK(r->history[0].back() > 0.0f);
    router.midiOff(0, 60, 0, 0, 0);
    r->blocks(120);
    CHECK(r->history[0].back() == 0.0f);
}

TEST_CASE("notes.router: a full MIDI hold table leaves one-shots, toggle and pads available", "[notes]")
{
    auto r = makeRig();
    auto& router = r->router;
    fillMidiHolds(*r, NoteRouter::kMaxHeldMidi);
    REQUIRE(router.pushMidi(0, 0, 60, 0, 0, 100, 0));
    r->param(2, TrackField::TriggerMode, static_cast<float>(TriggerMode::Toggle));
    REQUIRE(router.pushMidi(2, 0, 62, 0, 0, 100, 0));
    REQUIRE(router.pushMidi(2, 0, 62, 0, 0, 100, 0));
    r->param(3, TrackField::TriggerMode, static_cast<float>(TriggerMode::Gate));
    REQUIRE(router.pushLive(live(3, 100, 60, 3)));
    REQUIRE(router.pushLive(live(3, 0, 60, 3)));
    r->block();
    const auto events = router.blockEvents();
    REQUIRE(events.size() == 5);
    CHECK_FALSE(events[0].gate);
    for (int i : {1, 3})
    {
        const auto& on = events[static_cast<std::size_t>(i)];
        const auto& off = events[static_cast<std::size_t>(i + 1)];
        CHECK(on.kind == NoteKind::On);
        CHECK(off.kind == NoteKind::Off);
        CHECK(on.noteId == off.noteId);
    }
    // This bridge message must be consumed without sounding or blocking the following release.
    REQUIRE(router.pushLive(live(3, 100, 60, -1)));
    REQUIRE(router.pushLive(live(3, 0, 60, -1)));
    CHECK(router.pending() == 0);
}
