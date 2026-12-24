// SHIFT + tap under a finger on the SP-16's resistive panel: the finger wanders while it rests and as it lifts, and
// SHIFT may be let go of just before it. The touches go through GuiHost as the panel sends them, in panel pixels: down,
// a move for each new position, up.
#include "app/GuiHost.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/ListPopup.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

using hal::Control;
using Kind = hal::ControlEvent::Kind;
using TouchKind = hal::TouchEvent::Kind;

namespace
{
using Path = std::vector<std::pair<int, int>>; // offsets from where the finger goes down

// The knob strip starts at y 420 px, and the panel reports no touch below about y 455.
constexpr int kPanelFoot = 455;

// A finger on the readout of knob n0 + 1.
gui::RectF readout(int n0, int y = 440)
{
    const auto column = gui::layout::column(n0);
    return {column.x, static_cast<float>(y) * gui::touch::kToCanvas, column.w, 0};
}

struct Rig
{
    edit::CommandBus bus;
    app::GuiHost gui{bus, nullptr, ""};
    gui::Shell& shell = gui.shell();
    double now = 1000;
    int x0 = 0, y0 = 0, x = 0, y = 0;

    void key(Kind k, Control c) { gui.control({.kind = k, .control = c, .value = 100}, ++now); }
    void turn(Control c, std::int16_t detents)
    {
        gui.control({.kind = Kind::Turn, .control = c, .value = detents}, ++now);
    }
    void frame()
    {
        gui::DrawList dl;
        shell.frame(dl, now += 300);
    }
    void open(std::string_view screen)
    {
        REQUIRE(shell.open(screen));
        for (int n = 0; n < 4; ++n) // past the screen's opening transition
            frame();
    }
    // The finger, from the middle of a canvas rectangle.
    void down(const gui::RectF& r)
    {
        x = x0 = static_cast<int>(std::lround((r.x + r.w / 2) / gui::touch::kToCanvas));
        y = y0 = static_cast<int>(std::lround((r.y + r.h / 2) / gui::touch::kToCanvas));
        REQUIRE(y <= kPanelFoot);
        gui.touch({TouchKind::Down, x, y}, ++now);
    }
    void move(int dx, int dy)
    {
        x = x0 + dx;
        y = y0 + dy;
        REQUIRE(y <= kPanelFoot);
        gui.touch({TouchKind::Move, x, y}, ++now);
    }
    void up() { gui.touch({TouchKind::Up, x, y}, ++now); }
    void tap(const gui::RectF& r, const Path& wander)
    {
        down(r);
        for (const auto& [dx, dy] : wander)
            move(dx, dy);
        up();
    }
    float value(std::string_view k, int track = 0) { return shell.values().get(k, shell.state().trackScope(track)); }
    void set(std::string_view k, float v) { shell.values().set(k, shell.state().trackScope(), v); }
};

// NOTE of a MIDI track: knob 1 is its first note, 67 here and 60 by default.
struct NoteRig : Rig
{
    const gui::RectF knob = readout(0);
    NoteRig()
    {
        auto p = model::newProject();
        p->scenes[0].tracks[0].type = model::TrackType::Midi;
        p->scenes[0].tracks[0].midi.notes[0] = 67;
        bus.replaceProject(std::move(p));
        open("track.note");
    }
    int note() const { return bus.project().scenes[0].tracks[0].midi.notes[0]; }
};
} // namespace

TEST_CASE("a SHIFT tap on a knob that wanders as a finger does on the unit's panel still resets it", "[app][shift-tap]")
{
    NoteRig r;
    const auto wander = GENERATE(Path {{6, 0}, {10, -10}, {15, -10}}, // sideways and up
                                 Path {{0, -6}, {0, -12}},            // a step and a half up
                                 Path {{2, 4}, {3, 7}},               // down, as far as a tap may on the strip
                                 Path {{12, 0}, {0, 0}},              // sideways and back
                                 Path {{24, -24}});                   // almost a drag
    r.key(Kind::Press, Control::Shift);
    r.tap(r.knob, wander);
    CHECK(r.note() == 60);
    r.key(Kind::Release, Control::Shift);
    REQUIRE(r.bus.undo());
    CHECK(r.note() == 67); // the reset is the only edit: the finger's way there turned nothing
    CHECK_FALSE(r.bus.canUndo());
}

