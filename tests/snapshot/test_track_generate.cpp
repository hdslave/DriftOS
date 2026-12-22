// GENERATE screen (track.generate): navigation in and out from SEQUENCE and HOME, touch & rotary controls,
// and SP-16 CLASSIC preview renders.
#include "gui/screens/sequence/GenerateView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "snapshot/Screens.h"

#include <cmath>
#include <string>

namespace
{
hal::ControlEvent touchEvt(std::int16_t val, float canvasX, float canvasY) noexcept
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.value = val;
    e.x = static_cast<std::int16_t>(std::lround(canvasX / gui::touch::kToCanvas));
    e.y = static_cast<std::int16_t>(std::lround(canvasY / gui::touch::kToCanvas));
    return e;
}
void tap(gui::Shell& sh, float x, float y, double t = 100.0)
{
    sh.dispatch(touchEvt(gui::touch::kDown, x, y), t);
    sh.dispatch(touchEvt(gui::touch::kUp, x, y), t + 20.0);
}

gui::screens::GenerateView makeDemoView(bool enabled, int route, int part, bool groove = false)
{
    gui::screens::GenerateView v;
    v.enabled = enabled;
    v.hits = 5;
    v.length = 16;
    v.effectiveLength = 16;
    v.rotate = 1;
    v.part = part;
    v.woggle = 55;
    v.rate = 2; // 1/4
    v.smooth = 40;
    v.disturb = 35;
    v.burst = 45;
    v.canRoll = true;
    v.route = route;
    v.seed = 0; // LINK

    v.groove = groove;
    v.hitDelta = groove ? 0 : 1;
    v.rotDelta = groove ? 0 : 1;
    v.liveHits = v.hits + v.hitDelta;
    v.liveRotate = v.rotate + v.rotDelta;
    v.liveVelocity = 112;
    v.liveStepped = 620;
    v.liveWoggled = 410;
    v.liveBurst = 4;

    v.traceWindowSteps = 16;
    v.tracePlayX = 0.36f;
    constexpr int steppedSeq[8] = {-420, 680, -180, 840, -610, 320, 740, -290};
    for (int i = 0; i < gui::screens::GenerateView::kTraceSamples; ++i)
    {
        const int b = (i * 8) / gui::screens::GenerateView::kTraceSamples;
        const int prev = steppedSeq[b > 0 ? b - 1 : 0];
        const int cur = steppedSeq[b];
        const float frac = static_cast<float>((i * 8) % gui::screens::GenerateView::kTraceSamples) /
                           static_cast<float>(gui::screens::GenerateView::kTraceSamples);
        const int slew = static_cast<int>(prev + (cur - prev) * frac);
        const int w = slew + (cur - slew) * 60 / 100 + ((b % 3 == 0 ? 180 : -140) * 35 / 100);
        v.traceStepped[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(cur);
        v.traceWoggled[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(std::clamp(w, -1000, 1000));
        v.traceTick[static_cast<std::size_t>(i)] = (i % 8 == 0) ? 1 : 0;
        v.traceBurst[static_cast<std::size_t>(i)] = (cur > 650 && (i % 4 == 0)) ? 4 : 0;
    }

    v.wheelSteps = 16;
    v.wheelPlayIndex = 5;
    v.playStep = 6;
    v.patternLength = 32;
    v.loopStart = 0;
    v.loopLength = 16;

    const auto euclid = [](int h, int n, int rot, int p, int idx) {
        auto wrap = [n](int x) {
            int m = x % n;
            return m < 0 ? m + n : m;
        };
        auto body = [n](int k, int i) { return k > 0 && ((i * k) % n) < k; };
        int at = wrap(wrap(idx) - rot);
        switch (p & 3)
        {
        case 1: return body(h, wrap(at - n / 2));
        case 2: return h > 0 && h < n && ! body(h, at);
        case 3: return body(h / 2, at);
        default: return body(h, at);
        }
    };
    for (int pt = 0; pt < 4; ++pt)
    {
        std::uint32_t m = 0;
        for (int i = 0; i < 16; ++i)
            if (euclid(v.liveHits, 16, v.liveRotate, pt, i))
                m |= std::uint32_t {1} << i;
        v.partMasks[static_cast<std::size_t>(pt)] = m;
    }
    for (int i = 0; i < 16; ++i)
        if (euclid(v.hits, 16, v.rotate, v.part, i))
            v.basePartMask |= std::uint32_t {1} << i;

    constexpr int storedIdx[] = {0, 3, 4, 8, 10, 12, 14};
    for (int s : storedIdx)
    {
        v.stored.set(static_cast<std::size_t>(s));
        v.wheelStored |= std::uint32_t {1} << s;
    }
    const std::uint32_t activeMask = v.partMasks[static_cast<std::size_t>(v.part & 3)];
    for (int i = 0; i < 16; ++i)
    {
        const bool st = ((v.wheelStored >> i) & 1u) != 0;
        const bool hit = ((activeMask >> i) & 1u) != 0;
        const bool out = route == 1 ? (st && hit) : (route == 2 ? (st || hit) : hit);
        const bool bare = out && ! st;
        v.added.set(static_cast<std::size_t>(i), bare);
        if (out)
        {
            v.wheelOut |= std::uint32_t {1} << i;
            v.output.set(static_cast<std::size_t>(i));
            v.wheelVel[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(70 + ((i * 19) % 55));
            v.stepVel[static_cast<std::size_t>(i)] = v.wheelVel[static_cast<std::size_t>(i)];
            if (bare && (i == 2 || i == 13))
            {
                v.wheelBurst[static_cast<std::size_t>(i)] = 4;
                v.stepBurst[static_cast<std::size_t>(i)] = 4;
            }
        }
        else if (st)
        {
            v.wheelGated |= std::uint32_t {1} << i;
            v.gated.set(static_cast<std::size_t>(i));
        }
    }
    return v;
}

// The GENERATE top bar's rhythm badge (x 610..666, y 152..208): the die glyph adds a rounded-square face stroke,
// while the loop glyph (Kind::Sync) is drawn from fills only. The badge border is the only other stroke there.
const gui::DrawCmd* badgeDiceFace(const gui::DrawList& dl)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Stroke && c.rect.x >= 610 && c.rect.right() <= 666 && c.rect.y >= 152 &&
            c.rect.bottom() <= 208 && c.rect.w < 40)
            return &c;
    return nullptr;
}
bool badgeShowsInk(const gui::DrawList& dl, std::uint32_t argb)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.argb == argb && c.rect.x >= 610 && c.rect.right() <= 666 &&
            c.rect.y >= 152 && c.rect.bottom() <= 208)
            return true;
    return false;
}
} // namespace

