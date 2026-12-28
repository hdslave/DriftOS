// LIVE QUANTIZE (engine/seq/LiveQuant): live pad presses play on the transport's grid while it runs — a press
// between lines waits for the next one, a press just after a line (≤ kLateMs) takes that line and plays at once, a
// press lifted before its line still plays there with its lift after it, and stopped / OFF presses sound at once.
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/seq/PatternData.h"
#include "model/Enums.h"
#include "model/Pattern.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

using engine::AudioIO;
using engine::Engine;
using engine::kBlockFrames;

namespace
{
std::unique_ptr<Engine> makeEngine()
{
    auto e = std::make_unique<Engine>();
    engine::EngineConfig cfg;
    e->prepare(cfg);
    return e;
}

float block(Engine& e)
{
    std::array<std::array<float, kBlockFrames>, Engine::kOutputs> bufs {};
    std::array<float*, Engine::kOutputs> out {};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    AudioIO io;
    io.out = out.data();
    io.numOut = Engine::kOutputs;
    io.frames = kBlockFrames;
    base::rt::ScopedRealtimeThread rt;
    e.process(io);
    float peak = 0.0f;
    for (const float x : bufs[0])
        peak = std::max(peak, std::abs(x));
    return peak;
}

void play(Engine& e)
{
    e.transport().setTempo(120.0);
    e.transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    block(e); // the start edge: the transport runs from the next block
}

void press(Engine& e, int pad, int velocity)
{
    engine::notes::LiveNote n;
    n.pad = static_cast<std::int8_t>(pad);
    n.velocity = static_cast<std::uint8_t>(velocity);
    REQUIRE(e.router().pushLive(n));
}
} // namespace

TEST_CASE("live quant: a press between grid lines waits for the next 1/16 line and plays there", "[engine][live-quant]")
{
    auto e = makeEngine();
    e->liveQuant().set(true, 3); // 1/16: 48 / 48 steps = 0.25 quarter
    play(*e);
    for (int i = 0; i < 34; ++i)
        block(*e);
    CHECK(e->context().playing);
    const int before = e->router().hits(0);
    press(*e, 0, 100);
    block(*e); // block 35: PPQ ~0.10: past the 25 ms late window after line 0, so it waits for 0.25
    CHECK(e->liveQuant().waiting() == 1);
    CHECK(e->router().hits(0) == before);
    for (int i = 0; i < 45; ++i)
        block(*e); // through block 80
    CHECK(e->liveQuant().waiting() == 1);
    CHECK(e->router().hits(0) == before);
    // The line 0.25 quarter falls in block 86 (0.25 / (64 frames × 120 BPM / 60 / 44100)): frame 8 of it.
    int hitBlock = -1, hitFrame = -1;
    for (int b = 81; b < 95; ++b)
    {
        block(*e);
        for (const auto& ev : e->router().blockEvents())
            if (ev.source == engine::notes::NoteSource::Pad && ev.kind == engine::notes::NoteKind::On && ev.pad == 0)
            {
                hitBlock = b;
                hitFrame = ev.frame;
            }
    }
    CHECK(hitBlock == 86);
    CHECK(hitFrame == 8);
    CHECK(e->router().hits(0) == before + 1);
    CHECK(e->liveQuant().waiting() == 0);
}

