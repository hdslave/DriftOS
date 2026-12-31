// GENERATE and SEQUENCE use the same track, pattern, settings and edit history.
#include "app/ModelParamSource.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/track/TrackShared.h"
#include "domain/StepChord.h"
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

#include <array>
#include <cmath>
#include <memory>
#include <set>
#include <utility>
#include <vector>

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

TEST_CASE_METHOD(GenerateArea, "GENERATE edits one parameter set from eight tabs, and each edit undoes alone",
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
    values.generatePart = [&] { return shell.state().generatePart; };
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
    enum Tab
    {
        Rhythm,
        Motion,
        Beat,
        Feel,
        Kit,
        Notes,
        Tracks,
        Jam
    };
    auto open = [&](Tab tab) { tap(265 + 730 * tab / 8, 180); };
    auto drag = [&](int x0, int x1, int y)
    {
        for (const auto& [action, x] : {std::pair{gui::touch::kDown, x0}, std::pair{gui::touch::kDrag, (x0 + x1) / 2},
                                        std::pair{gui::touch::kDrag, x1}, std::pair{gui::touch::kUp, x1}})
        {
            hal::ControlEvent e{Kind::Touch, Control::Screen, action};
            e.x = static_cast<std::int16_t>(std::lround(static_cast<float>(x) / gui::touch::kToCanvas));
            e.y = static_cast<std::int16_t>(std::lround(static_cast<float>(y) / gui::touch::kToCanvas));
            shell.dispatch(e, now += 400); // slower than the bus joins separate edits
        }
        frame();
    };
    for (int knob = 1; knob <= base::kKnobs; ++knob)
        CHECK(bound(knob));

    SECTION("Knobs see the latest controls between frames without rebuilding the rhythm")
    {
        previews = 0;
        frame();
        CHECK(previews == 1);
        previews = 0;
        gen.cell = 7; // fixed rhythm, even before the next frame
        shell.dispatch({Kind::Turn, Control::Knob2, 1}, now += 1);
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

    SECTION("A groove keeps the destinations through a new rhythm and a printed cycle")
    {
        open(Motion);
        tap(987, 411); // VEL off
        REQUIRE_FALSE(gen.toVel);
        tap(592, 250); // REACT
        REQUIRE(gen.groove);
        REQUIRE_FALSE(gen.fixed);
        tap(987, 411); // a groove always accents: its VEL key is inert
        CHECK_FALSE(gen.toVel);
        turn(Control::Knob5, 45);
        REQUIRE(gen.woggle > 0);
        const auto saved = gen;
        open(Rhythm);
        CHECK(gen == saved);
        tap(463, 511); // LIBRARY
        tap(751, 287); // CARIBBEAN
        tap(463, 255); // SON
        REQUIRE(gen.cell == 1);
        CHECK(gen.groove);
        CHECK(gen.woggle == saved.woggle);
        open(Motion);
        tap(724, 250); // EVOLVE
        CHECK_FALSE(gen.groove);
        tap(987, 307); // a fixed rhythm's HITS is inert
        CHECK(gen.toHits);
        CHECK_FALSE(gen.toVel);
        tap(592, 250);
        const auto before = gen;
        const auto v = preview();
        CHECK(v.groove);
        CHECK(v.output.count() == 5);
        CHECK(v.partMasks[0] == model::kGenRhythms[0].hits);
        CHECK(v.stepTiming[0] == 0);
        tap(1046, 180); // WRITE STEPS
        REQUIRE(gen.woggle == 0);
        CHECK(gen.groove);
        for (std::size_t s = 0; s < 16; ++s)
        {
            const auto& cell = pat.cells[0][s];
            CHECK(v.output[s] == ! cell.empty());
            if (! cell.empty())
            {
                CHECK(cell.velocity == v.stepVel[s]);
                CHECK(cell.offset ==
                      std::lround(static_cast<double>(v.stepTiming[s]) / engine::seq::kGenDriftPerOffset));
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
        open(Feel);
        turn(Control::Knob2);
        CHECK(gen.burst == 0);
        CHECK(gen.roll == 43);
        REQUIRE(bus.undo());
        frame();
        CHECK(gen.burst == 42);
        CHECK(gen.roll == 0);
        tap(1110, 353); // 50
        CHECK(gen.burst == 0);
        CHECK(gen.roll == 50);
        tap(995, 353);
        CHECK(gen.roll == 0);
    }

    SECTION("A new generator plays ORIGINAL, and a KIT STYLE brings GROOVE and takes it away again")
    {
        const model::GenerativeSettings untouched;
        gen = untouched;
        frame();
        tap(80, 180); // GEN ON
        auto on = untouched;
        on.enabled = true;
        CHECK(gen == on);
        open(Beat);
        tap(534, 273); // HATS
        CHECK(gen.style == 1);
        CHECK(gen.feel == model::kGenFeelStart);
        CHECK(gen.roll == model::kGenRollStart);
        CHECK(gen.mine); // the kit listens to what you wrote
        tap(627, 273);   // DRIVE
        CHECK(gen.style == 2);
        CHECK(gen.feel == model::kGenFeelStart);
        tap(440, 273); // ORIGINAL
        CHECK(gen == on);
        tap(536, 273);
        open(Feel);
        turn(Control::Knob1); // a GROOVE of your own stays, for the next kit you pick
        open(Beat);
        tap(440, 273);
        CHECK(gen.style == model::kGenStyleOriginal);
        CHECK(gen.feel == model::kGenFeelStart + 1);
        gen = untouched;
        open(Feel);
        turn(Control::Knob1, 3); // GROOVE itself
        CHECK(gen.feel == 3);

        // An older project's plain generator keeps its sound through GEN OFF and ON.
        gen = untouched;
        gen.enabled = true;
        frame();
        tap(80, 180);
        CHECK_FALSE(gen.enabled);
        tap(80, 180);
        CHECK(gen.enabled);
        CHECK(gen.feel == 0);
        gen = untouched;
        gen.cell = 7;
        frame();
        tap(80, 180);
        CHECK(gen.enabled);
        CHECK(gen.feel == 0);
        tap(1168, 273); // GROOVE 75
        CHECK(gen.feel == 75);
        CHECK(preview().feel == 75);
    }

    SECTION("KIT STYLE belongs to every generating track and a new track joins the kit's groove")
    {
        auto& tracks = const_cast<model::Project&>(bus.project()).scenes[0].tracks;
        auto& second = tracks[1].seq.gen;
        auto& idle = tracks[2].seq.gen;
        second.enabled = true;
        second.feel = 100;
        second.roll = 50;
        gen = {};
        gen.enabled = true;
        gen.cell = 7;
        const auto first = gen, other = second, untouched = idle;
        frame();
        open(Beat);
        tap(722, 273); // SHUFFLE
        CHECK(gen.style == 3);
        CHECK(gen.feel == model::kGenFeelStart); // its GROOVE was off
        CHECK(second.style == 3);
        CHECK(second.feel == 100);
        CHECK(idle == untouched);
        CHECK(preview().style == 3);
        const auto styled = gen;
        tap(722, 273); // it is chosen already
        CHECK(gen == styled);
        REQUIRE(bus.undo()); // one step for the kit
        CHECK(gen == first);
        CHECK(second == other);
        CHECK_FALSE(bus.canUndo());
        turn(Control::Knob1, 4);
        CHECK(gen.style == 4);
        CHECK(second.style == 4);

        gen = {}; // an untouched track takes the kit's groove, style and rolls with its first edit
        frame();
        tap(80, 180);
        CHECK(gen.enabled);
        CHECK(gen.feel == 100);
        CHECK(gen.style == 4);
        CHECK(gen.roll == 50);
        REQUIRE(bus.undo());
        CHECK(gen == model::GenerativeSettings{});

        gen.kitRole = model::kit::Kick; // the FEEL tab says why FUNKY ROLL is silent on a kick
        gen.feel = 50;
        gen.style = 1;
        frame();
        CHECK(preview().single);
        gen.kitRole = model::kit::Closed;
        frame();
        CHECK_FALSE(preview().single);
    }

    SECTION("BEAT, MORPH TO and MORPH move the whole kit in one undo step, or THIS PART of it")
    {
        auto& tracks = const_cast<model::Project&>(bus.project()).scenes[0].tracks;
        constexpr model::kit::Role roles[] = {model::kit::Kick, model::kit::Snare, model::kit::Closed,
                                              model::kit::Open};
        for (std::size_t i = 0; i < std::size(roles); ++i)
        {
            auto& g = tracks[i].seq.gen;
            g = {};
            g.enabled = true;
            g.kitRole = roles[i];
            g.kitCell = false;
        }
        frame();
        open(Beat);
        tap(908, 320); // ELECTRO
        for (std::size_t i = 0; i < std::size(roles); ++i)
        {
            CHECK(tracks[i].seq.gen.style == 11);
            CHECK(tracks[i].seq.gen.mine);
        }
        const auto styled = tracks;
        const auto beats = [&](auto field)
        {
            std::array<int, 4> all{};
            for (std::size_t i = 0; i < all.size(); ++i)
                all[i] = static_cast<int>(tracks[i].seq.gen.*field);
            return all;
        };
        using All = std::array<int, 4>;
        tap(627, 380); // the second beat
        CHECK(beats(&model::GenerativeSettings::beat) == All{1, 1, 1, 1});
        REQUIRE(bus.undo());
        CHECK(tracks == styled);
        frame();

        tap(1180, 433); // THIS PART: the kick's
        CHECK(preview().section == "KICK");
        tap(785, 380);
        CHECK(beats(&model::GenerativeSettings::beat) == All{2, 0, 0, 0});
        shell.state().selectedTrack = 3; // both hats are one part
        frame();
        CHECK(preview().section == "HATS");
        tap(469, 442);
        CHECK(beats(&model::GenerativeSettings::beat) == All{2, 0, 3, 3});
        tap(1040, 433); // WHOLE KIT again
        shell.state().selectedTrack = 1;
        frame();

        drag(410, 674, 507); // one drag, one undo step for the kit
        CHECK(beats(&model::GenerativeSettings::morph) == All{50, 50, 50, 50});
        CHECK(preview().morphNow == 50);
        REQUIRE(bus.undo());
        CHECK(beats(&model::GenerativeSettings::morph) == All{0, 0, 0, 0});
        CHECK(beats(&model::GenerativeSettings::beat) == All{2, 0, 3, 3});
        frame();

        tap(1168, 353); // AUTO MORPH over 16 bars, and a hand on MORPH takes it back
        CHECK(beats(&model::GenerativeSettings::travel) == All{3, 3, 3, 3});
        turn(Control::Knob4, 7);
        CHECK(beats(&model::GenerativeSettings::travel) == All{0, 0, 0, 0});
        CHECK(beats(&model::GenerativeSettings::morph) == All{7, 7, 7, 7});
        open(Feel); // the same knobs beside GROOVE
        turn(Control::Knob5, 3);
        CHECK(beats(&model::GenerativeSettings::morph) == All{10, 10, 10, 10});

        // KIT SEED writes every part another beat in one tap and one undo step.
        open(Beat);
        const auto before = tracks;
        tap(911, 410);
        CHECK(beats(&model::GenerativeSettings::beat) == All{6, 6, 6, 6});
        tap(911, 410); // quick taps are one undo step
        CHECK(beats(&model::GenerativeSettings::beat) == All{7, 7, 7, 7});
        CHECK(preview().beat == 7);
        CHECK(preview().ends[0].name == "S2");
        CHECK(preview().ends[0].kick != preview().beats[0].kick);
        REQUIRE(bus.undo());
        CHECK(tracks == before);
        frame();
        tap(1180, 433); // THIS PART: the kick's
        tap(911, 410);  // the key kept S2
        CHECK(beats(&model::GenerativeSettings::beat) == All{7, 0, 3, 3});
        tap(1040, 433);
    }

    SECTION("MY PARTS plays the steps on a track as its part and shows the kit fitted around them")
    {
        auto& tracks = const_cast<model::Project&>(bus.project()).scenes[0].tracks;
        for (auto& row : pat.cells)
            for (auto& cell : row)
                cell = {};
        for (int i = 0; i < 2; ++i)
        {
            auto& g = tracks[static_cast<std::size_t>(i)].seq.gen;
            g = {};
            g.enabled = true;
            g.kitRole = i ? model::kit::Snare : model::kit::Kick;
            g.kitCell = false;
        }
        for (const std::size_t s : {0u, 3u, 10u})
            pat.cells[0][s].trig = model::Trig::Full;
        frame();
        open(Beat);
        tap(908, 320); // ELECTRO switches MY PARTS on
        CHECK(preview().keeps);
        CHECK(preview().partsAround == 1);
        CHECK(preview().output.to_ulong() == 0b0000'0100'0000'1001u);
        CHECK(preview().partMasks[0] == 0b0000'0100'0000'1001u);
        CHECK(preview().added.none());
        tap(1040, 513); // OFF: the kit's own kick
        CHECK_FALSE(preview().keeps);
        CHECK(preview().partsAround == 0);
        CHECK(preview().output.to_ulong() != 0b0000'0100'0000'1001u);
        tap(1180, 513);
        CHECK(preview().keeps);
        tap(310, 246); // ADD: the steps stay and the beat fills in around them, so MORPH starts from the beat
        REQUIRE(gen.route == model::GenRoute::Add);
        CHECK_FALSE(preview().keeps);
        CHECK(preview().partsAround == 1);
        CHECK((preview().output.to_ulong() & 0b0000'0100'0000'1001u) == 0b0000'0100'0000'1001u);
        CHECK(preview().added.any());
        for (auto& row : pat.cells)
            for (auto& cell : row)
                cell = {};
        pat = *original;
    }

    SECTION("CLEAR takes every movement off in one undo and leaves the rest")
    {
        open(Motion);
        tap(1194, 250); // nothing to clear
        CHECK_FALSE(bus.canUndo());
        gen.woggle = 40;
        gen.drift = 20;
        gen.roll = 25;
        gen.cell = 7;
        gen.seed = 5;
        gen.hitDepth = 60;
        const auto moving = gen;
        frame();
        tap(1194, 250);
        auto still = moving;
        still.woggle = still.drift = still.roll = 0;
        CHECK(gen == still);
        REQUIRE(bus.undo());
        CHECK(gen == moving);
        CHECK_FALSE(bus.canUndo());
    }

    SECTION("One drag is one undo step, across both of the pad's axes")
    {
        const auto initial = gen;
        open(Motion);
        drag(520, 760, 466);
        CHECK(gen.woggle > 50);
        REQUIRE(bus.undo());
        CHECK(gen == initial);
        CHECK_FALSE(bus.canUndo());
        open(Feel);
        drag(674, 900, 310);
        CHECK(gen.pocket > 10);
        CHECK(gen.activity > 60);
        REQUIRE(bus.undo());
        CHECK(gen == initial);
        CHECK_FALSE(bus.canUndo());
    }

    SECTION("Opening tabs edits nothing, and the steppers and tiles set the rhythm")
    {
        const auto initial = gen;
        for (const auto tab : {Motion, Beat, Feel, Kit, Notes, Tracks, Jam, Rhythm})
            open(tab);
        CHECK(gen == initial);
        CHECK_FALSE(bus.canUndo());
        tap(742, 511);
        tap(812, 511);
        tap(1222, 511);
        CHECK(gen.hits == 5);
        CHECK(gen.length == 15);
        CHECK(gen.rotate == 1);
        tap(463, 511); // LIBRARY
        tap(607, 287); // AFRICA
        CHECK(gen.cell == model::kGenCellEuclid);
        tap(895, 255);  // BEMBE
        tap(1100, 319); // ECHO
        CHECK(gen.cell == 7);
        CHECK(gen.part == model::GenPart::Echo);
        CHECK_FALSE(bound(2));
        CHECK_FALSE(bound(3));
        tap(742, 511); // the preset keeps its own count
        CHECK(gen.hits == 5);
        turn(Control::Knob1); // the knob goes through the library as it is shown
        CHECK(gen.cell == 8);
        turn(Control::Knob1, -4);
        CHECK(gen.cell == 4); // GAHU opens AFRICA
        turn(Control::Knob1, -1);
        CHECK(gen.cell == 31); // JAZZ RIDE closes BASICS
        turn(Control::Knob1, -100);
        CHECK(gen.cell == model::kGenCellEuclid);
        turn(Control::Knob1);
        CHECK(gen.cell == model::kGenCellRandom);
        turn(Control::Knob1, 100);
        CHECK(gen.cell == 85); // the last page's last rhythm
        tap(463, 511);
        tap(463, 287); // BASICS
        CHECK(gen.cell == 85);
        tap(607, 255); // RANDOM
        CHECK(gen.cell == model::kGenCellRandom);
        CHECK(bound(2));
        CHECK(bound(3));
        shift(true);
        turn(Control::Knob5);
        shift(false);
        CHECK(gen.seed == 1);
    }

    SECTION("A chosen rhythm replaces the kit role's beat in one undo")
    {
        open(Kit);
        tap(700, 273); // KICK
        REQUIRE(gen.kitRole == model::kit::Kick);
        CHECK_FALSE(gen.kitCell);
        open(Rhythm);
        CHECK(shell.strip().model().columns[0].valueText == "ROLE BEAT");
        const auto role = gen;
        tap(751, 255); // FOUR FLOOR
        CHECK(gen.kitCell);
        CHECK(gen.cell == 11);
        REQUIRE(bus.undo());
        CHECK(gen == role);
        turn(Control::Knob1); // the knob leaves the role for the rhythm it had, EUCLID here
        CHECK(gen.kitCell);
        CHECK(gen.cell == 0);
        open(Kit);
        tap(470, 402); // ROLE BEAT
        CHECK_FALSE(gen.kitCell);
    }

    SECTION("A lead track answers at once, in one undo")
    {
        gen.fixed = gen.groove = true;
        frame();
        const auto before = gen;
        open(Kit);
        tap(815, 402); // LISTEN TO track 2
        CHECK(gen.listen == 2);
        CHECK(gen.relation == 2); // ANSWER
        CHECK_FALSE(gen.fixed);   // REACT
        CHECK(gen.groove);
        REQUIRE(bus.undo());
        CHECK(gen == before);
    }

    SECTION("JAM's one tap writes a bar's shape and moves FIXED to REACT")
    {
        gen.fixed = gen.groove = true;
        frame();
        open(Jam);
        tap(761, 447); // BAR 4 = FILL
        CHECK(gen.phrase == 0b11'00'00'00);
        CHECK(gen.groove);
        CHECK_FALSE(gen.fixed);
        CHECK(gen.phraseReact);
        REQUIRE(bus.undo());
        CHECK(gen.phrase == 0);
        CHECK(gen.fixed);
        CHECK_FALSE(gen.phraseReact);
    }

    // The selector's push, and its release.
    const auto push = [&]
    {
        shell.dispatch({Kind::Press, Control::SelectorPush, 1}, now += 40);
        frame();
        shell.dispatch({Kind::Release, Control::SelectorPush, 0}, now += 40);
        frame();
    };
    const auto move = [&](int by) { turn(Control::Selector, static_cast<std::int16_t>(by)); };

    SECTION("The selector goes round the top row and flips the tabs in hand")
    {
        move(-1); // from the tabs to GEN
        push();
        CHECK(gen.enabled == false);
        push();
        CHECK(gen.enabled);
        move(1);
        push(); // the tabs in hand
        move(1);
        CHECK(shell.state().generateTab == Motion);
        move(5);
        CHECK(shell.state().generateTab == Tracks);
        move(-9);
        CHECK(shell.state().generateTab == Rhythm);
        push(); // let go: the next turn moves on
        while (bus.canUndo())
            REQUIRE(bus.undo());
        move(1);
        CHECK(shell.state().generateTab == Rhythm);
        push(); // WRITE STEPS
        CHECK(pat.cells[0][4].trig == model::Trig::Full);
        REQUIRE(bus.undo());
        move(1);
        push();
        CHECK(shell.current().id == "track.sequence");
    }

    SECTION("The selector presses and sets what RHYTHM shows")
    {
        move(3); // the library
        push();
        move(1);
        CHECK(gen.cell == model::kGenCellRandom);
        move(1);
        CHECK(gen.cell == 11); // FOUR FLOOR
        push();
        move(1); // LIBRARY's region: looking changes nothing
        push();
        move(2);
        push();
        CHECK(gen.cell == 11);
        move(-1);
        push();
        move(1); // CARIBBEAN, the page on show, from its first rhythm
        CHECK(gen.cell == 1);
        move(1);
        CHECK(gen.cell == 2);
        push();
        move(2);
        push();
        move(1); // the parts
        CHECK(gen.part == model::GenPart::Echo);
        push();
        move(1); // SON's hits and length are its own: straight on to ROTATE
        push();
        move(3);
        CHECK(gen.rotate == 3);
        CHECK(gen.hits == 4);
        CHECK(gen.length == 16);
        shift(true);
        shell.dispatch({Kind::Press, Control::Back, 1}, now += 40); // one hold is one step back
        shift(false);
        REQUIRE(bus.undo());
        CHECK(gen.rotate == 0);
        CHECK(gen.part == model::GenPart::Echo);
        move(1); // and undo let go of it
        CHECK(gen.rotate == 0);
    }

    SECTION("The selector goes round to the steps and the wheel's side")
    {
        move(-2); // STEP's place is two back; one back is GEN, so go on from there
        move(1);
        move(-1);
        push(); // ROUTE, the last place before GEN, in hand
        move(1);
        CHECK(gen.route == model::GenRoute::Gate);
        CHECK(shell.current().id == "track.generate");
        push();
        move(-1); // the wheel has no place of its own on RHYTHM: step 16
        push();
        CHECK(pat.cells[0][15].trig == model::Trig::Full);
        move(-3);
        push();
        CHECK(pat.cells[0][12].trig == model::Trig::Full);
        shift(true);
        move(-1); // the group before: the library
        shift(false);
        push();
        move(1);
        CHECK(gen.cell == model::kGenCellRandom);
        push();
        shift(true);
        move(3); // steps, wheel's side, top row
        shift(false);
        push(); // GEN
        CHECK_FALSE(gen.enabled);
        while (bus.canUndo())
            REQUIRE(bus.undo());
    }

    SECTION("The selector sets MOTION, in round steps and with SHIFT in single ones")
    {
        open(Motion);
        gen.fixed = false;
        gen.groove = false;
        frame();
        move(3);
        push();
        move(-1);
        CHECK(gen.groove); // REACT
        move(1);
        CHECK_FALSE(gen.groove);
        push();
        move(1); // CLEAR has nothing to clear: HITS' switch
        const bool toHits = gen.toHits;
        push();
        CHECK(gen.toHits != toHits);
        move(1);
        push();
        const int depth = gen.hitDepth;
        move(depth > 50 ? -1 : 1);
        CHECK(gen.hitDepth % 5 == 0);
        CHECK(gen.hitDepth != depth);
        push();
        move(5); // ROTATE and VEL, then WOGGLE
        push();
        move(3);
        CHECK(gen.woggle == 15);
        shift(true);
        move(2);
        CHECK(gen.woggle == 17);
        shift(false);
        move(1);
        CHECK(gen.woggle == 20);
        shell.dispatch({Kind::Press, Control::Back, 1}, now += 40); // BACK lets go and stays
        frame();
        CHECK(shell.current().id == "track.generate");
        move(-7);
        push(); // CLEAR
        CHECK(gen.woggle == 0);
    }

    SECTION("Each hold of the selector is one undo step")
    {
        open(Motion);
        gen.fixed = gen.groove = false;
        gen.woggle = 0;
        frame();
        move(10); // WOGGLE
        push();
        move(3);
        move(1);
        CHECK(gen.woggle == 20);
        push();
        push();
        move(1);
        CHECK(gen.woggle == 25);
        push();
        REQUIRE(bus.undo());
        CHECK(gen.woggle == 20);
        REQUIRE(bus.undo());
        CHECK(gen.woggle == 0);
    }

    SECTION("A page picked for one rhythm is forgotten once another one plays")
    {
        gen.kitCell = true;
        gen.cell = 1; // SON
        frame();
        tap(460, 510); // LIBRARY
        tap(608, 306); // AFRICA: only a look
        CHECK(gen.cell == 1);
        gen.cell = 2; // RUMBA, by undo or from another screen: its own page is back
        frame();
        turn(Control::Knob1, -1);
        CHECK(gen.cell == 1);
        turn(Control::Knob1, 1);
        CHECK(gen.cell == 2);
    }

    SECTION("The selector sets BEAT, FEEL and KIT")
    {
        open(Beat);
        move(3);
        push();
        move(1); // HATS brings GROOVE and FUNKY ROLL
        CHECK(gen.style == 1);
        CHECK(gen.feel == 50);
        CHECK(gen.roll == 25);
        push();
        open(Feel);
        move(3);
        push();
        move(1); // ACTIVITY
        CHECK(gen.activity == 55);
        push();
        move(1);
        push();
        move(-4); // POCKET
        CHECK(gen.pocket == -4);
        push();
        move(1);
        push();
        move(1); // GROOVE
        CHECK(gen.feel == 75);
        move(5);
        CHECK(gen.feel == 100);
        push();
        open(Kit);
        move(2);
        move(1);
        push();
        move(2); // KICK
        CHECK(gen.kitRole == model::kit::Kick);
        push();
        move(1);
        push(); // ROLE BEAT <-> MY RHYTHM
        CHECK(gen.kitCell);
        push();
        CHECK_FALSE(gen.kitCell);
        scene.tracks[2].seq.gen.enabled = true; // track 3 plays no steps to listen to
        frame();
        move(3); // LISTEN TO, past LINK and UNLINK
        push();
        move(1);
        CHECK(gen.listen == 2);
        CHECK(gen.relation == 2); // ANSWER
        move(1);
        CHECK(gen.listen == 4);
        move(-9);
        CHECK(gen.listen == 0);
        CHECK(gen.relation == 0);
        move(1);
        push();
        move(1);
        push();
        move(1);
        CHECK(gen.relation == 3); // AVOID
    }

    SECTION("The selector plays JAM and reaches every track")
    {
        open(Jam);
        move(3);
        move(3); // the phrase's fourth bar
        push();
        move(3);
        CHECK(gen.phrase == 0b11'00'00'00);
        push();
        move(1);
        push();
        const int balance = gen.balance;
        move(1);
        CHECK(gen.balance == (balance / 5 + 1) * 5);
        push();
        move(-2);
        push();
        move(-1); // the hold is over: BAR 3 in hand keeps BAR 4
        CHECK(gen.phrase == 0b11'00'00'00);
        open(Tracks);
        move(3);
        push(); // the other bank
        move(2);
        push(); // track 9's name
        CHECK(shell.state().selectedTrack == 9);
        move(1);
        push();
        move(-2);
        CHECK(scene.tracks[8].seq.probability == 90);
        CHECK(scene.tracks[0].seq.probability == 100);
        shift(true);
        move(1); // a jump is a step of one while the value is in hand
        shift(false);
        CHECK(scene.tracks[8].seq.probability == 91);
        push();
        shift(true);
        move(1);
        shift(false);
        push(); // track 10's MUTE
        CHECK(scene.tracks[9].mute);
    }

    SECTION("A value in the selector's hand belongs to its track, and a touch takes over")
    {
        open(Motion);
        move(-2);
        push();
        move(3);
        tap(700, 466); // WOGGLE by finger
        const int woggle = gen.woggle;
        REQUIRE(woggle > 0);
        push(); // the focus went with the finger
        move(1);
        CHECK(gen.woggle == (woggle / 5 + 1) * 5);
        const auto held = gen.woggle;
        shell.state().selectedTrack = 2;
        frame();
        move(1); // another track: only the focus moves
        CHECK(gen.woggle == held);
        CHECK(scene.tracks[1].seq.gen.woggle == 0);
        CHECK(scene.tracks[1].seq.gen.drift == 0);
    }

    SECTION("The tab stays when the track or the project changes")
    {
        open(Motion);
        shell.state().selectedTrack = 2;
        frame();
        turn(Control::Knob5);
        CHECK(scene.tracks[1].seq.gen.woggle == 1);
        CHECK(gen.woggle == 0);
        shell.state().selectedTrack = 1;
        const auto old = bus.replaceProject(model::newProject());
        frame();
        CHECK(shell.state().generateTab == Motion);
        tap(80, 176);
        const auto& fresh = bus.project().scenes[0].tracks[0].seq.gen;
        CHECK(fresh.enabled);
        CHECK(fresh.woggle == 0);
        CHECK(preview().output.count() == 4);
        CHECK(pat == *original);
        return;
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
    CHECK(gen.groove); // REACT plays the phrase
    CHECK(gen.phraseReact);
    REQUIRE(bus.undo());
    CHECK_FALSE(gen.phraseReact);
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
    // The key that is lit already leaves no undo step, and REDO stays.
    REQUIRE(bus.canRedo());
    gen.phraseReact = true; // the first shape tapped on REACT turns the phrase on there
    const auto before = gen;
    REQUIRE(router.command({"seq.gen.edit", 0, 3, gen.phrase}));
    REQUIRE(router.command({"seq.gen.edit", 0, 1, gen.fixed ? 0 : gen.groove ? 1 : 2}));
    REQUIRE(router.command({"seq.gen.edit", 0, 0, gen.cell}));
    CHECK(gen == before);
    CHECK(bus.canRedo());
    CHECK_FALSE(router.command({"seq.gen.edit", -1, 2, 15}));
    CHECK_FALSE(router.command({"seq.gen.edit", 0, 2, 16}));
}

TEST_CASE_METHOD(GenerateArea, "One turn or one hold of GENERATE's controls is one undo step", "[app][generative][kit]")
{
    double now = 10;
    bus.setClock([&] { return now; });
    int pattern = 0;
    app::ModelParamSource values(bus, &pattern);
    auto& tracks = scene.tracks;
    constexpr model::kit::Role roles[] = {model::kit::Kick, model::kit::Snare, model::kit::Closed};
    for (std::size_t i = 0; i < std::size(roles); ++i)
    {
        tracks[i].seq.gen.enabled = true;
        tracks[i].seq.gen.kitRole = roles[i];
    }
    // A knob keeps its step open for a second. The selector and a finger name their hold, however long they rest.
    const auto turn = [&](const char* key, std::initializer_list<float> path, std::uint64_t hold = 0)
    {
        for (const float v : path)
        {
            const gui::ParamSource::ParamEdit edit{key, v};
            if (hold)
                values.setParams(0, {&edit, 1}, hold);
            else
                values.set(key, 0, v);
            now += hold ? 4000 : 40;
        }
    };
    const auto oneStep = [&](const auto& before)
    {
        CHECK_FALSE(tracks == before);
        REQUIRE(bus.undo());
        CHECK(tracks == before);
        CHECK_FALSE(bus.canUndo());
        now += 5000;
    };

    for (const std::uint64_t hold : {0u, 7u})
    {
        CAPTURE(hold);
        const auto plain = tracks;
        turn("seq.gen.style", {1, 2, 3, 11}, hold); // GROOVE, FUNKY ROLL and MY PARTS come with the first
        CHECK(tracks[2].seq.gen.style == 11);
        CHECK(tracks[2].seq.gen.feel == model::kGenFeelStart);
        oneStep(plain);

        for (std::size_t i = 0; i < std::size(roles); ++i)
            tracks[i].seq.gen.style = 11;
        const auto silent = tracks;
        turn("seq.gen.beat", {1, 2, 3}, hold); // a beat is heard through GROOVE, which comes up with it
        CHECK(tracks[1].seq.gen.beat == 3);
        CHECK(tracks[1].seq.gen.feel == model::kGenFeelStart);
        oneStep(silent);

        for (std::size_t i = 0; i < std::size(roles); ++i)
        {
            tracks[i].seq.gen.feel = 60;
            tracks[i].seq.gen.travel = 3;
        }
        const auto travelling = tracks;
        turn("seq.gen.morph", {40, 45, 50}, hold); // takes over from AUTO MORPH
        CHECK(tracks[1].seq.gen.morph == 50);
        CHECK(tracks[1].seq.gen.travel == 0);
        oneStep(travelling);

        turn("seq.gen.mine", {1}, hold);
        CHECK(tracks[1].seq.gen.mine);
        oneStep(travelling);

        // The first edit of an untouched track joins it to the kit.
        tracks[3].seq.gen = {};
        const auto untouched = tracks;
        const auto scope = base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{3});
        for (const float v : {10.0f, 20.0f, 30.0f})
        {
            const gui::ParamSource::ParamEdit edit{"seq.gen.woggle", v};
            if (hold)
                values.setParams(static_cast<std::uint16_t>(scope.track.value()), {&edit, 1}, hold);
            else
                values.set("seq.gen.woggle", static_cast<std::uint16_t>(scope.track.value()), v);
            now += hold ? 4000 : 40;
        }
        CHECK(tracks[3].seq.gen.style == 11);
        CHECK(tracks[3].seq.gen.woggle == 30);
        oneStep(untouched);
        tracks = plain;
    }

    // An encoder at its end stop leaves no step behind.
    const auto plain = tracks;
    turn("seq.gen.style", {11, 11, 11});
    // One click at a time: a second one in the same turn would take an empty step back out by itself.
    for (const char* key : {"seq.gen.style", "seq.gen.beat", "seq.gen.morph"})
    {
        CAPTURE(key);
        now += 5000;
        turn(key, {key == std::string_view("seq.gen.style") ? 11.0f : 0.0f});
    }
    oneStep(plain);

    // Nor does it bring GROOVE up on a kit that has it at 0, and switching AUTO MORPH off asks for none.
    const auto grooving = tracks;
    for (std::size_t i = 0; i < std::size(roles); ++i)
    {
        tracks[i].seq.gen.feel = 0;
        tracks[i].seq.gen.style = 11;
        tracks[i].seq.gen.morph = 0;
        tracks[i].seq.gen.travel = 0;
    }
    const auto silent = tracks;
    for (const std::uint64_t hold : {0u, 8u})
        for (const char* key : {"seq.gen.beat", "seq.gen.nextBeat", "seq.gen.morph", "seq.gen.travel", "seq.gen.mine"})
        {
            CAPTURE(key, hold);
            now += 5000;
            turn(key, {values.get(key, 0)}, hold);
            CHECK(tracks == silent);
            CHECK_FALSE(bus.canUndo());
        }
    for (std::size_t i = 0; i < std::size(roles); ++i)
        tracks[i].seq.gen.travel = 2;
    const auto travelling = tracks;
    now += 5000;
    turn("seq.gen.travel", {0});
    CHECK(tracks == silent);
    oneStep(travelling);
    // MORPH takes over from AUTO MORPH also at the value it was left on.
    turn("seq.gen.morph", {0});
    CHECK(tracks[1].seq.gen.travel == 0);
    oneStep(travelling);

    // A track that joins a grooving kit keeps its steps only if the kit does.
    for (const bool mine : {false, true})
    {
        CAPTURE(mine);
        tracks = grooving;
        for (std::size_t i = 0; i < std::size(roles); ++i)
        {
            tracks[i].seq.gen.feel = i == 0 ? 0 : 60;
            tracks[i].seq.gen.style = 4;
            tracks[i].seq.gen.mine = i == 0 ? ! mine : mine;
        }
        const auto joining = tracks;
        now += 5000;
        turn("seq.gen.style", {5});
        CHECK(tracks[0].seq.gen.feel == model::kGenFeelStart);
        CHECK(tracks[0].seq.gen.mine == mine);
        CHECK(tracks[1].seq.gen.mine == mine);
        oneStep(joining);
    }
    tracks = grooving;

    // A BURST of an old project goes to 0 in one turn, although FUNKY ROLL is there already.
    tracks[0].seq.gen.burst = 20;
    const auto low = tracks;
    turn("seq.gen.roll", {0}, 10);
    CHECK(tracks[0].seq.gen.burst == 0);
    CHECK(tracks[0].seq.gen.roll == 0);
    oneStep(low);

    // A hold on FUNKY ROLL takes an old project's BURST off in the same step.
    tracks[0].seq.gen.burst = 40;
    const auto old = tracks;
    turn("seq.gen.roll", {25, 50}, 9);
    CHECK(tracks[0].seq.gen.roll == 50);
    CHECK(tracks[0].seq.gen.burst == 0);
    oneStep(old);
}

TEST_CASE_METHOD(GenerateArea, "A generator of the kit that is off follows the kit's style and beats",
                 "[app][generative][kit]")
{
    int pattern = 0;
    app::ModelParamSource values(bus, &pattern);
    auto& tracks = scene.tracks;
    for (std::size_t i = 0; i < 2; ++i)
    {
        tracks[i].seq.gen.enabled = i == 0;
        tracks[i].seq.gen.style = 11;
        tracks[i].seq.gen.feel = 60;
    }
    tracks[2].seq.gen = {}; // never used
    values.set("seq.gen.style", 0, 3);
    values.set("seq.gen.beat", 0, 4);
    values.set("seq.gen.morph", 0, 30);
    CHECK(tracks[1].seq.gen.style == 3);
    CHECK(tracks[1].seq.gen.beat == 4);
    CHECK(tracks[1].seq.gen.morph == 30);
    CHECK_FALSE(tracks[1].seq.gen.enabled);
    CHECK(tracks[2].seq.gen == model::GenerativeSettings{});
}

TEST_CASE_METHOD(GenerateArea, "SEQUENCE's view tells a frozen take from a generator that is off", "[app][generative]")
{
    const auto view = [&]() -> const gui::screens::SequenceView&
    { return *static_cast<const gui::screens::SequenceView*>(router.view("sequence")); };
    CHECK(view().generative);
    CHECK_FALSE(view().genFrozen);
    pat.midiFxOff[0] = pat.printedGenerator[0] = true;
    CHECK_FALSE(view().generative);
    CHECK(view().genFrozen);
    gen.enabled = false;
    CHECK_FALSE(view().genFrozen);
}

TEST_CASE_METHOD(GenerateArea, "A track that joins the kit with a turn of any knob is undone to what it was",
                 "[app][generative][undo]")
{
    gen.feel = 40;
    gen.style = 9;
    gen.beat = 3;
    gen.nextBeat = 5;
    gen.morph = 20;
    gen.travel = 2;
    gen.roll = 35;
    gen.mine = true;
    double now = 1000;
    bus.setClock([&] { return now; });
    const int index = 0;
    app::ModelParamSource values(bus, &index);
    constexpr std::uint16_t kJoining = 1; // the track beside the kit's, untouched so far
    for (const char* key : {"seq.gen.style", "seq.gen.beat", "seq.gen.nextBeat", "seq.gen.morph", "seq.gen.travel",
                            "seq.gen.mine", "seq.gen.roll", "seq.gen.feel", "seq.gen.hits"})
    {
        CAPTURE(key);
        const auto before = std::make_unique<model::Project>(bus.project());
        now += 5000;
        values.set(key, 0, 2.0f);
        for (const float value : {1.0f, 0.0f, 1.0f})
        {
            now += 40; // one turn of the knob, right after the same one on the track beside it
            values.set(key, kJoining, value);
        }
        for (const std::uint16_t untouched : {2, 3}) // and one gesture on two settings that goes on to another track
            for (const float value : {2.0f, 3.0f})
            {
                now += 40;
                const std::array<gui::ParamSource::ParamEdit, 2> both{
                    {{"seq.gen.roll", value}, {"seq.gen.feel", value}}};
                values.setParams(untouched, both, 77);
            }
        const auto after = std::make_unique<model::Project>(bus.project());
        int undone = 0;
        while (bus.undo())
            ++undone;
        CHECK(undone > 0);
        CHECK(bus.project() == *before);
        while (bus.redo())
        {
        }
        CHECK_FALSE(bus.project() == *before);
        CHECK(bus.project() == *after);
        while (bus.undo())
        {
        }
    }
}

TEST_CASE_METHOD(GenerateArea, "MORPH by hand takes over from AUTO MORPH on a track that joins with it too",
                 "[app][generative][beat]")
{
    gen.feel = 40;
    gen.style = 9;
    gen.travel = 2;
    const int index = 0;
    app::ModelParamSource values(bus, &index);
    values.set("seq.gen.morph", 1, 60.0f);
    for (const int t : {0, 1})
    {
        CAPTURE(t);
        CHECK(scene.tracks[static_cast<std::size_t>(t)].seq.gen.morph == 60);
        CHECK(scene.tracks[static_cast<std::size_t>(t)].seq.gen.travel == 0);
    }
}

namespace
{
// Track 1 as a DRUM MACHINE on MIDI, with GENERATE open on its KIT tab.
struct DrumArea : GenerateArea
{
    const int pattern = 0;
    app::ModelParamSource values{bus, &pattern};
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    std::unique_ptr<gui::Shell> shell;
    DrumArea()
    {
        values.setFallback(&router.values());
        gui::screens::registerAll(screens, bodies);
        shell = std::make_unique<gui::Shell>(
            gui::ShellConfig{.screens = &screens,
                             .bodies = &bodies,
                             .values = &values,
                             .commands = [this](const gui::UiCommand& c) { return router.command(c); },
                             .views = [this](std::string_view key) { return router.view(key); }});
        ctx.host = shell.get();
        scene.tracks[0].type = model::TrackType::Midi;
        gen.drums = gen.groove = true;
        gen.style = 11;
        gen.feel = model::kGenFeelStart;
        gen.roll = 60;
    }
    const gui::screens::GenerateView& drum(int d)
    {
        shell->state().generateDrum = d;
        return preview();
    }
    const gui::screens::GenerateDrumsView& tiles()
    {
        return *static_cast<const gui::screens::GenerateDrumsView*>(router.view("generate.drums"));
    }
    const gui::screens::GenerateKitView& rows()
    {
        return *static_cast<const gui::screens::GenerateKitView*>(router.view("generate.kit"));
    }
    // The notes written on a step.
    std::set<int> notes(int step) const
    {
        std::set<int> out;
        const auto chord = domain::chordOf(pat, scene.tracks[0], 0, step, scene.tracks[0].seq.offset);
        for (int i = 0; ! pat.cells[0][static_cast<std::size_t>(step)].empty() && i < chord.count; ++i)
            out.insert(chord.notes[static_cast<std::size_t>(i)].pitch);
        return out;
    }
};
constexpr int kDrums = gui::screens::GenerateControls::kDrums;
} // namespace

TEST_CASE_METHOD(DrumArea, "DRUM MACHINE shows the kit it writes on the ring, the steps, the tiles and TRACKS",
                 "[app][generative][drums]")
{
    gen.style = GENERATE(0, 3, 11);
    gen.roll = GENERATE(0, 60);
    gen.drumsOff = 1 << 2;
    pat.length = 32;
    std::array<gui::screens::GenerateView, kDrums> shown;
    for (int d = 0; d < kDrums; ++d)
    {
        shown[static_cast<std::size_t>(d)] = drum(d);
        const auto& v = shown[static_cast<std::size_t>(d)];
        CAPTURE(d);
        CHECK(v.drums);
        CHECK(v.drum == d);
        CHECK(v.drumRests() == (d == 2));
        CHECK(v.output.any() == (d != 2 && (tiles().drums[static_cast<std::size_t>(d)].notes != 0 || v.output.any())));
        if (d == 2)
            CHECK((v.output.none() && v.added.none() && v.wheelOut == 0));
    }
    const auto drums = tiles();
    const auto row = rows();
    CHECK(row.drums[0]);
    CHECK_FALSE(row.drums[1]);
    CHECK(row.names[0] == "DRUMS");
    const auto steps = *static_cast<const gui::screens::SequenceView*>(router.view("sequence"));
    CHECK(steps.genCell == "DRUM MACHINE");
    REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
    int strokes = 0, rolls = 0;
    for (int s = 0; s < 32; ++s)
    {
        CAPTURE(gen.style, s);
        const auto written = notes(s);
        bool any = false;
        for (int d = 0; d < kDrums; ++d)
        {
            const auto su = static_cast<std::size_t>(s), du = static_cast<std::size_t>(d);
            const bool out = shown[du].output[su];
            CAPTURE(d, drums.drums[du].note);
            strokes += out;
            any |= out;
            if (out)
                CHECK(written.contains(drums.drums[du].note));
            else if (gen.roll == 0) // a roll's repeats are written on the steps around it
                CHECK_FALSE(written.contains(drums.drums[du].note));
            if (s < 16)
            {
                CHECK(((drums.drums[du].notes >> s & 1) != 0) == out);
                CHECK(((drums.drums[du].rolls >> s & 1) != 0) == (out && shown[du].stepBurst[su] >= 2));
                rolls += (drums.drums[du].rolls >> s & 1) != 0;
            }
        }
        CHECK((steps.cells[static_cast<std::size_t>(s)].kind == gui::StepKind::Full) == any);
        if (s < 16)
            CHECK(((row.notes[0] >> s & 1) != 0) == any);
    }
    CHECK(strokes > 20);
    CHECK((rolls > 0) == (gen.roll > 0));
    for (int d = 0; d < kDrums; ++d) // what plays is written now, and nothing more would be
    {
        CAPTURE(d);
        const auto& v = drum(d);
        CHECK(v.added.none());
        CHECK(v.output == shown[static_cast<std::size_t>(d)].output);
        CHECK((v.output & ~v.stored).none());
    }
    REQUIRE(bus.undo());
    CHECK(notes(0).empty());
}

TEST_CASE_METHOD(DrumArea, "A tap on a DRUM MACHINE's step writes that drum's note", "[app][generative][drums]")
{
    gen.route = model::GenRoute::Add;
    gen.enabled = false;
    const auto tap = [&](int step, int d) { return router.command({"seq.gen.drumStep", 0, step, d}); };
    REQUIRE(tap(4, 1));
    REQUIRE(tap(4, 0));
    CHECK(notes(4) == std::set{36, 38});
    CHECK(drum(1).stored[4]);
    CHECK(drum(0).stored[4]);
    CHECK_FALSE(drum(3).stored[4]);
    REQUIRE(tap(4, 1)); // and takes it out again
    CHECK(notes(4) == std::set{36});
    CHECK_FALSE(drum(1).stored[4]);
    REQUIRE(tap(4, 0));
    CHECK(pat.cells[0][4].empty());
    REQUIRE(bus.undo());
    CHECK(notes(4) == std::set{36});
    CHECK_FALSE(tap(16, 0)); // outside the loop
    CHECK_FALSE(tap(4, kDrums));
    CHECK_FALSE(tap(4, -1));

    // In GATE a step opens every drum, so a tap closes it.
    gen.enabled = true;
    gen.route = model::GenRoute::Gate;
    REQUIRE(tap(4, 5));
    CHECK(pat.cells[0][4].empty());

    // Every drum hears the note AUTO, or the player, gives it.
    gen.route = model::GenRoute::Add;
    gen.drumNotes[1] = 61;
    REQUIRE(tap(8, 1));
    CHECK(notes(8) == std::set{61});
    CHECK(drum(1).drumNote == 61);
    CHECK(tiles().drums[1].note == 61);
}

TEST_CASE_METHOD(DrumArea, "DRUM MACHINE names what it plays and leaves other tracks as they are",
                 "[app][generative][drums]")
{
    CHECK(tiles().plugin.empty());
    CHECK(tiles().channel == 1);
    const auto& v = drum(6);
    CHECK(v.drumName == "PERC");
    CHECK(v.roleName == "PERC");
    REQUIRE(router.command({"seq.gen.edit", 0, 0, 14})); // a rhythm: PERC's
    CHECK(gen.cell == 14);
    CHECK(gen.kitCell);
    CHECK(drum(6).roleName.empty());
    CHECK(drum(1).roleName == "SNARE");
    gen.kitCell = false;

    // LINK GEN passes it by: its drums are a kit already.
    scene.tracks[0].playback.sample = "Kick.wav";
    scene.tracks[1].playback.sample = "Snare.wav";
    scene.tracks[1].seq.gen.enabled = true;
    REQUIRE(router.command({"seq.gen.linkKit", 0, 1, 0}));
    CHECK(gen.kitRole == 0);
    CHECK(scene.tracks[1].seq.gen.kitRole != 0);

    // A track with one sound has no DRUM MACHINE, whatever its settings say.
    scene.tracks[0].type = model::TrackType::Sample;
    REQUIRE(router.command({"seq.gen.edit", 0, 0, 15}));
    CHECK_FALSE(gen.kitCell);
    REQUIRE(router.command({"seq.gen.linkKit", 0, 1, 0}));
    CHECK(gen.kitRole != 0);
    const auto& one = drum(1);
    CHECK_FALSE(one.drumsFit);
    CHECK_FALSE(one.drums);
    CHECK_FALSE(rows().drums[0]);
    CHECK(tiles().drums[0].note == -1);
}

TEST_CASE_METHOD(DrumArea, "Every DRUM MACHINE control on KIT is one edit, and undoes alone",
                 "[app][generative][drums]")
{
    gen.drums = false;
    gui::DrawList dl;
    double now = 1000;
    const auto frame = [&]
    {
        dl.clear();
        shell->frame(dl, now += 500);
    };
    shell->state().generateTab = 4;
    REQUIRE(shell->open("track.generate"));
    frame();
    const auto tap = [&](float x, float y)
    {
        hal::ControlEvent e{hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kDown};
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        shell->dispatch(e, now += 40);
        e.value = gui::touch::kUp;
        shell->dispatch(e, now += 20);
        frame();
    };
    bus.setClock([&] { return now; });
    const auto before = gen;
    tap(547, 512);
    CHECK(gen.drums);
    tap(1148, 290); // CLOSED HAT
    CHECK(shell->state().generateDrum == 3);
    tap(547, 456); // off
    CHECK(gen.drumsOff == 1 << 3);
    tap(1096, 456); // NOTE +
    CHECK(gen.drumNotes[3] == 43);
    now += 1000;
    tap(1194, 456); // AUTO
    CHECK(gen.drumNotes[3] == model::kGenDrumAuto);
    tap(547, 512);
    CHECK_FALSE(gen.drums);
    for (int i = 0; i < 5; ++i)
        REQUIRE(bus.undo());
    CHECK(gen == before);
}

TEST_CASE_METHOD(GenerateArea, "NOTES shows the kit's chords by name, and the notes WRITE STEPS writes",
                 "[app][generative][notes]")
{
    const int index = 0;
    app::ModelParamSource values(bus, &index);
    const auto view = [&]() -> const gui::screens::GenerateNotesView&
    { return *static_cast<const gui::screens::GenerateNotesView*>(router.view("generate.notes")); };
    CHECK(view().count == 0); // no part yet
    scene.tracks[0].type = model::TrackType::Midi;
    gen.feel = model::kGenFeelStart;
    gen.style = 10; // FUNK
    values.set("seq.gen.kit", 0, static_cast<float>(model::kit::Chords));
    values.set("seq.gen.key", 0, 4); // E
    REQUIRE(gen.kitRole == model::kit::Chords);
    REQUIRE(gen.key == 4);
    // The roman degrees of the player's own choice, by name: E minor, then its fourth and its sixth.
    values.set("seq.gen.scale", 0, static_cast<float>(model::kGenScaleFirst + 6)); // AEOLIAN
    values.set("seq.gen.tones", 0, 3);                                             // SEVENTH
    values.set("seq.gen.chord.p1", 0, 1);
    values.set("seq.gen.chord.p2", 0, 4);
    values.set("seq.gen.chord.p3", 0, 6);
    const auto name = [&](std::size_t bar) { return std::string_view(view().chords[bar].data()); };
    CHECK(name(0) == "Em7");
    CHECK(name(1) == "Am7");
    CHECK(name(2) == "Cmaj7");
    CHECK(view().root == 4);
    CHECK(view().tones == (1u << 4 | 1u << 7 | 1u << 11 | 1u << 2));
    CHECK(view().playing == -1);

    for (const auto role : {model::kit::Bass, model::kit::Lead, model::kit::Chords, model::kit::Techno})
    {
        CAPTURE(static_cast<int>(role));
        gen.kitRole = role;
        gen.enabled = false; // GEN OFF previews it, in its own key and over its own chords
        CHECK(view().count > 0);
        // Without a CHORDS part in the kit the others name them as FUNK would stack them.
        CHECK(name(0) == (role == model::kit::Chords ? "Em7" : "Em9"));
        CHECK(name(1) == (role == model::kit::Chords ? "Am7" : "Am9"));
        gen.enabled = true;
        using Note = std::pair<int, int>;
        std::set<Note> shown, written;
        const auto& v = view();
        for (int i = 0; i < v.count; ++i)
        {
            const auto& note = v.notes[static_cast<std::size_t>(i)];
            CHECK(note.length > 0);
            CHECK(note.start + note.length <= 16);
            shown.emplace(static_cast<int>(note.start), note.key);
        }
        CHECK((v.count > static_cast<int>(preview().output.count())) == (role == model::kit::Chords));
        REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
        for (int s = 0; s < 16; ++s)
            if (! pat.cells[0][static_cast<std::size_t>(s)].empty())
            {
                const auto chord = domain::chordOf(pat, scene.tracks[0], 0, s, 0);
                for (int n = 0; n < chord.count; ++n)
                    written.emplace(s, chord.notes[static_cast<std::size_t>(n)].pitch);
            }
        CHECK(shown == written);
        REQUIRE(bus.undo());
    }

    // With one, every page names the same chords.
    auto& stack = scene.tracks[1].seq.gen;
    stack = gen;
    stack.kitRole = model::kit::Chords;
    stack.tones = 1;
    CHECK(name(0) == "E5");
    stack.tones = 3;
    CHECK(name(0) == "Em7");
    stack.enabled = false;
    CHECK(name(0) == "Em9");
    stack = {};

    // FUNKY ROLL is for drums: SEQUENCE names no roll on a part that never plays one.
    gen.roll = 25;
    const auto roll = [&] { return static_cast<const gui::screens::SequenceView*>(router.view("sequence"))->genBurst; };
    CHECK(roll() == 0);
    gen.kitRole = model::kit::Snare;
    CHECK(roll() == 25);
    gen.roll = 0;

    // The steps' own notes show where they play: with MY PARTS, in ADD and in GATE. PLAY has the line there.
    gen.kitRole = model::kit::Bass;
    const auto at = [&](int step)
    {
        const auto& v = view();
        const auto* found = std::find_if(v.notes.begin(), v.notes.begin() + v.count,
                                         [&](const auto& n) { return static_cast<int>(n.start) == step; });
        return found == v.notes.begin() + v.count ? gui::screens::GenerateNotesView::Note{-1, 0, 0} : *found;
    };
    gen.mine = false;
    REQUIRE(at(0).start == 0);
    const int line = at(0).key;
    CHECK(line != 71);
    pat.cells[0][0].trig = model::Trig::Full;
    pat.cells[0][0].velocity = 100;
    pat.setLock({0, 0, model::LockSlot::MidiNote, 71});
    pat.setLock({0, 0, model::LockSlot::MidiLength, 3});
    CHECK(at(0).key == line);
    for (const int route : {0, 1, 2})
    {
        CAPTURE(route);
        gen.route = static_cast<model::GenRoute>(route);
        gen.mine = route == 0;
        CHECK(at(0).key == 71);
        CHECK(at(0).length == 3.0f);
    }
    gen.route = model::GenRoute{};
    gen.mine = false;
    CHECK(view().noted);
    scene.tracks[0].type = model::TrackType::Deck; // its steps are hot cues
    CHECK(view().count == 0);
    CHECK_FALSE(view().noted);

    // A sample shows what it sounds: its own note is SAMPLE NOTE, not the C that plays it.
    scene.tracks[0].type = model::TrackType::Sample;
    pat = {};
    const auto keys = [&]
    {
        std::vector<int> found;
        const auto& v = view();
        for (int i = 0; i < v.count; ++i)
            found.push_back(v.notes[static_cast<std::size_t>(i)].key);
        return found;
    };
    for (const auto stretch : {model::StretchMode::Off, model::StretchMode::Grain})
        for (const int sample : {0, 3, 9})
        {
            CAPTURE(static_cast<int>(stretch), sample);
            scene.tracks[0].playback.stretch = stretch;
            gen.sampleKey = sample;
            const auto played = keys();
            REQUIRE_FALSE(played.empty());
            for (const int key : played)
                CHECK((view().tones >> (key % 12) & 1u) != 0);
            // Written, and played by MY PARTS, they are the same.
            REQUIRE(router.command({"seq.gen.print", 0, 0, 0}));
            gen.mine = true;
            CHECK(keys() == played);
            gen.mine = false;
            REQUIRE(bus.undo());
        }
}

TEST_CASE_METHOD(GenerateArea, "KIT ROLE turns from the drums to CHORDS in one undo, and leaves DRUM MACHINE",
                 "[app][generative][notes]")
{
    const int index = 0;
    app::ModelParamSource values(bus, &index);
    double now = 1000;
    bus.setClock([&] { return now; });
    gen.feel = model::kGenFeelStart;
    gen.style = 3;
    gen.kitRole = model::kit::Bass;
    gen.key = 7;
    auto& other = scene.tracks[4].seq.gen;
    other.kitRole = model::kit::Tom - 1;
    other.style = 3;
    other.feel = model::kGenFeelStart;
    const auto before = other;
    for (const std::uint64_t gesture : {std::uint64_t{0}, std::uint64_t{77}}) // a knob, the selector
    {
        CAPTURE(gesture);
        for (int role = model::kit::Tom; role <= model::kit::Chords; ++role)
        {
            const gui::ParamSource::ParamEdit edit{"seq.gen.kit", static_cast<float>(role)};
            if (gesture != 0)
                values.setParams(4, {&edit, 1}, gesture);
            else
                values.set(edit.key, 4, edit.value);
            now += 50;
        }
        CHECK(other.kitRole == model::kit::Chords);
        CHECK(other.key == 7);
        REQUIRE(bus.undo());
        CHECK(other == before);
        now += 5000;
    }
    // A DRUM MACHINE that was the BASS before is the BASS again, in one step too.
    scene.tracks[0].type = model::TrackType::Midi;
    gen.drums = true;
    const auto machine = gen;
    values.set("seq.gen.kit", 0, static_cast<float>(model::kit::Bass));
    CHECK_FALSE(gen.drums);
    CHECK(gen.kitRole == model::kit::Bass);
    REQUIRE(bus.undo());
    CHECK(gen == machine);
    REQUIRE(bus.redo());
    const auto state = gen;
    values.set("seq.gen.kit", 0, static_cast<float>(model::kit::Bass)); // nothing left to do
    CHECK(gen == state);
    REQUIRE(bus.undo());
    CHECK(gen == machine);
}

TEST_CASE_METHOD(GenerateArea, "Choosing BASS, LEAD or CHORDS joins the harmony of the kit in one undo",
                 "[app][generative][notes]")
{
    const int index = 0;
    app::ModelParamSource values(bus, &index);
    gen.feel = model::kGenFeelStart;
    gen.style = 3;
    values.set("seq.gen.kit", 0, static_cast<float>(model::kit::Bass));
    values.set("seq.gen.key", 0, 7);
    values.set("seq.gen.chord.p2", 0, 5);
    const auto& lead = scene.tracks[4].seq.gen;
    const auto before = lead;
    values.set("seq.gen.kit", 4, static_cast<float>(model::kit::Lead));
    CHECK(lead.kitRole == model::kit::Lead);
    CHECK(lead.key == 7);
    CHECK(lead.chords == gen.chords);
    CHECK(lead.style == 3); // it is a part of the kit
    REQUIRE(bus.undo());
    CHECK(lead == before);
    REQUIRE(bus.redo());
    values.set("seq.gen.key", 4, 2); // whichever of them turns it, KEY is one
    CHECK(gen.key == 2);
    REQUIRE(bus.undo());
    CHECK(gen.key == 7);
    CHECK(lead.key == 7);
}
