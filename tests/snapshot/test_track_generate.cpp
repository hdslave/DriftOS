// GENERATE screen (track.generate): navigation in and out from SEQUENCE and HOME, touch & rotary controls,
// and SP-16 CLASSIC preview renders.
#include "gui/screens/sequence/GenerateView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "model/Generative.h"
#include "params/GenCellPreview.h"
#include "snapshot/Screens.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <string>
#include <vector>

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

// The GENERATE top bar's rhythm badge (x 155.2..211.2, y 148.8..208): the die glyph adds a rounded-square face stroke,
// while the loop glyph (Kind::Sync) is drawn from fills only. The badge border is the only other stroke there.
const gui::DrawCmd* badgeDiceFace(const gui::DrawList& dl)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Stroke && c.rect.x >= 155 && c.rect.right() <= 212 && c.rect.y >= 148 &&
            c.rect.bottom() <= 208.1f && c.rect.w < 40)
            return &c;
    return nullptr;
}
bool badgeShowsInk(const gui::DrawList& dl, std::uint32_t argb)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.argb == argb && c.rect.x >= 155 && c.rect.right() <= 212 &&
            c.rect.y >= 148 && c.rect.bottom() <= 208.1f)
            return true;
    return false;
}
bool shows(const gui::DrawList& dl, std::string_view label)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == label)
            return true;
    return false;
}

// The top row's eight tabs (x 219.2..948.8).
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
constexpr std::string_view kTabs[] = {"rhythm", "motion", "beat", "feel", "kit", "notes", "tracks", "jam"};
void openTab(snapshot::ShellFixture& fx, Tab tab)
{
    tap(*fx.shell, 219.2f + 91.2f * (static_cast<float>(tab) + 0.5f), 180, fx.now + 100);
    fx.settle();
}
void classic(snapshot::ShellFixture& fx)
{
    fx.values.set("ui.theme", 0, 3);
    fx.shell->state().skin = gui::theme::Skin::Classic;
}
// A kit style's beats as the app names them.
void giveBeats(gui::screens::GenerateControls& v)
{
    constexpr std::string_view names[] = {"BREAKER", "BASS BIN", "HALF MOON", "MOTOR", "SPLINTER", "CALL BACK"};
    for (std::size_t i = 0; i < v.beats.size(); ++i)
        v.beats[i] = {names[i], static_cast<std::uint16_t>(0x0449u << i), 0x1010};
}
} // namespace

TEST_CASE("GENERATE keeps the wheel, the steps and WOGGLE's knob while a tab changes its panel",
          "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    classic(fx);
    auto& sh = *fx.shell;
    REQUIRE(sh.open("track.generate"));
    fx.settle();
    const std::string_view own[] = {"FOUR FLOOR", "EVOLVE",    "AUTO MORPH",   "BUSIER",
                                    "LISTEN TO",  "THIS TRACK PLAYS NOTES", "SOURCE STEPS", "BALANCE"};
    const auto& cols = sh.strip().model().columns;
    const auto label = [&](int knob) { return cols[static_cast<std::size_t>(knob - 1)].spec->label; };
    for (int t = Rhythm; t <= Jam; ++t)
    {
        CAPTURE(t);
        openTab(fx, static_cast<Tab>(t));
        for (int i = 0; i < static_cast<int>(std::size(own)); ++i)
            CHECK((shows(fx.dl, own[i]) || i == Beat) == (i == t || i == Beat)); // AUTO MORPH names a knob as well
        // TRACKS takes the full width. Every other tab keeps ROUTE and the step strip.
        CHECK(shows(fx.dl, "GATE") == (t != Tracks));
        CHECK(shows(fx.dl, "BAR 1") == (t != Tracks || own[t] == "BALANCE"));
        REQUIRE(cols[5].spec != nullptr);
        if (t == Beat)
        {
            REQUIRE(cols[4].spec != nullptr);
            CHECK(label(5) == "AUTO MORPH");
            CHECK(label(6) == "MY PARTS");
            continue;
        }
        if (t == Notes) // before the track has a part, only the style
        {
            for (std::size_t i = 0; i < 5; ++i)
                CHECK(cols[i].spec == nullptr);
            CHECK(label(6) == "KIT STYLE");
            continue;
        }
        REQUIRE(cols[4].spec != nullptr);
        CHECK(label(5) == "WOGGLE");
        CHECK(label(6) == (t == Feel || t == Jam ? "KIT STYLE" : "RATE"));
    }
    // The screen opens on the tab it was left on.
    openTab(fx, Feel);
    tap(sh, 1204, 180, fx.now + 100); // STEP
    fx.settle();
    REQUIRE(sh.current().id == "track.sequence");
    REQUIRE(sh.open("track.generate"));
    fx.settle();
    CHECK(shows(fx.dl, "BUSIER"));
}

TEST_CASE("GENERATE binds each tab's own knobs and SHIFT knobs", "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    REQUIRE(sh.open("track.generate"));
    fx.settle();
    using Row = std::array<std::string_view, 4>;
    struct Expect
    {
        Tab tab;
        Row base, shift;
    };
    const Row live{"GROOVE", "FUNKY ROLL", "ACTIVITY", "POCKET"}, liveShift{"ROTATE", "MAX COUNT", "RESPONSE", "DRIFT"};
    const Expect rows[] = {
        {Rhythm, {"CELL", "HITS", "LENGTH", "ROTATE"}, {"PART", "FUNKY ROLL", "ACTIVITY", "ROUTE"}},
        {Motion, {"SMOOTH", "DISTURB", "INPUT", "DRIFT"}, {"HITS DEPTH", "ROTATE DEPTH", "VEL DEPTH", "FUNKY ROLL"}},
        {Beat, {"KIT STYLE", "BEAT", "MORPH TO", "MORPH"}, {"GROOVE", "FUNKY ROLL", "MAX COUNT", "ACTIVITY"}},
        {Feel, live, liveShift},
        {Kit, {"KIT ROLE", "FUNKY ROLL", "ACTIVITY", "POCKET"}, {"CELL", "MAX COUNT", "RESPONSE", "DRIFT"}},
        {Tracks, {"CELL", "FUNKY ROLL", "ACTIVITY", "POCKET"}, liveShift},
        {Jam, live, liveShift}};
    const auto& cols = sh.strip().model().columns;
    for (const auto& row : rows)
    {
        CAPTURE(row.tab);
        openTab(fx, row.tab);
        for (std::size_t i = 0; i < row.base.size(); ++i)
        {
            REQUIRE(cols[i].spec != nullptr);
            CHECK(cols[i].spec->label == row.base[i]);
        }
        sh.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Shift, 1}, fx.now + 100);
        fx.settle();
        for (std::size_t i = 0; i < row.shift.size(); ++i)
        {
            REQUIRE(cols[i].spec != nullptr);
            CHECK(cols[i].spec->label == row.shift[i]);
        }
        CHECK(cols[4].spec->label == (row.tab == Beat ? "POCKET" : "SEED"));
        CHECK(cols[5].spec->label == (row.tab == Beat ? "SEED" : "CLOCK"));
        sh.dispatch({hal::ControlEvent::Kind::Release, hal::Control::Shift, 0}, fx.now + 100);
        fx.settle();
    }
    // A kit with a style has MORPH in WOGGLE's place while it plays, and BEAT and SEED over the last two knobs.
    fx.values.set("seq.gen.style", sh.state().trackScope(), 11);
    for (const auto tab : {Feel, Jam})
    {
        openTab(fx, tab);
        CHECK(cols[4].spec->label == "MORPH");
        CHECK(cols[5].spec->label == "KIT STYLE");
        sh.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Shift, 1}, fx.now + 100);
        fx.settle();
        CHECK(cols[4].spec->label == "BEAT");
        CHECK(cols[5].spec->label == "SEED");
        sh.dispatch({hal::ControlEvent::Kind::Release, hal::Control::Shift, 0}, fx.now + 100);
        fx.settle();
    }
    openTab(fx, Motion);
    CHECK(cols[4].spec->label == "WOGGLE");
}

