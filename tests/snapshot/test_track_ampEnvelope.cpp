// AMP ENVELOPE on the default sample track. ENV DEST starts at NONE.
#include "snapshot/Screens.h"

#include "gui/core/Touch.h"
#include "gui/screens/ampenvelope/Mode2000View.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/EnvelopeEditor.h"
#include "model/Mode2000Envelope.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

TEST_CASE("snapshot.track_ampEnvelope: the default envelope and its destination", "[snapshot][envmod]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.ampEnvelope", "track_ampEnvelope");
    const auto& knob = fx.shell->strip().model().columns.back();
    REQUIRE(knob.spec != nullptr);
    CHECK(knob.spec->label == "ENV DEST");
    CHECK(knob.valueText == "NONE");
    CHECK(fx.shell->current().rail.front().label == "ENV DEST");
}

TEST_CASE("AMP ENVELOPE SHIFT turns decay and sustain on the selected track", "[snapshot][ampenv]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.ampEnvelope"));
    fx.settle();
    using Kind = hal::ControlEvent::Kind;
    fx.shell->dispatch({.kind = Kind::Press, .control = hal::Control::Shift}, fx.now);
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob3, .value = 5}, fx.now);
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob4, .value = 40}, fx.now);
    const auto scope = fx.shell->state().trackScope();
    CHECK(fx.values.get("env.decay", scope) == 5.0f);
    CHECK(fx.values.get("env.sustain", scope) == 40.0f);
}

TEST_CASE("AMP SHIFT drags the modulation attack and cancels a drag on page or scene change", "[snapshot][envmod]")
{
    snapshot::ShellFixture fx(false);
    REQUIRE(fx.shell->open("track.ampEnvelope"));
    using Kind = hal::ControlEvent::Kind;
    const auto scope = fx.shell->state().trackScope();
    const auto touch = [&](std::int16_t kind, int x) {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
        e.y = 126;
        e.value = kind;
        fx.shell->dispatch(e, fx.now);
    };
    fx.shell->dispatch({.kind = Kind::Press, .control = hal::Control::Shift}, fx.now);
    fx.settle();
    CHECK(fx.shell->strip().model().tab == "MOD ENVELOPE");

    // A scene switch during a drag must not write to the same pad in the next scene.
    touch(gui::touch::kDown, 272);
    fx.shell->state().scene = 2;
    touch(gui::touch::kDrag, 480);
    touch(gui::touch::kUp, 480);
    CHECK(fx.values.get("lfo.envelopeAttack", fx.shell->state().trackScope()) == 0);
    fx.shell->state().scene = 1;
    fx.settle();

    touch(gui::touch::kDown, 272);
    touch(gui::touch::kDrag, 480);
    const auto attack = fx.values.get("lfo.envelopeAttack", scope);
    CHECK(attack > 0);
    fx.shell->dispatch({.kind = Kind::Release, .control = hal::Control::Shift}, fx.now);
    touch(gui::touch::kDrag, 800);
    touch(gui::touch::kUp, 800);
    CHECK(fx.values.get("env.attack", scope) == 0);
    CHECK(fx.values.get("env.velocity", scope) == 127);
    CHECK(fx.values.get("lfo.envelopeAttack", scope) == attack);

    fx.shell->dispatch({.kind = Kind::Press, .control = hal::Control::Shift}, fx.now);
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob5, .value = -64}, fx.now);
    fx.settle();
    CHECK(fx.shell->strip().model().tab == "AMP FOLLOW");
    CHECK(fx.shell->strip().model().columns[0].inactive);
    touch(gui::touch::kDown, 272);
    touch(gui::touch::kDrag, 480);
    touch(gui::touch::kUp, 480);
    CHECK(fx.values.get("env.attack", scope) == 0);
    CHECK(fx.values.get("lfo.envelopeAttack", scope) == attack);
}