TEST_CASE("GENERATE starts with three controls and reveals the selected modules", "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    fx.values.set("ui.theme", 0, 3);
    auto& sh = *fx.shell;
    sh.state().skin = gui::theme::Skin::Classic;
    REQUIRE(sh.open("track.generate"));
    auto shows = [&](std::string_view label)
    {
        for (const auto& cmd : fx.dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text && fx.dl.textOf(cmd) == label)
                return true;
        return false;
    };
    snapshot::writePpm(snapshot::render(fx.settle()), APP_ARTIFACT_DIR "/generate-screen-euclidean.ppm");
    CHECK(shows("EUCLIDEAN"));
    CHECK(shows("ZULARIC"));
    CHECK(shows("WOGGLE CLOCK MOD"));
    CHECK_FALSE(shows("GHOST"));
    CHECK_FALSE(shows("FUNKY ROLL"));
    CHECK_FALSE(shows("SEED"));
    tap(sh, 840, 300, fx.now + 100);
    fx.settle();
    CHECK(shows("GHOST"));
    CHECK(shows("BEMBE"));
    CHECK(shows("CLOSE"));
    CHECK_FALSE(shows("FUNKY ROLL"));
    tap(sh, 1170, 234, fx.now + 100);
    fx.settle();
    CHECK(shows("FUNKY ROLL"));
    CHECK(shows("GHOST"));
    CHECK_FALSE(shows("BEMBE"));
    tap(sh, 530, 234, fx.now + 100);
    fx.settle();
    CHECK_FALSE(shows("GHOST"));
    CHECK(shows("FUNKY ROLL"));
    tap(sh, 1170, 234, fx.now + 100);
    fx.settle();
    CHECK_FALSE(shows("FUNKY ROLL"));
    CHECK(shows("EUCLIDEAN"));
}

