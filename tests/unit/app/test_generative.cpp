// GENERATE and SEQUENCE use the same track, pattern, settings and edit history.
#include "app/ModelParamSource.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/track/TrackShared.h"
#include "edit/CommandBus.h"
#include "engine/seq/Generative.h"
#include "gui/core/Shell.h"
#include "gui/screens/Screens.h"
#include "gui/screens/sequence/GenerateView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "model/GenerateKit.h"
#include "model/Project.h"
#include "params/Params.h"
#include "unit/engine/SeqRig.h"

#include <cmath>

#include <catch_amalgamated.hpp>

namespace
{
struct GenerateArea
{
    edit::CommandBus bus;
    app::SettingsValues settings;
    app::AppContext ctx;
    app::track::Shared shared{ctx};
    app::UiRouter router;
    model::Scene& scene = const_cast<model::Project&>(bus.project()).scenes[0];
    model::Pattern& pat = scene.patterns[0];
    model::GenerativeSettings& gen = scene.tracks[0].seq.gen;

    GenerateArea()
    {
        ctx.bus = &bus;
        ctx.settings = &settings;
        app::track::registerSequence(router, shared);
        gen.enabled = true;
        pat.length = 16;
    }
    const gui::screens::GenerateView& preview()
    {
        return *static_cast<const gui::screens::GenerateView*>(router.view("generate"));
    }
};
} // namespace

TEST_CASE_METHOD(GenerateArea, "GENERATE writes only the played bars and undoes separately from RATE",
                 "[app][generative]")
{
    settings.set("seq.barMode", 0, 0);
    pat.length = 128;
    gen.length = 0;
    pat.cells[0][65].trig = model::Trig::Full;
    pat.setLock({65, 0, model::LockSlot::Volume, 77.0});
    double now = 10;
    bus.setClock([&] { return now; });
    REQUIRE(router.command({"seq.rate", 0, 4, 0}));
    const auto before = pat;
    now += 500;
    const auto& v = preview();
    CHECK(v.patternLength == 64);
    CHECK(v.added.count() == 4);
    CHECK(v.gated.none());
    REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
    CHECK(pat.length == 128);
    CHECK(pat.cells[0][65] == before.cells[0][65]);
    CHECK(pat.locks == before.locks);
    for (std::size_t i = 0; i < 128; ++i)
        CHECK(! pat.cells[0][i].empty() == (i == 65 || (i < 64 && i % 16 == 0)));
    REQUIRE(bus.undo());
    CHECK(pat == before);
    REQUIRE(bus.undo());
    CHECK(pat.loops.rate[0] == model::TrackRate::Sixteenth);
}

TEST_CASE_METHOD(GenerateArea, "GENERATE previews and writes the same eight bars of RANDOM HALF", "[app][generative]")
{
    settings.set("seq.barMode", 0, 1);
    pat.length = 128;
    gen.cell = model::kGenCellRandom;
    gen.part = model::GenPart::Half;
    gen.length = 0;
    gen.hits = 32;
    gen.woggle = 85;
    gen.burst = 100;
    gen.rate = 0;
    pat.loops.rate[0] = model::TrackRate::ThirtySecond;
    const bool conditional = GENERATE(false, true);
    if (conditional)
    {
        scene.tracks[0].seq.condition = 2; // !1ST
        for (int i = 1; i < pat.length; i += 2)
            pat.setLock({static_cast<std::uint8_t>(i), 0, model::LockSlot::Condition, 1.0}); // 1ST
    }
    const auto v = preview();
    REQUIRE(v.loopLength == 128);
    REQUIRE(v.output.any());
    if (conditional)
        CHECK(v.output.count() < v.added.count());
    const auto steps = *static_cast<const gui::screens::SequenceView*>(router.view("sequence"));
    const auto spec = engine::seq::specFrom(gen);
    REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
    const auto origin = engine::seq::GenClock::at(0, 0.125);
    for (int i = 0; i < 128; ++i)
    {
        CAPTURE(i);
        const auto s = static_cast<std::size_t>(i);
        const auto d = engine::seq::decide(spec, false, i, 128, origin.advance(i), 0, 0);
        // Conditions silence notes on this pass. They leave the underlying rhythm and its saved repeats intact.
        const bool sounds = d.hit && (! conditional || i % 2 == 1);
        CHECK(v.added[s] == d.hit);
        CHECK(v.output[s] == sounds);
        CHECK((steps.cells[s].kind == gui::StepKind::Full) == d.hit);
        CHECK(pat.cells[0][s].empty() == ! d.hit);
        if (i < v.wheelSteps)
            CHECK(((v.partMasks[3] >> i) & 1u) == d.hit);
        if (! d.hit)
            continue;
        CHECK(v.stepVel[s] == (sounds ? d.velocity : 0));
        CHECK(pat.cells[0][s].velocity == d.velocity);
        CHECK(v.stepBurst[s] == (sounds ? d.burst : 0));
        const auto* lock = pat.lock(i, 0, model::LockSlot::RetriggerCount);
        CHECK((lock ? static_cast<int>(lock->value) : 0) == d.burst);
    }
}

TEST_CASE_METHOD(GenerateArea, "Woggle scope repeats samples but only marks each edge once", "[app][generative]")
{
    gen.woggle = gen.burst = 100;
    for (int rate = 0; rate < engine::seq::kGenRates; ++rate)
    {
        gen.rate = rate;
        const auto& v = preview();
        const auto spec = engine::seq::specFrom(gen);
        const int width = v.kTraceSamples / v.traceWindowSteps;
        for (int i = 0; i < v.kTraceSamples; ++i)
        {
            CAPTURE(rate, i);
            const auto s = static_cast<std::size_t>(i);
            const auto sample = engine::seq::woggleAt(spec, v.effectiveLength, i / width, 0, 0);
            CHECK(v.traceStepped[s] == sample.stepped);
            CHECK(v.traceWoggled[s] == sample.woggled);
            CHECK(v.traceTick[s] == (i % width == 0 && sample.clockEdge));
            CHECK(v.traceBurst[s] == (i % width == 0 ? sample.burstRatchet : 0));
        }
    }
}

TEST_CASE_METHOD(GenerateArea, "GENERATE rejects step edits outside the displayed loop", "[app][generative]")
{
    pat.length = 12;
    pat.loops.start[0] = 2;
    pat.loops.length[0] = 6;
    pat.cells[0][9].trig = model::Trig::Full;
    pat.setLock({9, 0, model::LockSlot::Volume, 32.0});
    const auto before = pat;
    for (int step : {-1, 0, 1, 8, 9, 14, 128})
        CHECK_FALSE(router.command({"seq.toggleStep", 0, step, 0}));
    CHECK(pat == before);
    REQUIRE(router.command({"seq.toggleStep", 0, 2, 0}));
    CHECK_FALSE(pat.cells[0][2].empty());
}