TEST_CASE("AMP ENVELOPE: with SYNC on, the time columns show note lengths, and a stock project's 1/16 steps",
          "[snapshot][ampenv]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.ampEnvelope"));
    const auto scope = fx.shell->state().trackScope();
    const auto text = [&](int column) {
        fx.settle();
        return std::string(fx.shell->strip().model().columns[static_cast<std::size_t>(column)].valueText);
    };
    fx.values.set("env.attack", scope, 72);
    fx.values.set("env.hold", scope, 112);
    fx.values.set("env.release", scope, 127);
    CHECK(text(1).empty()); // SYNC off: the column's own formatter (the free time)
    fx.values.set("env.sync", scope, 1);
    CHECK(text(1) == "1/4");
    CHECK(text(2) == "2 BAR");
    CHECK(text(3) == "4 BAR");
    // A stock-format project counts 1/16 steps from its own table, as stock shows them: ATTACK 101 = 22 and HOLD 101
    // = 23 (attack has its own table above 96), RELEASE 60 = 8 (one second at 120 BPM).
    fx.values.stockTiming = true;
    fx.values.set("env.attack", scope, 101);
    fx.values.set("env.hold", scope, 101);
    fx.values.set("env.release", scope, 60);
    CHECK(text(1) == "22");
    CHECK(text(2) == "23");
    CHECK(text(3) == "8");
    fx.values.set("env.sync", scope, 0); // free: the stock table's times
    CHECK(text(1) == "2.75 s");
    CHECK(text(3) == "1.00 s");
}

// 2000 MODE (docs/2000-mode.md): a SAMPLE track's AMP ENVELOPE shows the 2000's envelope. The expected numbers are
// worked by hand from VMPC's law (rate = round(0x3fff · 0x1000 / (0x57db · ms)), length = 2 · 0x3fff / rate / 11 ms).
TEST_CASE("AMP ENVELOPE in 2000 MODE: the columns show the 2000's values and times, HOLD as END or START",
          "[snapshot][ampenv][mode2000]")
{
    using Kind = hal::ControlEvent::Kind;
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.ampEnvelope"));
    const auto scope = fx.shell->state().trackScope();
    const auto text = [&](int column)
    {
        fx.settle();
        return std::string(fx.shell->strip().model().columns[static_cast<std::size_t>(column)].valueText);
    };
    fx.values.set("env.attack", scope, 110);  // 2000 ATTACK 87: 3785 ms, rate 1
    fx.values.set("env.release", scope, 57);  // DECAY 45: 1013 ms, rate 2
    CHECK(text(1).empty());                   // 2000 MODE OFF: the column's own formatter
    fx.values.set("project.mode2000", scope, 1);
    const auto& columns = fx.shell->strip().model().columns;
    fx.settle();
    REQUIRE(columns[0].spec->label == "LEVEL");
    REQUIRE(columns[1].spec->label == "ATTACK");
    REQUIRE(columns[2].spec->label == "DECAY MODE");
    REQUIRE(columns[3].spec->label == "DECAY");
    REQUIRE(columns[4].spec->label == "VOICE");
    CHECK(text(1) == "87 \xC2\xB7 2.98 s");
    CHECK(text(2) == "END");
    CHECK(text(3) == "45 \xC2\xB7 992 ms");
    fx.values.set("env.release", scope, 128); // INFINITY: DECAY 100, 5000 ms
    CHECK(text(3) == "100 \xC2\xB7 2.98 s");
    fx.values.set("env.attack", scope, 0);
    fx.values.set("env.hold", scope, 10);     // any finite HOLD is START
    CHECK(text(1) == "0 \xC2\xB7 0 ms");
    CHECK(text(2) == "START");
    fx.values.set("env.sync", scope, 1);      // SYNC does not apply: the same values
    CHECK(text(1) == "0 \xC2\xB7 0 ms");
    CHECK(text(3) == "100 \xC2\xB7 2.98 s");
    fx.values.set("env.sync", scope, 0);
    // HOLD's knob is the DECAY MODE switch: one detent up is END, one down START, from any value.
    fx.values.set("env.hold", scope, 50);
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob3, .value = 1}, fx.now);
    CHECK(fx.values.get("env.hold", scope) == 128.0f);
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob3, .value = 1}, fx.now);
    CHECK(fx.values.get("env.hold", scope) == 128.0f);
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob3, .value = -1}, fx.now);
    CHECK(fx.values.get("env.hold", scope) == 0.0f);
    CHECK(text(2) == "START");
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob2, .value = 1}, fx.now);
    CHECK(fx.values.get("env.attack", scope) == 1.0f); // ATTACK still turns by one
    fx.values.set("track.type", scope, 2);    // a MIDI track: DriftOS's envelope, its own captions and HOLD
    CHECK(text(2).empty());
    fx.shell->dispatch({.kind = Kind::Turn, .control = hal::Control::Knob3, .value = 1}, fx.now);
    CHECK(fx.values.get("env.hold", scope) == 1.0f);
}