TEST_CASE("GENERATE shows the full Euclidean loop count even when the ring shows only 32 steps",
          "[snapshot][generative]")
{
    gui::screens::GenerateView v;
    v.length = 0;
    v.patternLength = v.loopLength = v.effectiveLength = 64;
    v.wheelSteps = 32;
    v.partMasks[0] = 0x10001u;
    snapshot::ShellFixture fx(false);
    fx.views["generate"] = &v;
    REQUIRE(fx.shell->open("track.generate"));
    const auto& dl = fx.settle();
    bool fullCount = false;
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text)
            fullCount |= dl.textOf(cmd) == "4/64";
    CHECK(fullCount);
}

TEST_CASE("GENERATE wheel follows a drag started on its rim and stays on the original track", "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    REQUIRE(sh.open("track.generate"));
    fx.settle();
    const auto scope = sh.state().trackScope();
    const auto angle = [&] { return fx.values.get("seq.gen.rotate", scope); };
    const auto move = [&](std::int16_t action, float x, float y)
    { sh.dispatch(touchEvt(action, x, y), fx.now += 2); };
    move(gui::touch::kDown, 308, 404);
    REQUIRE(angle() == 4);
    move(gui::touch::kDrag, 196, 516);
    CHECK(angle() == 8);
    move(gui::touch::kDrag, 196, 404); // crossing the hub cannot toggle or change the angle
    CHECK(angle() == 8);
    CHECK(fx.values.get("seq.gen.on", scope) == 0);
    move(gui::touch::kDrag, 84, 404);
    CHECK(angle() == 12);
    move(gui::touch::kUp, 84, 404);
    move(gui::touch::kDown, 196, 404);
    move(gui::touch::kDrag, 196, 292);
    move(gui::touch::kUp, 196, 292);
    CHECK(angle() == 12);
    CHECK(fx.values.get("seq.gen.on", scope) == 1);
    move(gui::touch::kDown, 308, 404);
    sh.selectTrack(2);
    move(gui::touch::kDrag, 196, 516);
    move(gui::touch::kUp, 196, 516);
    CHECK(angle() == 4);
    CHECK(fx.values.get("seq.gen.rotate", sh.state().trackScope()) == 0);
}

TEST_CASE("GENERATE refreshes the last playhead and hardware bar changes while stopped", "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    REQUIRE(sh.open("track.generate"));
    sh.state().bars.setCount(2);
    sh.state().playing = true;
    fx.settle();
    sh.state().playing = false;
    CHECK(sh.dirty(fx.now + 1000));
    fx.settle();
    REQUIRE_FALSE(sh.dirty(fx.now + 1000));
    sh.state().bars.select(1);
    CHECK(sh.dirty(fx.now + 1000));
    fx.settle();
    CHECK_FALSE(sh.dirty(fx.now + 1000));
}

TEST_CASE("GENERATE accepts touches at the enlarged edges and leaves gaps inactive", "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    fx.values.set("ui.theme", 0, 3);
    auto& sh = *fx.shell;
    sh.state().skin = gui::theme::Skin::Classic;
    const auto scope = sh.state().trackScope();
    REQUIRE(sh.open("track.sequence"));
    fx.settle();
    auto touch = [&](float x, float y)
    {
        tap(sh, x, y, fx.now + 100);
        fx.settle();
    };

    touch(1212, 356);
    REQUIRE(sh.current().id == "track.generate");
    touch(100, 204);
    CHECK(fx.values.get("seq.gen.on", scope) == 1);
    touch(476, 204);
    CHECK(fx.values.get("seq.gen.route", scope) == 2);
    touch(352, 348);
    CHECK(fx.values.get("seq.gen.hits", scope) == 3);

    touch(840, 300); // add Zularic
    touch(380, 264);
    CHECK(fx.values.get("seq.gen.cell", scope) == 1);
    touch(252, 244); // name between the arrows
    touch(380, 272); // gap above the part rows
    CHECK(fx.values.get("seq.gen.cell", scope) == 1);
    touch(184, 264);
    CHECK(fx.values.get("seq.gen.cell", scope) == 0);

    const auto& cols = sh.strip().model().columns;
    touch(1088, 264); // add Woggle
    REQUIRE(cols[4].spec != nullptr);
    touch(1088, 272); // just below CLOSE
    CHECK(cols[4].spec != nullptr);
    REQUIRE(cols[3].spec != nullptr);
    CHECK(cols[3].spec->label == "PART");
    touch(504, 264); // close Zularic. Knob 4 now controls Woggle's roll amount.
    REQUIRE(cols[3].spec != nullptr);
    CHECK(cols[3].spec->label == "FUNKY ROLL");
    touch(1248, 264);
    CHECK(cols[3].spec == nullptr);
    CHECK(cols[4].spec == nullptr);
    touch(1060, 204);
    CHECK(sh.current().id == "track.sequence");
}