TEST_CASE("GENERATE renders every tab in every theme", "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    auto v = makeDemoView(true, 0, 0);
    v.cell = 0;
    v.kit = 1;
    v.kitCell = true;
    v.linked = 3;
    v.listen = 2;
    v.relation = 2;
    v.phrase = 0b11'01'00'00;
    v.currentBar = 2;
    v.pins = 1 << 2;
    v.rests = 1 << 7;
    v.activity = 62;
    v.pocket = 6;
    v.feel = 50;
    v.drift = 35;
    v.rollCount = 2;
    v.burst = 50;
    v.style = 11;
    v.nextBeat = 4;
    v.morph = v.morphNow = 35;
    v.mine = v.keeps = true;
    v.partsAround = 2;
    v.section = "SNARE + CLAP";
    giveBeats(v);
    gui::screens::GenerateKitView kit;
    constexpr std::string_view names[] = {"KICK", "SNARE", "CLOSED HAT", "OPEN HAT", "CLAP", "PERC", "TOM", "SHAKER"};
    for (std::size_t i = 0; i < kit.names.size(); ++i)
    {
        kit.names[i] = names[i % std::size(names)];
        kit.notes[i] = static_cast<std::uint16_t>(0x1111u << (i % 4));
        kit.enabled[i] = i % 3 == 0;
        kit.keeps[i] = i == 3;
        kit.muted[i] = i == 4;
        kit.chance[i] = 100 - static_cast<int>(i) * 5;
    }
    fx.views["generate"] = &v;
    fx.views["generate.kit"] = &kit;
    REQUIRE(sh.open("track.generate"));
    struct Look
    {
        gui::theme::Skin skin;
        std::string_view name;
    };
    const Look looks[] = {{gui::theme::Skin::Classic, "classic"},
                          {gui::theme::Skin::Dark, "dark"},
                          {gui::theme::Skin::DriftOS, "driftos"},
                          {gui::theme::Skin::Light, "light"},
                          {gui::theme::Skin::Noir, "noir"},
                          {gui::theme::Skin::CloudPop, "cloud-pop"}};
    for (const auto& look : looks)
        for (int t = Rhythm; t <= Jam; ++t)
        {
            sh.state().skin = look.skin;
            openTab(fx, static_cast<Tab>(t));
            snapshot::writePpm(snapshot::render(fx.settle()), std::string(APP_ARTIFACT_DIR "/generate-") +
                                                                  std::string(look.name) + "-" + std::string(kTabs[t]) +
                                                                  ".ppm");
            // The chosen cell, role and lead track are filled with the accent in every theme.
            const auto filled = [&](float x, int row)
            {
                const auto accent = gui::theme::palette(look.skin).accent;
                for (const auto& c : fx.dl.commands())
                    if (c.op == gui::DrawCmd::Op::Fill && c.argb == accent && c.rect.x == x &&
                        std::abs(c.rect.y - 1.6f * static_cast<float>(row)) < 0.01f)
                        return true;
                return false;
            };
            INFO(look.name << " " << kTabs[t]);
            if (t == Rhythm)
                CHECK(filled(394, 139)); // EUCLID
            if (t == Beat)
            {
                CHECK(filled(394, 218)); // BREAKER
                CHECK(shows(fx.dl, "MY STEPS"));
                CHECK(shows(fx.dl, "SPLINTER"));
                CHECK(shows(fx.dl, "FITS 2 TRACKS"));
            }
            if (t == Tracks)
                CHECK(shows(fx.dl, "MINE"));
            if (t == Kit)
            {
                CHECK(filled(394 + 123.6f, 152)); // AUTO
                CHECK(filled(784, 237)); // track 2
            }
        }
    // A kick's hits stay single in GROOVE.
    v.single = true;
    openTab(fx, Feel);
    CHECK(shows(fx.dl, "50%  STAYS SINGLE"));
    v.single = false;
    // Another region of the library, and the index of them all.
    sh.state().skin = gui::theme::Skin::Classic;
    v.cell = 18; // CASCARA
    openTab(fx, Rhythm);
    CHECK(shows(fx.dl, "CASCARA"));
    CHECK_FALSE(shows(fx.dl, "BEMBE"));
    CHECK(shows(fx.dl, "CARIBBEAN"));
    snapshot::writePpm(snapshot::render(fx.dl), APP_ARTIFACT_DIR "/generate-classic-rhythm2.ppm");
    tap(*fx.shell, 463, 511, fx.now += 100);
    fx.settle();
    CHECK(shows(fx.dl, "MIDDLE EAST"));
    snapshot::writePpm(snapshot::render(fx.dl), APP_ARTIFACT_DIR "/generate-classic-regions.ppm");
    v.cell = 0;
    openTab(fx, Feel); // another tab closes it
    // A role's beat takes HITS' and LENGTH's place, and no library tile is lit.
    sh.state().skin = gui::theme::Skin::Classic;
    v.kitCell = false;
    v.roleName = "KICK";
    openTab(fx, Rhythm);
    CHECK(shows(fx.dl, "KICK beat from KIT. Tap a rhythm to replace it."));
    CHECK_FALSE(shows(fx.dl, "LENGTH")); // neither the stepper nor the knob
    snapshot::writePpm(snapshot::render(fx.dl), APP_ARTIFACT_DIR "/generate-classic-role-beat.ppm");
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

TEST_CASE("GENERATE centres the top row's titles in their keys on the panel's pixels", "[snapshot][generative]")
{
    using gui::theme::Skin;
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    auto v = makeDemoView(true, 0, 0);
    fx.views["generate"] = &v;
    REQUIRE(sh.open("track.generate"));
    // The free pixels around the ink in a box of the picture: left, right, above, below.
    const auto room = [](const snapshot::Image& img, int x0, int y0, int x1, int y1)
    {
        const auto light = [&](int x, int y)
        {
            const auto c = img.px[static_cast<std::size_t>(y * img.w + x)];
            return static_cast<int>((c >> 16 & 255) + (c >> 8 & 255) + (c & 255));
        };
        const int face = light(x0, (y0 + y1) / 2);
        std::array<int, 4> free{x1 - x0, x1 - x0, y1 - y0, y1 - y0};
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
                if (std::abs(light(x, y) - face) > 200)
                    free = {std::min(free[0], x - x0), std::min(free[1], x1 - 1 - x), std::min(free[2], y - y0),
                            std::min(free[3], y1 - 1 - y)};
        return free;
    };
    for (const auto skin : {Skin::Classic, Skin::Dark, Skin::DriftOS, Skin::Light, Skin::Noir, Skin::CloudPop})
        for (const auto open : {Rhythm, Jam})
        {
            sh.state().skin = skin;
            openTab(fx, open);
            const auto img = snapshot::render(fx.settle(), 800, 480);
            for (int tab = Rhythm; tab <= Jam; ++tab)
            {
                if (tab == open)
                    continue;
                INFO(static_cast<int>(skin) << " " << kTabs[tab]);
                const int x = 137 + 57 * tab; // the line before the tab
                const auto free = room(img, x + 2, 92 + 12, x + 56, 129 - 12); // without the mark below a tab in use
                CHECK(free[0] >= 6);
                // A pixel is left over beside an odd width. The rounded K has more air beside it than the T.
                CHECK(std::abs(free[0] - free[1]) <= (skin == Skin::CloudPop && tab == Kit ? 2 : 1));
                CHECK(free[2] == free[3]);
            }
            const auto write = room(img, 598 + 2, 92 + 2, 710 - 2, 129 - 2);
            CHECK(std::abs(write[0] - write[1]) <= 1);
            CHECK(std::abs(write[2] - write[3]) <= 1);
        }
    // The keys of the panels below: a title's row is a whole number of pixels, with one left over at the most.
    struct Key
    {
        Tab tab;
        float x, w;
        int top, height;
    };
    constexpr Key kKeys[] = {
        {Rhythm, 24 + 344.0f / 3, 344.0f / 3, 138, 31}, // GATE
        {Beat, 394, 560.0f / 6, 152, 29},               // ORIGINAL
        {Beat, 966 + 144, 144, 152, 31},                // BEAT B
        {Beat, 966 + 144, 144, 305, 31},                // MY PARTS ON
        {Feel, 966, 288.0f / 5, 203, 31},               // FUNKY ROLL 0
        {Kit, 394, 118, 152, 31},                       // OFF
        {Kit, 394, 118, 186, 31},                       // SHAKER
        {Kit, 394, 306, 270, 31},                       // LINK ACTIVE GEN
        {Jam, 826, 211, 139, 38},                       // FILL
        {Jam, 826, 211, 216, 38},                       // STRIP BACK
        {Jam, 1043, 211, 258, 38},                      // TURNAROUND
    };
    for (const auto skin : {Skin::Classic, Skin::Dark, Skin::DriftOS, Skin::Light, Skin::Noir, Skin::CloudPop})
        for (const auto& key : kKeys)
        {
            INFO(static_cast<int>(skin) << " " << kTabs[key.tab] << " " << key.x << " " << key.top);
            sh.state().skin = skin;
            openTab(fx, key.tab);
            const auto img = snapshot::render(fx.settle(), 800, 480);
            const auto free = room(img, static_cast<int>(key.x / 1.6f) + 4, key.top + 4,
                                   static_cast<int>((key.x + key.w) / 1.6f) - 4, key.top + key.height - 4);
            CHECK(free[2] >= 3);
            CHECK(std::abs(free[2] - free[3]) <= 1);
        }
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
    classic(fx);
    auto& sh = *fx.shell;
    const auto scope = sh.state().trackScope();
    const auto get = [&](const char* key) { return fx.values.get(key, scope); };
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
    CHECK(get("seq.gen.on") == 1);
    touch(360, 266); // ROUTE's bottom right corner
    CHECK(get("seq.gen.route") == 2);
    touch(544, 530); // HITS -
    CHECK(get("seq.gen.hits") == 3);
    touch(770, 490); // HITS +
    CHECK(get("seq.gen.hits") == 4);
    touch(657, 511); // the value between the keys
    CHECK(get("seq.gen.hits") == 4);
    touch(785, 511);
    CHECK(get("seq.gen.length") == 15);
    touch(1240, 511);
    CHECK(get("seq.gen.rotate") == 1);

    CHECK(shows(fx.dl, "BASICS"));
    touch(684, 228); // FOUR FLOOR's top left corner
    CHECK(get("seq.gen.cell") == 11);
    touch(678, 255); // between RANDOM and FOUR FLOOR
    touch(600, 287); // between the first two rows
    CHECK(get("seq.gen.cell") == 11);
    touch(674, 280); // RANDOM's bottom right corner
    CHECK(get("seq.gen.cell") == 15);
    touch(528, 530); // LIBRARY's bottom right corner: the regions take the page's place
    for (const auto region : params::genRegions())
        CHECK(shows(fx.dl, region));
    CHECK_FALSE(shows(fx.dl, "FOUR FLOOR"));
    touch(528, 530); // and give it back
    CHECK(shows(fx.dl, "FOUR FLOOR"));
    CHECK_FALSE(shows(fx.dl, "EUROPE"));
    touch(463, 511);
    touch(960, 470); // EAST ASIA's bottom right corner
    CHECK(shows(fx.dl, "GUTGEORI"));
    CHECK_FALSE(shows(fx.dl, "FOUR FLOOR"));
    CHECK(get("seq.gen.cell") == 15); // looking changes nothing
    touch(607, 319);                  // a place without a rhythm on a shorter page is TELU SANGSIH here
    CHECK(get("seq.gen.cell") == 84);
    touch(960, 470); // nothing there
    CHECK(get("seq.gen.cell") == 84);
    fx.values.set("seq.gen.cell", scope, 7); // the knob brings the rhythm's page back
    fx.settle();
    CHECK(shows(fx.dl, "BEMBE"));
    CHECK(shows(fx.dl, "AFRICA"));
    touch(1240, 345); // ECHO
    CHECK(get("seq.gen.part") == 1);
    touch(1100, 351); // between ECHO and GHOST
    CHECK(get("seq.gen.part") == 1);
    touch(1040, 212); // below WRITE STEPS
    CHECK(sh.current().id == "track.generate");
    touch(1260, 204);
    CHECK(sh.current().id == "track.sequence");
}

TEST_CASE("GENERATE keeps a fixed rhythm's count and length inert", "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    const auto scope = sh.state().trackScope();
    fx.values.set("seq.gen.cell", scope, 7); // BEMBE
    REQUIRE(sh.open("track.generate"));
    fx.settle();
    const auto& cols = sh.strip().model().columns;
    CHECK(cols[0].spec != nullptr);
    CHECK(cols[1].spec == nullptr);
    CHECK(cols[2].spec == nullptr);
    CHECK(cols[3].spec != nullptr);
    tap(sh, 642, 511, fx.now + 100); // HITS +
    tap(sh, 932, 511, fx.now + 200); // LENGTH +
    CHECK(fx.values.get("seq.gen.hits", scope) == 4);
    CHECK(fx.values.get("seq.gen.length", scope) == 16);
    tap(sh, 1222, 511, fx.now + 300); // ROTATE +
    CHECK(fx.values.get("seq.gen.rotate", scope) == 1);
    openTab(fx, Motion);
    CHECK(shows(fx.dl, "PRESET COUNT"));
    tap(sh, 987, 307, fx.now + 100);
    CHECK(fx.values.get("seq.gen.toHits", scope) == 1);
}

TEST_CASE("GENERATE MOTION switches and scales WOGGLE's destinations and picks its INPUT", "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    classic(fx);
    auto& sh = *fx.shell;
    const auto scope = sh.state().trackScope();
    std::vector<gui::UiCommand> commands;
    fx.onCommand = [&](const gui::UiCommand& c)
    {
        commands.push_back(c);
        return true;
    };
    REQUIRE(sh.open("track.generate"));
    openTab(fx, Motion);
    auto touch = [&](float x, float y)
    {
        tap(sh, x, y, fx.now + 100);
        fx.settle();
    };
    const auto drag = [&](float x0, float x1, float y)
    {
        sh.dispatch(touchEvt(gui::touch::kDown, x0, y), fx.now += 2);
        sh.dispatch(touchEvt(gui::touch::kDrag, x1, y), fx.now += 2);
        sh.dispatch(touchEvt(gui::touch::kUp, x1, y), fx.now += 2);
        fx.settle();
    };
    auto get = [&](const char* key) { return fx.values.get(key, scope); };

    CHECK(shows(fx.dl, "HITS"));
    CHECK(shows(fx.dl, "ROTATE"));
    CHECK(shows(fx.dl, "VEL"));
    CHECK(shows(fx.dl, "WOGGLED"));
    touch(987, 307);
    CHECK(get("seq.gen.toHits") == 0);
    touch(987, 359);
    CHECK(get("seq.gen.toRotate") == 0);
    touch(987, 411);
    CHECK(get("seq.gen.toVel") == 0);
    touch(987, 330); // between HITS and ROTATE
    CHECK(get("seq.gen.toHits") == 0);
    CHECK(get("seq.gen.toRotate") == 0);
    touch(987, 411);
    CHECK(get("seq.gen.toVel") == 1);
    drag(1180, 1121, 307);
    CHECK(get("seq.gen.hitDepth") == 50);
    drag(1100, 1200, 359); // past the end of the bar
    CHECK(get("seq.gen.turnDepth") == 100);
    drag(1180, 1060, 411);
    CHECK(get("seq.gen.velDepth") <= 5);
    drag(600, 674, 466);
    CHECK(get("seq.gen.woggle") == 50);
    drag(600, 500, 514);
    CHECK(get("seq.gen.drift") == 0);
    touch(1006, 466);
    CHECK(get("seq.gen.input") == 1);
    CHECK(shows(fx.dl, "STEPPED"));
    touch(1006, 466);
    CHECK(get("seq.gen.input") == 0);
    touch(1222, 514); // SEED +
    CHECK(get("seq.gen.seed") == 1);
    touch(958, 514);
    touch(958, 514); // LINK wraps to S16
    CHECK(get("seq.gen.seed") == 16);

    commands.clear();
    touch(724, 250); // EVOLVE is on already
    CHECK(commands.empty());
    touch(460, 250); // FIXED
    REQUIRE(commands.size() == 1);
    CHECK(commands[0].id == "seq.gen.edit");
    CHECK(commands[0].b == 1);
    CHECK(commands[0].c == 0);
    commands.clear();
    touch(1194, 250); // CLEAR
    REQUIRE(commands.size() == 1);
    CHECK(commands[0].id == "seq.gen.clearMotion");
    fx.values.set("seq.gen.woggle", scope, 0);
    commands.clear();
    touch(1194, 250); // nothing left to clear
    CHECK(commands.empty());
    fx.values.set("seq.gen.groove", scope, 1);
    fx.settle();
    CHECK(shows(fx.dl, "TURN WOGGLE UP"));

    auto gv = makeDemoView(true, 0, 0, true);
    gv.stepTiming[1] = -42;
    gv.stepTiming[5] = 36;
    gv.stepTiming[2] = 96; // silent steps are excluded from the range
    fx.views["generate"] = &gv;
    snapshot::writePpm(snapshot::render(fx.settle()), APP_ARTIFACT_DIR "/generate-classic-motion-react.ppm");
    CHECK(shows(fx.dl, "EARLY"));
    CHECK(shows(fx.dl, "4.4%"));
    CHECK(shows(fx.dl, "LATE"));
    CHECK(shows(fx.dl, "3.8%"));
    // GROOVE keeps the hits: the green lit loop badge, still over the next pass.
    CHECK(badgeDiceFace(fx.dl) == nullptr);
    CHECK(badgeShowsInk(fx.dl, gui::tokens::classic.play));
    fx.settle();
    CHECK(badgeDiceFace(fx.dl) == nullptr);
    // Without GROOVE, Woggle's PATCH moves the hits: the die. Stopped, it holds one colour and asks for no frames.
    gv.groove = false;
    fx.now = 24000;
    fx.settle();
    REQUIRE(badgeDiceFace(fx.dl) != nullptr);
    const auto stoppedInk = badgeDiceFace(fx.dl)->argb;
    CHECK_FALSE(sh.dirty(fx.now + 600));
    fx.now = 28600;
    fx.settle();
    CHECK(badgeDiceFace(fx.dl)->argb == stoppedInk);
    // While the pattern plays it cycles its colour.
    sh.state().playing = true;
    fx.now = 30000;
    fx.settle();
    CHECK(badgeDiceFace(fx.dl) != nullptr);
    CHECK_FALSE(badgeShowsInk(fx.dl, gui::tokens::classic.play));
    const auto diceInk = badgeDiceFace(fx.dl)->argb;
    fx.now = 36000;
    fx.settle();
    CHECK(badgeDiceFace(fx.dl) != nullptr);
    CHECK(badgeDiceFace(fx.dl)->argb != diceInk);
    // GEN OFF: nothing generates, so the dimmed die holds still under a running transport.
    gv.enabled = false;
    fx.now = 37000;
    fx.settle();
    REQUIRE(badgeDiceFace(fx.dl) != nullptr);
    const auto offInk = badgeDiceFace(fx.dl)->argb;
    fx.now = 38600;
    fx.settle();
    CHECK(badgeDiceFace(fx.dl)->argb == offInk);
    gv.enabled = true;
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
    sh.state().playing = false;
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
    fx.settle();
    // A groove keeps the hits: HITS and ROTATE are readouts, and VEL cannot be switched off.
    fx.values.set("seq.gen.toHits", scope, 1);
    touch(987, 307);
    touch(987, 411);
    CHECK(get("seq.gen.toHits") == 1);
    CHECK(get("seq.gen.toVel") == 1);
    drag(1180, 1121, 411);
    CHECK(get("seq.gen.velDepth") == 50);
}

TEST_CASE("GENERATE's rhythm badge says what can change the hits", "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    auto v = makeDemoView(true, 0, 0);
    v.phrase = 3;
    v.variesByStep = true;
    fx.views["generate"] = &v;
    REQUIRE(sh.open("track.generate"));
    fx.settle();
    const auto badge = [&]
    {
        tap(sh, 184, 180, fx.now + 100);
        fx.settle(1);
    };
    badge();
    CHECK(shows(fx.dl, "Hits can change: WOGGLE, PHRASE, CHANCE"));
    v.phrase = 0;
    v.variesByStep = false;
    v.toHits = v.toRotate = false;
    badge();
    CHECK(shows(fx.dl, "The same hits play every pass"));
    v.frozen = true;
    badge();
    CHECK(shows(fx.dl, "The frozen take repeats"));
}

TEST_CASE("GENERATE KIT picks a role, a lead track and a relation", "[snapshot][generative][kit]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    const auto scope = sh.state().trackScope();
    REQUIRE(sh.open("track.generate"));
    openTab(fx, Kit);
    auto touch = [&](float x, float y)
    {
        tap(sh, x, y, fx.now + 100);
        fx.settle();
    };
    auto get = [&](const char* key) { return fx.values.get(key, scope); };
    touch(470, 402); // ROLE BEAT without a role
    CHECK(get("seq.gen.kitCell") == 0);
    CHECK(shows(fx.dl, "Pick a role first"));
    touch(700, 273); // KICK
    CHECK(get("seq.gen.kit") == 2);
    touch(620, 402); // MY RHYTHM
    CHECK(get("seq.gen.kitCell") == 1);
    touch(470, 402);
    CHECK(get("seq.gen.kitCell") == 0);
    touch(922, 510); // ANSWER needs a lead
    CHECK(get("seq.gen.relation") == 0);
    touch(747, 402); // this track
    CHECK(get("seq.gen.listen") == 0);
    fx.values.set("seq.gen.on", sh.state().trackScope(3), 1);
    touch(883, 402); // track 3 runs its own generator: it has no steps to follow
    CHECK(get("seq.gen.listen") == 0);
    CHECK(shows(fx.dl, "Choose a track playing steps"));
    fx.values.set("seq.gen.fixed", scope, 1);
    touch(815, 402); // track 2: heard at once, on ANSWER and out of FIXED
    CHECK(get("seq.gen.listen") == 2);
    CHECK(get("seq.gen.relation") == 2);
    CHECK(get("seq.gen.fixed") == 0);
    touch(1033, 510);
    CHECK(get("seq.gen.relation") == 3); // AVOID
    touch(951, 402);                     // another lead keeps the relation
    CHECK(get("seq.gen.listen") == 4);
    CHECK(get("seq.gen.relation") == 3);
    touch(951, 402); // the lead again: both let go
    CHECK(get("seq.gen.listen") == 0);
    CHECK(get("seq.gen.relation") == 0);
    touch(1170, 510); // RESPONSE's middle
    CHECK(get("seq.gen.response") == 50);
    touch(450, 273); // OFF
    CHECK(get("seq.gen.kit") == 0);
}

TEST_CASE("GENERATE FEEL drags activity and pocket together, sets groove and rolls and clears pins",
          "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    const auto scope = sh.state().trackScope();
    std::vector<gui::UiCommand> commands;
    fx.onCommand = [&](const gui::UiCommand& c)
    {
        commands.push_back(c);
        return true;
    };
    REQUIRE(sh.open("track.generate"));
    openTab(fx, Feel);
    auto get = [&](const char* key) { return fx.values.get(key, scope); };
    const auto move = [&](std::int16_t action, float x, float y) { sh.dispatch(touchEvt(action, x, y), fx.now += 2); };
    move(gui::touch::kDown, 674, 390.4f);
    CHECK(get("seq.gen.activity") == 50);
    CHECK(get("seq.gen.pocket") == 0);
    move(gui::touch::kDrag, 1200, 240); // past the corner
    CHECK(get("seq.gen.activity") == 100);
    CHECK(get("seq.gen.pocket") == 24);
    move(gui::touch::kUp, 1200, 240);
    move(gui::touch::kDrag, 674, 390.4f); // the touch is over
    CHECK(get("seq.gen.activity") == 100);
    CHECK(shows(fx.dl, "TAP A STEP"));
    CHECK(shows(fx.dl, "PICK A STYLE")); // ORIGINAL leaves GROOVE out
    tap(sh, 1168, 273, fx.now += 100);
    CHECK(get("seq.gen.feel") == 75);
    fx.settle();
    CHECK(shows(fx.dl, "PICK A STYLE"));
    // ORIGINAL and eleven kits in two rows on BEAT: each has a key, and its line says what it does.
    openTab(fx, Beat);
    CHECK(shows(fx.dl, "STEADY AND STRAIGHT"));
    constexpr std::string_view kLines[] = {
        "STEADY AND STRAIGHT", "OPEN HAT ANSWERS",    "STRAIGHT AND PUSHING", "SWUNG",
        "BEHIND THE BEAT",     "BACKBEAT ON THREE",   "AROUND YOUR RHYTHM",   "HARD, IN TRIPLETS",
        "ROLLING IN TWO",      "LATIN KICK AND BELL", "ONE DRUM AT A TIME",   "A MACHINE FOR BREAKERS"};
    static_assert(std::size(kLines) == model::kGenStyles.size());
    for (int style = static_cast<int>(std::size(kLines)) - 1; style >= 0; --style)
    {
        CAPTURE(style);
        tap(sh, 394 + 93.3f * (static_cast<float>(style % 6) + 0.5f), style < 6 ? 252 : 338, fx.now += 100);
        CHECK(get("seq.gen.style") == static_cast<float>(style));
        fx.settle();
        CHECK(shows(fx.dl, kLines[style]));
    }
    openTab(fx, Feel);
    CHECK(get("seq.gen.roll") == 0);
    tap(sh, 1110, 353, fx.now += 100);
    CHECK(get("seq.gen.roll") == 50);
    CHECK(get("seq.gen.feel") == 75);
    tap(sh, 1074, 433, fx.now += 100);
    CHECK(get("seq.gen.maxCount") == 2);
    fx.values.set("seq.gen.pins", scope, 5);
    fx.values.set("seq.gen.rests", scope, 2);
    fx.settle();
    CHECK(shows(fx.dl, "2 PINS  1 REST"));
    tap(sh, 1110, 513, fx.now += 100);
    CHECK(get("seq.gen.pins") == 0);
    CHECK(get("seq.gen.rests") == 0);
    // FEEL's steps pin the generator's hits. RHYTHM's edit the pattern.
    commands.clear();
    tap(sh, 146 + 72 * 2, 592, fx.now += 100);
    REQUIRE(commands.size() == 1);
    CHECK(commands[0].id == "seq.gen.edit");
    CHECK(commands[0].b == 2);
    CHECK(commands[0].c == 2);
    openTab(fx, Rhythm);
    commands.clear();
    tap(sh, 146 + 72 * 2, 592, fx.now += 100);
    REQUIRE(commands.size() == 1);
    CHECK(commands[0].id == "seq.toggleStep");
}

TEST_CASE("GENERATE BEAT picks two beats, morphs between them and fits the kit to written parts",
          "[snapshot][generative][beat]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    const auto scope = sh.state().trackScope();
    REQUIRE(sh.open("track.generate"));
    openTab(fx, Beat);
    const auto get = [&](const char* key) { return static_cast<int>(std::lround(fx.values.get(key, scope))); };
    const auto press = [&](float x, float y)
    {
        tap(sh, x, y, fx.now += 100);
        fx.settle();
    };
    const auto tile = [](int i)
    { return std::pair{469.0f + 158.0f * static_cast<float>(i % 3), i < 3 ? 380.0f : 442.0f}; };

    // ORIGINAL is one beat: the beats and MORPH wait for a style, and say so.
    CHECK(shows(fx.dl, "PICK A STYLE"));
    press(tile(4).first, tile(4).second);
    press(911, 410);
    CHECK_FALSE(shows(fx.dl, "KIT SEED"));
    press(674, 507);
    press(1224, 353);
    CHECK(get("seq.gen.beat") == 0);
    CHECK(get("seq.gen.morph") == 0);
    CHECK(get("seq.gen.travel") == 0);
    CHECK_FALSE(shows(fx.dl, "MORPH 0%"));

    press(908, 320); // ELECTRO
    REQUIRE(get("seq.gen.style") == 11);
    CHECK_FALSE(shows(fx.dl, "PICK A STYLE"));
    for (int i = 5; i >= 0; --i)
    {
        CAPTURE(i);
        press(tile(i).first, tile(i).second);
        CHECK(get("seq.gen.beat") == i);
        CHECK(get("seq.gen.nextBeat") == 1);
    }
    CHECK(shows(fx.dl, "PLAYS AT 0%"));
    press(1180, 273); // BEAT B: the tiles set MORPH TO
    CHECK(shows(fx.dl, "PLAYS AT 100%"));
    press(tile(3).first, tile(3).second);
    CHECK(get("seq.gen.beat") == 0);
    CHECK(get("seq.gen.nextBeat") == 3);

    // KIT SEED: the first tap plays a seed, the next ones go on, SHIFT goes back, and a named beat keeps its place.
    const auto seedTap = [&] { press(911, 410); };
    const auto held = [&](bool down)
    {
        sh.dispatch({down ? hal::ControlEvent::Kind::Press : hal::ControlEvent::Kind::Release, hal::Control::Shift,
                     static_cast<std::int16_t>(down)},
                    fx.now += 40);
        fx.settle();
    };
    CHECK(shows(fx.dl, "KIT SEED"));
    const auto onKey = [&](std::string_view name) // and not beside MORPH, which names it too
    {
        const auto& all = fx.dl.commands();
        return std::any_of(all.begin(), all.end(),
                           [&](const auto& cmd)
                           {
                               return cmd.op == gui::DrawCmd::Op::Text && fx.dl.textOf(cmd) == name &&
                                      cmd.rect.x > 860 && cmd.rect.x < 960 && cmd.rect.y > 350 && cmd.rect.y < 440;
                           });
    };
    CHECK(onKey("S1"));
    seedTap(); // BEAT B is up: MORPH TO
    CHECK(get("seq.gen.nextBeat") == 6);
    CHECK(get("seq.gen.beat") == 0);
    seedTap();
    seedTap();
    CHECK(get("seq.gen.nextBeat") == 8);
    CHECK(onKey("S3"));
    press(tile(3).first, tile(3).second);
    CHECK(get("seq.gen.nextBeat") == 3);
    CHECK(onKey("S3")); // waiting on the key
    seedTap();
    CHECK(get("seq.gen.nextBeat") == 8);
    held(true);
    for (const int beat : {7, 6, 37, 36})
    {
        seedTap();
        CHECK(get("seq.gen.nextBeat") == beat);
    }
    held(false);
    seedTap();
    seedTap();
    CHECK(get("seq.gen.nextBeat") == 6);          // S32, and round to S1
    fx.values.set("seq.gen.nextBeat", scope, 20); // a seed that came another way
    fx.settle();
    CHECK(onKey("S15"));
    press(tile(2).first, tile(2).second);
    CHECK(onKey("S15"));
    seedTap();
    CHECK(get("seq.gen.nextBeat") == 20);
    press(1040, 273); // BEAT A begins with the same one
    seedTap();
    CHECK(get("seq.gen.beat") == 20);
    press(tile(0).first, tile(0).second);
    press(1180, 273);
    press(tile(3).first, tile(3).second);
    CHECK(get("seq.gen.beat") == 0);
    CHECK(get("seq.gen.nextBeat") == 3);

    // MORPH follows the finger to both ends, beyond the bar too.
    const auto move = [&](std::int16_t action, float x, float y) { sh.dispatch(touchEvt(action, x, y), fx.now += 2); };
    move(gui::touch::kDown, 674, 507);
    CHECK(get("seq.gen.morph") == 50);
    move(gui::touch::kDrag, 1200, 700);
    CHECK(get("seq.gen.morph") == 100);
    move(gui::touch::kDrag, 200, 507);
    CHECK(get("seq.gen.morph") == 0);
    move(gui::touch::kUp, 200, 507);
    fx.settle();
    CHECK(shows(fx.dl, "MORPH 0%"));

    constexpr float kTravel[] = {996, 1053, 1110, 1168, 1224};
    for (int i = 4; i >= 0; --i)
    {
        press(kTravel[i], 353);
        CHECK(get("seq.gen.travel") == i);
        CHECK(shows(fx.dl, i ? "BARS, BOTH WAYS" : "BY HAND"));
    }
    CHECK_FALSE(sh.state().generatePart);
    press(1180, 433); // THIS PART
    CHECK(sh.state().generatePart);
    press(1040, 433);
    CHECK_FALSE(sh.state().generatePart);
    CHECK(shows(fx.dl, "KIT ALONE"));
    press(1180, 513); // MY PARTS
    CHECK(get("seq.gen.mine") == 1);
    CHECK(shows(fx.dl, "NO STEPS YET"));
    press(1040, 513);
    CHECK(get("seq.gen.mine") == 0);

    // The selector reaches the beats once there are any, and the tiles it turns are the deck's.
    const auto turn = [&](int by)
    {
        sh.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(by)},
                    fx.now += 100);
        fx.settle();
    };
    const auto push = [&]
    {
        sh.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush, 1}, fx.now += 40);
        sh.dispatch({hal::ControlEvent::Kind::Release, hal::Control::SelectorPush, 0}, fx.now += 40);
        fx.settle();
    };
    openTab(fx, Rhythm);
    openTab(fx, Beat);
    turn(3); // past STEP and KIT STYLE
    push();
    turn(2);
    CHECK(get("seq.gen.nextBeat") == 5);
    push();
    turn(1);
    push(); // KIT SEED: the one it kept
    CHECK(get("seq.gen.nextBeat") == 20);
    turn(1);
    push();
    turn(3);
    CHECK(get("seq.gen.morph") == 15);
}