TEST_CASE_METHOD(GenerateArea, "GENERATE separates the edit from audible notes and shows preset counts",
                 "[app][generative]")
{
    gen.route = model::GenRoute::Add;
    pat.cells[0][1].trig = model::Trig::Full;
    pat.cells[0][1].velocity = 22;
    pat.cells[0][2].trig = model::Trig::Param;
    pat.setLock({0, 0, model::LockSlot::Probability, 0.0});
    pat.setLock({4, 0, model::LockSlot::RetriggerCount, 3.0});
    pat.cells[0][5].trig = model::Trig::Half;
    pat.setLock({5, 0, model::LockSlot::RetriggerCount, 2.0});
    const auto& v = preview();
    CHECK(v.added[0]);
    CHECK_FALSE(v.output[0]);
    CHECK(v.output[1]);
    CHECK(v.stepVel[1] == 22);
    CHECK(v.param[2]);
    CHECK_FALSE(v.output[2]);
    CHECK(v.stepBurst[4] == 3);
    CHECK(v.stepBurst[5] == 2);
    gen.cell = 7; // BEMBE
    const auto& preset = preview();
    const auto* badge = static_cast<const gui::screens::SequenceView*>(router.view("sequence"));
    REQUIRE(badge);
    CHECK(preset.cellName == "BEMBE");
    CHECK(preset.liveHits == 7);
    CHECK(preset.effectiveLength == 12);
    CHECK(badge->genCell == preset.cellName);
    CHECK(badge->genHits == preset.liveHits);
    CHECK(badge->genLength == preset.effectiveLength);
    CHECK(preset.added[2]);
    CHECK(preset.output[2]);
}

TEST_CASE_METHOD(GenerateArea, "GENERATE and STEP agree on offsets and repeat overrides", "[app][generative]")
{
    auto& seq = scene.tracks[0].seq;
    seq.offset = 6;
    seq.retriggerCount = 5;
    gen.burst = 100;
    pat.cells[0][0].retrig = 3;
    pat.setLock({0, 0, model::LockSlot::RetriggerSpeed, 1.0});
    pat.setLock({4, 0, model::LockSlot::RetriggerCount, 1.0});
    pat.setLock({4, 0, model::LockSlot::Offset, 0.0});
    const auto& v = preview();
    const auto& step = *static_cast<const gui::screens::SequenceView*>(router.view("sequence"));
    CHECK(v.stepBurst[0] == 3);
    CHECK(step.cells[0].retrigCount == 3);
    CHECK(step.cells[0].retrigSpeed == 1);
    CHECK(step.cells[0].offset48 == 6);
    CHECK(v.stepBurst[4] == 0);
    CHECK(step.cells[4].retrigCount == 1);
    CHECK(step.cells[4].offset48 == 0);
}