TEST_CASE("GENERATE patches WOGGLE to HITS, ROTATE and VEL and picks its INPUT",
          "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    fx.values.set("ui.theme", 0, 3);
    auto& sh = *fx.shell;
    sh.state().skin = gui::theme::Skin::Classic;
    const auto scope = sh.state().trackScope();
    REQUIRE(sh.open("track.generate"));
    fx.settle();
    auto shows = [&](std::string_view label)
    {
        for (const auto& cmd : fx.dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text && fx.dl.textOf(cmd) == label)
                return true;
        return false;
    };
    auto touch = [&](float x, float y)
    {
        tap(sh, x, y, fx.now + 100);
        fx.settle();
    };
    auto get = [&](const char* key) { return fx.values.get(key, scope); };

    touch(840, 460); // add Woggle alone
    REQUIRE(shows("FUNKY ROLL"));
    CHECK(shows("VEL"));
    CHECK_FALSE(shows("SLIDE"));
    CHECK_FALSE(shows("GRID"));
    CHECK(shows("WOGGLED"));
    CHECK(get("seq.gen.toHits") == 1);
    CHECK(get("seq.gen.toRotate") == 1);
    CHECK(get("seq.gen.toVel") == 1);

    CHECK(shows("GROOVE"));
    touch(1000, 244);
    CHECK(get("seq.gen.groove") == 1);
    CHECK(shows("TURN KNOB 5"));
    CHECK_FALSE(shows("VEL"));

    auto gv = makeDemoView(true, 0, 0, true);
    gv.stepTiming[1] = -42;
    gv.stepTiming[5] = 36;
    gv.stepTiming[2] = 96; // silent steps are excluded from the range
    fx.views["generate"] = &gv;
    snapshot::writePpm(snapshot::render(fx.settle()), APP_ARTIFACT_DIR "/generate-screen-groove.ppm");
    CHECK(shows("EARLY 4.4%"));
    CHECK(shows("LATE 3.8%"));
    CHECK_FALSE(shows("HITS REPEAT"));
    CHECK_FALSE(shows("HITS CAN CHANGE"));
    // GROOVE keeps the hits: the green lit loop badge, still over the next pass.
    CHECK(badgeDiceFace(fx.dl) == nullptr);
    CHECK(badgeShowsInk(fx.dl, gui::tokens::classic.play));
    fx.settle();
    CHECK(badgeDiceFace(fx.dl) == nullptr);
    // Without GROOVE, Woggle's PATCH moves the hits: the die, cycling its colour.
    gv.groove = false;
    fx.now = 30000;
    fx.settle();
    CHECK(badgeDiceFace(fx.dl) != nullptr);
    CHECK_FALSE(badgeShowsInk(fx.dl, gui::tokens::classic.play));
    const auto diceInk = badgeDiceFace(fx.dl)->argb;
    fx.now = 36000;
    fx.settle();
    CHECK(badgeDiceFace(fx.dl) != nullptr);
    CHECK(badgeDiceFace(fx.dl)->argb != diceInk);
    // Reduce Motion holds the die on one colour.
    sh.state().reduceMotion = true;
    fx.now = 40000;
    fx.settle();
    CHECK(badgeDiceFace(fx.dl) != nullptr);
    const auto heldInk = badgeDiceFace(fx.dl)->argb;
    fx.now = 44000;
    fx.settle();
    CHECK(badgeDiceFace(fx.dl)->argb == heldInk);
    sh.state().reduceMotion = false;
    gv.toRotate = gv.toHits = false;
    fx.settle();
    CHECK(badgeDiceFace(fx.dl) == nullptr);
    CHECK(badgeShowsInk(fx.dl, gui::tokens::classic.play));
    gv.cellName = "RANDOM";
    gv.groove = true;
    fx.settle();
    CHECK(badgeDiceFace(fx.dl) != nullptr);
    gv.hits = 16;
    fx.settle();
    CHECK(badgeDiceFace(fx.dl) == nullptr);
    gv.variesByStep = true;
    fx.settle();
    CHECK(badgeDiceFace(fx.dl) != nullptr);
    gv.frozen = true;
    fx.settle();
    CHECK(badgeDiceFace(fx.dl) == nullptr);
    CHECK(badgeShowsInk(fx.dl, gui::tokens::classic.play));
    fx.views.erase("generate");
    touch(1120, 406); // GROOVE hides the jacks: VEL stays patched
    CHECK(get("seq.gen.toVel") == 1);
    touch(840, 244);
    CHECK(get("seq.gen.groove") == 0);
    CHECK(shows("VEL"));
    touch(1120, 406); // VEL jack
    CHECK(get("seq.gen.toVel") == 0);
    touch(1120, 298); // HITS jack
    CHECK(get("seq.gen.toHits") == 0);
    touch(1120, 352); // ROTATE jack
    CHECK(get("seq.gen.toRotate") == 0);
    touch(880, 484); // INPUT tile
    CHECK(get("seq.gen.input") == 1);
    CHECK(get("seq.gen.seed") == 0);
    snapshot::writePpm(snapshot::render(fx.dl), APP_ARTIFACT_DIR "/generate-screen-woggle-patch.ppm");

    touch(1120, 272); // gap between CLOSE and the HITS jack
    touch(1120, 328); // gap between the HITS and ROTATE jacks
    touch(1074, 406); // gap beside the VEL jack
    CHECK(get("seq.gen.toHits") == 0);
    CHECK(get("seq.gen.toRotate") == 0);
    CHECK(get("seq.gen.toVel") == 0);
    touch(880, 484);
    CHECK(get("seq.gen.input") == 0);
}