TEST_CASE("live quant: a press within 25 ms after a line takes that line at once; OFF and stopped play at once",
          "[engine][live-quant]")
{
    auto e = makeEngine();
    e->liveQuant().set(true, 3);
    play(*e);
    const int before = e->router().hits(0);
    // Block 2 starts ~6 ms after PPQ 0: inside the 25 ms window of line 0 → plays in this block (recorded on line 0).
    block(*e);
    block(*e);
    press(*e, 0, 100);
    block(*e);
    CHECK(e->liveQuant().waiting() == 0);
    CHECK(e->router().hits(0) == before + 1);
    bool recordedOnLine = false;
    for (const auto& ev : e->router().blockEvents())
        if (ev.kind == engine::notes::NoteKind::On && ev.pad == 0)
            recordedOnLine = ev.frame == 0 && ev.recordFrames <= 0; // played now, recorded back on line 0
    CHECK(recordedOnLine);

    // OFF: a press sounds in its own block.
    e->liveQuant().set(true, 0);
    for (int i = 0; i < 40; ++i)
        block(*e);
    const int mid = e->router().hits(0);
    press(*e, 0, 90);
    block(*e);
    CHECK(e->router().hits(0) == mid + 1);
    CHECK(e->liveQuant().waiting() == 0);

    // Stopped: a press sounds at once too.
    e->liveQuant().set(true, 3);
    e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 0.0});
    block(*e);
    block(*e);
    const int stopped = e->router().hits(0);
    press(*e, 0, 80);
    block(*e);
    CHECK(e->router().hits(0) == stopped + 1);
    CHECK(e->liveQuant().waiting() == 0);
}

namespace
{
// Track 0's pad 0 On / Off events of the next `blocks` blocks, in the order the router applied them, as
// (+1 On / -1 Off, absolute frame).
std::vector<std::pair<int, long>> padNotes(Engine& e, int blocks, long& frame)
{
    std::vector<std::pair<int, long>> out;
    for (int i = 0; i < blocks; ++i, frame += kBlockFrames)
    {
        block(e);
        for (const auto& ev : e.router().blockEvents())
            if (ev.track == 0 && (ev.kind == engine::notes::NoteKind::On || ev.kind == engine::notes::NoteKind::Off))
                out.emplace_back(ev.kind == engine::notes::NoteKind::On ? 1 : -1, frame + ev.frame);
    }
    return out;
}
} // namespace

TEST_CASE("live quant: a press lifted before its line still plays there, its lift after it", "[engine][live-quant]")
{
    auto e = makeEngine();
    e->liveQuant().set(true, 3);
    play(*e);
    for (int i = 0; i < 34; ++i)
        block(*e);
    const int before = e->router().hits(0);
    press(*e, 0, 100);
    block(*e);
    CHECK(e->liveQuant().waiting() == 1);
    CHECK(e->router().hits(0) == before);
    press(*e, 0, 0); // lift: a short tap, before its line
    long frame = 0;
    const auto notes = padNotes(*e, 60, frame);
    CHECK(e->liveQuant().waiting() == 0);
    CHECK(e->router().hits(0) == before + 1);
    REQUIRE(notes.size() == 2);
    CHECK(notes[0].first == 1); // the note first, then its lift: the router never sees the Off before the On
    CHECK(notes[1].first == -1);
    CHECK(notes[1].second >= notes[0].second);
    CHECK(notes[1].second - notes[0].second <= 2 * kBlockFrames); // about as long as the tap
}

TEST_CASE("live quant: a re-press on the same line replaces the lifted press",
          "[engine][live-quant]")
{
    auto e = makeEngine();
    e->liveQuant().set(true, 5); // 1/8: room for two presses before one line
    play(*e);
    for (int i = 0; i < 40; ++i)
        block(*e);
    press(*e, 0, 100);
    block(*e);
    press(*e, 0, 0);
    block(*e);
    press(*e, 0, 110);
    block(*e);
    CHECK(e->liveQuant().waiting() == 1);
    int ons = 0, offs = 0;
    for (int i = 0; i < 600; ++i)
    {
        block(*e);
        for (const auto& ev : e->router().blockEvents())
            if (ev.pad == 0 && ev.kind == engine::notes::NoteKind::On)
            {
                ++ons;
                CHECK(ev.velocity == 110);
            }
            else if (ev.track == 0 && ev.kind == engine::notes::NoteKind::Off)
                ++offs;
        if (i == 100)
            press(*e, 0, 0); // the held press's own lift (before its line: its Off follows the note by the tap's length)
    }
    CHECK(ons == 1);
    CHECK(offs == 1); // the replaced press's lift is not played either
    CHECK(e->liveQuant().waiting() == 0);
}