TEST_CASE_METHOD(GenerateArea, "GENERATE exposes only the selected modules and keeps their edits independent",
                 "[app][generative]")
{
    using hal::Control;
    using Kind = hal::ControlEvent::Kind;
    const int pattern = 0;
    app::ModelParamSource values(bus, &pattern);
    values.setFallback(&router.values());
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    int previews = 0;
    gui::Shell shell({.screens = &screens,
                      .bodies = &bodies,
                      .values = &values,
                      .commands = [&](const gui::UiCommand& c) { return router.command(c); },
                      .views = [&](std::string_view key)
                      {
                          if (key == "generate")
                              ++previews;
                          return router.view(key);
                      }});
    ctx.host = &shell;
    gui::DrawList dl;
    double now = 1000;
    auto frame = [&]
    {
        dl.clear();
        shell.frame(dl, now += 500);
    };
    auto tap = [&](int x, int y)
    {
        hal::ControlEvent e{Kind::Touch, Control::Screen, gui::touch::kDown};
        e.x = static_cast<std::int16_t>(std::lround(static_cast<float>(x) / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(static_cast<float>(y) / gui::touch::kToCanvas));
        shell.dispatch(e, now += 40);
        e.value = gui::touch::kUp;
        shell.dispatch(e, now += 20);
        frame();
    };
    auto turn = [&](Control knob, std::int16_t amount = 1)
    {
        shell.dispatch({Kind::Turn, knob, amount}, now += 40);
        frame();
    };
    auto shift = [&](bool held)
    {
        shell.dispatch({held ? Kind::Press : Kind::Release, Control::Shift, static_cast<std::int16_t>(held)},
                       now += 40);
        frame();
    };
    auto bound = [&](int knob)
    { return shell.strip().model().columns[static_cast<std::size_t>(knob - 1)].spec != nullptr; };
    pat.cells[0][0].trig = model::Trig::Full;
    pat.setLock({0, 0, model::LockSlot::RetriggerCount, 5.0});
    const auto original = std::make_unique<model::Pattern>(pat);
    REQUIRE(shell.open("track.generate"));
    frame();
    frame();
    CHECK(gen.woggle == 0);
    CHECK(preview().output.count() == 4);
    CHECK(preview().stepBurst[0] == 5);
    CHECK(bound(1));
    CHECK(bound(2));
    CHECK(bound(3));
    CHECK_FALSE(bound(4));
    CHECK_FALSE(bound(5));
    CHECK_FALSE(bound(6));

    SECTION("Knobs see the latest controls between frames without rebuilding the rhythm")
    {
        previews = 0;
        frame();
        CHECK(previews == 1);
        previews = 0;
        gen.cell = 7; // fixed rhythm, even before the next frame
        shell.dispatch({Kind::Turn, Control::Knob1, 1}, now += 1);
        CHECK(gen.hits == 4);
        CHECK(gen.cell == 8);
        gen.cell = 0;
        for (int i = 0; i < 8; ++i)
            shell.dispatch({Kind::Turn, Control::Knob2, 1}, now += 1);
        CHECK(gen.hits == 12);
        CHECK(previews == 0);
        frame();
        CHECK(previews == 1);
        CHECK(preview().output.count() == 12);
    }

    SECTION("BAR uses the current pattern length before the next surface update")
    {
        pat.length = 32;
        tap(65, 590);
        REQUIRE(shell.state().bars.shown() == 1);
        tap(145, 590);
        CHECK(pat.cells[0][16].trig == model::Trig::Full);
        CHECK(pat.cells[0][0].trig == model::Trig::Full);
        tap(65, 590);
        CHECK(shell.state().bars.shown() == 0);
        REQUIRE(bus.undo());
        pat.length = original->length;
    }

    SECTION("GROOVE keeps the patch while browsing Zularic and printing a cycle")
    {
        tap(840, 460); // Woggle
        tap(1120, 406); // patch SLIDE
        tap(1210, 406); // FREE
        tap(1004, 242); // GROOVE
        REQUIRE(gen.groove);
        tap(1120, 406); // the hidden jacks no longer take touches
        tap(1210, 406);
        CHECK(gen.toSlide);
        CHECK(gen.slide == model::GenSlide::Free);
        turn(Control::Knob5, 45);
        REQUIRE(gen.woggle > 0);
        const auto saved = gen;
        tap(530, 234); // show Zularic too
        tap(66, 242);  // LIBRARY
        CHECK(bound(5)); // browsing does not reassign the knobs
        tap(1170, 234); // back without removing Woggle
        CHECK(bound(5));
        CHECK(gen == saved);
        tap(66, 242);
        tap(860, 300); // SON
        CHECK(bound(5));
        REQUIRE(gen.cell == 1);
        CHECK(gen.groove);
        CHECK(gen.woggle == saved.woggle);
        tap(840, 242); // PATCH
        CHECK_FALSE(gen.groove);
        tap(1120, 298); // fixed HITS is inert
        CHECK(gen.toHits);
        CHECK(gen.toSlide);
        tap(1004, 242); // GROOVE
        const auto before = gen;
        const auto v = preview();
        CHECK(v.groove);
        CHECK(v.output.count() == 5);
        CHECK(v.partMasks[0] == model::kGenRhythms[0].hits);
        CHECK(v.stepTiming[0] == 0);
        CHECK(v.liveSlide == 0);
        tap(910, 180); // WRITE STEPS
        REQUIRE(gen.woggle == 0);
        CHECK(gen.groove);
        for (std::size_t s = 0; s < 16; ++s)
        {
            const auto& c = pat.cells[0][s];
            CHECK(v.output[s] == ! c.empty());
            if (! c.empty())
            {
                CHECK(c.velocity == v.stepVel[s]);
                CHECK(c.offset == std::lround(static_cast<double>(v.stepTiming[s]) / engine::seq::kGenDriftPerOffset));
            }
        }
        REQUIRE(bus.undo());
        CHECK(gen == before);
    }

    SECTION("FUNKY ROLL preserves old bursts until the first edit and undo restores the sound")
    {
        gen.burst = 42;
        frame();
        CHECK(preview().legacyBurst);
        turn(Control::Knob4);
        CHECK(gen.burst == 0);
        CHECK(gen.roll == 43);
        REQUIRE(bus.undo());
        frame();
        CHECK(gen.burst == 42);
        CHECK(gen.roll == 0);
        tap(1000, 476);
        CHECK(gen.burst == 0);
        CHECK(gen.roll == 50);
        tap(1000, 476);
        tap(1000, 476);
        tap(1000, 476);
        CHECK(gen.roll == 0);
        CHECK(bound(4));
    }

    SECTION("Plain controls and hidden knobs")
    {
        const auto initial = gen;
        turn(Control::Knob4);
        turn(Control::Knob5);
        turn(Control::Knob6);
        shift(true);
        turn(Control::Knob1);
        turn(Control::Knob3);
        turn(Control::Knob6);
        shift(false);
        tap(334, 230); // no hidden CELL arrow
        CHECK(gen == initial);
        CHECK_FALSE(bus.canUndo());
        tap(580, 300);
        tap(386, 387);
        tap(580, 474);
        CHECK(gen.hits == 5);
        CHECK(gen.length == 15);
        CHECK(gen.rotate == 1);
    }

    SECTION("Add Zularic first, combine with modulation, remove each and undo")
    {
        const auto initial = gen;
        tap(835, 290);
        CHECK(bound(4));
        CHECK_FALSE(bound(5));
        CHECK(gen == initial);
        tap(1180, 490); // RANDOM
        CHECK(gen.cell == model::kGenCellRandom);
        shift(true);
        CHECK(bound(5)); // RANDOM has a seed even without Woggle
        CHECK(bound(6));
        turn(Control::Knob5);
        shift(false);
        tap(1180, 355); // BEMBE
        tap(470, 350);  // ECHO
        CHECK(gen.cell == 7);
        CHECK(gen.part == model::GenPart::Echo);
        REQUIRE(shell.strip().model().columns[0].spec->label == "CELL");
        turn(Control::Knob1);
        CHECK(gen.cell == 8);
        CHECK(gen.hits == initial.hits);
        turn(Control::Knob1, -1);
        const auto rhythm = gen;
        tap(1170, 234);
        REQUIRE(bound(5));
        REQUIRE(bound(6));
        CHECK(gen == rhythm);
        turn(Control::Knob5);
        turn(Control::Knob2);
        shift(true);
        CHECK(shell.strip().model().columns[2].spec->label == "INPUT");
        CHECK(shell.strip().model().columns[5].spec->label == "CLOCK");
        shift(false);
        const auto combined = gen;
        REQUIRE(gen.woggle > 0);
        REQUIRE(gen.roll > 0);
        tap(1170, 234);
        CHECK(gen == rhythm);
        CHECK_FALSE(bound(5));
        REQUIRE(bus.undo());
        frame();
        CHECK(bound(5));
        CHECK(gen == combined);
        REQUIRE(bus.redo());
        frame();
        CHECK_FALSE(bound(5));
        REQUIRE(bus.undo());
        frame();
        tap(530, 234);
        CHECK(bound(4)); // Woggle alone puts FUNKY ROLL here
        CHECK(bound(5));
        CHECK(gen.cell == 0);
        CHECK(gen.part == model::GenPart::Body);
        CHECK(gen.seed == 1);
        CHECK(gen.woggle == combined.woggle);
        CHECK(gen.roll == combined.roll);
        REQUIRE(bus.undo());
        CHECK(gen == combined);
    }

    SECTION("A project change clears panel choices, and turning through zero keeps the active knob")
    {
        gen.woggle = 1;
        frame();
        turn(Control::Knob5, -1);
        CHECK(gen.woggle == 0);
        CHECK(bound(5));
        turn(Control::Knob5);
        CHECK(gen.woggle == 1);
        tap(530, 234);
        CHECK(bound(4));
        const auto old = bus.replaceProject(model::newProject());
        frame();
        CHECK_FALSE(bound(4));
        CHECK_FALSE(bound(5));
        tap(100, 176);
        const auto& fresh = bus.project().scenes[0].tracks[0].seq.gen;
        CHECK(fresh.enabled);
        CHECK(fresh.woggle == 0);
        CHECK(fresh.burst == 0);
        CHECK(preview().output.count() == 4);
        CHECK(pat == *original);
        return;
    }

    SECTION("Selector opens Woggle first and scope follows the selected track")
    {
        turn(Control::Selector, 3);
        shell.dispatch({Kind::Press, Control::SelectorPush, 1}, now += 40);
        frame();
        CHECK(bound(4));
        CHECK(bound(5));
        CHECK_FALSE(bus.canUndo());
        tap(530, 234);
        CHECK(bound(4));
        CHECK(bound(5));
        CHECK_FALSE(bus.canUndo());
        shell.state().selectedTrack = 2;
        frame();
        CHECK_FALSE(bound(4));
        CHECK_FALSE(bound(5));
        auto& saved = scene.tracks[1].seq.gen;
        saved.burst = 63;
        saved.part = model::GenPart::Ghost;
        frame();
        CHECK(bound(4));
        CHECK(bound(5));
        CHECK_FALSE(bus.canUndo());
        tap(1170, 234);
        CHECK(saved.burst == 0);
        CHECK(saved.part == model::GenPart::Ghost);
        CHECK_FALSE(bound(5));
        CHECK(gen.part == model::GenPart::Body);
        CHECK(gen.burst == 0);
    }
    CHECK(pat == *original);
}

TEST_CASE_METHOD(GenerateArea, "FREEZE plays printed steps until PATTERN OFF is released", "[app][generative]")
{
    gen.hits = 1;
    gen.route = model::GenRoute::Play;
    pat.cells[0][7].trig = model::Trig::Full;
    pat.midiFxOff[0] = true;
    CHECK(preview().output[0]); // manually bypassing MIDI FX keeps the generator live
    pat.printedGenerator[0] = true;
    const auto& v = preview();
    REQUIRE(v.frozen);
    const auto* controls = static_cast<const gui::screens::GenerateControls*>(router.view("generate.controls"));
    REQUIRE(controls != nullptr);
    CHECK(controls->frozen);
    CHECK(v.wheelOut == (1u << 7));
    CHECK(v.wheelGated == 0);
    CHECK(v.gated[7]); // WRITE STEPS still previews the edit
    CHECK(v.wheelVel[7] == pat.cells[0][7].velocity);
    CHECK(v.output.count() == 1);
    CHECK(v.output[7]);
    const auto* seq = static_cast<const gui::screens::SequenceView*>(router.view("sequence"));
    REQUIRE(seq != nullptr);
    CHECK_FALSE(seq->generative);
    pat.midiFxOff[0] = false;
    CHECK_FALSE(preview().frozen);
    controls = static_cast<const gui::screens::GenerateControls*>(router.view("generate.controls"));
    REQUIRE(controls != nullptr);
    CHECK_FALSE(controls->frozen);
    CHECK(preview().output[0]);
    CHECK_FALSE(preview().output[7]);
}

TEST_CASE_METHOD(GenerateArea, "GENERATE previews the original condition passes after FREEZE expands the pattern",
                 "[app][generative][condition]")
{
    pat.length = 32;
    pat.loops.conditionLength[0] = 16;
    scene.tracks[0].seq.condition = 4; // 2:2
    gen.length = 16;
    gen.hits = 1;
    const auto& v = preview();
    CHECK(v.output.count() == 1);
    CHECK(v.output[16]);
    pat.length = 24; // no longer a whole number of source passes
    CHECK(preview().output.none());
}

TEST_CASE_METHOD(GenerateArea, "GENERATE keeps wheel marks and reads only this step and track's locks",
                 "[app][generative][condition]")
{
    using model::LockSlot;
    gen.hits = 4;
    gen.length = 16;
    gen.route = model::GenRoute::Play;
    pat.cells[0][0].trig = model::Trig::Param;
    pat.cells[0][1].trig = model::Trig::Full; // gated rest
    pat.cells[0][4].trig = model::Trig::Full; // rejected by probability
    pat.setLock({0, 0, LockSlot::Volume, 64.0});
    pat.setLock({0, 0, LockSlot::Condition, 1.0}); // 1ST
    pat.setLock({0, 0, LockSlot::Probability, 100.0});
    pat.setLock({0, 0, LockSlot::RetriggerCount, 5.0});
    pat.setLock({0, 1, LockSlot::Probability, 0.0});
    pat.setLock({0, 1, LockSlot::RetriggerCount, 9.0});
    pat.setLock({1, 0, LockSlot::RetriggerCount, 7.0});
    pat.setLock({4, 0, LockSlot::Probability, 0.0});
    pat.setLock({8, 1, LockSlot::Condition, 2.0}); // !1ST on a different track
    const auto& v = preview();
    CHECK(v.wheelStored == 0x13);
    CHECK(v.wheelGated == 0x02);
    CHECK(v.wheelOut == 0x1101);
    CHECK(v.added[0]);
    CHECK(v.wheelBurst[0] == 5);
    CHECK(v.wheelBurst[1] == 0);
    CHECK(v.wheelBurst[4] == 0);
    CHECK(v.wheelBurst[8] == 0);
}

TEST_CASE_METHOD(GenerateArea, "GENERATE applies conditions and probability before and after WRITE STEPS",
                 "[app][generative][condition]")
{
    using namespace seqtest;
    gen.length = 16;
    gen.hits = 4;
    scene.tracks[0].seq.condition = 2; // !1ST
    pat.setLock({0, 0, model::LockSlot::Condition, 1.0}); // 1ST
    pat.setLock({4, 0, model::LockSlot::Condition, 0.0}); // ALWAYS
    pat.setLock({8, 0, model::LockSlot::Probability, 0.0});
    const auto& v = preview();
    CHECK(v.added.count() == 4);
    CHECK(v.output.count() == 2);
    CHECK(v.output[0]);
    CHECK(v.output[4]);
    CHECK(v.wheelOut == 0x11);
    for (bool write : {false, true})
    {
        if (write)
            REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
        Rig r;
        r.setPattern(0, 0, pat);
        r.seq.setTrackCondition(0, 0, 2);
        if (! write)
            r.seq.setGenerative(0, 0, engine::seq::specFrom(gen));
        r.clock.play();
        r.runUntilPpq(7.95);
        const auto ons = r.of(NoteKind::On, 0);
        REQUIRE(ons.size() == 4);
        CHECK(ons[0].frame == frameOf(0));
        CHECK(ons[1].frame == frameOf(1));
        CHECK(ons[2].frame == frameOf(5));
        CHECK(ons[3].frame == frameOf(7));
    }
}

TEST_CASE_METHOD(GenerateArea, "STEP edits a generated burst from its displayed count and writes the same repeats",
                 "[app][generative]")
{
    using namespace seqtest;
    using model::LockSlot;
    const int patternIndex = 0;
    app::ModelParamSource values(bus, &patternIndex);
    values.setFallback(&router.values());
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    gui::Shell shell({.screens = &screens,
                      .bodies = &bodies,
                      .values = &values,
                      .commands = [&](const gui::UiCommand& c) { return router.command(c); },
                      .views = [&](std::string_view key) { return router.view(key); }});
    if (GENERATE(false, true)) // a speed turn starts at the generated rate on a held step
    {
        gen.roll = 100;
        gen.hits = 16;
        gen.seed = 3;
        scene.tracks[0].seq.retriggerSpeed = 5;
        const auto& step = *static_cast<const gui::screens::SequenceView*>(router.view("sequence"));
        int target = 0;
        for (int i = 1; i < 16; ++i)
            if (step.cells[static_cast<std::size_t>(i)].retrigCount > 1)
                target = i;
        REQUIRE(target > 0);
        const auto speed = step.cells[static_cast<std::size_t>(target)].retrigSpeed;
        REQUIRE(speed != 5);
        REQUIRE(shell.open("track.sequence"));
        gui::DrawList frame;
        shell.frame(frame, 1000);
        shell.state().setStepKeyHeld(target + 1, true);
        frame.clear();
        shell.frame(frame, 1600);
        CHECK(shell.strip().model().columns[2].value == speed);
        shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob3, 1}, 1700);
        const auto* lock = pat.lock(target, 0, LockSlot::RetriggerSpeed);
        REQUIRE(lock != nullptr);
        CHECK(lock->value == params::spec(params::ParamId::SeqRetriggerSpeed).step(speed, 1, false));
        return;
    }
    gen.burst = 100;
    gen.hits = 2;
    gen.rate = 0;
    const auto initial = preview();
    REQUIRE(initial.stepBurst[0] > 1);
    REQUIRE(initial.stepBurst[8] > 1);
    REQUIRE(shell.open("track.sequence"));
    gui::DrawList dl;
    shell.frame(dl, 1000);
    dl.clear();
    shell.frame(dl, 1500);
    const bool held = GENERATE(false, true);
    if (held)
    {
        shell.state().setStepKeyHeld(1, true);
        shell.state().setStepKeyHeld(9, true);
    }
    else
    {
        hal::ControlEvent tap{hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kDown};
        tap.x = static_cast<std::int16_t>(100 / gui::touch::kToCanvas);
        tap.y = static_cast<std::int16_t>(225 / gui::touch::kToCanvas);
        shell.dispatch(tap, 1600);
        tap.value = gui::touch::kUp;
        shell.dispatch(tap, 1620);
    }
    dl.clear();
    shell.frame(dl, 1700);
    CHECK(shell.strip().model().columns[1].value == initial.stepBurst[held ? 8 : 0]);
    shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Shift}, 1710);
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob2, 1}, 1720);
    shell.dispatch({hal::ControlEvent::Kind::Release, hal::Control::Shift}, 1730);
    REQUIRE(pat.lock(0, 0, LockSlot::Condition));
    CHECK(pat.lock(0, 0, LockSlot::Condition)->value == 1);
    CHECK_FALSE(pat.lock(0, 0, LockSlot::RetriggerCount));
    CHECK(preview().stepBurst[0] == initial.stepBurst[0]);
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob2, 1}, 1750);
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob2, 1}, 1800);
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob3, 1}, 1850);
    const int count = initial.stepBurst[0] + 2;
    REQUIRE(pat.lock(0, 0, LockSlot::RetriggerCount));
    REQUIRE(pat.lock(0, 0, LockSlot::RetriggerSpeed));
    CHECK(pat.lock(0, 0, LockSlot::RetriggerCount)->value == count);
    CHECK(pat.lock(0, 0, LockSlot::RetriggerSpeed)->value == 3);
    CHECK(preview().stepBurst[0] == count);
    CHECK(scene.tracks[0].seq.retriggerCount == 1);
    if (held)
    {
        REQUIRE(pat.lock(8, 0, LockSlot::RetriggerCount));
        CHECK(pat.lock(8, 0, LockSlot::RetriggerCount)->value == initial.stepBurst[8] + 2);
    }
    else
        CHECK_FALSE(pat.lock(8, 0, LockSlot::RetriggerCount));

    const auto before = pat;
    for (bool write : {false, true})
    {
        if (write)
            REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
        Rig r;
        engine::seq::PerfStage perf;
        perf.setSequencer(&r.seq);
        r.perf = &perf;
        r.setPattern(0, 0, pat);
        if (! write)
            r.seq.setGenerative(0, 0, engine::seq::specFrom(gen));
        r.clock.play();
        r.runUntilPpq(1.9);
        const auto ons = r.of(NoteKind::On, 0);
        REQUIRE(ons.size() == static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i)
            CHECK(ons[static_cast<std::size_t>(i)].frame == std::llround(i * 1837.5));
    }
    REQUIRE(bus.undo());
    CHECK(pat == before);
}