TEST_CASE("AMP ENVELOPE in 2000 MODE: SYNC is greyed out and a tap leaves it", "[snapshot][ampenv][mode2000]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.ampEnvelope"));
    const auto scope = fx.shell->state().trackScope();
    const auto syncAt = [&]
    {
        for (const auto& c : fx.settle().commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == "SYNC")
                return c;
        FAIL("no SYNC");
        return gui::DrawCmd {};
    };
    const auto tap = [&](const gui::DrawCmd& c)
    {
        for (const auto kind : {gui::touch::kDown, gui::touch::kUp})
        {
            hal::ControlEvent e;
            e.kind = hal::ControlEvent::Kind::Touch;
            e.control = hal::Control::Screen;
            e.x = static_cast<std::int16_t>(std::lround((c.rect.x + c.rect.w / 2) / gui::touch::kToCanvas));
            e.y = static_cast<std::int16_t>(std::lround((c.rect.y + c.rect.h / 2) / gui::touch::kToCanvas));
            e.value = kind;
            fx.shell->dispatch(e, fx.now);
        }
    };
    const auto off = syncAt();
    tap(off); // 2000 MODE OFF: SYNC toggles
    CHECK(fx.values.get("env.sync", scope) == 1.0f);
    tap(off);
    CHECK(fx.values.get("env.sync", scope) == 0.0f);
    fx.values.set("project.mode2000", scope, 1);
    const auto on = syncAt();
    CHECK(on.argb != off.argb); // drawn disabled
    tap(on);
    CHECK(fx.values.get("env.sync", scope) == 0.0f);
    fx.values.set("env.sync", scope, 1); // a project saved with SYNC on keeps it for 2000 MODE OFF
    tap(syncAt());
    CHECK(fx.values.get("env.sync", scope) == 1.0f);
    // The graph's time axis: note values with SYNC (2000 MODE OFF), seconds in 2000 MODE.
    const auto noteAxis = [&]
    {
        constexpr auto plot = gui::EnvelopeEditor::kPlot;
        int notes = 0, times = 0;
        for (const auto& c : fx.settle().commands())
            if (c.op == gui::DrawCmd::Op::Text && std::fabs(c.rect.y - (plot.bottom() + 24)) < 0.5f)
            {
                const auto t = fx.dl.textOf(c);
                notes += t.find('/') != std::string_view::npos || t.find("BAR") != std::string_view::npos;
                times += t.ends_with(" s") || t.ends_with(" ms");
            }
        return std::pair {notes, times};
    };
    CHECK(noteAxis() == std::pair {0, 5});
    fx.values.set("project.mode2000", scope, 0);
    CHECK(noteAxis().first > 0);
}