TEST_CASE("GENERATE JAM sets a bar's shape in one tap and guards a held bar", "[snapshot][generative][perform]")
{
    snapshot::ShellFixture fx(false);
    classic(fx);
    auto& sh = *fx.shell;
    auto v = makeDemoView(true, 0, 0);
    v.phrase = 0b11'00'00'00;
    fx.views["generate"] = &v;
    std::vector<gui::UiCommand> commands;
    fx.onCommand = [&](const gui::UiCommand& c)
    {
        commands.push_back(c);
        return true;
    };
    const auto count = [&](std::string_view id)
    { return std::count_if(commands.begin(), commands.end(), [&](const auto& c) { return c.id == id; }); };
    REQUIRE(sh.open("track.generate"));
    openTab(fx, Jam);
    auto touch = [&](float x, float y)
    {
        tap(sh, x, y, fx.now + 100);
        fx.settle();
    };
    commands.clear();
    touch(549, 391); // BAR 2 = BREAK
    REQUIRE(commands.size() == 1);
    CHECK(commands[0].id == "seq.gen.edit");
    CHECK(commands[0].b == 3);
    CHECK(commands[0].c == 0b11'00'10'00);

    commands.clear();
    touch(931, 379); // HOLD: STRIP BACK runs while it is touched
    REQUIRE(commands.size() == 2);
    CHECK(commands[0].id == "seq.gen.perform");
    CHECK(commands[0].b == 1);
    CHECK(commands[1].b == 0);
    touch(1147, 316); // LATCH
    commands.clear();
    touch(931, 379);
    REQUIRE(commands.size() == 1);
    CHECK(shows(fx.dl, "LIVE ONLY"));
    openTab(fx, Tracks); // another tab ends it
    REQUIRE(commands.size() == 2);
    CHECK(commands[1].b == 0);
    CHECK_FALSE(shows(fx.dl, "LIVE ONLY"));

    openTab(fx, Jam);
    v.performance = 3;
    fx.settle();
    snapshot::writePpm(snapshot::render(fx.dl), APP_ARTIFACT_DIR "/generate-classic-jam-held.ppm");
    commands.clear();
    const auto on = fx.values.get("seq.gen.on", sh.state().trackScope());
    touch(80, 180);  // GEN
    touch(549, 391); // a shape
    touch(931, 254); // FILL
    touch(80, 246);  // ROUTE
    touch(146, 592); // a step
    openTab(fx, Rhythm);
    CHECK(commands.empty());
    CHECK(fx.values.get("seq.gen.on", sh.state().trackScope()) == on);
    CHECK(shows(fx.dl, "BALANCE"));
    openTab(fx, Tracks); // its mutes stay live
    CHECK(shows(fx.dl, "BAR HELD: MUTES STAY LIVE"));
    commands.clear();
    touch(1046, 180); // RELEASE BAR
    REQUIRE(count("seq.gen.perform") == 1);
    CHECK(commands[0].a == 3);
    CHECK(count("seq.gen.print") == 0);
}

TEST_CASE("GENERATE TRACKS selects, mutes and sets chance in two banks", "[snapshot][generative][perform]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    REQUIRE(sh.open("track.generate"));
    openTab(fx, Tracks);
    auto touch = [&](float x, float y)
    {
        tap(sh, x, y, fx.now + 100);
        fx.settle();
    };
    touch(50, 340); // track 2's mute
    CHECK(fx.values.get("track.mute", sh.state().trackScope(2)) == 1);
    touch(1198, 340);
    CHECK(fx.values.get("seq.probability", sh.state().trackScope(2)) == 50);
    CHECK(sh.state().selectedTrack == 1);
    touch(170, 240); // bank two
    touch(146, 300);
    CHECK(sh.state().selectedTrack == 9);
}

TEST_CASE("GENERATE MOTION switches the woggle's CLOCK from SYNC to FREE, FREE RATE on knob 6",
          "[snapshot][generative][wave]")
{
    snapshot::ShellFixture fx(false);
    classic(fx);
    auto& sh = *fx.shell;
    const auto scope = sh.state().trackScope();
    REQUIRE(sh.open("track.generate"));
    openTab(fx, Motion);
    const auto& cols = sh.strip().model().columns;
    CHECK(shows(fx.dl, "SYNC 1 BAR"));
    REQUIRE(cols[5].spec != nullptr);
    CHECK(cols[5].spec->maxValue == 5.0f); // RATE
    tap(sh, 1174, 466, fx.now + 100);
    fx.values.set("seq.gen.freeRate", scope, 13);
    fx.values.set("seq.gen.drift", scope, 80);
    fx.settle();
    CHECK(fx.values.get("seq.gen.clock", scope) == 1);
    CHECK(shows(fx.dl, "FREE 2.00 Hz"));
    for (int t = Rhythm; t <= Jam; ++t) // the same knob on every tab that has RATE
    {
        if (t == Beat || t == Feel || t == Notes || t == Jam)
            continue;
        openTab(fx, static_cast<Tab>(t));
        REQUIRE(cols[5].spec != nullptr);
        CHECK(cols[5].spec->maxValue == 23.0f);
    }
    openTab(fx, Motion);
    tap(sh, 1174, 466, fx.now + 100);
    fx.settle();
    CHECK(fx.values.get("seq.gen.clock", scope) == 0);
    CHECK(cols[5].spec->maxValue == 5.0f);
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
    openTab(fx, Motion);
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
    openTab(fx, Rhythm);

    // 2. Interactive controls on track.generate
    gv = makeDemoView(true, 0, 0);
    fx.values.set("seq.gen.on", scope, 1.0f);
    tap(sh, 80, 176); // top GEN button toggles off
    CHECK(fx.values.get("seq.gen.on", scope) == 0.0f);
    gv.enabled = false;
    tap(sh, 196, 392); // center hub of Euclidean wheel toggles back on
    CHECK(fx.values.get("seq.gen.on", scope) == 1.0f);

    tap(sh, 196, 246); // GATE
    CHECK(fx.values.get("seq.gen.route", scope) == 1.0f);
    tap(sh, 1100, 319); // ECHO
    CHECK(fx.values.get("seq.gen.part", scope) == 1.0f);

    // 3. Easy exit back to SEQUENCE via STEP
    tap(sh, 1204, 176);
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
    CHECK(cols[0].spec->label == "CELL");
    CHECK_FALSE(cols[0].readOnly);
    CHECK(cols[1].spec == nullptr); // BEMBE brings its own count and length
    CHECK(cols[2].spec == nullptr);
    tap(sh, 176, 592, 1600); // right edge of the first step
    REQUIRE(toggles == 1);
    tap(sh, 182, 592, 1650); // gap between steps 1 and 2
    tap(sh, 145 + 9 * 72, 592, 1700);
    tap(sh, 145 + 14 * 72, 592, 1800);
    CHECK(toggles == 1);
    tap(sh, 1027, 212, 1850); // gap below WRITE STEPS
    CHECK(writes == 0);
    tap(sh, 1027, 204, 1900);
    CHECK(writes == 1);
    v.enabled = false;
    tap(sh, 1027, 176, 2000);
    CHECK(writes == 1);
}

TEST_CASE("GENERATE's library draws each rhythm's own pulses", "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    REQUIRE(sh.open("track.generate"));
    fx.settle();
    // The pulse row of the tile at `index`: 9 px for a hit, 2 px for a rest.
    const auto pulses = [&](int index)
    {
        const float x = 394 + 144.0f * static_cast<float>(index % 4),
                    y = 1.6f * static_cast<float>(139 + 41 * (index / 4));
        std::string result;
        for (const auto& cmd : fx.dl.commands())
        {
            const auto& r = cmd.rect;
            if (cmd.op == gui::DrawCmd::Op::Fill && r.x > x + 5 && r.right() < x + 134 && r.y >= y + 38 &&
                r.bottom() <= y + 51 && r.h <= 9)
                result += r.h > 2 ? '1' : '0';
        }
        return result;
    };
    CHECK(pulses(0).empty());               // EUCLID is parameterized
    CHECK(pulses(1).empty());               // RANDOM has no fixed hits
    CHECK(pulses(2) == "1000100010001000"); // FOUR FLOOR
    CHECK(pulses(7) == "101101101101");     // 12/8 SHUFFLE has 12 pulses
    CHECK(shows(fx.dl, "4 IN 16"));
    CHECK(shows(fx.dl, "25% CHANCE"));
    // Every region's page draws all of its rhythms, whatever their length.
    int cells = 0;
    for (int region = 0; region < static_cast<int>(params::genRegions().size()); ++region)
    {
        tap(sh, 463, 511, fx.now += 100);
        tap(sh, 463 + 144 * static_cast<float>(region % 4), 287 + 128 * static_cast<float>(region / 4), fx.now += 100);
        fx.settle();
        const auto page = params::genRegionCells(region);
        REQUIRE(page.size() <= 16); // the tiles a page has
        for (std::size_t place = 0; place < page.size(); ++place)
        {
            CAPTURE(region, place);
            const auto rhythm = params::genCellPreview(page[place]);
            std::string want;
            for (int step = 0; step < rhythm.steps; ++step)
                want += (rhythm.hits >> step & 1u) != 0 ? '1' : '0';
            CHECK(pulses(static_cast<int>(place)) == want);
            CHECK(params::genCellRegion(page[place]) == region);
            ++cells;
        }
    }
    CHECK(cells == params::spec(params::ParamId::SeqGenCell).enumCount());
}

TEST_CASE("GENERATE's selector stops at every control it can use, once a lap", "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    REQUIRE(sh.open("track.generate"));
    fx.settle();
    sh.state().skin = gui::theme::Skin::Dark;
    const auto& p = gui::theme::palette(gui::theme::Skin::Dark);
    // The focus ring is the only 3.2 lpx line in the accent.
    const auto ring = [&]
    {
        gui::RectF found{};
        int rings = 0;
        for (const auto& c : fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Stroke && c.argb == p.accent && std::abs(c.strokeWidth - 3.2f) < 0.01f)
            {
                found = {c.rect.x - 1.6f, c.rect.y - 1.6f, c.rect.w + 3.2f, c.rect.h + 3.2f};
                ++rings;
            }
        CHECK(rings == 1);
        return found;
    };
    const auto turn = [&](int by)
    {
        sh.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(by)},
                    fx.now += 100);
        fx.settle();
    };
    // Passed over here: WRITE STEPS while GEN is off, CLEAR and CLEAR PINS with nothing to clear, ROLE BEAT without a
    // role, UNLINK, RELATION without a lead track, and BAR with one bar.
    struct Lap
    {
        Tab tab;
        int stops;
    };
    for (const auto lap :
         {Lap{Rhythm, 3 + 6 + 16 + 1}, Lap{Motion, 3 + 12 + 16 + 2}, Lap{Beat, 3 + 3 + 16 + 2},
          Lap{Feel, 3 + 5 + 16 + 2}, Lap{Kit, 3 + 4 + 16 + 2}, Lap{Notes, 3 + 4 + 16 + 2}, Lap{Tracks, 3 + 1 + 24},
          Lap{Jam, 3 + 13 + 16 + 2}})
    {
        CAPTURE(static_cast<int>(lap.tab));
        openTab(fx, lap.tab);
        const auto start = ring();
        std::vector<gui::RectF> seen{start};
        for (int i = 0; i < 60; ++i)
        {
            turn(1);
            const auto at = ring();
            CHECK(at.x >= 16);
            CHECK(at.right() <= 1264);
            // From 7 pixels below the context bar to 4 above the knob strip's name, on whole pixels.
            CHECK(at.y > 1.6f * 92 - 0.01f);
            CHECK(at.bottom() < 1.6f * 396 + 0.01f);
            CHECK(std::abs(std::remainder(at.y, 1.6f)) < 0.01f);
            CHECK(std::abs(std::remainder(at.bottom(), 1.6f)) < 0.01f);
            if (std::abs(at.x - start.x) < 0.1f && std::abs(at.y - start.y) < 0.1f)
                break;
            for (const auto& before : seen)
                CHECK_FALSE((std::abs(at.x - before.x) < 0.1f && std::abs(at.y - before.y) < 0.1f));
            seen.push_back(at);
        }
        CHECK(static_cast<int>(seen.size()) == lap.stops);
        turn(-1); // and backwards
        CHECK(std::abs(ring().x - seen.back().x) < 0.1f);
        turn(1);
    }
}