TEST_CASE("GENERATE offers kit roles by touch and on knob one", "[snapshot][generative][kit]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    REQUIRE(sh.open("track.generate"));
    fx.settle();
    tap(sh, 438, 240, fx.now + 100);
    fx.settle();
    tap(sh, 950, 345, fx.now + 100); // KICK
    fx.settle();
    CHECK(fx.values.get("seq.gen.kit", sh.state().trackScope()) == 2);
    const auto& cols = sh.strip().model().columns;
    REQUIRE(cols[0].spec != nullptr);
    CHECK(cols[0].spec->label == "KIT ROLE");
    tap(sh, 690, 345, fx.now + 100); // OFF
    fx.settle();
    CHECK(fx.values.get("seq.gen.kit", sh.state().trackScope()) == 0);
}

TEST_CASE("GENERATE puts DRIFT on SHIFT knob 4 while WOGGLE is open, ROUTE otherwise", "[snapshot][generative][drift]")
{
    snapshot::ShellFixture fx(false);
    fx.values.set("ui.theme", 0, 3);
    auto& sh = *fx.shell;
    sh.state().skin = gui::theme::Skin::Classic;
    REQUIRE(sh.open("track.generate"));
    fx.settle();
    const auto& cols = sh.strip().model().columns;
    sh.state().shift = true;
    fx.settle();
    REQUIRE(cols[3].spec != nullptr);
    CHECK(cols[3].spec->label == "ROUTE");
    sh.state().shift = false;
    tap(sh, 840, 460, fx.now + 100); // add Woggle alone
    fx.settle();
    sh.state().shift = true;
    fx.settle();
    REQUIRE(cols[3].spec != nullptr);
    CHECK(cols[3].spec->label == "DRIFT");
    CHECK(cols[2].spec->label == "INPUT");
}

TEST_CASE("GENERATE switches the woggle's CLOCK from SYNC to FREE on the SEED tile's clock line, FREE RATE on knob 6",
          "[snapshot][generative][wave]")
{
    snapshot::ShellFixture fx(false);
    fx.values.set("ui.theme", 0, 3);
    auto& sh = *fx.shell;
    sh.state().skin = gui::theme::Skin::Classic;
    const auto scope = sh.state().trackScope();
    REQUIRE(sh.open("track.generate"));
    fx.settle();
    auto shows = [&](std::string_view label)
    {
        for (const auto& cmd : fx.dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text && fx.dl.textOf(cmd) == label)
                return true;
        return false;
    };
    auto touch = [&](float x, float y)
    {
        tap(sh, x, y, fx.now + 100);
        fx.settle();
    };
    auto get = [&](const char* key) { return fx.values.get(key, scope); };
    const auto& cols = sh.strip().model().columns;

    touch(840, 460); // add Woggle alone
    REQUIRE(shows("CLK 1 BAR"));
    REQUIRE(cols[5].spec != nullptr);
    CHECK(cols[5].spec->maxValue == 5.0f); // RATE
    touch(1175, 514); // the clock line under SEED
    CHECK(get("seq.gen.clock") == 1);
    CHECK(get("seq.gen.seed") == 0);
    CHECK(shows("FREE 1.00 Hz"));
    REQUIRE(cols[5].spec != nullptr);
    CHECK(cols[5].spec->maxValue == 23.0f); // FREE RATE
    fx.values.set("seq.gen.freeRate", scope, 13);
    fx.values.set("seq.gen.drift", scope, 80);
    fx.settle();
    CHECK(shows("FREE 2.00 Hz"));
    CHECK(shows("DRIFT"));
    snapshot::writePpm(snapshot::render(fx.dl), APP_ARTIFACT_DIR "/generate-screen-woggle-free.ppm");
    touch(1175, 470); // SEED itself still cycles
    CHECK(get("seq.gen.seed") == 1);
    CHECK(get("seq.gen.clock") == 1);
    touch(1175, 514);
    CHECK(get("seq.gen.clock") == 0);
    CHECK(shows("CLK 1 BAR"));
    REQUIRE(cols[5].spec != nullptr);
    CHECK(cols[5].spec->maxValue == 5.0f); // RATE
}