TEST_CASE("AMP ENVELOPE in 2000 MODE draws the 2000's envelope over the track's sample and drags it",
          "[snapshot][ampenv][mode2000]")
{
    using Kind = hal::ControlEvent::Kind;
    const gui::WaveOverview overview {.levels = {}, .frames = 44100}; // one second at 44.1 kHz
    gui::screens::SampleViews samples;
    samples.tracks[0] = {&overview, overview.frames};
    snapshot::ShellFixture fx;
    fx.views["samples"] = &samples;
    REQUIRE(fx.shell->open("track.ampEnvelope"));
    const auto scope = fx.shell->state().trackScope();
    fx.values.set("env.release", scope, 28); // DECAY 22, 242 ms: rate 12, a 248 ms decay
    const auto texts = [&]
    {
        std::vector<std::pair<std::string, float>> out; // text, x
        for (const auto& c : fx.settle().commands())
            if (c.op == gui::DrawCmd::Op::Text)
                out.emplace_back(std::string(fx.dl.textOf(c)), c.rect.x);
        return out;
    };
    const auto find = [](const auto& all, std::string_view what)
    {
        for (const auto& [t, x] : all)
            if (t == what)
                return x;
        return -1.0f;
    };
    // OFF: HOLD INFINITY holds (∞), R at the right.
    auto drawn = texts();
    CHECK(find(drawn, "\xE2\x88\x9E") > 0);
    CHECK(find(drawn, "END") < 0);

    // ON, END: the sample plays 970 ms (1 s less 30 ms), so the decay starts on the timer of 720 ms (72 ticks) and
    // ends before the forced stop at 970 ms; the shutdown ends at 43840 frames (0.994 s), so the window is 2 s. R sits
    // at the decay's start: x = 256 + 976 · 0.72 / 2 = 607.36. H at the right reads END.
    fx.values.set("project.mode2000", scope, 1);
    fx.shell->state().selectedTrack = 2; // a new track: the window re-fits
    fx.settle();
    fx.shell->state().selectedTrack = 1;
    drawn = texts();
    CHECK(find(drawn, "END") > 0);
    CHECK(find(drawn, "\xE2\x88\x9E") < 0);
    CHECK(find(drawn, "D") == Catch::Approx(607.36f).margin(0.01f));
    CHECK(fx.shell->strip().model().columns[3].valueText == "22 \xC2\xB7 248 ms");

    // The curve: the fill under it is one 2 lpx column per step, its top at the curve. Every column's level is the
    // law's (the engine's, test_mode2000_envelope.cpp) at that time; on the shutdown's tail, drawn through eight
    // chords, it may lie above the law by a chord's sag, at most 0.021 of full scale (0.16 · 0.133). The fill ends
    // where the level reaches 0 (reachesZeroS; < 0: not checked). The window is the editor's fit of that envelope.
    namespace m2k = model::ampenv2000;
    using Stage = model::ampenv::EnvStage;
    struct Case
    {
        float pitch = 0;
        int hold = 128, release = 28;
        std::int32_t frames = 44100;
        double reachesZeroS = -1;
    };
    const auto curveIs = [&](const Case& k)
    {
        samples.tracks[0].frames = k.frames;
        fx.values.set("playback.pitch", scope, k.pitch);
        fx.values.set("env.hold", scope, static_cast<float>(k.hold));
        fx.values.set("env.release", scope, static_cast<float>(k.release));
        fx.shell->state().selectedTrack = 2; // a new track: the window re-fits
        fx.settle();
        fx.shell->state().selectedTrack = 1;
        m2k::Setup setup;
        setup.decayMs = m2k::stageMs(Stage::Release, static_cast<std::uint8_t>(k.release));
        setup.holdMs = m2k::stageMs(Stage::Hold, static_cast<std::uint8_t>(k.hold));
        setup.note.frames44 = k.frames;
        setup.note.pitchStep = m2k::pitchStep(k.pitch * 100.0f);
        const auto plan = m2k::plan(setup);
        gui::EnvelopeModel model;
        gui::screens::amp2000::traceOf(plan, model.trace);
        const auto window = static_cast<double>(gui::EnvelopeEditor::fitWindow(model));
        const double tailFrom = plan.forcedStopTicks == m2k::kNoTick ? 1e18 : plan.forcedStopTicks * 441.0 + 4;
        CAPTURE(k.pitch, k.hold, k.release, k.frames, window);
        constexpr auto plot = gui::EnvelopeEditor::kPlot;
        int columns = 0, onTail = 0;
        float lastX = 0;
        for (const auto& c : fx.settle().commands())
        {
            if (c.op != gui::DrawCmd::Op::Fill || c.rect.w != 2 || c.rect.x < plot.x ||
                std::fabs(c.rect.y + c.rect.h - plot.bottom()) > 0.01f)
                continue;
            const double seconds = static_cast<double>((c.rect.x + 1 - plot.x) / plot.w) * window;
            const double frames = seconds * 44100;
            const auto f0 = static_cast<std::int64_t>(std::floor(frames));
            const double law = std::lerp(m2k::levelAfter(plan, f0), m2k::levelAfter(plan, f0 + 1),
                                         frames - static_cast<double>(f0));
            const double top = static_cast<double>((plot.bottom() - c.rect.y) / plot.h);
            CAPTURE(c.rect.x, seconds);
            if (frames > tailFrom)
            {
                CHECK(top >= law - 2e-3);
                CHECK(top <= law + 0.025);
                ++onTail;
            }
            else
                CHECK(top == Catch::Approx(law).margin(2e-3));
            ++columns;
            lastX = std::max(lastX, c.rect.x);
        }
        CHECK(columns > 40);
        if (k.reachesZeroS >= 0) // the last column filled: its middle (x + 1) still half a pixel above the bottom
        {
            const double zeroX = static_cast<double>(plot.x) + static_cast<double>(plot.w) * k.reachesZeroS / window;
            CHECK(static_cast<double>(lastX) + 1 <= zeroX);
            CHECK(static_cast<double>(lastX) + 1 > zeroX - 3);
        }
        return std::pair {window, onTail};
    };
    // The decay starts on tick 72 (31752 frames) and reaches 0 after ⌈0x3fff · 8 / 12⌉ = 10922 more.
    CHECK(curveIs({.reachesZeroS = (31752 + 10922) / 44100.0}).first == 2.0);
    // PITCH +12: twice as fast. The sample plays 485 ms; rate round(0x3fff · 0x2000 / (0x57db · 242)) = 25 lasts
    // 119 ms; the decay starts on tick 37 (16317 frames) and reaches 0 after ⌈0x3fff · 8 / 25⌉ = 5243 more.
    CHECK(curveIs({.pitch = 12, .reachesZeroS = (16317 + 5243) / 44100.0}).first < 1.0);
    // START (any finite HOLD): the decay from the attack's end, its first timer at 20 ms, cut by the forced stop at
    // 250 ms (25 ticks) into the shutdown, long before the sample's end.
    CHECK(curveIs({.hold = 0}).first < 1.0);
    // RELEASE 0 in END on a 0.1 s sample: the forced stop and the decay's timer coincide (7 ticks, 70 ms), so the
    // note holds full level to 3087 frames, drops to 0.16 in 3 frames and fades over the 24 ms tail, in a 0.2 s window.
    const auto [window, onTail] = curveIs({.release = 0, .frames = 4410});
    CHECK(window == Catch::Approx(0.2));
    CHECK(onTail > 20); // the fill stops once the tail is under half a pixel, about 443 frames (49 lpx) into it
    curveIs({}); // back to the case the handles are checked on

    const auto touch = [&](std::int16_t kind, float x, float y)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        e.value = kind;
        fx.shell->dispatch(e, fx.now);
    };
    // R left: the RELEASE whose decay starts nearest the touch, a longer decay that still ends by the sample's end.
    // A long decay's rate is a whole number per frame, so here it can start only at 0.23, 0.38, 0.47 or 0.55 s (rates
    // 4 … 7: 744, 595, 496, 425 ms, each started on the tick that ends it by 970 ms). x 500 (0.5 s in the 2 s window)
    // takes 0.47 s; x 441.44 (0.38 s) takes 0.38 s. Every END decay ends near the sample's end, so only the start
    // tells the two apart.
    const auto releaseStartsAt = [&]
    {
        const auto release = static_cast<std::uint8_t>(fx.values.get("env.release", scope));
        m2k::Setup dragged;
        dragged.decayMs = m2k::stageMs(Stage::Release, release);
        dragged.note.frames44 = 44100;
        return static_cast<double>(m2k::stages(m2k::plan(dragged)).decayStart) / 44100.0;
    };
    touch(gui::touch::kDown, 607, 542);
    touch(gui::touch::kDrag, 500, 542);
    touch(gui::touch::kUp, 500, 542);
    CHECK(fx.values.get("env.release", scope) > 28);
    CHECK(releaseStartsAt() == Catch::Approx(0.47).margin(1e-3));
    fx.settle();
    const float at = find(texts(), "D"); // a drag keeps the grab's offset: take R where it is drawn
    touch(gui::touch::kDown, at, 542);
    touch(gui::touch::kDrag, 441.44f, 542);
    touch(gui::touch::kUp, 441.44f, 542);
    CHECK(releaseStartsAt() == Catch::Approx(0.38).margin(1e-3));
    CHECK(fx.values.get("env.hold", scope) == 128);
    // R past the plot's right end: the latest decay start (the shortest decay, ending at 0.97 s), never INFINITY,
    // whose 5000 ms decay starts earliest.
    const float before = fx.values.get("env.release", scope);
    fx.settle();
    const float r = find(texts(), "D");
    touch(gui::touch::kDown, r, 542);
    touch(gui::touch::kDrag, 1250, 542);
    touch(gui::touch::kUp, 1250, 542);
    CHECK(fx.values.get("env.release", scope) < 128);
    CHECK(releaseStartsAt() > 0.9);
    fx.values.set("env.release", scope, before);
    fx.settle();
    // H left from END into the plot (x 400): START (HOLD 0), wherever it lands.
    touch(gui::touch::kDown, 1176, 202);
    touch(gui::touch::kDrag, 400, 202);
    touch(gui::touch::kUp, 400, 202);
    CHECK(fx.values.get("env.hold", scope) == 0.0f);
    drawn = texts();
    CHECK(find(drawn, "END") < 0);
}