TEST_CASE("TRACK MENU opens GENERATE in one tap, and BACK returns to its card", "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    gui::screens::SequenceView seq;
    fx.views["sequence"] = &seq;
    const auto openMenu = [&]
    {
        REQUIRE(sh.open("track.menu"));
        fx.settle();
    };
    const auto turn = [&](int by)
    {
        sh.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(by)},
                    fx.now += 100);
        fx.settle();
    };
    openMenu();
    CHECK(shows(fx.dl, "GENERATE"));
    CHECK(shows(fx.dl, "OFF"));
    CHECK_FALSE(shows(fx.dl, "SON"));
    tap(sh, 1046, 492, fx.now += 100); // SEQUENCE's right edge only takes the focus
    CHECK(sh.current().id == "track.menu");
    tap(sh, 1060, 452, fx.now += 100); // GENERATE's corner
    CHECK(sh.current().id == "track.generate");
    fx.settle();
    sh.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Back, 1}, fx.now += 100);
    CHECK(sh.current().id == "track.menu");
    fx.settle();
    // Back on the card: its knobs set the generator from here, and a push opens it again.
    CHECK(sh.strip().model().columns[1].spec->label == "KIT STYLE");
    sh.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Knob1, 1}, fx.now += 100);
    CHECK(fx.values.get("seq.gen.on", sh.state().trackScope()) == 1);
    turn(-1);
    CHECK(sh.strip().model().columns[5].spec->label == "PROBABILITY"); // SEQUENCE comes before it
    turn(1);
    sh.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush, 1}, fx.now += 100);
    CHECK(sh.current().id == "track.generate");
    // The card says what the track plays.
    seq.generative = true;
    seq.genCell = "SON";
    openMenu();
    CHECK(shows(fx.dl, "ON"));
    CHECK(shows(fx.dl, "SON"));
    seq.generative = false; // MIDI FX printed it, and GEN is still on
    seq.genFrozen = true;
    fx.settle();
    CHECK(shows(fx.dl, "ON"));
    CHECK(shows(fx.dl, "FROZEN"));
    seq.generative = true;
    seq.genFrozen = false;
    const std::pair<gui::theme::Skin, const char*> looks[] = {{gui::theme::Skin::Classic, "classic"},
                                                              {gui::theme::Skin::Dark, "dark"},
                                                              {gui::theme::Skin::DriftOS, "driftos"},
                                                              {gui::theme::Skin::Light, "light"},
                                                              {gui::theme::Skin::Noir, "noir"},
                                                              {gui::theme::Skin::CloudPop, "cloud-pop"}};
    for (const auto& [skin, name] : looks)
    {
        sh.state().skin = skin;
        fx.settle();
        CHECK(shows(fx.dl, "SON"));
        snapshot::writePpm(snapshot::render(fx.dl),
                           (std::string(APP_ARTIFACT_DIR "/generate-entry-menu-") + name + ".ppm").c_str());
    }
    // A THRU track has no steps, so nothing opens there.
    fx.values.set("track.type", sh.state().trackScope(), 1.0f);
    openMenu();
    CHECK_FALSE(shows(fx.dl, "GENERATE"));
    tap(sh, 1150, 492, fx.now += 100);
    CHECK(sh.current().id == "track.menu");
}