TEST_CASE_METHOD(GenerateArea, "STEP targets follow the edited pattern and the sounding step values",
                 "[app][generative][step]")
{
    using hal::Control;
    using Kind = hal::ControlEvent::Kind;
    using model::LockSlot;
    int pattern = 0;
    app::ModelParamSource values(bus, &pattern);
    values.setFallback(&router.values());
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);
    int grids = 0;
    gui::Shell shell({.screens = &screens,
                      .bodies = &bodies,
                      .values = &values,
                      .commands = [&](const gui::UiCommand& c) { return router.command(c); },
                      .views = [&](std::string_view key) {
                          grids += key == "sequence";
                          return router.view(key);
                      }});
    ctx.host = &shell;
    gen.enabled = false;
    pat.length = 32;
    pat.cells[0][0] = {.trig = model::Trig::Full, .offset = -8, .retrig = 5};
    pat.cells[0][16] = {.trig = model::Trig::Full, .offset = 6, .retrig = 3};
    REQUIRE(shell.open("track.sequence"));
    gui::DrawList dl;
    auto frame = [&](double ms) {
        dl.clear();
        shell.frame(dl, ms);
    };
    frame(1000);
    frame(2000);
    hal::ControlEvent touch{Kind::Touch, Control::Screen, gui::touch::kDown};
    touch.x = 62;
    touch.y = 145;
    shell.dispatch(touch, 2010);
    touch.value = gui::touch::kUp;

    SECTION("a stationary touch wakes for the hold, even with no animation running")
    {
        frame(2020);
        CHECK_FALSE(shell.dirty(2509));
        CHECK(shell.dirty(2510));
        frame(2510);
        REQUIRE(shell.state().heldPatternStep() == 1);
        CHECK(shell.strip().model().columns[0].value == -8);
        CHECK(shell.strip().model().columns[1].value == 5);
        shell.dispatch({Kind::Turn, Control::Knob1, 1}, 2520);
        shell.dispatch({Kind::Turn, Control::Knob2, 1}, 2530);
        REQUIRE(pat.lock(0, 0, LockSlot::Offset));
        CHECK(pat.lock(0, 0, LockSlot::Offset)->value == -7);
        REQUIRE(pat.lock(0, 0, LockSlot::RetriggerCount));
        CHECK(pat.lock(0, 0, LockSlot::RetriggerCount)->value == 6);
        shell.dispatch(touch, 2540);
        CHECK(shell.state().stepHeld == 0);
    }
    SECTION("a late release cannot become a tap while the hold frame is pending")
    {
        shell.dispatch(touch, 2520);
        shell.dispatch({Kind::Turn, Control::Knob2, 1}, 2530);
        CHECK_FALSE(pat.lock(0, 0, LockSlot::RetriggerCount));
        CHECK(scene.tracks[0].seq.retriggerCount == 2);
    }
    SECTION("a touch spanning a track change does not select a step on the new track")
    {
        shell.state().selectedTrack = 2;
        shell.dispatch(touch, 2030);
        shell.dispatch({Kind::Turn, Control::Knob2, 1}, 2040);
        CHECK_FALSE(pat.lock(0, 1, LockSlot::RetriggerCount));
        CHECK(scene.tracks[1].seq.retriggerCount == 2);
    }
    auto releaseTarget = [&] {
        shell.dispatch(touch, 2030);
        frame(2050);
    };

    SECTION("visible targets wake on flash boundaries, bar changes and stop")
    {
        releaseTarget();
        CHECK_FALSE(shell.dirty(2249));
        CHECK(shell.dirty(2250));
        frame(2250);
        CHECK_FALSE(shell.dirty(2251));
        shell.state().bars.setCount(2);
        shell.state().bars.select(1);
        CHECK(shell.dirty(2260));
        frame(2260);
        CHECK_FALSE(shell.dirty(2500));
        shell.state().playing = true;
        frame(2510);
        shell.state().playing = false;
        CHECK(shell.dirty(2520));
        frame(2520);
        CHECK_FALSE(shell.dirty(2530));
    }
    SECTION("selection spans bars and one undo restores every affected offset")
    {
        releaseTarget();
        CHECK(shell.strip().model().columns[0].value == -8);
        CHECK(shell.strip().model().columns[1].value == 5);
        shell.state().bars.setCount(2);
        shell.state().bars.select(1);
        shell.dispatch({Kind::Press, Control::Step1}, 2100);
        shell.dispatch({Kind::Release, Control::Step1}, 2110);
        shell.dispatch({Kind::Turn, Control::Knob1, 1}, 2120);
        REQUIRE(pat.lock(0, 0, LockSlot::Offset));
        REQUIRE(pat.lock(16, 0, LockSlot::Offset));
        CHECK(pat.lock(0, 0, LockSlot::Offset)->value == -7);
        CHECK(pat.lock(16, 0, LockSlot::Offset)->value == 7);
        REQUIRE(bus.undo());
        CHECK_FALSE(pat.lock(0, 0, LockSlot::Offset));
        CHECK_FALSE(pat.lock(16, 0, LockSlot::Offset));
    }
    SECTION("changing tracks, scenes, patterns or projects drops targets before the next knob event")
    {
        releaseTarget();
        const auto change = GENERATE(0, 1, 2, 3);
        if (change == 0)
            shell.state().selectedTrack = 2;
        else if (change == 1)
        {
            pattern = 1;
            shell.state().pattern = 2;
        }
        else if (change == 2)
            shell.state().scene = 2;
        else
            bus.replaceProject(model::newProject());
        shell.dispatch({Kind::Turn, Control::Knob2, 1}, 2100);
        const auto& current = bus.project().scenes[static_cast<std::size_t>(shell.state().scene - 1)];
        CHECK(current.patterns[static_cast<std::size_t>(pattern)].locks.empty());
        CHECK(current.tracks[static_cast<std::size_t>(shell.state().selectedTrack - 1)].seq.retriggerCount == 2);
    }
    SECTION("SHIFT reads one grid per frame and none for an encoder turn")
    {
        releaseTarget();
        shell.dispatch({Kind::Press, Control::Shift}, 2100);
        grids = 0;
        frame(2110);
        CHECK(grids == 1);
        grids = 0;
        shell.dispatch({Kind::Turn, Control::Knob2, 1}, 2120);
        CHECK(grids == 0);
    }
}