TEST_CASE("AMP ENVELOPE in 2000 MODE says when the note is too short to sound", "[snapshot][ampenv][mode2000]")
{
    // The 2000's 30 ms rule (docs/2000-mode.md): a 1000-frame sample (22 ms) plays nothing; the graph says so across
    // the plot, in the warning ink.
    const gui::WaveOverview overview {.levels = {}, .frames = 1000};
    gui::screens::SampleViews samples;
    samples.tracks[0] = {&overview, overview.frames};
    snapshot::ShellFixture fx;
    fx.views["samples"] = &samples;
    REQUIRE(fx.shell->open("track.ampEnvelope"));
    const auto scope = fx.shell->state().trackScope();
    const auto& p = gui::theme::palette(fx.shell->state().skin);
    const auto says = [&]
    {
        for (const auto& c : fx.settle().commands())
            if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == "TOO SHORT \xC2\xB7 SILENT IN 2000 MODE")
            {
                CHECK(c.argb == p.warn);
                return true;
            }
        return false;
    };
    CHECK_FALSE(says()); // 2000 MODE OFF
    fx.values.set("project.mode2000", scope, 1);
    CHECK(says());
    fx.values.set("env.bypass", scope, 1);
    CHECK_FALSE(says());
    fx.values.set("env.bypass", scope, 0);
    samples.tracks[0].frames = 44100;
    CHECK_FALSE(says());
    samples.tracks[0].frames = 1000;
    fx.values.set("playback.loop", scope, 1);
    CHECK_FALSE(says());
}