TEST_CASE("A control that went dead under the selector cannot be taken in hand", "[snapshot][generative]")
{
    for (const bool held : {false, true})
    {
        CAPTURE(held);
        snapshot::ShellFixture fx(false);
        auto& sh = *fx.shell;
        auto v = makeDemoView(true, 1, 0);
        fx.views["generate"] = &v;
        REQUIRE(sh.open("track.menu"));
        fx.settle();
        REQUIRE(sh.open("track.generate"));
        fx.settle();
        sh.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, -2}, fx.now += 100); // ROUTE
        fx.settle();
        v.performance = held ? 3 : 0; // a held bar has its route already
        fx.settle();
        sh.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush, 1}, fx.now += 100);
        sh.dispatch({hal::ControlEvent::Kind::Release, hal::Control::SelectorPush, 0}, fx.now += 100);
        fx.settle();
        // BACK lets go of a control in hand first, and leaves when there is none.
        sh.dispatch({hal::ControlEvent::Kind::Press, hal::Control::Back, 1}, fx.now += 100);
        CHECK(sh.current().id == (held ? "track.menu" : "track.generate"));
    }
}

TEST_CASE("GENERATE offers its notes to a plug-in that plays a pattern of its own", "[snapshot][generative]")
{
    snapshot::ShellFixture fx(false);
    auto& sh = *fx.shell;
    auto v = makeDemoView(true, 1, 0);
    fx.views["generate"] = &v;
    fx.views["generate.controls"] = static_cast<const gui::screens::GenerateControls*>(&v);
    std::vector<int> asked; // the tracks whose plug-in is to play the notes
    fx.onCommand = [&](const gui::UiCommand& c)
    {
        if (c.id == "seq.gen.playNotes")
            asked.push_back(c.a);
        return true;
    };
    REQUIRE(sh.open("track.generate"));
    sh.state().selectedTrack = 3;
    fx.settle();
    CHECK(shows(fx.dl, "GATE"));

    v.ownPattern = "SLINK";
    fx.settle();
    CHECK(shows(fx.dl, "PLAY SLINK BY NOTES"));
    CHECK_FALSE(shows(fx.dl, "GATE")); // no route has anything to play until the plug-in takes the notes
    snapshot::writePpm(snapshot::render(fx.dl), APP_ARTIFACT_DIR "/generate-own-pattern.ppm");
    for (const float x : {80.0f, 200.0f, 320.0f})
        tap(sh, x, 246, fx.now += 100);
    CHECK(asked == std::vector{2, 2, 2});

    // Off, GENERATE leaves the plug-in its pattern and shows the route it will use.
    v.enabled = false;
    fx.settle();
    CHECK(shows(fx.dl, "GATE"));
    tap(sh, 200, 246, fx.now += 100);
    CHECK(asked.size() == 3);

    // A long name stays inside the key.
    v.enabled = true;
    v.ownPattern = "GROOVEBOX DELUXE MARK II";
    fx.settle();
    snapshot::writePpm(snapshot::render(fx.dl), APP_ARTIFACT_DIR "/generate-own-pattern-long.ppm");
    v.ownPattern = "AN INSTRUMENT WITH A NAME OF FORTY-EIGHT LETTERS";
    fx.settle();
    const auto& all = fx.dl.commands(); // the name gives way, never what the key does
    CHECK(std::any_of(all.begin(), all.end(),
                      [&](const auto& cmd)
                      {
                          return cmd.op == gui::DrawCmd::Op::Text && fx.dl.textOf(cmd).starts_with("PLAY AN") &&
                                 fx.dl.textOf(cmd).ends_with("NOTES");
                      }));
}