TEST_CASE_METHOD(GenerateArea, "GENERATE labels live step routing without changing the edit", "[app][generative][step-lfo]")
{
    auto& lfo = scene.tracks[0].lfo;
    const auto before = preview();
    REQUIRE(before.outputLabel() == "OUT");
    lfo.destination = "track.mute";
    const auto& v = preview();
    CHECK(v.outputLabel() == "PRE LFO");
    CHECK(v.wheelOut == before.wheelOut);
    CHECK(v.added == before.added);
    lfo.bypass = true;
    CHECK(preview().outputLabel() == "OUT");
    lfo.bypass = false;
    lfo.depth = 0;
    CHECK(preview().outputLabel() == "OUT");
    pat.setLock({0, 0, model::LockSlot::LfoDepth, 127.0});
    CHECK(preview().outputLabel() == "PRE LFO");
    lfo.destination = "track.volume";
    CHECK(preview().outputLabel() == "OUT");
    lfo.destination2 = "seq.probability";
    lfo.depth2 = -32;
    CHECK(preview().outputLabel() == "PRE LFO");
    pat.midiFxOff[0] = true;
    CHECK(preview().outputLabel() == "PRE LFO");
    pat.printedStepLfo[0] = true;
    CHECK(preview().outputLabel() == "OUT");
    gen.enabled = false;
    CHECK(preview().outputLabel() == "PREVIEW");
}