TEST_CASE("live quant: a TOGGLE tap plays on its line and the next tap releases it", "[engine][live-quant]")
{
    auto e = makeEngine();
    e->router().setTrackParam(0, 0, engine::notes::TrackField::TriggerMode,
                              static_cast<float>(model::TriggerMode::Toggle));
    e->liveQuant().set(true, 3);
    play(*e);
    for (int i = 0; i < 34; ++i)
        block(*e);
    long frame = 0;
    press(*e, 0, 100);
    auto notes = padNotes(*e, 1, frame);
    press(*e, 0, 0); // a TOGGLE lift: the note stays latched
    const auto more = padNotes(*e, 60, frame);
    notes.insert(notes.end(), more.begin(), more.end());
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].first == 1);
    press(*e, 0, 100); // the next tap releases it
    const auto release = padNotes(*e, 60, frame);
    press(*e, 0, 0);
    padNotes(*e, 2, frame);
    REQUIRE(release.size() == 1);
    CHECK(release[0].first == -1);
    CHECK(e->liveQuant().waiting() == 0);

    // A second tap before the first one's line: the note plays on its line and is released right after it.
    press(*e, 0, 100);
    auto quick = padNotes(*e, 1, frame);
    press(*e, 0, 0);
    padNotes(*e, 1, frame);
    press(*e, 0, 100);
    const auto rest = padNotes(*e, 60, frame);
    quick.insert(quick.end(), rest.begin(), rest.end());
    REQUIRE(quick.size() == 2);
    CHECK(quick[0].first == 1);
    CHECK(quick[1].first == -1);
}

TEST_CASE("live quant: STOP plays the waiting presses at once, their lifts after them", "[engine][live-quant]")
{
    auto e = makeEngine();
    e->liveQuant().set(true, 5);
    play(*e);
    for (int i = 0; i < 40; ++i)
        block(*e);
    const int before = e->router().hits(0);
    press(*e, 0, 100);
    block(*e);
    press(*e, 0, 0);
    block(*e);
    REQUIRE(e->liveQuant().waiting() == 1);
    REQUIRE(e->router().hits(0) == before);
    e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 0.0});
    long frame = 0;
    const auto notes = padNotes(*e, 3, frame);
    CHECK(e->liveQuant().waiting() == 0);
    REQUIRE(notes.size() == 2);
    CHECK(notes[0].first == 1);
    CHECK(notes[1].first == -1);
}

TEST_CASE("live quant: a full block cannot lose a tap or its release", "[engine][live-quant]")
{
    using namespace engine::notes;
    const int room = GENERATE(2, 1, 0);
    CAPTURE(room);
    // The 48 incoming keyboard notes and 14–16 sequencer steps leave room for both events, one or neither.
    model::Pattern pattern;
    for (int t = room; t < base::kTracks; ++t)
        pattern.cells[t][1].trig = model::Trig::Full;
    std::unique_ptr<const engine::seq::PatternData, decltype(&engine::seq::destroyPattern)> data(
        engine::seq::buildPattern(pattern), &engine::seq::destroyPattern);
    auto e = makeEngine();
    e->sequencer().install(0, 0, data.get());
    e->liveQuant().set(true, 3);
    auto& router = e->router();
    play(*e);
    for (int i = 0; i < 34; ++i)
        block(*e);
    press(*e, 0, 100);
    const auto id = router.lastNoteId();
    press(*e, 0, 0);
    for (int i = 34; i < 85; ++i)
        block(*e);
    REQUIRE(e->liveQuant().waiting() == 1);
    for (int i = 0; i < NoteRouter::kMaxLiveEvents; ++i)
    {
        LiveNote n;
        n.velocity = 99;
        n.key = static_cast<std::uint8_t>(36 + i);
        n.track = 1;
        REQUIRE(router.pushLive(n));
    }
    int ons = 0, offs = 0;
    for (int i = 0; i < 3; ++i)
    {
        block(*e); // line at frame 8, then the first available frame, then no duplicates
        for (const auto& event : router.blockEvents())
            if (event.source == NoteSource::Pad && event.noteId == id)
            {
                CHECK(event.frame == (i == 0 ? 8 : 0));
                if (event.kind == NoteKind::On)
                    ++ons;
                if (event.kind == NoteKind::Off)
                {
                    CHECK(ons == 1);
                    ++offs;
                }
            }
        CHECK(ons == (i == 0 && room == 0 ? 0 : 1));
        CHECK(offs == (i == 0 && room < 2 ? 0 : 1));
    }
    CHECK(e->liveQuant().waiting() == 0);
}