namespace
{
// The demo track with every command the screen sends.
struct Stage
{
    snapshot::ShellFixture fx{false};
    gui::screens::GenerateView v = makeDemoView(true, 0, 0);
    gui::screens::GenerateKitView kit;
    std::vector<gui::UiCommand> sent;
    gui::Shell& sh = *fx.shell;

    explicit Stage(Tab tab)
    {
        fx.views["generate"] = &v;
        fx.views["generate.controls"] = static_cast<const gui::screens::GenerateControls*>(&v);
        fx.views["generate.kit"] = &kit;
        fx.onCommand = [this](const gui::UiCommand& c)
        {
            sent.push_back(c);
            return true;
        };
        sh.state().generateTab = tab;
        open();
    }
    void open()
    {
        REQUIRE(sh.open("track.generate"));
        fx.settle();
        sent.clear();
    }
    void event(hal::Control control, hal::ControlEvent::Kind kind, int value)
    {
        sh.dispatch({kind, control, static_cast<std::int16_t>(value)}, fx.now += 40);
    }
    void turn(int by)
    {
        event(hal::Control::Selector, hal::ControlEvent::Kind::Turn, by);
        fx.settle();
    }
    void push() { event(hal::Control::SelectorPush, hal::ControlEvent::Kind::Press, 1); }
    void release() { event(hal::Control::SelectorPush, hal::ControlEvent::Kind::Release, 0); }
    void press(float x, float y)
    {
        tap(sh, x, y, fx.now += 100);
        fx.settle();
    }
    // The gestures (a = 0) or ROLL amounts (a = 1) sent since the last look.
    std::vector<int> performed(int a)
    {
        std::vector<int> out;
        for (const auto& c : sent)
            if (c.id == "seq.gen.perform" && c.a == a)
                out.push_back(c.b);
        sent.clear();
        return out;
    }
    int get(const char* key) { return static_cast<int>(std::lround(fx.values.get(key, sh.state().trackScope()))); }
};
constexpr float kStripBackX = 931, kStripBackY = 379;
} // namespace

TEST_CASE("A JAM gesture lasts as long as whatever holds it", "[snapshot][generative][perform]")
{
    Stage s(Jam);
    s.press(kStripBackX, kStripBackY); // a touch, and the focus comes along
    CHECK(s.performed(0) == std::vector{1, 0});

    // The selector's push holds it, whatever a finger does on the knob strip meanwhile.
    s.push();
    CHECK(s.performed(0) == std::vector{1});
    s.press(300, 740);
    CHECK(s.performed(0).empty());
    s.release();
    CHECK(s.performed(0) == std::vector{0});

    // A popup takes the release, so it ends the gesture.
    s.push();
    CHECK(s.performed(0) == std::vector{1});
    gui::MessageRequest saved;
    saved.title = "SAVED";
    s.sh.showMessage(saved);
    CHECK(s.performed(0) == std::vector{0});
}

TEST_CASE("A latched JAM gesture goes out when the engine ends it", "[snapshot][generative][perform]")
{
    Stage s(Jam);
    s.press(1147, 316); // LATCH
    s.press(kStripBackX, kStripBackY);
    CHECK(s.performed(0) == std::vector{1});
    CHECK(shows(s.fx.dl, "LIVE ONLY"));
    ++s.v.performancesEnded; // STOP, or another pattern
    s.fx.settle();
    CHECK_FALSE(shows(s.fx.dl, "LIVE ONLY"));
    s.press(kStripBackX, kStripBackY); // so a tap starts it again
    CHECK(s.performed(0) == std::vector{1});
    CHECK(shows(s.fx.dl, "LIVE ONLY"));
    s.press(kStripBackX, kStripBackY);
    CHECK(s.performed(0) == std::vector{0});
    CHECK_FALSE(shows(s.fx.dl, "LIVE ONLY"));
}

TEST_CASE("Another track takes a value out of the selector's hand, but not the kit's ROLL",
          "[snapshot][generative][perform]")
{
    {
        Stage s(Jam);
        s.press(840, 508); // ROLL, at its low end
        s.performed(1);
        s.push();
        s.release();
        s.turn(2);
        CHECK(s.performed(1) == std::vector{10});
        s.sh.state().selectedTrack = 3;
        s.turn(1);
        CHECK(s.performed(1) == std::vector{15});
        s.push(); // let go
        CHECK(s.performed(1) == std::vector{0});
    }
    Stage s(Feel);
    s.press(1110, 273); // GROOVE at 50%
    REQUIRE(s.get("seq.gen.feel") == 50);
    s.push();
    s.release();
    s.turn(1);
    CHECK(s.get("seq.gen.feel") == 75);
    s.sh.state().selectedTrack = 3;
    const int other = s.get("seq.gen.feel");
    s.turn(1); // moves on instead, to FUNKY ROLL
    CHECK(s.get("seq.gen.feel") == other);
    s.sh.state().selectedTrack = 1;
    s.fx.settle();
    const int roll = s.get("seq.gen.roll");
    s.turn(1); // and nothing comes back into the hand
    CHECK(s.get("seq.gen.feel") == 75);
    CHECK(s.get("seq.gen.roll") == roll);
}

TEST_CASE("A hand on MORPH goes on from where AUTO MORPH is", "[snapshot][generative][beat]")
{
    Stage s(Beat);
    giveBeats(s.v);
    s.v.style = 11;
    s.v.morph = 0;
    s.v.morphNow = 40;
    s.v.travel = 3;
    s.fx.values.set("seq.gen.style", s.sh.state().trackScope(), 11);
    s.fx.settle();
    s.event(hal::Control::Knob4, hal::ControlEvent::Kind::Turn, 1);
    CHECK(s.get("seq.gen.morph") == 41);
    s.v.travel = 0; // by hand from here
    s.event(hal::Control::Knob4, hal::ControlEvent::Kind::Turn, 1);
    CHECK(s.get("seq.gen.morph") == 42);
}

TEST_CASE("GEN says why it stays shut on a frozen PLUGIN track", "[snapshot][generative]")
{
    Stage s(Rhythm);
    s.v.enabled = false;
    s.v.clip = true;
    for (const auto& [x, y] : {std::pair{80.0f, 180.0f}, std::pair{196.0f, 404.0f}}) // the key and the ring's centre
    {
        s.press(x, y);
        CHECK(s.get("seq.gen.on") == 0);
        CHECK(shows(s.fx.dl, "Unfreeze to edit the notes"));
        s.fx.now += 10000;
        s.fx.settle();
    }
    s.v.clip = false;
    s.press(80, 180);
    CHECK(s.get("seq.gen.on") == 1);
}

TEST_CASE("TRACKS opens on the selected track's bank and edits what each row plays", "[snapshot][generative]")
{
    Stage s(Tracks);
    s.sh.state().selectedTrack = 12;
    REQUIRE(s.sh.open("track.menu"));
    s.fx.settle();
    s.open();
    s.press(146, 300);
    CHECK(s.sh.state().selectedTrack == 9);

    // GEN is on for track 9, and it plays its steps all the same: a frozen clip or a printed take.
    s.fx.values.set("seq.gen.on", s.sh.state().trackScope(), 1);
    s.sent.clear();
    s.press(345, 296);
    REQUIRE(s.sent.size() == 1);
    CHECK(s.sent[0].id == "seq.toggleStep");
    s.kit.enabled[8] = true;
    s.sent.clear();
    s.press(345, 296);
    REQUIRE(s.sent.size() == 1);
    CHECK(s.sent[0].id == "seq.gen.edit");
    CHECK(s.sent[0].b == 2);
}

TEST_CASE("KIT SEED keeps its seed while the screen is away", "[snapshot][generative][beat][seed]")
{
    Stage s(Beat);
    s.fx.views.erase("generate");
    s.fx.views.erase("generate.controls");
    s.fx.values.set("seq.gen.style", s.sh.state().trackScope(), 11);
    s.fx.settle();
    for (int i = 0; i < 3; ++i)
        s.press(911, 410);
    REQUIRE(s.get("seq.gen.beat") == 8);
    s.press(469, 380); // a named beat
    REQUIRE(s.get("seq.gen.beat") == 0);
    REQUIRE(s.sh.open("track.menu"));
    s.fx.settle();
    s.open();
    s.press(911, 410);
    CHECK(s.get("seq.gen.beat") == 8);
}

namespace
{
// A PLUGIN track with DRUM MACHINE on, its SNARE selected, CLAP switched off and no SHAKER in the instrument.
struct Drums : Stage
{
    gui::screens::GenerateDrumsView tiles;
    static constexpr int kNotes[] = {36, 38, 39, 42, 46, -1, 56, 45};
    Drums() : Stage(Kit)
    {
        constexpr std::string_view names[] = {"KICK",     "SNARE",  "CLAP", "CLOSED HAT",
                                              "OPEN HAT", "SHAKER", "PERC", "TOM"};
        constexpr std::string_view sounds[] = {"Kick 1", "Snare", "Clap", "Closed Hat", "Open Hat", "", "Cowbell", ""};
        constexpr std::uint16_t hits[] = {0x0449, 0x1010, 0, 0xDDDD, 0x4004, 0, 0x2492, 0xA000};
        for (std::size_t i = 0; i < tiles.drums.size(); ++i)
            tiles.drums[i] = {names[i], sounds[i], kNotes[i], hits[i], static_cast<std::uint16_t>(i == 3 ? 0x8080 : 0)};
        tiles.plugin = "Foundry";
        v.drumsFit = v.drums = true;
        v.drumsOff = 1 << 2;
        v.style = 11;
        fx.views["generate.drums"] = &tiles;
        select(1);
        open();
    }
    // What the app answers once a drum is picked.
    void select(int drum)
    {
        v.drum = drum;
        v.drumNote = kNotes[drum];
        v.drumName = v.roleName = tiles.drums[static_cast<std::size_t>(drum)].name;
    }
    // The notes heard since the last look, 0 = let go.
    std::vector<int> heard()
    {
        std::vector<int> out;
        for (const auto& c : sent)
            if (c.id == "note.audition")
                out.push_back(c.c == 0 ? 0 : c.b);
        sent.clear();
        return out;
    }
};
} // namespace