TEST_CASE("snapshot.track_generate: easy navigation in and out and interactive controls", "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    fx.values.set("ui.theme", 0, 3);
    auto& sh = *fx.shell;
    auto& st = sh.state();
    st.skin = gui::theme::Skin::Classic;
    st.playing = true;
    const auto scope = st.trackScope();

    auto gv = makeDemoView(true, 0, 0);
    gui::screens::SequenceView sv;
    sv.generative = true;
    sv.genHits = 5;
    sv.genLength = 16;
    sv.genPart = 0;
    sv.genRoute = 0;
    sv.genWoggle = 55;
    sv.playStep = 6;
    sv.playFraction = 0.4f;
    for (int i = 0; i < 16; ++i)
    {
        if (gv.stored[static_cast<std::size_t>(i)])
            sv.programmed.set(static_cast<std::size_t>(i));
        if (gv.output[static_cast<std::size_t>(i)])
        {
            sv.cells[static_cast<std::size_t>(i)].kind = gui::StepKind::Full;
            if (gv.stepBurst[static_cast<std::size_t>(i)] >= 2)
                sv.cells[static_cast<std::size_t>(i)].retrigCount = gv.stepBurst[static_cast<std::size_t>(i)];
        }
    }
    fx.views["generate"] = &gv;
    fx.views["sequence"] = &sv;

    // 1. Open SEQUENCE, render entry preview, tap GENERATE on STEP | GENERATE pill -> opens track.generate
    REQUIRE(sh.open("track.sequence"));
    snapshot::writePpm(snapshot::render(fx.settle()), APP_ARTIFACT_DIR "/generate-entry-sequence.ppm");

    tap(sh, 1140, 330); // right half of STEP | GENERATE pill
    REQUIRE(sh.current().id == "track.generate");

    // Render ACTIVE (PLAY) preview
    snapshot::writePpm(snapshot::render(fx.settle()), APP_ARTIFACT_DIR "/generate-screen-active.ppm");

    // Render GATE mode preview
    gv = makeDemoView(true, 1, 0);
    snapshot::writePpm(snapshot::render(fx.settle()), APP_ARTIFACT_DIR "/generate-screen-gate.ppm");

    // Render BYPASSED (OFF) preview
    gv = makeDemoView(false, 0, 0);
    snapshot::writePpm(snapshot::render(fx.settle()), APP_ARTIFACT_DIR "/generate-screen-off.ppm");

    // Render DRIFT's voltage over the woggle on CLOCK FREE
    gv = makeDemoView(true, 0, 0);
    gv.drift = 70;
    gv.clock = 1;
    gv.freeRate = 13;
    gv.liveDrift = -190;
    for (int i = 0; i < gui::screens::GenerateView::kTraceSamples; ++i)
    {
        const double t = i / 8.0;
        const double settle = std::exp(-(t - std::floor(t)) * 2.5);
        gv.traceDrift[static_cast<std::size_t>(i)] =
            static_cast<std::int16_t>(std::lround(700.0 * std::sin(t * 1.3) * (1.0 - 0.4 * settle)));
    }
    snapshot::writePpm(snapshot::render(fx.settle()), APP_ARTIFACT_DIR "/generate-screen-drift-free.ppm");

    // 2. Interactive controls on track.generate
    gv = makeDemoView(true, 0, 0);
    fx.values.set("seq.gen.on", scope, 1.0f);
    tap(sh, 100, 176); // top ACTIVE button toggles off
    CHECK(fx.values.get("seq.gen.on", scope) == 0.0f);
    gv.enabled = false;
    tap(sh, 196, 392); // center hub of Euclidean wheel toggles back on
    CHECK(fx.values.get("seq.gen.on", scope) == 1.0f);

    // Woggle is already configured. Add Zularic alongside it, then choose a part.
    tap(sh, 330, 176); // GATE (middle segment of kRouteSeg {208,152,252,48})
    CHECK(fx.values.get("seq.gen.route", scope) == 1.0f);
    tap(sh, 540, 234); // + ZULARIC
    tap(sh, 450, 350); // ECHO row in Zularic 4-part matrix
    CHECK(fx.values.get("seq.gen.part", scope) == 1.0f);

    // SEED tile tap cycles LINK -> S01
    fx.values.set("seq.gen.seed", scope, 0.0f);
    tap(sh, 1170, 480);
    CHECK(fx.values.get("seq.gen.seed", scope) == 1.0f);

    // 3. Easy exit back to SEQUENCE via STEP pill
    tap(sh, 1068, 176); // left half of STEP | GENERATE pill
    CHECK(sh.current().id == "track.sequence");

    // 4. Easy jump via strip tab both ways
    tap(sh, 100, 662); // strip tab on SEQUENCE -> track.generate
    CHECK(sh.current().id == "track.generate");
    tap(sh, 100, 662); // strip tab on GENERATE -> track.sequence
    CHECK(sh.current().id == "track.sequence");

    // 5. Opening track.generate from HOME returns directly to HOME on BACK
    sh.home();
    REQUIRE(sh.current().id == "home");
    REQUIRE(sh.open("track.generate"));
    CHECK(sh.current().id == "track.generate");
    sh.back();
    CHECK(sh.current().id == "home");
}