TEST_CASE("live quant: a full block can delay a gated release across STOP without replaying the hit",
          "[engine][live-quant]")
{
    using namespace engine::notes;
    constexpr int frames = 22050;
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(
        dsp::allocateSampleBuffer(frames, 1, base::kEngineRate));
    REQUIRE(sample != nullptr);
    std::fill_n(dsp::writableChannel(sample.get(), 0), frames, 0.25f);
    auto e = makeEngine();
    dsp::retain(sample.get());
    e->setSample(0, 0, sample.get());
    auto& router = e->router();
    router.setTrackParam(0, 0, TrackField::TriggerMode, static_cast<float>(model::TriggerMode::Gate));
    e->liveQuant().set(true, 3);
    play(*e);
    for (int i = 0; i < 34; ++i)
        block(*e);
    press(*e, 0, 100);
    block(*e);
    press(*e, 0, 0);
    block(*e);
    REQUIRE(e->liveQuant().waiting() == 1);
    e->transport().command({engine::TransportCmd::Stop, 0.0});
    // Only the attack fits on STOP. Keep the next block full as well.
    NoteEvent other;
    other.kind = NoteKind::Off;
    other.source = NoteSource::Sequencer;
    other.track = 1;
    float peak = 0.0f;
    for (int room : {1, 0})
    {
        for (int i = 0; i < NoteRouter::kMaxEvents - room; ++i)
        {
            other.noteId = router.newNoteId();
            REQUIRE(router.push(other));
        }
        peak = std::max(peak, block(*e));
        CHECK(e->liveQuant().waiting() == 1);
    }
    long frame = 0;
    const auto notes = padNotes(*e, 2, frame);
    for (int i = 0; i < 120; ++i)
        block(*e);
    CHECK(block(*e) == 0.0f);
    CHECK(peak > 0.0f);
    CHECK(router.hits(0) == 1);
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].first == -1);
    CHECK(notes[0].second == 0);
    CHECK(e->liveQuant().waiting() == 0);
}

TEST_CASE("live quant: keyboard events keep their order around a pad tap", "[engine][live-quant]")
{
    using namespace engine::notes;
    auto e = makeEngine();
    auto& router = e->router();
    e->liveQuant().set(true, 3);
    play(*e);
    for (int i = 0; i < 34; ++i)
        block(*e);

    // No pad, then an attack between two keys, then just its lift between two more keys.
    for (int i = 0; i < 3; ++i)
    {
        REQUIRE(router.pushMidi(1, 0, 48, 0, 0, 100, 0));
        const auto first = router.lastNoteId();
        if (i != 0)
            press(*e, 0, i == 1 ? 100 : 0);
        REQUIRE(router.pushMidi(2, 0, 52, 0, 0, 100, 0));
        const auto second = router.lastNoteId();
        block(*e);
        const auto events = router.blockEvents();
        REQUIRE(events.size() == 2);
        CHECK(events[0].noteId == first);
        CHECK(events[1].noteId == second);
        CHECK(e->liveQuant().waiting() == (i == 0 ? 0 : 1));
    }
    long frame = 0;
    const auto notes = padNotes(*e, 60, frame);
    REQUIRE(notes.size() == 2);
    CHECK(notes[0].first == 1);
    CHECK(notes[1].first == -1);
    CHECK(notes[0].second < notes[1].second);
}