TEST_CASE_METHOD(GenerateArea, "FUNKY ROLL preview agrees with STEP and WRITE STEPS", "[app][generative]")
{
    gen.hits = 16;
    gen.roll = 100;
    gen.seed = 3;
    pat.setLock({11, 0, model::LockSlot::RetriggerCount, 1.0});
    const auto v = preview();
    const auto& step = *static_cast<const gui::screens::SequenceView*>(router.view("sequence"));
    REQUIRE(v.rollCount > 0);
    gen.enabled = false;
    CHECK(preview().stepBurst == v.stepBurst);
    gen.enabled = true;
    CHECK(v.stepBurst[0] == 0);
    CHECK(v.stepBurst[11] == 0);
    REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
    int rolls = 0;
    for (std::size_t i = 0; i < 16; ++i)
    {
        if (v.stepBurst[i] < 2)
            continue;
        ++rolls;
        CHECK(step.cells[i].retrigCount == v.stepBurst[i]);
        const auto* speed = pat.lock(static_cast<int>(i), 0, model::LockSlot::RetriggerSpeed);
        REQUIRE(speed != nullptr);
        CHECK(step.cells[i].retrigSpeed == speed->value);
    }
    CHECK(v.rollCount == rolls);
    const int index = 0;
    app::ModelParamSource values(bus, &index);
    for (int s = 0; s < 16; ++s)
    {
        const auto* lock = pat.lock(s, 0, model::LockSlot::RetriggerSpeed);
        if (! lock)
            continue;
        const auto written = *lock;
        REQUIRE(written.rollShape != 0);
        values.setLock("seq.retriggerSpeed", 0, s + 1, 5.0f);
        REQUIRE(pat.lock(s, 0, model::LockSlot::RetriggerSpeed)->rollShape == 0);
        REQUIRE(bus.undo());
        CHECK(*pat.lock(s, 0, model::LockSlot::RetriggerSpeed) == written);
        break;
    }
}