TEST_CASE("GENERATE protects hidden cells and fixed preset values", "[snapshot][generative]")
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    values.set("ui.theme", 0, 3);
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);
    auto v = makeDemoView(true, 0, 0);
    v.patternLength = 12;
    v.loopLength = 8;
    v.cell = 7;
    v.cellName = "BEMBE";
    v.liveHits = 7;
    v.effectiveLength = 12;
    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.measure = &snapshot::measure;
    cfg.views = [&](std::string_view name) -> const void* { return name == "generate" ? &v : nullptr; };
    int toggles = 0, writes = 0;
    cfg.commands = [&](const gui::UiCommand& c)
    {
        if (c.id == "seq.toggleStep")
            ++toggles;
        if (c.id == "seq.gen.print")
            ++writes;
        return true;
    };
    gui::Shell sh(std::move(cfg));
    snapshot::homeTracks(sh.state());
    gui::DrawList dl;
    REQUIRE(sh.open("track.generate"));
    sh.frame(dl, 1000);
    dl.clear();
    sh.frame(dl, 1500);
    const auto& cols = sh.strip().model().columns;
    REQUIRE(cols[0].spec != nullptr);
    REQUIRE(cols[1].spec != nullptr);
    CHECK(cols[0].spec->label == "CELL");
    CHECK(cols[1].spec->label == "FUNKY ROLL");
    CHECK_FALSE(cols[0].readOnly);
    CHECK_FALSE(cols[1].readOnly);
    const auto scope = sh.state().trackScope();
    values.set("seq.gen.cell", scope, 7.0f);
    tap(sh, 152, 231, 1520);
    CHECK(values.get("seq.gen.cell", scope) == 6);
    tap(sh, 336, 231, 1560);
    CHECK(values.get("seq.gen.cell", scope) == 7);
    tap(sh, 176, 592, 1600); // right edge of the first step
    REQUIRE(toggles == 1);
    tap(sh, 182, 592, 1650); // gap between steps 1 and 2
    tap(sh, 145 + 9 * 72, 592, 1700);
    tap(sh, 145 + 14 * 72, 592, 1800);
    CHECK(toggles == 1);
    tap(sh, 885, 212, 1850); // gap below WRITE STEPS
    CHECK(writes == 0);
    tap(sh, 885, 204, 1900);
    CHECK(writes == 1);
    v.enabled = false;
    tap(sh, 885, 176, 2000);
    CHECK(writes == 1);
}