TEST_CASE("a SHIFT tap may rest on the knob as long as SHIFT is held", "[app][shift-tap]")
{
    NoteRig r;
    r.key(Kind::Press, Control::Shift);
    r.down(r.knob);
    r.now += 3000;
    r.up();
    CHECK(r.note() == 60);
}

TEST_CASE("a SHIFT tap on a knob counts though SHIFT is released before the finger", "[app][shift-tap]")
{
    SECTION("it resets once, and the rest of the touch does nothing")
    {
        NoteRig r;
        r.key(Kind::Press, Control::Shift);
        r.down(r.knob);
        r.move(3, -10);
        r.now += 400;
        r.key(Kind::Release, Control::Shift);
        CHECK(r.note() == 60);
        r.move(3, -20);
        r.move(3, -60);
        r.up();
        CHECK(r.note() == 60);
        REQUIRE(r.bus.undo());
        CHECK(r.note() == 67);
        CHECK_FALSE(r.bus.canUndo());
        r.tap(r.knob, {{0, -8}}); // the next touch turns as usual
        CHECK(r.note() == 68);
    }
    SECTION("it resets what the SHIFT page showed under the finger")
    {
        Rig r;
        r.open("track.ampEnvelope");
        const auto attack = r.value("env.attack"), hold = r.value("lfo.envelopeHold");
        r.set("env.attack", attack + 9);
        r.set("lfo.envelopeHold", hold + 9);
        r.key(Kind::Press, Control::Shift);
        r.down(readout(1)); // ATTACK, and with SHIFT the modulation envelope's HOLD
        SECTION("in a tap")
        {
            r.key(Kind::Release, Control::Shift);
            r.up();
            CHECK(r.value("lfo.envelopeHold") == hold);
        }
        SECTION("a finger that has rested there changes neither page")
        {
            r.move(2, -12);
            r.now += 900;
            r.key(Kind::Release, Control::Shift);
            r.move(3, -14);
            r.up();
            CHECK(r.value("lfo.envelopeHold") == hold + 9);
        }
        CHECK(r.value("env.attack") == attack + 9);
    }
    SECTION("later than that it resets nothing, and the finger turns the knob from where it is")
    {
        NoteRig r;
        r.key(Kind::Press, Control::Shift);
        r.down(r.knob);
        r.move(2, -12);
        r.now += 600;
        r.key(Kind::Release, Control::Shift);
        CHECK(r.note() == 67);
        r.move(3, -14);
        CHECK(r.note() == 67);
        r.move(3, -28);
        CHECK(r.note() == 69);
        r.up();
        CHECK(r.note() == 69);
    }
    SECTION("a held step: the finger was on its lock, so the track's value stays")
    {
        const int order = GENERATE(0, 1, 2);
        CAPTURE(order);
        Rig r;
        r.open("track.playback");
        const auto pitch = r.value("playback.pitch") + 5;
        r.set("playback.pitch", pitch);
        r.key(Kind::Press, Control::Step3);
        r.key(Kind::Press, Control::Shift);
        r.down(readout(0));
        if (order == 1)
            r.key(Kind::Release, Control::Shift);
        r.key(Kind::Release, Control::Step3);
        if (order == 0)
            r.key(Kind::Release, Control::Shift);
        r.up();
        if (order == 2)
            r.key(Kind::Release, Control::Shift);
        CHECK(r.value("playback.pitch") == pitch);
    }
    SECTION("a popup, another screen or another track under the finger ends the tap")
    {
        NoteRig r;
        const int before = GENERATE(0, 1, 2);
        CAPTURE(before);
        r.key(Kind::Press, Control::Shift);
        r.down(r.knob);
        if (before == 0)
        {
            gui::ListRequest list;
            list.title = "LIST";
            list.items.push_back({"ONE", {}, {}, 0});
            r.shell.showList(std::move(list));
        }
        else if (before == 1)
            REQUIRE(r.shell.open("mixer"));
        else
            r.shell.selectTrack(2);
        const auto volume = r.value("track.volume");
        r.key(Kind::Release, Control::Shift);
        r.up();
        CHECK(r.note() == 67);
        CHECK(r.value("track.volume") == volume);
        CHECK_FALSE(r.bus.canUndo());
    }
}