TEST_CASE_METHOD(GenerateArea, "KIT links named generators, keeps manual choices and restores the original cells",
                 "[app][generative][kit]")
{
    using namespace model::kit;
    CHECK(identify("808 BD01.wav") == Kick);
    CHECK(identify("808DeepKick02.wav") == Kick);
    CHECK(identify("ClosedHH_11") == Closed);
    CHECK(identify("KickLoop.wav") == Off);
    CHECK(identify("SnareClap") == Off);
    scene.tracks[0].playback.sample = "sha256:3bd728377";
    CHECK(detect(bus.project(), scene.tracks[0]) == Off);
    CHECK(identify("909_SD-2.aif") == Snare);
    CHECK(identify("OH-2") == Open);
    CHECK(identify("Open Hi Hat") == Open);
    CHECK(identify("TR808_CH_12") == Closed);
    CHECK(identify("HandClap_07") == Clap);
    CHECK(identify("Dry_Shaker_15") == Shaker);
    CHECK(identify("High Tom 7") == Tom);
    CHECK(identify("Conga A") == Perc);
    CHECK(identify("Kick Kit/CHORD 01.wav") == Off);
    CHECK(identify("kick snare loop.wav") == Off);
    CHECK(identify("808") == Off);
    gen.cell = model::kGenCellRandom;
    gen.roll = 45;
    gen.groove = true;
    scene.tracks[0].playback.sample = "808_CH.wav";
    scene.tracks[1].playback.sample = "Open Hat.wav";
    scene.tracks[1].seq.gen.enabled = true;
    scene.tracks[2].playback.sample = "Kick.wav";
    scene.tracks[3].playback.sample = "Keys.wav";
    scene.tracks[3].seq.gen.enabled = true;
    scene.tracks[4].playback.sample = "Snare.wav";
    scene.tracks[4].seq.gen.enabled = true;
    scene.tracks[4].seq.gen.kitRole = Tom;
    const auto original = gen;
    const auto steps = pat;
    REQUIRE(router.command({"seq.gen.linkKit", 0, 1, 0}));
    CHECK(gen.kitRole == Auto);
    CHECK(gen.cell == model::kGenCellRandom);
    CHECK(scene.tracks[1].seq.gen.kitRole == Auto);
    CHECK(scene.tracks[2].seq.gen.kitRole == Off);
    CHECK(scene.tracks[3].seq.gen.kitRole == Off);
    CHECK(scene.tracks[4].seq.gen.kitRole == Tom);
    CHECK(preview().linked == 3);
    CHECK(preview().roleName == "CLOSED HAT");
    CHECK(preview().liveHits == 6);
    CHECK_FALSE(preview().output[6]);
    CHECK_FALSE(preview().output[14]);
    REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
    CHECK(pat.cells[0][6].empty());
    CHECK(pat.cells[0][14].empty());
    CHECK_FALSE(pat.cells[0][2].empty());
    REQUIRE(bus.undo());
    CHECK(pat == steps);
    REQUIRE(bus.undo());
    CHECK(gen == original);
    REQUIRE(bus.redo());
    REQUIRE(router.command({"seq.gen.linkKit", 0, 0, 0}));
    CHECK(gen == original);
    CHECK(scene.tracks[4].seq.gen.kitRole == Off);
    REQUIRE(bus.undo());
    CHECK(scene.tracks[4].seq.gen.kitRole == Tom);
}

TEST_CASE_METHOD(GenerateArea, "Muted and probability-gated peers leave space in the preview and WRITE STEPS",
                 "[app][generative][roll]")
{
    gen.hits = 16;
    gen.groove = true;
    gen.roll = 100;
    gen.seed = 1;
    pat.cells[1][3].trig = model::Trig::Full;
    CHECK(preview().stepBurst[3] == 2);
    scene.tracks[1].mute = true;
    CHECK(preview().stepBurst[3] == 3);
    scene.tracks[1].mute = false;
    pat.trackSolos[0] = true;
    CHECK(preview().stepBurst[3] == 3);
    pat.trackSolos[0] = false;
    scene.tracks[1].seq.probability = 0;
    CHECK(preview().stepBurst[3] == 3);
    pat.setLock({3, 1, model::LockSlot::Probability, 100.0});
    CHECK(preview().stepBurst[3] == 2);
    pat.setLock({3, 1, model::LockSlot::Condition, 2.0});
    CHECK(preview().stepBurst[3] == 3);
    REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
    const auto* lock = pat.lock(3, 0, model::LockSlot::RetriggerCount);
    REQUIRE(lock != nullptr);
    CHECK(lock->value == 3);
}