TEST_CASE("GENERATE KIT shows a DRUM MACHINE's eight drums in every theme", "[snapshot][generative][drums]")
{
    Drums d;
    auto& [fx, v, kit, sent, sh] = static_cast<Stage&>(d);
    using gui::theme::Skin;
    for (const auto& [skin, name] :
         {std::pair{Skin::Classic, "classic"}, std::pair{Skin::Dark, "dark"}, std::pair{Skin::DriftOS, "driftos"},
          std::pair{Skin::Light, "light"}, std::pair{Skin::Noir, "noir"},
          std::pair{Skin::CloudPop, "cloud-pop"}})
    {
        INFO(name);
        sh.state().skin = skin;
        openTab(fx, Kit);
        for (const auto* text : {"KICK", "CLOSED HAT", "TOM", "PLAYS Foundry", "Cowbell", "NO NOTE", "OFF", "SNARE ON",
                                 "SNARE NOTE", "D3  38", "PERC: MY RHYTHM", "1-16  ALL DRUMS"})
            CHECK(shows(fx.dl, text));
        CHECK_FALSE(shows(fx.dl, "LISTEN TO"));
        snapshot::writePpm(snapshot::render(fx.dl), std::string(APP_ARTIFACT_DIR "/generate-") + name + "-drums.ppm");
    }
    d.tiles.plugin = {};
    d.tiles.channel = 10;
    fx.settle();
    openTab(fx, Kit);
    CHECK(shows(fx.dl, "PLAYS MIDI CHANNEL 10"));
    v.drums = false; // the track could play a kit
    v.roleName = {};
    sh.state().skin = Skin::Classic;
    openTab(fx, Kit);
    CHECK(shows(fx.dl, "DRUM MACHINE"));
    CHECK(shows(fx.dl, "LINK GEN"));
    CHECK(shows(fx.dl, "LISTEN TO"));
    snapshot::writePpm(snapshot::render(fx.dl), APP_ARTIFACT_DIR "/generate-classic-drums-off.ppm");
    d.press(547, 512);
    CHECK(d.get("seq.gen.drums") == 1);
    v.drumsFit = false; // a SAMPLE track has one sound
    openTab(fx, Kit);
    CHECK_FALSE(shows(fx.dl, "DRUM MACHINE"));
    CHECK(shows(fx.dl, "LINK ACTIVE GEN"));
    fx.values.set("seq.gen.drums", sh.state().trackScope(), 0);
    d.press(547, 512); // UNLINK ALL, shut
    CHECK(d.get("seq.gen.drums") == 0);
}

TEST_CASE("GENERATE KIT picks, hears, tunes and rests a DRUM MACHINE's drums", "[snapshot][generative][drums]")
{
    Drums d;
    const auto scope = d.sh.state().trackScope();
    d.fx.values.set("seq.gen.drums", scope, 1);
    d.press(500, 290); // KICK, heard under the finger. The app picks the drum the state names.
    CHECK(d.sh.state().generateDrum == 0);
    CHECK(d.heard() == std::vector{38, 0}); // this fixture's app still answers SNARE
    d.select(0);
    d.sh.state().playing = true; // while the pattern plays it is only shown
    d.press(1148, 380);
    CHECK(d.sh.state().generateDrum == 7);
    CHECK(d.heard().empty());
    d.sh.state().playing = false;
    d.select(7);
    d.fx.settle();

    // NOTE goes on from what AUTO has found, a semitone a tap, and AUTO comes back.
    CHECK(d.get("seq.gen.drumNote.p8") == 120);
    d.press(1096, 456);
    CHECK(d.get("seq.gen.drumNote.p8") == 46);
    CHECK(d.heard() == std::vector{46, 0});
    d.press(748, 456);
    CHECK(d.get("seq.gen.drumNote.p8") == 44); // from the 45 this fixture's app keeps answering
    d.press(1194, 456);
    CHECK(d.get("seq.gen.drumNote.p8") == 120);
    d.sent.clear();

    // ON / OFF is this drum's own, beside the CLAP that is off already.
    d.press(547, 456);
    CHECK(d.get("seq.gen.drumsOff") == ((1 << 7) | (1 << 2)));
    d.v.drumsOff = (1 << 7) | (1 << 2);
    d.press(547, 456);
    CHECK(d.get("seq.gen.drumsOff") == 1 << 2);
    d.v.drumsOff = 1 << 2;

    // PERC's rhythm, wherever it is chosen, is PERC's.
    d.press(1120, 512);
    CHECK(d.get("seq.gen.kitCell") == 1);
    CHECK(d.sh.state().generateDrum == 6);
    d.select(1);
    d.sh.state().generateDrum = 1;
    openTab(d.fx, Rhythm);
    CHECK(shows(d.fx.dl, "SNARE beat from KIT. Tap a rhythm for PERC."));
    d.press(560, 330);
    CHECK(d.sh.state().generateDrum == 6);

    openTab(d.fx, Kit);
    d.press(547, 512);
    CHECK(d.get("seq.gen.drums") == 0);

    // A drum the instrument does not have: no switch, and NOTE starts at the kick's.
    d.select(5);
    d.fx.settle();
    d.sent.clear();
    d.press(547, 456);
    CHECK(d.get("seq.gen.drumsOff") == 1 << 2);
    d.press(1096, 456);
    CHECK(d.get("seq.gen.drumNote.p6") == 37);
}

TEST_CASE("A DRUM MACHINE's steps and first knob are the selected drum's", "[snapshot][generative][drums]")
{
    Drums d;
    const auto stepTaps = [&]
    {
        std::vector<std::array<int, 3>> out;
        for (const auto& c : d.sent)
            if (c.id == "seq.gen.drumStep")
                out.push_back({c.a, c.b, c.c});
            else
                CHECK(c.id != "seq.toggleStep");
        d.sent.clear();
        return out;
    };
    for (const auto tab : {Kit, Feel, Jam, Rhythm}) // no pins on any of them
    {
        CAPTURE(static_cast<int>(tab));
        openTab(d.fx, tab);
        d.sent.clear();
        d.press(290, 590); // step 3
        CHECK(stepTaps() == std::vector{std::array{0, 2, 1}});
        CHECK(shows(d.fx.dl, "STORED"));
    }
    openTab(d.fx, Feel);
    CHECK(shows(d.fx.dl, "OFF IN DRUM MACHINE"));
    d.select(5);
    d.sent.clear();
    d.press(290, 590); // no note to write
    CHECK(stepTaps().empty());

    d.select(1);
    openTab(d.fx, Kit);
    CHECK(shows(d.fx.dl, "DRUM NOTE"));
    const auto knob = [&](int by)
    {
        d.event(hal::Control::Knob1, hal::ControlEvent::Kind::Turn, by);
        d.fx.settle();
    };
    knob(1);
    CHECK(d.get("seq.gen.drumNote.p2") == 39); // on from the 38 AUTO found
    d.fx.values.set("seq.gen.drumNote.p2", d.sh.state().trackScope(), 120);
    knob(-1);
    CHECK(d.get("seq.gen.drumNote.p2") == 37);
    d.select(3); // another drum, another knob
    d.fx.settle();
    knob(1);
    CHECK(d.get("seq.gen.drumNote.p4") == 43);
    CHECK(d.get("seq.gen.drumNote.p2") == 37);
}

TEST_CASE("The selector reaches every control of a DRUM MACHINE", "[snapshot][generative][drums]")
{
    Drums d;
    d.sh.state().skin = gui::theme::Skin::Dark;
    const auto accent = gui::theme::palette(gui::theme::Skin::Dark).accent;
    const auto ring = [&]
    {
        for (const auto& c : d.fx.dl.commands())
            if (c.op == gui::DrawCmd::Op::Stroke && c.argb == accent && std::abs(c.strokeWidth - 3.2f) < 0.01f)
                return std::pair{std::lround(c.rect.x), std::lround(c.rect.y)};
        return std::pair{0L, 0L};
    };
    const auto lap = [&]
    {
        std::vector<std::pair<long, long>> seen{ring()};
        for (int i = 0; i < 60; ++i)
        {
            d.turn(1);
            if (ring() == seen.front())
                break;
            seen.push_back(ring());
        }
        return seen;
    };
    d.fx.values.set("seq.gen.drums", d.sh.state().trackScope(), 1);
    openTab(d.fx, Kit);
    const auto stops = lap();
    CHECK(stops.size() == 4 + 6 + 16 + 3); // the top row, KIT, the steps, and BAR with their knobs
    CHECK(std::set(stops.begin(), stops.end()).size() == stops.size());
    // The tiles are one stop: taken in hand, a turn goes through the drums.
    for (int i = 0; i < 60 && ring().second != 242; ++i)
        d.turn(1);
    REQUIRE(ring().second == 242);
    d.push();
    d.release();
    d.turn(2);
    CHECK(d.sh.state().generateDrum == 3);
    d.push();
    d.release();
    d.turn(1); // ON / OFF
    d.push();
    d.release();
    CHECK(d.get("seq.gen.drumsOff") == ((1 << 2) | (1 << 1)));
    d.turn(1); // NOTE
    d.push();
    d.release();
    d.turn(3);
    CHECK(d.get("seq.gen.drumNote.p2") == 41);
}

TEST_CASE("TRACKS leaves a DRUM MACHINE's steps to its KIT tab", "[snapshot][generative][drums]")
{
    Drums d;
    d.kit.enabled[0] = d.kit.drums[0] = true;
    d.kit.names[0] = "DRUMS";
    openTab(d.fx, Tracks);
    CHECK(shows(d.fx.dl, "01 DRUMS"));
    d.sent.clear();
    d.press(345, 296);
    CHECK(d.sent.empty());
    d.kit.drums[0] = false;
    d.press(345, 296);
    CHECK(d.sent.size() == 1);
}

namespace
{
// A part of the kit that plays notes, with what the app shows of it: E minor, a bar of a bass line.
struct Melody : Stage
{
    gui::screens::GenerateNotesView roll;
    explicit Melody(int part = gui::screens::GenerateControls::kBass) : Stage(Notes)
    {
        constexpr std::string_view chords[] = {"Em7", "Cmaj7", "Am9", "B7#9"};
        for (std::size_t i = 0; i < roll.chords.size(); ++i)
            chords[i].copy(roll.chords[i].data(), chords[i].size());
        roll.bar = 1;
        roll.playing = 1;
        roll.root = 0;
        roll.tones = 1u << 0 | 1u << 4 | 1u << 7 | 1u << 11;
        fx.views["generate.notes"] = &roll;
        v.style = 10;
        v.roleName = {};
        become(part);
        open();
    }
    void become(int part)
    {
        using Note = gui::screens::GenerateNotesView::Note;
        v.kit = part;
        fx.values.set("seq.gen.kit", sh.state().trackScope(), static_cast<float>(part));
        roll.count = 0;
        const auto add = [&](Note n) { roll.notes[static_cast<std::size_t>(roll.count++)] = n; };
        if (part == gui::screens::GenerateControls::kChords)
            for (const float at : {0.0f, 7.0f, 10.0f})
                for (const int key : {48, 52, 55, 59})
                    add({at, 2.5f, key});
        else if (part == gui::screens::GenerateControls::kTechno)
            for (const Note n : {Note{2, 0.5f, 52}, Note{3, 0.5f, 52}, Note{6, 0.5f, 52}, Note{7, 0.5f, 52},
                                 Note{10, 0.5f, 52}, Note{11, 0.5f, 52}, Note{14, 0.5f, 64}, Note{15, 0.5f, 52}})
                add(n);
        else
            for (const Note n : {Note{0, 1.5f, 36}, Note{3, 1, 36}, Note{6, 0.8f, 43}, Note{8, 2, 36}, Note{11, 1, 47},
                                 Note{14, 1, 48}})
                add(n);
    }
    std::string_view label(int knob) const
    {
        const auto* spec = sh.strip().model().columns[static_cast<std::size_t>(knob - 1)].spec;
        return spec != nullptr ? spec->label : std::string_view{};
    }
    void shift(bool held)
    {
        event(hal::Control::Shift, held ? hal::ControlEvent::Kind::Press : hal::ControlEvent::Kind::Release, held);
        fx.settle();
    }
};
constexpr int kBassPart = gui::screens::GenerateControls::kBass, kLeadPart = gui::screens::GenerateControls::kLead,
              kChordsPart = gui::screens::GenerateControls::kChords,
              kTechnoPart = gui::screens::GenerateControls::kTechno;
} // namespace

