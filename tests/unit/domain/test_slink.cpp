#include "domain/Slink.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"
#include <catch_amalgamated.hpp>

namespace
{
using namespace domain::slink;
using Slot = model::LockSlot;

TEST_CASE("Slink: CLAP pitch labels include octave and sharps", "[slink]")
{
    CHECK(midiPitch("C-1") == 0);
    CHECK(midiPitch("F#3") == 54);
    CHECK(midiPitch("A4") == 69);
    CHECK(midiPitch("G9") == 127);
    CHECK(midiPitch("G#9") == -1);
    CHECK(midiPitch("C4x") == -1);
    CHECK(midiPitch("0") == -1);
}

TEST_CASE("Slink: advance before clock, gated slides, timing, dynamics, per-pattern undo", "[slink]")
{
    auto project = model::newProject();
    auto& scene = project->scenes[0];
    auto& track = scene.tracks[0];
    track.type = model::TrackType::Plugin;
    track.seq.transpose = 2;
    track.seq.offset = 9;
    track.midi.notes[1] = 7;
    auto& original = scene.patterns[0];
    original.cells[1][0].trig = model::Trig::Full;
    original.cells[0][2].trig = model::Trig::Full;
    original.setLock({0, 0, Slot::Volume, 74});
    const auto before = original;
    auto copy = std::make_unique<model::Pattern>(before);
    Score score;
    score.count = 4;
    score.swing = 0.625;
    score.precise = true;
    score.steps[0] = {44, true, false, false};
    score.steps[1] = {36, true, true, true, 15};
    score.steps[2] = {50, false, false, false, -3};
    score.steps[3] = {40, false, false, false};
    auto r = print(*copy, track, 0, 16, 25, score, {});
    REQUIRE(r.error.empty());
    CHECK(r.written == 12);
    CHECK(r.replaced == 1);
    CHECK(copy->cells[0][0].velocity == 127);
    CHECK(copy->cells[0][1].velocity == 80);
    CHECK(copy->cells[0][1].offset == 8);
    CHECK(copy->cells[0][2].empty());
    CHECK(copy->cells[1] == before.cells[1]);
    auto value = [&](int step, Slot slot) {
        const auto* l = copy->lock(step, 0, slot);
        REQUIRE(l != nullptr);
        return l->value;
    };
    CHECK(value(0, Slot::Volume) == 74);
    CHECK(value(0, Slot::MidiNote) == 34);
    CHECK(value(0, Slot::Note2) == 0);
    CHECK(value(0, Slot::MidiLength) > 1.25);
    CHECK(value(1, Slot::MidiLength) == 0.375);
    CHECK(value(1, Slot::Offset) == 8);
    CHECK(value(1, Slot::PitchBend) == -96);
    CHECK(128 * value(1, Slot::Cc2P5) + value(1, Slot::Cc2P6) - 1 == 36 * 128 + 15);
    CHECK(value(15, Slot::MidiNote) == 42);
    edit::CommandBus bus(std::move(project));
    REQUIRE(bus.execute(edit::makeExchange("SLINK EXPORT", edit::patternSlot(base::SceneIndex {0}, base::PatternIndex {0}),
                                           std::move(copy))));
    CHECK(scene.patterns[1].cells[0][0].empty());
    REQUIRE(bus.undo());
    CHECK(scene.patterns[0] == before);
    REQUIRE(bus.redo());
    CHECK(scene.patterns[0].cells[0][0].velocity == 127);
}

TEST_CASE("Slink: merge once, no overwrite and no silent loss on a dense clock", "[slink]")
{
    model::Pattern p;
    model::Track tr;
    Score score;
    score.count = 2;
    score.steps[0] = score.steps[1] = {50, true, true, true};
    p.cells[0][0] = {model::Trig::Full, 62};
    auto r = print(p, tr, 0, 16, 0, score, {.merge = true, .once = true, .accents = false, .slides = false});
    CHECK(r.written == 1);
    CHECK(r.skipped == 1);
    CHECK(p.cells[0][0].velocity == 62);
    CHECK(p.cells[0][1].velocity == 80);
    CHECK(p.cells[0][2].empty());
    score.division = 7;
    CHECK_FALSE(print(p, tr, 0, 16, 0, score, {}).error.empty());
    p.loops.rate[0] = model::TrackRate::ThirtySecond;
    CHECK(print(p, tr, 0, 16, 0, score, {}).written == 16);
}
}

TEST_CASE("Slink: 32 steps, 8-step resets, short gates and controller conflicts", "[slink]")
{
    model::Pattern p;
    p.length = 32;
    model::Track tr;
    Score score;
    score.count = 32;
    for (int i = 0; i < score.count; ++i)
        score.steps[static_cast<std::size_t>(i)] = {40 + i, true, false, false};
    score.resetBars = 1;
    auto r = print(p, tr, 0, 32, 0, score, {});
    REQUIRE(r.written == 32);
    REQUIRE(p.lock(16, 0, Slot::MidiNote));
    CHECK(p.lock(16, 0, Slot::MidiNote)->value == 41);
    score.resetBars = 0;
    score.gate = 0.1;
    r = print(p, tr, 0, 32, 0, score, {});
    REQUIRE(r.rounded);
    CHECK(p.lock(16, 0, Slot::MidiNote)->value == 57);
    CHECK(p.lock(31, 0, Slot::MidiNote)->value == 40);
    CHECK(p.lock(31, 0, Slot::MidiLength)->value == 0.25);
    score.count = 8;
    score.precise = true;
    r = print(p, tr, 0, 32, 0, score, {.once = true});
    REQUIRE(r.written == 8);
    CHECK(p.cells[0][8].empty());
    p.setLock({0, 0, Slot::Cc2P4, 17});
    CHECK_FALSE(print(p, tr, 0, 32, 0, score, {}).error.empty());
}