TEST_CASE("GENERATE PATCH page offers HITS, ROTATE and VEL depths", "[snapshot][generative][perform]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    REQUIRE(sh.open("track.generate"));
    fx.settle();
    const auto scope = sh.state().trackScope();
    const auto move = [&](std::int16_t action, float x, float y)
    { sh.dispatch(touchEvt(action, x, y), fx.now += 2); };
    tap(sh, 1200, 180, fx.now += 10); // PERFORM
    tap(sh, 1080, 244, fx.now += 10); // PATCH page
    fx.settle();
    const auto shows = [&](std::string_view text)
    {
        for (const auto& cmd : fx.dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text && fx.dl.textOf(cmd) == text)
                return true;
        return false;
    };
    CHECK(shows("HITS"));
    CHECK(shows("ROTATE"));
    CHECK(shows("VEL"));
    CHECK_FALSE(shows("SLIDE"));
    CHECK_FALSE(shows("ACCENT"));
    tap(sh, 700, 464, fx.now += 10); // VEL label switches its connection
    CHECK(fx.values.get("seq.gen.toVel", scope) == 0);
    move(gui::touch::kDown, 1000, 360);
    move(gui::touch::kDrag, 900, 360);
    move(gui::touch::kUp, 900, 360);
    CHECK(fx.values.get("seq.gen.hitDepth", scope) == 23);
    move(gui::touch::kDown, 1100, 464);
    move(gui::touch::kDrag, 900, 464);
    move(gui::touch::kUp, 900, 464);
    CHECK(fx.values.get("seq.gen.velDepth", scope) == 23);
}

TEST_CASE("GENERATE performance offers a full rhythm library, two banks and the live and shift knobs",
          "[snapshot][generative][perform]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    REQUIRE(sh.open("track.generate"));
    fx.settle();
    const auto touch = [&](float x, float y)
    {
        tap(sh, x, y, fx.now + 100);
        fx.settle();
    };
    touch(1200, 180); // PERFORM
    const auto& cols = sh.strip().model().columns;
    const std::string_view base[] = {"CELL", "FUNKY ROLL", "ACTIVITY", "POCKET", "WOGGLE", "RATE"};
    const std::string_view advanced[] = {"ROTATE", "MAX COUNT", "RESPONSE", "DRIFT", "SEED", "CLOCK"};
    for (std::size_t i = 0; i < std::size(base); ++i)
    {
        REQUIRE(cols[i].spec != nullptr);
        CHECK(cols[i].spec->label == base[i]);
    }
    sh.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Shift, 1}, fx.now + 100);
    fx.settle();
    for (std::size_t i = 0; i < std::size(advanced); ++i)
    {
        REQUIRE(cols[i].spec != nullptr);
        CHECK(cols[i].spec->label == advanced[i]);
    }
    sh.dispatch({hal::ControlEvent::Kind::Release, hal::Control::Shift, 0}, fx.now + 100);
    fx.settle();
    touch(48, 244); // LIBRARY
    const auto pulses = [&](float x, float bottom)
    {
        std::string result;
        for (const auto& cmd : fx.dl.commands())
        {
            const auto& r = cmd.rect;
            if (cmd.op == gui::DrawCmd::Op::Fill && r.x > x && r.right() < x + 140 &&
                r.y >= bottom - 15 && r.bottom() <= bottom - 8 && r.h <= 7)
                result += r.h > 2 ? '1' : '0';
        }
        return result;
    };
    CHECK(pulses(662, 336).empty());                  // EUCLID is parameterized
    CHECK(pulses(811, 336) == "1001001000101000");   // SON
    CHECK(pulses(960, 336) == "1001000100101000");   // RUMBA
    CHECK(pulses(1109, 402) == "101011010101");      // BEMBE has 12 pulses
    CHECK(pulses(1109, 534).empty());                // RANDOM has no fixed hits
    touch(1180, 372); // BEMBE
    CHECK(fx.values.get("seq.gen.cell", sh.state().trackScope()) == 7);
    touch(1110, 368); // pocket and activity
    CHECK(fx.values.get("seq.gen.activity", sh.state().trackScope()) > 70);
    CHECK(fx.values.get("seq.gen.pocket", sh.state().trackScope()) > 0);
    touch(838, 240); // KIT
    touch(170, 240); // bank two
    touch(146, 300);
    CHECK(sh.state().selectedTrack == 9);
    touch(1200, 178); // EDITOR
    CHECK(sh.strip().model().columns[0].spec->label != "KIT ROLE");
}