TEST_CASE("with LFO chosen in the header, a SHIFT tap that wanders removes a knob's link", "[app][shift-tap]")
{
    using Quick = gui::screens::QuickRoutes;
    Rig r;
    r.open("track.playback");
    const auto* quick = r.shell.viewAs<Quick>("mod.quick");
    REQUIRE(quick != nullptr);
    const auto link = [&] { return quick->route("playback.pitch", false, 0); };
    REQUIRE(quick->route("playback.pitch", false, 5).status == Quick::Linked);
    const auto pitch = r.value("playback.pitch");
    r.key(Kind::Press, Control::Shift);
    r.frame();
    r.tap({772, 92, 8, 8}, {}); // LFO in the context bar
    REQUIRE(r.shell.state().quickSource == 2);
    r.frame();
    SECTION("lifted first")
    {
        r.tap(readout(0), {{4, -9}, {9, -12}});
        CHECK(link().status == Quick::Free);
    }
    SECTION("SHIFT released first")
    {
        r.down(readout(0));
        r.move(9, -12);
        r.key(Kind::Release, Control::Shift);
        r.move(9, -30);
        r.up();
        CHECK(link().status == Quick::Free);
    }
    SECTION("a drag changes the amount instead, from the edge of the tap's reach")
    {
        r.tap(readout(0), {{0, -24}, {0, -34}});
        CHECK(link().status == Quick::Linked);
        CHECK(link().amount == 6);
    }
    CHECK(r.value("playback.pitch") == pitch);
}

TEST_CASE("a SHIFT drag on a knob edits from the edge of a tap's reach, without a jump", "[app][shift-tap]")
{
    NoteRig r;
    r.key(Kind::Press, Control::Shift);
    r.down(r.knob);
    SECTION("up, one step per 8 px past the first 25")
    {
        r.move(0, -24);
        CHECK(r.note() == 67);
        r.move(0, -32);
        CHECK(r.note() == 67);
        r.move(0, -34);
        CHECK(r.note() == 68);
        r.move(0, -42);
        CHECK(r.note() == 69);
        r.move(0, -32); // and back
        CHECK(r.note() == 68);
        r.move(0, 0);
        CHECK(r.note() == 64);
        r.up();
        CHECK(r.note() == 64); // back where it went down, it is still a drag
    }
    SECTION("in one fast move")
    {
        r.move(0, -50);
        CHECK(r.note() == 70);
        r.up();
        CHECK(r.note() == 70);
    }
    SECTION("sideways first: it turns from the height where the finger left the tap")
    {
        r.move(26, -20);
        CHECK(r.note() == 67);
        r.move(26, -29);
        CHECK(r.note() == 68);
        r.move(0, -29);
        r.up();
        CHECK(r.note() == 68);
    }
    SECTION("released SHIFT does not turn a drag back into a tap")
    {
        r.move(0, -34);
        r.key(Kind::Release, Control::Shift);
        CHECK(r.note() == 68);
        r.up();
        CHECK(r.note() == 68);
    }
}

