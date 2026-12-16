// LIVE QUANTIZE (engine/seq/LiveQuant): live pad presses play on the transport's grid while it runs — a press
// between lines waits for the next one, a press just after a line (≤ kLateMs) takes that line and plays at once, a
// press lifted before its line sounds nothing, and stopped / OFF presses sound at once.
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>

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

void block(Engine& e)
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

TEST_CASE("live quant: a press lifted before its line sounds nothing; a re-press replaces it", "[engine][live-quant]")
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
    press(*e, 0, 0); // lift
    block(*e);
    CHECK(e->liveQuant().waiting() == 0);
    for (int i = 0; i < 60; ++i)
        block(*e);
    CHECK(e->router().hits(0) == before);

    // Re-press on the same pad: the newer press is the one that plays.
    for (int i = 0; i < 10; ++i)
        block(*e);
    press(*e, 0, 100);
    block(*e);
    CHECK(e->liveQuant().waiting() == 1);
    press(*e, 0, 0);
    block(*e);
    press(*e, 0, 110);
    block(*e);
    CHECK(e->liveQuant().waiting() == 1);
    int notes = 0;
    for (int i = 0; i < 100; ++i)
    {
        block(*e);
        for (const auto& ev : e->router().blockEvents())
            if (ev.kind == engine::notes::NoteKind::On && ev.pad == 0)
            {
                ++notes;
                CHECK(ev.velocity == 110);
            }
    }
    CHECK(notes == 1);
    CHECK(e->liveQuant().waiting() == 0);
}