TEST_CASE_METHOD(GenerateArea, "KIT predicts and writes the response to a programmed drum without changing that drum",
                 "[app][generative][kit]")
{
    gen.kitRole = model::kit::Perc;
    gen.roll = 0;
    auto& drum = scene.tracks[1];
    drum.playback.sample = "Rim_01.wav";
    for (const int step : {3, 6})
        pat.cells[1][static_cast<std::size_t>(step)].trig = model::Trig::Full;
    const auto before = pat;
    CHECK(preview().kitPeers);
    CHECK_FALSE(preview().kitVaries);
    CHECK(preview().output[2]); // pickup
    CHECK_FALSE(preview().output[3]);
    CHECK_FALSE(preview().output[6]);
    CHECK(preview().output[7]); // answer
    CHECK(preview().stepVel[7] < preview().stepVel[11]);
    drum.mute = true;
    CHECK_FALSE(preview().output[2]);
    CHECK(preview().output[3]);
    CHECK(preview().output[6]);
    CHECK_FALSE(preview().output[7]);
    drum.mute = false;
    drum.seq.probability = 50;
    CHECK(preview().kitVaries);
    pat.trackMutes[1] = true;
    CHECK_FALSE(preview().kitVaries);
    pat.trackMutes[1] = false;
    drum.seq.probability = 100;
    pat.loops.length[1] = 5;
    CHECK(preview().kitVaries);
    pat.loops.reset = model::PhaseReset::Pattern;
    CHECK_FALSE(preview().kitVaries);
    pat.loops = before.loops;
    drum.seq.probability = 0;
    CHECK_FALSE(preview().output[2]);
    CHECK(preview().output[3]);
    drum.seq.probability = 100;
    pat.trackSolos[0] = true;
    CHECK(preview().output[6]);
    pat.trackSolos[0] = false;
    const auto expected = preview().output;
    REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
    for (std::size_t i = 0; i < 16; ++i)
        CHECK(!pat.cells[0][i].empty() == expected[i]);
    CHECK(pat.cells[1] == before.cells[1]);
    CHECK(preview().output == expected);
    CHECK_FALSE(router.command({"seq.gen.print", 0, 0, 0})); // the printed answers still play
    REQUIRE(bus.undo());
    CHECK(pat == before);
}

TEST_CASE_METHOD(GenerateArea, "KIT honours existing notes, locks, GATE and linked cover conditions",
                 "[app][generative][kit]")
{
    gen.kitRole = model::kit::Clap;
    scene.tracks[1].seq.gen.enabled = true;
    scene.tracks[1].seq.gen.kitRole = model::kit::Snare;
    CHECK_FALSE(preview().output[4]);
    scene.tracks[1].seq.probability = 0;
    CHECK(preview().output[4]);
    pat.setLock({4, 1, model::LockSlot::Probability, 100});
    CHECK_FALSE(preview().output[4]);
    pat.setLock({4, 1, model::LockSlot::Condition, 2});
    CHECK(preview().output[4]);
    pat.setLock({4, 0, model::LockSlot::Probability, 0});
    CHECK_FALSE(preview().output[4]);
    gen.route = model::GenRoute::Gate;
    CHECK(preview().output.none());
    gen.route = model::GenRoute::Add;
    pat.cells[0][7].trig = model::Trig::Full;
    pat.cells[0][7].velocity = 91;
    pat.cells[1][7].trig = model::Trig::Full;
    scene.tracks[1].seq.gen.enabled = false;
    CHECK(preview().output[7]);
    CHECK(preview().stepVel[7] == 91);
    CHECK_FALSE(preview().added[7]);
}

TEST_CASE_METHOD(GenerateArea, "A named Zularic keeps its own clock and part when linked, edited and undone",
                 "[app][generative][perform]")
{
    auto& track = scene.tracks[0];
    track.playback.sample = "Conga 12.wav";
    gen.cell = 7;
    gen.part = model::GenPart::Half;
    const auto before = gen;
    REQUIRE(router.command({"seq.gen.linkKit", 0, 1, 0}));
    CHECK(gen.kitRole == model::kit::Auto);
    CHECK(gen.kitCell);
    CHECK(preview().cellName == "BEMBE");
    CHECK(preview().effectiveLength == 12);
    CHECK(std::popcount(preview().partMasks[3]) == 4);
    REQUIRE(router.command({"seq.gen.edit", 0, 0, 8}));
    CHECK(preview().cellName == "FUME-FUME");
    CHECK(preview().effectiveLength == 12);
    CHECK(gen.part == model::GenPart::Half);
    REQUIRE(bus.undo());
    CHECK(preview().cellName == "BEMBE");
    REQUIRE(bus.undo());
    CHECK(gen == before);
}

TEST_CASE_METHOD(GenerateArea, "Performance edits are reversible and leave programmed steps in place",
                 "[app][generative][perform]")
{
    pat.cells[0][9].trig = model::Trig::Full;
    const auto original = pat;
    REQUIRE(router.command({"seq.gen.edit", 0, 1, 0}));
    CHECK(gen.fixed);
    CHECK(gen.groove);
    REQUIRE(router.command({"seq.gen.edit", 0, 1, 1}));
    CHECK_FALSE(gen.fixed);
    CHECK(gen.groove);
    REQUIRE(router.command({"seq.gen.edit", 0, 3, 208}));
    CHECK(gen.phrase == 208);
    CHECK_FALSE(gen.groove);
    REQUIRE(bus.undo());
    CHECK(gen.groove);
    CHECK(gen.phrase == 0);
    REQUIRE(router.command({"seq.gen.edit", 0, 2, 15}));
    CHECK(gen.pins == 32768);
    CHECK(preview().output[15]);
    REQUIRE(router.command({"seq.gen.edit", 0, 2, 15}));
    CHECK(gen.rests == 32768);
    CHECK_FALSE(preview().output[15]);
    REQUIRE(router.command({"seq.gen.edit", 0, 2, 15}));
    CHECK((gen.pins | gen.rests) == 0);
    REQUIRE(bus.undo());
    CHECK(gen.rests == 32768);
    CHECK(pat == original);
    CHECK_FALSE(router.command({"seq.gen.edit", -1, 2, 15}));
    CHECK_FALSE(router.command({"seq.gen.edit", 0, 2, 16}));
}