TEST_CASE("a SHIFT drag down the strip lowers a value in the few pixels the panel has there", "[app][shift-tap]")
{
    const bool shift = GENERATE(true, false), fast = GENERATE(false, true);
    const auto [from, lowered] = GENERATE(std::pair {435, 65}, std::pair {447, 66});
    CAPTURE(shift, fast, from);
    NoteRig r;
    if (shift)
        r.key(Kind::Press, Control::Shift);
    r.down(readout(0, from));
    for (int dy = 2; ! fast && from + dy < kPanelFoot; dy += 2)
        r.move(0, dy);
    r.move(0, kPanelFoot - from);
    CHECK(r.note() == lowered);
    SECTION("lifted at the foot") {}
    SECTION("back up, the value follows")
    {
        r.move(0, 0);
        CHECK(r.note() == 67);
        r.move(0, kPanelFoot - from);
    }
    r.up();
    CHECK(r.note() == lowered);
}

TEST_CASE("a knob turned while a finger with SHIFT rests on a readout", "[app][shift-tap]")
{
    const bool wander = GENERATE(false, true), shiftFirst = GENERATE(false, true);
    CAPTURE(wander, shiftFirst);
    NoteRig r;
    r.key(Kind::Press, Control::Shift);
    r.down(r.knob);
    if (wander)
        r.move(4, -9);
    const auto letGo = [&] {
        if (shiftFirst)
            r.key(Kind::Release, Control::Shift);
        r.up();
        if (! shiftFirst)
            r.key(Kind::Release, Control::Shift);
    };
    SECTION("its own: what was dialled in stays")
    {
        r.turn(Control::Knob1, 5);
        CHECK(r.note() == 72);
        if (wander)
            r.move(4, -12);
        letGo();
        CHECK(r.note() == 72);
    }
    SECTION("another: the tap still resets")
    {
        r.turn(Control::Knob6, 1);
        letGo();
        CHECK(r.note() == 60);
    }
}

TEST_CASE("CHANNEL EQ keeps HI GAIN and OUTPUT GAIN on knobs 5 and 6 under SHIFT, to turn finely and to reset",
          "[app][shift-tap]")
{
    Rig r;
    constexpr auto slot = base::FxSlot::Fx1;
    REQUIRE(domain::selectFxType(r.bus, static_cast<int>(slot), 0, 0, model::EffectType::ChannelEq));
    r.shell.state().rackSlot = slot;
    r.open("track.rack");
    const int n = GENERATE(4, 5);
    const std::string_view key = n == 4 ? "fx1.channeleq.high" : "fx1.channeleq.output";
    CAPTURE(key);
    const auto* spec = r.shell.values().spec(key);
    REQUIRE(spec != nullptr);
    const float flat = r.value(key), fine = spec->step(flat, 3, true);
    REQUIRE(fine != spec->step(flat, 3, false));
    r.key(Kind::Press, Control::Shift);
    r.frame();
    r.turn(n == 4 ? Control::Knob5 : Control::Knob6, 3);
    CHECK(r.value(key) == fine);
    r.tap(readout(n), {{3, -8}});
    CHECK(r.value(key) == flat);
}

TEST_CASE("with TOUCH BUTTON RESPONSE at ON RELEASE a button acts with the SHIFT it was touched with",
          "[app][shift-tap]")
{
    Rig r;
    r.set("ui.touchRelease", 1);
    const bool drawn = GENERATE(false, true); // a frame between SHIFT and the lift
    CAPTURE(drawn);
    const auto between = [&](Kind shift) {
        r.key(shift, Control::Shift);
        if (drawn)
            r.frame();
        r.up();
        CHECK(r.shell.state().shift == (shift == Kind::Press));
    };
    SECTION("AT and LFO in the header")
    {
        const int source = GENERATE(1, 2);
        CAPTURE(source);
        r.open("track.playback");
        r.key(Kind::Press, Control::Shift);
        r.frame();
        r.down({source == 1 ? 694.0f : 772.0f, 92, 8, 8});
        between(Kind::Release);
        CHECK(r.shell.state().quickSource == source);
    }
    SECTION("DELETE in the ARRANGER")
    {
        r.open("arranger");
        for (int n = 0; n < 3; ++n)
            REQUIRE(r.shell.command({"arranger.insertCurrent", 0}));
        r.frame();
        const auto rows = [&] { return r.shell.viewAs<gui::screens::ArrangerView>("arranger")->rows.size(); };
        const auto before = rows();
        REQUIRE(r.shell.current().rail[3].label == "DELETE");
        const auto button = gui::layout::railItem(3);
        SECTION("SHIFT released before the finger still asks to clear them all")
        {
            r.key(Kind::Press, Control::Shift);
            r.frame();
            r.down(button);
            between(Kind::Release);
            CHECK(r.shell.popupDepth() == 1);
            CHECK(rows() == before);
        }
        SECTION("SHIFT pressed under the finger deletes the one row")
        {
            r.down(button);
            between(Kind::Press);
            CHECK(r.shell.popupDepth() == 0);
            CHECK(rows() == before - 1);
        }
    }
}