TEST_CASE("2000 SAMPLE: one encoder detent per displayed value across both ramps and LEVEL",
          "[snapshot][mode2000]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.ampEnvelope"));
    const auto scope = fx.shell->state().trackScope();
    fx.values.set("project.mode2000", scope, 1);
    fx.settle();
    for (const std::size_t i : {0u, 1u, 3u})
    {
        const auto& spec = *fx.shell->strip().model().columns[i].spec;
        float raw = 0;
        for (int j = 0; j <= 100; ++j)
        {
            CAPTURE(i, j);
            char buf[16];
            spec.formatValue(raw, buf, sizeof buf);
            REQUIRE(std::string(buf) == std::to_string(j));
            CHECK(spec.step(0, j, true) == raw);
            if (j > 0)
                CHECK(spec.step(raw, -1, false) == spec.step(0, j - 1, false));
            raw = spec.step(raw, 1, false);
        }
    }
    fx.values.set("env.release", scope, 128); // saved INFINITY is DECAY 100
    fx.shell->dispatch({.kind = hal::ControlEvent::Kind::Turn, .control = hal::Control::Knob4, .value = -1}, fx.now);
    fx.settle();
    CHECK(fx.shell->strip().model().columns[3].valueText.starts_with("99 "));
    fx.values.set("project.mode2000", scope, 0);
    fx.settle();
    CHECK(fx.shell->strip().model().columns[2].spec->label == "HOLD");
    CHECK(fx.shell->strip().model().columns[3].spec->label == "RELEASE");
}

TEST_CASE("2000 SAMPLE: the RESAMPLE graph uses the tempo ratio even with stored TUNE", "[snapshot][mode2000]")
{
    gui::screens::SampleView sample;
    sample.resampleRate = 0.5;
    const auto get = [](std::string_view key, float fallback)
    {
        return key == "playback.pitch" ? 12.0f : (key == "playback.stretch" ? 1.0f : fallback);
    };
    CHECK(gui::screens::amp2000::noteOf(get, sample).pitchStep == 0x800);
}