TEST_CASE("GENERATE NOTES picks a part, then shows its key, chords and notes in every theme",
          "[snapshot][generative][notes]")
{
    using gui::theme::Skin;
    for (const auto& [skin, name] :
         {std::pair{Skin::Classic, "classic"}, std::pair{Skin::Dark, "dark"}, std::pair{Skin::DriftOS, "driftos"},
          std::pair{Skin::Light, "light"}, std::pair{Skin::Noir, "noir"},
          std::pair{Skin::CloudPop, "cloud-pop"}})
    {
        INFO(name);
        const auto save = [&](snapshot::ShellFixture& fx, const char* what)
        {
            snapshot::writePpm(snapshot::render(fx.dl),
                               std::string(APP_ARTIFACT_DIR "/generate-") + name + "-notes-" + what + ".ppm");
        };
        Melody m(0);
        auto& [fx, v, kit, sent, sh] = static_cast<Stage&>(m);
        sh.state().skin = skin;
        openTab(fx, Notes);
        for (const auto* text : {"THIS TRACK PLAYS NOTES", "BASS", "LEAD", "CHORDS", "TECHNO", "WITH THE KICK",
                                 "A SINGLE LOW NOTE", "OVER THE CHORDS", "A PERCUSSIVE RIFF"})
            CHECK(shows(fx.dl, text));
        CHECK_FALSE(shows(fx.dl, "LINE"));
        save(fx, "pick");
        m.become(kBassPart);
        openTab(fx, Notes);
        for (const auto* text : {"KEY", "SCALE", "LINE", "MOVEMENT", "LENGTH", "OCTAVE", "Em7", "Cmaj7", "Am9", "B7#9",
                                 "BAR 2", "VII", "C3", "C4"})
            CHECK(shows(fx.dl, text));
        CHECK_FALSE(shows(fx.dl, "CHORD SIZE"));
        CHECK_FALSE(shows(fx.dl, "SAMPLE NOTE"));
        save(fx, "bass");
        v.sampled = true;
        m.become(kLeadPart);
        openTab(fx, Notes);
        CHECK(shows(fx.dl, "SAMPLE NOTE"));
        save(fx, "sample");
        v.sampled = false;
        m.become(kChordsPart);
        openTab(fx, Notes);
        CHECK(shows(fx.dl, "CHORD SIZE"));
        save(fx, "chords");
        v.sampled = true; // all six rows
        openTab(fx, Notes);
        CHECK(shows(fx.dl, "CHORD SIZE"));
        CHECK(shows(fx.dl, "SAMPLE NOTE"));
        save(fx, "chords-sample");
        v.sampled = false;
        m.become(kTechnoPart);
        openTab(fx, Notes);
        CHECK(shows(fx.dl, "MOVEMENT"));
        CHECK_FALSE(shows(fx.dl, "CHORD SIZE"));
        save(fx, "techno");
        m.become(kChordsPart);
        m.roll.count = 0;
        openTab(fx, Notes);
        CHECK(shows(fx.dl, "NO NOTES IN THIS BAR"));
        m.roll.noted = false;
        openTab(fx, Notes);
        CHECK(shows(fx.dl, "THIS TRACK TYPE PLAYS NO NOTES"));
        openTab(fx, Kit); // the part follows the whole kit, never one track of it
        CHECK(shows(fx.dl, "THE WHOLE KIT"));
        save(fx, "kit");
    }
}

TEST_CASE("GENERATE NOTES sets the part, the key, the chords and how they are played", "[snapshot][generative][notes]")
{
    Melody m(0);
    m.press(498, 370); // the BASS tile
    CHECK(m.get("seq.gen.kit") == kBassPart);
    m.press(715, 370);
    CHECK(m.get("seq.gen.kit") == kLeadPart);
    m.press(932, 370);
    CHECK(m.get("seq.gen.kit") == kChordsPart);
    m.press(1149, 370);
    CHECK(m.get("seq.gen.kit") == kTechnoPart);

    m.become(kBassPart);
    m.fx.settle();
    m.press(580, 249); // LEAD, in the row of parts
    CHECK(m.get("seq.gen.kit") == kLeadPart);
    m.press(729, 249);
    CHECK(m.get("seq.gen.kit") == kTechnoPart);
    m.press(800, 249); // KEY goes round
    CHECK(m.get("seq.gen.key") == 11);
    m.press(946, 249);
    CHECK(m.get("seq.gen.key") == 0);
    m.press(1000, 249); // SCALE stops at STYLE
    CHECK(m.get("seq.gen.scale") == 0);
    m.press(1230, 249);
    CHECK(m.get("seq.gen.scale") == 1);

    m.press(430, 372); // STYLE, then the first of the seven degrees, on bar 1
    CHECK(m.get("seq.gen.chord.p1") == 0);
    m.press(498, 372);
    CHECK(m.get("seq.gen.chord.p1") == 1);
    m.press(743, 313); // BAR 3
    m.press(915, 372); // VII
    CHECK(m.get("seq.gen.chord.p3") == 7);
    CHECK(m.get("seq.gen.chord.p1") == 1);

    m.press(990, 305); // LINE goes round
    CHECK(m.get("seq.gen.line") == model::kGenLines - 1);
    m.press(1230, 305);
    CHECK(m.get("seq.gen.line") == 0);
    const int octave = m.get("seq.gen.octave");
    m.press(1230, 513); // the last of BASS' four rows
    CHECK(m.get("seq.gen.octave") == octave + 1);
    m.press(1110, 374); // MOVEMENT under the finger
    CHECK(m.get("seq.gen.motion") == 50);
    m.press(966, 444);
    CHECK(m.get("seq.gen.noteLength") == 0);
    m.press(1253, 444);
    CHECK(m.get("seq.gen.noteLength") == 100);

    // CHORDS on an instrument of one voice: their size has nothing to do.
    m.become(kChordsPart);
    m.v.oneNote = true;
    m.fx.settle();
    m.press(1230, 513);
    CHECK(m.get("seq.gen.tones") == 0);
    CHECK(shows(m.fx.dl, "It plays one note at a time"));
    m.v.oneNote = false;
    m.fx.settle();
    m.press(1230, 513);
    CHECK(m.get("seq.gen.tones") == 1);
}

TEST_CASE("GENERATE NOTES has the part's own knobs, and the chords on SHIFT", "[snapshot][generative][notes]")
{
    Melody m;
    const auto six = [&](std::array<std::string_view, 6> names)
    {
        for (int knob = 1; knob <= 6; ++knob)
        {
            CAPTURE(knob);
            CHECK(m.label(knob) == names[static_cast<std::size_t>(knob - 1)]);
        }
    };
    six({"LINE", "MOVEMENT", "LENGTH", "OCTAVE", "", "KEY"});
    m.shift(true);
    six({"CHORD 1", "CHORD 2", "CHORD 3", "CHORD 4", "", "SCALE"});
    m.shift(false);
    m.become(kChordsPart);
    m.v.sampled = true;
    m.fx.settle();
    six({"LINE", "MOVEMENT", "LENGTH", "OCTAVE", "CHORD SIZE", "KEY"});
    m.shift(true);
    six({"CHORD 1", "CHORD 2", "CHORD 3", "CHORD 4", "SAMPLE NOTE", "SCALE"});
    m.shift(false);
}

TEST_CASE("GENERATE NOTES: the selector turns every value of the part", "[snapshot][generative][notes]")
{
    Melody m(kChordsPart);
    const auto step = [&](int by) // to a control, taken in hand
    {
        m.turn(by);
        m.push();
        m.release();
        m.fx.settle();
    };
    const auto leave = [&]
    {
        m.push();
        m.release();
        m.fx.settle();
    };
    step(3); // from the tabs past WRITE STEPS and STEP
    m.turn(-1);
    CHECK(m.get("seq.gen.kit") == kLeadPart);
    m.turn(-3); // no further than BASS: OFF would take the control out of hand
    CHECK(m.get("seq.gen.kit") == kBassPart);
    m.become(kBassPart);
    m.fx.settle();
    m.turn(-1);
    CHECK(m.get("seq.gen.kit") == kBassPart);
    m.become(kChordsPart);
    leave();
    struct Turned
    {
        const char* key;
        int by, value;
    };
    for (const auto& t :
         {Turned{"seq.gen.key", 4, 4}, Turned{"seq.gen.scale", 2, 2}, Turned{"seq.gen.chord.p1", 1, 1},
          Turned{"seq.gen.chord.p2", 6, 6}, Turned{"seq.gen.chord.p3", 4, 4}, Turned{"seq.gen.chord.p4", 5, 5}})
    {
        INFO(t.key);
        const int from = m.get(t.key);
        step(1);
        m.turn(t.by);
        CHECK(m.get(t.key) == from + t.value);
        leave();
    }
}

TEST_CASE("GENERATE NOTES has a row for everything CHORDS can set on a SAMPLE track", "[snapshot][generative][notes]")
{
    Melody m(kChordsPart);
    m.v.sampled = true;
    m.fx.settle();
    const auto row = [](int i) { return 1.6f * (175.0f + 27.0f * static_cast<float>(i) + 12.5f); };
    m.press(1253, row(1));
    CHECK(m.get("seq.gen.motion") == 100);
    m.press(1253, row(2));
    CHECK(m.get("seq.gen.noteLength") == 100);
    for (const auto& [key, i] : {std::pair{"seq.gen.line", 0}, std::pair{"seq.gen.octave", 3},
                                 std::pair{"seq.gen.tones", 4}, std::pair{"seq.gen.sampleKey", 5}})
    {
        INFO(key);
        const int before = m.get(key);
        m.press(1230, row(i));
        CHECK(m.get(key) == before + 1);
        m.press(990, row(i));
        CHECK(m.get(key) == before);
    }
}

TEST_CASE("The selector stays with its control when NOTES gets other rows", "[snapshot][generative][notes]")
{
    Melody m(kChordsPart);
    m.v.sampled = true;
    m.fx.settle();
    const auto nudge = [&](const char* key) // turns what has the focus, and says how far that took `key`
    {
        const int before = m.get(key);
        m.push();
        m.release();
        m.turn(1);
        const int moved = m.get(key) - before;
        m.turn(-1);
        m.push();
        m.release();
        return moved;
    };
    m.press(1230, 1.6f * (175 + 27 * 5 + 12)); // SAMPLE NOTE, the last of six
    CHECK(nudge("seq.gen.sampleKey") == 1);
    m.become(kLeadPart); // ... and of five
    m.fx.settle();
    CHECK(nudge("seq.gen.sampleKey") == 1);
    m.become(kChordsPart);
    m.fx.settle();
    CHECK(nudge("seq.gen.sampleKey") == 1);
    m.v.sampled = false; // gone: the tab's first control
    m.become(kBassPart);
    m.fx.settle();
    CHECK(nudge("seq.gen.kit") == 1);
}

TEST_CASE("GENERATE NOTES marks the chord whose notes it shows", "[snapshot][generative][notes]")
{
    Melody m;
    const auto marked = [&]
    {
        m.fx.settle();
        std::vector<int> bars;
        for (const auto& c : m.fx.dl.commands())
            for (int bar = 0; bar < 4; ++bar)
            {
                const float x = 394 + 8 + 141.0f * static_cast<float>(bar);
                if (c.op == gui::DrawCmd::Op::Fill && c.rect.h == 4 && std::abs(c.rect.x - x) < 0.1f && c.rect.w == 117)
                    bars.push_back(bar);
            }
        return bars;
    };
    CHECK(marked() == std::vector{1});
    m.roll.playing = 3; // the page follows a bar behind
    CHECK(marked() == std::vector{3});
    m.roll.playing = -1; // stopped
    CHECK(marked() == std::vector{1});
    m.roll.bar = 2;
    CHECK(marked() == std::vector{2});
}

TEST_CASE("The degrees of GENERATE NOTES go with the chord a knob turns", "[snapshot][generative][notes]")
{
    Melody m;
    m.shift(true);
    m.event(hal::Control::Knob3, hal::ControlEvent::Kind::Turn, 1);
    m.shift(false);
    const int turned = m.get("seq.gen.chord.p3");
    CHECK(turned > 0);
    m.press(915, 372); // VII, for the bar that knob 3 has
    CHECK(m.get("seq.gen.chord.p3") == 7);
    CHECK(m.get("seq.gen.chord.p1") == 0);
    m.press(498, 372);
    CHECK(m.get("seq.gen.chord.p3") == 1);
}