TEST_CASE("a knob turns by touch after 8 px without SHIFT, and with SHIFT while a step is held", "[app][shift-tap]")
{
    SECTION("without SHIFT")
    {
        NoteRig r;
        r.tap(r.knob, {{0, -8}});
        CHECK(r.note() == 68);
    }
    SECTION("a held step's lock")
    {
        Rig r;
        r.open("track.playback");
        r.key(Kind::Press, Control::Step3);
        r.key(Kind::Press, Control::Shift);
        const auto base = r.value("playback.pitch");
        const auto lock = [&] {
            float v = -1000;
            r.shell.values().lockOf("playback.pitch", r.shell.state().trackScope(), 3, v);
            return v;
        };
        r.down(readout(0));
        r.move(0, -8);
        const float first = lock();
        CHECK(first > base);
        r.key(Kind::Release, Control::Step3); // the finger goes on turning, now the track's own value
        r.move(0, -16);
        CHECK(r.value("playback.pitch") > base);
        r.up();
        CHECK(lock() == first);
        CHECK(r.value("playback.pitch") > base);
    }
}

TEST_CASE("a SHIFT tap on a held step's lock takes that lock off", "[app][shift-tap][lock]")
{
    Rig r;
    r.open("track.playback");
    constexpr std::string_view pitch = "playback.pitch", volume = "track.volume";
    const auto scope = r.shell.state().trackScope();
    auto& values = r.shell.values();
    const auto& pattern = r.bus.project().scenes[0].patterns[0];
    const auto lock = [&](std::string_view k, int step) {
        float v = 0;
        return values.lockOf(k, scope, step, v) ? v : -1000.0f;
    };
    for (const auto step : {Control::Step3, Control::Step5}) // triggers
    {
        r.key(Kind::Press, step);
        r.key(Kind::Release, step);
    }
    values.setLock(pitch, scope, 3, 4);
    values.setLock(pitch, scope, 5, 7);
    values.setLock(pitch, scope, 9, 2);
    values.setLock(volume, scope, 3, 50);
    const auto track = r.value(pitch);
    const auto triggers = pattern.cells;
    const auto undone = r.bus.generation();

    SECTION("on every held step at once, and nothing else")
    {
        r.key(Kind::Press, Control::Step3);
        r.key(Kind::Press, Control::Step5);
        r.key(Kind::Press, Control::Shift);
        r.tap(readout(0), {{6, 0}, {15, -10}});
        CHECK(lock(pitch, 3) == -1000);
        CHECK(lock(pitch, 5) == -1000);
        CHECK(lock(pitch, 9) == 2);
        CHECK(lock(volume, 3) == 50);
        CHECK(r.value(pitch) == track);
        SECTION("the step keys leave their triggers")
        {
            r.key(Kind::Release, Control::Step3);
            r.key(Kind::Release, Control::Step5);
            r.key(Kind::Release, Control::Shift);
            CHECK(pattern.cells == triggers);
        }
        SECTION("one undo brings both back")
        {
            REQUIRE(r.bus.undo());
            CHECK(lock(pitch, 3) == 4);
            CHECK(lock(pitch, 5) == 7);
        }
        SECTION("the same hold can lock it again")
        {
            r.key(Kind::Release, Control::Shift);
            r.turn(Control::Knob1, 1);
            CHECK(lock(pitch, 3) == lock(pitch, 5));
            CHECK(lock(pitch, 3) > track);
        }
    }
    SECTION("though SHIFT or the step is let go of just before the finger")
    {
        const auto first = GENERATE(Control::Shift, Control::Step3);
        r.key(Kind::Press, Control::Step3);
        r.key(Kind::Press, Control::Shift);
        r.down(readout(0));
        r.key(Kind::Release, first);
        CHECK(lock(pitch, 3) == -1000);
        r.move(3, -40); // the rest of the touch does nothing
        r.up();
        r.key(Kind::Release, first == Control::Shift ? Control::Step3 : Control::Shift);
        CHECK(lock(pitch, 3) == -1000);
        CHECK(r.value(pitch) == track);
        CHECK(pattern.cells == triggers);
    }
    SECTION("a drag turns the lock finely, as before")
    {
        r.key(Kind::Press, Control::Step3);
        r.key(Kind::Press, Control::Shift);
        r.tap(readout(0), {{0, -24}, {0, -40}});
        CHECK(lock(pitch, 3) > 4);
        CHECK(lock(pitch, 3) < 5);
        CHECK(r.value(pitch) == track);
    }
    SECTION("a long rest that ends with SHIFT first changes nothing, the lock's end mode included")
    {
        r.open("home"); // VOLUME, whose lock a plain tap turns from STEP to LATCH
        r.key(Kind::Press, Control::Step3);
        r.key(Kind::Press, Control::Shift);
        r.down(readout(0));
        r.now += 900;
        r.key(Kind::Release, Control::Shift);
        r.up();
        CHECK(lock(volume, 3) == 50);
        CHECK(values.lockEndOf(volume, scope, 3) == gui::ParamSource::kLockStep);
        CHECK(r.bus.generation() == undone);
    }
    SECTION("on a knob with no lock, or one that SHIFT gives another control, it takes nothing off")
    {
        const bool swapped = GENERATE(false, true); // ATTACK is locked, and SHIFT brings the MOD ENVELOPE's HOLD
        if (swapped)
        {
            r.open("track.ampEnvelope");
            values.setLock("env.attack", scope, 3, 20);
        }
        const auto before = r.bus.generation();
        r.key(Kind::Press, Control::Step3);
        r.key(Kind::Press, Control::Shift);
        r.tap(readout(1), {});
        r.key(Kind::Release, Control::Step3); // and the step key's release leaves the trigger alone
        r.key(Kind::Release, Control::Shift);
        CHECK(r.bus.generation() == before);
        CHECK(pattern.cells == triggers);
        CHECK(lock("env.attack", 3) == (swapped ? 20 : -1000));
    }
    SECTION("on SHIFT's own page a lock without end modes comes off")
    {
        r.open("track.sequence");
        constexpr std::string_view condition = "seq.condition", offset = "seq.offset"; // OFFSET is on both pages
        const int column = GENERATE(0, 1);
        const auto key = column == 0 ? offset : condition;
        values.setLock(key, scope, 3, 1);
        REQUIRE(lock(key, 3) == 1);
        r.key(Kind::Press, Control::Step3);
        r.key(Kind::Press, Control::Shift);
        r.tap(readout(column), {});
        CHECK(lock(key, 3) == -1000);
        r.key(Kind::Release, Control::Step3);
        CHECK(pattern.cells == triggers);
    }
    SECTION("where a knob is only there with SHIFT, it sets the end of its lock")
    {
        REQUIRE(domain::selectFxType(r.bus, 0, 0, 0, model::EffectType::DynamicEq));
        r.open("track.fx1");
        constexpr std::string_view mix = "fx1.dynamiceq.mix";
        values.setLock(mix, scope, 3, 0.5f);
        REQUIRE(values.lockEndOf(mix, scope, 3) == gui::ParamSource::kLockStep);
        r.key(Kind::Press, Control::Step3);
        r.key(Kind::Press, Control::Shift);
        r.frame();
        int column = -1;
        for (int n = 0; n < base::kKnobs; ++n)
            if (const auto* spec = r.shell.strip().model().columns[static_cast<std::size_t>(n)].spec;
                spec != nullptr && spec->label == "MIX")
                column = n;
        REQUIRE(column >= 0);
        r.tap(readout(column), {});
        CHECK(lock(mix, 3) == 0.5f);
        CHECK(values.lockEndOf(mix, scope, 3) == gui::ParamSource::kLockLatch);
        r.key(Kind::Release, Control::Step3);
        CHECK(pattern.cells == triggers);
    }
    SECTION("another track under the finger keeps its own locks, a new hold there included")
    {
        const bool newHold = GENERATE(false, true);
        r.key(Kind::Press, Control::Step3);
        r.key(Kind::Press, Control::Shift);
        r.down(readout(0));
        r.now += 900; // longer than a tap: letting go of the step does not end the touch
        if (newHold)
            r.key(Kind::Release, Control::Step3);
        r.shell.selectTrack(2);
        values.setLock(pitch, r.shell.state().trackScope(), 3, 6);
        if (newHold)
            r.key(Kind::Press, Control::Step3);
        r.up();
        CHECK(lock(pitch, 3) == 4);
        float other = 0;
        REQUIRE(values.lockOf(pitch, r.shell.state().trackScope(), 3, other));
        CHECK(other == 6);
    }
}

TEST_CASE("a step's own notes are no lock to take off", "[app][shift-tap][lock]")
{
    NoteRig r;
    auto& values = r.shell.values();
    const auto scope = r.shell.state().trackScope();
    values.setLock("midi.length", scope, 3, 2);
    values.setLock("track.volume", scope, 3, 50);
    const auto step = base::stepBit(2);
    CHECK(values.clearLocks("midi.length", scope, step) == 0);
    CHECK(values.clearLocks("track.volume", scope, step, false) == 1); // counted only
    float v = 0;
    CHECK(values.lockOf("midi.length", scope, 3, v));
    CHECK(values.lockOf("track.volume", scope, 3, v));
    CHECK(values.clearLocks("track.volume", scope, step) == 1);
    CHECK_FALSE(values.lockOf("track.volume", scope, 3, v));
}

TEST_CASE("MIXER's number chips take a tap that wanders off them: MUTE, and SOLO with SHIFT", "[app][shift-tap]")
{
    Rig r;
    const bool release = GENERATE(false, true); // TOUCH BUTTON RESPONSE
    CAPTURE(release);
    r.shell.values().set("ui.touchRelease", 0, release ? 1.0f : 0.0f);
    r.open("mixer");
    const auto chip = gui::ChannelStrip::mixerLayout(5, true, true).mute; // 35 x 33 px
    const auto on = [&](std::string_view key, int track) { return r.value(key, track) >= 0.5f; };
    const bool shift = GENERATE(true, false);
    CAPTURE(shift);
    const std::string_view key = shift ? "track.solo" : "track.mute", other = shift ? "track.mute" : "track.solo";
    if (shift)
        r.key(Kind::Press, Control::Shift);
    SECTION("20 px sideways, over the next track's chip")
    {
        r.tap(chip, {{8, 0}, {20, 3}});
        CHECK(on(key, 5));
        CHECK_FALSE(on(other, 5));
        CHECK_FALSE(on(key, 6));
        r.tap(chip, {{-4, 22}}); // below it
        CHECK_FALSE(on(key, 5));
    }
    SECTION("a longer slide: ON TOUCH has acted already, ON RELEASE it cancels, also when the finger comes back")
    {
        r.tap(chip, {{26, 0}});
        CHECK(on(key, 5) == ! release);
        r.tap(chip, {{0, -30}, {0, 0}});
        CHECK_FALSE(on(key, 5)); // ON TOUCH: the second touch put it back
        CHECK_FALSE(on(other, 5));
        CHECK_FALSE(on(key, 6));
    }
    CHECK(r.shell.state().selectedTrack == 1);
}
