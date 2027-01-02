// app/MidiHost: the platform's MIDI ports in the PortManager's slots (fixed slots, remembered slots, hot-plug) and the
// UTILITY settings — the project's MIDI switches and channel maps, SYNC SOURCE / PORT, CLOCK LOSS, MIDI OUT MODE —
// reaching the engine's MIDI stage and the port routing (plan §9.2, §9.3, Appendix A.1 / A.2).
#include "app/EngineHost.h"
#include "app/MidiHost.h"
#include "app/GuiHost.h"
#include "app/ControllerHost.h"
#include "app/SampleHost.h"
#include "platform/shared/audio/WavWriter.h"
#include "platform/shared/display/MemorySurface.h"
#include "app/SettingsValues.h"
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "domain/SystemSettings.h"
#include "domain/FxEdits.h"
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/render/DrawList.h"
#include "gui/screens/effects/FxView.h"
#include "gui/widgets/ChannelStrip.h"
#include "edit/CommandBus.h"
#include "engine/midi_rt/MidiStage.h"
#include "model/Project.h"
#include "params/MidiFx.h"
#include "platform/shared/midi/LoopbackMidi.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <functional>

namespace
{
using engine::midi_rt::Enable;
using engine::midi_rt::SyncSource;

// A MIDI system whose port list the test changes (hot-plug); the ports are loopbacks.
class FakeMidi final : public hal::MidiSystem
{
public:
    void add(std::string id, std::string name, int fixedSlot = -1, bool hardwareThru = false)
    {
        hal::MidiPortInfo p;
        p.id = std::move(id);
        p.name = std::move(name);
        p.input = p.output = true;
        p.fixedSlot = fixedSlot;
        p.hardwareThru = hardwareThru;
        infos.push_back(p);
        ++changes;
    }
    void remove(const std::string& id)
    {
        std::erase_if(infos, [&](const hal::MidiPortInfo& p) { return p.id == id; });
        ++changes;
    }
    std::vector<hal::MidiPortInfo> list() override { return infos; }
    base::Result<std::unique_ptr<hal::MidiPort>> open(const std::string& id) override
    {
        if (busy && busy())
            return base::Result<std::unique_ptr<hal::MidiPort>>::failure("MIDI port busy", id);
        for (const auto& p : infos)
            if (p.id == id)
                return std::unique_ptr<hal::MidiPort>(std::make_unique<platform::shared::LoopbackMidiPort>(p));
        return base::Result<std::unique_ptr<hal::MidiPort>>::failure("MIDI port not found", id);
    }
    std::uint64_t changeCount() noexcept override { return changes; }

    std::vector<hal::MidiPortInfo> infos;
    std::function<bool()> busy;
    std::uint64_t changes = 0;
};

struct Rig
{
    FakeMidi system;
    app::EngineHost engine {2, 0, 44100.0};
    base::threads::ThreadMap map;
    app::SettingsValues settings;
    edit::CommandBus bus;
    std::unique_ptr<app::MidiHost> host;
    double now = 0;

    Rig() { settings.attachProject(&bus); }
    void start() { host = std::make_unique<app::MidiHost>(system, engine, map, settings, &bus); }
    // A UI frame, then two engine blocks (the bridge drains at the block start).
    void step()
    {
        host->frame(now += 16);
        engine.engine().processBlock();
        engine.engine().processBlock();
    }
    engine::midi_rt::MidiStage& midi() { return engine.engine().midi(); }
};
} // namespace

TEST_CASE("MidiHost: ports take their fixed, remembered or lowest free slot; hot-plug")
{
    Rig r;
    r.system.add("seq:a", "Keys");
    r.system.add("seq:b", "Drum Pads");
    r.settings.setList("midi.slots", {"-", "-", "seq:b"}); // Drum Pads was port 3 last time
    r.start();
    r.step();
    const auto& s = r.host->slots();
    REQUIRE(s[0]);
    CHECK(s[0]->name == "Keys");
    CHECK_FALSE(s[1]);
    REQUIRE(s[2]);
    CHECK(s[2]->name == "Drum Pads");
    CHECK(s[2]->attached);
    CHECK(r.host->ports().attached(2));
    CHECK(r.host->portNames() == std::vector<std::string> {"Keys", "", "Drum Pads"});

    // Unplug: the slot is free, its id remembered; a new port does not take it; the old one comes back to it.
    r.system.remove("seq:b");
    r.step();
    CHECK_FALSE(r.host->slots()[2]);
    CHECK_FALSE(r.host->ports().attached(2));
    r.system.add("seq:c", "Synth");
    r.step();
    REQUIRE(r.host->slots()[1]);
    CHECK(r.host->slots()[1]->name == "Synth");
    r.system.add("seq:b", "Drum Pads");
    r.step();
    REQUIRE(r.host->slots()[2]);
    CHECK(r.host->slots()[2]->id == "seq:b");
    CHECK(r.settings.list("midi.slots") == std::vector<std::string> {"seq:a", "seq:c", "seq:b"});
}

TEST_CASE("MidiHost: the unit's fixed DIN / USB-B slots")
{
    Rig r;
    r.system.add("usb-host:x", "Controller");
    r.system.add("usb-b", "USB-B", 1);
    r.system.add("din", "DIN", 0, true);
    r.start();
    r.step();
    CHECK(r.host->slots()[0]->id == "din");
    CHECK(r.host->slots()[1]->id == "usb-b");
    CHECK(r.host->slots()[2]->id == "usb-host:x");
    // THRU (MIDI IN) on a DIN socket with hardware thru.
    r.settings.set("midi.portMode", 0, 3);
    const auto c = r.host->wanted();
    CHECK(c.routing.hardwareThru);
    CHECK((c.routing.thru & 1u) != 0);
    CHECK((c.routing.unitOut & 1u) == 0);
    CHECK((c.routing.unitOut & 6u) == 6u); // USB-B and the further port carry the unit
}

TEST_CASE("MidiHost: clock and notes recover on a listed port after a busy open or an IN change", "[midi-reopen]")
{
    const int slot = GENERATE(0, 1);
    const bool busyAtBoot = GENERATE(false, true);
    CAPTURE(slot, busyAtBoot);
    Rig r;
    r.system.add("instrument", "Instrument", slot);
    r.settings.set("midi.syncSource", 0, 1);
    r.settings.set("midi.syncPort", 0, static_cast<float>(slot + 1));
    r.settings.set("midi.out.clock", 0, 0); // keep the loopback from returning our own clock
    r.settings.set("midi.out.startStop", 0, 0);
    r.settings.set("midi.portIn", slot, busyAtBoot ? 1 : 0);
    r.start();
    auto& ports = r.host->ports();
    bool busy = busyAtBoot;
    r.system.busy = [&] { return busy || ports.attached(slot); }; // exclusive input
    r.step();
    REQUIRE(ports.attached(slot) == ! busyAtBoot);
    if (busyAtBoot)
    {
        busy = false;
        r.step();
        CHECK_FALSE(ports.attached(slot)); // no retry loop on each UI frame
        r.now += app::MidiHost::kRescanMs;
    }
    else
        r.settings.set("midi.portIn", slot, 1);
    r.step();
    REQUIRE(ports.attached(slot));
    REQUIRE(r.host->slots()[static_cast<std::size_t>(slot)]->attached);
    REQUIRE(r.midi().following());
    REQUIRE(r.midi().syncPort() == slot);
    const std::uint8_t bytes[] = {0xFA, 0x90, 60, 0xF8, 100};
    REQUIRE(ports.port(slot)->write(bytes) == 5);
    const auto until = base::os::monotonicNs() + 2'000'000'000;
    while (r.midi().stats().notesIn == 0 && base::os::monotonicNs() < until)
    {
        base::os::sleepForNs(1'000'000);
        const auto frame = static_cast<std::int64_t>(r.engine.engine().blocks()) * engine::kBlockFrames;
        r.midi().beginPeriod(frame, base::os::monotonicNs(), engine::kBlockFrames, 0);
        r.step();
    }
    REQUIRE(ports.stats(slot).messagesIn == 3);
    CHECK(r.midi().stats().ticksIn == 1);
    CHECK(r.midi().stats().notesIn == 1);
    CHECK(r.engine.engine().transport().playing());
}

TEST_CASE("MidiHost: the project's MIDI settings reach the engine, undo included")
{
    Rig r;
    r.start();
    r.step();
    CHECK(r.midi().enabled(false, Enable::Clock));
    CHECK(r.midi().inChannel(4) == 5);
    namespace sys = domain::system;
    sys::setMidiValue(r.bus, {false, sys::MidiField::Clock, 0}, 0);
    sys::setMidiValue(r.bus, {true, sys::MidiField::NoteCc, 0}, 0);
    sys::setMidiValue(r.bus, {false, sys::MidiField::Channel, 4}, 0);
    sys::setMidiValue(r.bus, {true, sys::MidiField::Channel, 9}, 2);
    const auto before = r.host->posts();
    r.step();
    CHECK(r.host->posts() - before == 4); // only what changed
    CHECK_FALSE(r.midi().enabled(false, Enable::Clock));
    CHECK_FALSE(r.midi().enabled(true, Enable::NoteCc));
    CHECK(r.midi().inChannel(4) == 0);
    CHECK(r.midi().outChannel(9) == 2);
    r.bus.undo();
    r.step();
    CHECK(r.midi().outChannel(9) == 10);
    // Through the settings layer's keys too (the UTILITY screens' path).
    r.settings.set("midi.in.startStop", 0, 0);
    r.step();
    CHECK_FALSE(r.bus.project().midi.input.startStop);
    CHECK_FALSE(r.midi().enabled(false, Enable::StartStop));
    r.step();
    const auto idle = r.host->posts();
    r.step();
    CHECK(r.host->posts() == idle); // nothing changed, nothing sent
}

TEST_CASE("MidiHost: SYNC SOURCE and port, clock loss, PRO DJ LINK")
{
    Rig r;
    r.system.add("seq:a", "A");
    r.system.add("seq:b", "B");
    r.system.add("seq:c", "C");
    r.start();
    r.step();
    CHECK(r.midi().syncPort() == 0);
    CHECK_FALSE(r.midi().following());

    r.settings.set("midi.syncSource", 0, 1); // MIDI CLOCK on USB
    r.settings.set("midi.syncPort", 0, 2);
    r.settings.set("midi.clockLoss", 0, 1);
    r.step();
    CHECK(r.midi().following());
    CHECK(r.midi().syncPort() == 1);
    r.settings.set("midi.syncPort", 0, 3); // a further port
    r.step();
    CHECK(r.midi().syncPort() == 2);
    // IN CLOCK off: not following.
    r.settings.set("midi.in.clock", 0, 0);
    r.step();
    CHECK_FALSE(r.midi().following());

    r.settings.set("midi.syncSource", 0, 2); // PRO DJ LINK
    r.settings.set("pdjl.syncMode", 0, 1);
    r.step();
    CHECK(r.midi().followingGrid());
    CHECK(r.host->wanted().pdjl);
    r.settings.set("midi.syncSource", 0, 0);
    r.step();
    CHECK_FALSE(r.midi().followingGrid());
    CHECK_FALSE(r.host->proDjLink().running());
}

TEST_CASE("MidiHost: DJS-1000 SYNC follows MIDI clock for the session", "[djs1000]")
{
    Rig r;
    r.system.add("din", "DIN", 0, true);
    r.settings.set("midi.in.clock", 0, 0);
    r.start();
    r.step();
    CHECK_FALSE(r.midi().following());

    r.settings.setSession("midi.syncSource", 1);
    r.step();
    CHECK(r.midi().following());
    CHECK(r.midi().syncSource() == SyncSource::DinMidi);
    CHECK_FALSE(r.bus.project().midi.input.clock);

    r.settings.set("midi.syncSource", 0, 1); // choosing MIDI CLOCK in UTILITY clears the button's override
    r.step();
    CHECK_FALSE(r.settings.inSession("midi.syncSource"));
    CHECK_FALSE(r.midi().following());
    CHECK(r.settings.get("midi.syncSource", 0) == 1.0f);
}

TEST_CASE("MidiHost: Ableton Link publishes its session grid and clears it on exit", "[ableton-link]")
{
    Rig r;
    r.start();
    r.settings.set("midi.syncSource", 0, 4);
    r.step();
    using engine::midi_rt::SyncSource;
    CHECK(r.midi().syncSource() == SyncSource::Link);
    CHECK(r.midi().followingGrid());
    CHECK(r.host->describe().find("ABLETON LINK: ") != std::string::npos);
    CHECK(r.midi().hub().linkGrid().valid);
    CHECK(r.midi().hub().linkGrid().bpm == r.bus.project().settings.tempo);
    CHECK_FALSE(r.midi().syncLost());

    r.settings.set("midi.syncSource", 0, 0);
    r.step();
    CHECK(r.midi().syncSource() == SyncSource::Internal);
    CHECK_FALSE(r.midi().hub().linkGrid().valid);
    CHECK(r.host->describe().find("ABLETON LINK: ") == std::string::npos);
}

TEST_CASE("MidiHost: MIDI OUT MODE of the further ports and the IN switch")
{
    Rig r;
    r.system.add("seq:a", "A");
    r.system.add("seq:b", "B");
    r.system.add("seq:c", "C");
    r.system.add("seq:d", "D");
    r.start();
    r.step();
    auto c = r.host->wanted();
    CHECK(c.routing.unitOut == 0xFu);
    r.settings.set("midi.portMode", 2, 2); // port 3: OUT + MERGE B (the USB input)
    r.settings.set("midi.portMode", 3, 3); // port 4: THRU A (the DIN input)
    r.settings.set("midi.portMode", 0, 1); // DIN: OUT + MIDI IN
    c = r.host->wanted();
    CHECK(c.routing.from[2] == 2u);
    CHECK(c.routing.from[3] == 1u);
    CHECK(c.routing.from[0] == 1u);
    CHECK((c.routing.thru & 8u) != 0);
    CHECK(c.routing.unitOut == 0x7u);
    r.step();
    // IN off on port 2: the port is attached again without its input.
    r.settings.set("midi.portIn", 1, 0);
    r.step();
    CHECK(r.host->ports().attached(1));
    CHECK_FALSE(r.host->wanted().portIn[1]);
}

TEST_CASE("MidiHost: MIDI IN TO MIDI TRACKS, a machine setting, reaches the engine and stays out of the project")
{
    Rig r;
    r.start();
    r.step();
    CHECK(r.host->wanted().inToMidiTracks); // on by default
    CHECK(r.midi().inToNoteTracks());
    r.settings.set("midi.inToMidiTracks", 0, 0);
    CHECK_FALSE(r.host->wanted().inToMidiTracks);
    r.step();
    CHECK_FALSE(r.midi().inToNoteTracks());
    CHECK_FALSE(r.bus.canUndo()); // not a project edit
    r.settings.set("midi.inToMidiTracks", 0, 1);
    r.step();
    CHECK(r.midi().inToNoteTracks());
}

TEST_CASE("the status row's IN and OUT light when a message passes, not for clock", "[midi-lights]")
{
    Rig r;
    r.system.add("keys", "Keys", 0);
    r.system.add("synth", "Synth", 1);
    r.system.infos[0].output = false; // the loopbacks must not hand OUT's messages to IN
    r.system.infos[1].input = false;
    auto project = model::newProject();
    project->scenes[0].tracks[0].type = model::TrackType::Midi;
    r.bus.replaceProject(std::move(project));
    r.engine.sync().installProject(r.bus.project());
    r.start();
    r.step();
    app::AppContext ctx;
    ctx.settings = &r.settings;
    ctx.midi = r.host.get();
    app::GuiHost gui(r.bus, &r.engine, APP_SOURCE_DIR "/resources/atlas", {}, ctx);
    auto& shell = gui.shell();
    platform::shared::MemorySurface screen({800, 480});
    const auto draw = [&] { // true = the screen was drawn
        r.step();
        return gui.frame(screen, r.now);
    };
    const auto inkOf = [&](std::string_view label) { // as the top row draws it now
        gui::DrawList dl;
        shell.frame(dl, r.now);
        std::uint32_t ink = 0;
        for (const auto& cmd : dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text && cmd.rect.y < gui::layout::statusH && dl.textOf(cmd) == label)
                ink = cmd.argb;
        REQUIRE(ink != 0);
        return ink;
    };
    const auto waitFor = [&](auto done) {
        const auto until = base::os::monotonicNs() + 2'000'000'000;
        while (! done() && base::os::monotonicNs() < until)
            base::os::sleepForNs(200'000);
        REQUIRE(done());
    };
    auto& ports = r.host->ports();
    std::uint64_t received = 0;
    const auto receive = [&](std::initializer_list<std::uint8_t> bytes, std::uint64_t messages, std::uint32_t lights) {
        REQUIRE(ports.port(0)->write(std::vector<std::uint8_t>(bytes)) == static_cast<int>(bytes.size()));
        received += messages;
        waitFor([&] { return ports.stats(0).messagesIn == received && ports.traffic().in == lights; });
    };
    REQUIRE(ports.attached(0));
    REQUIRE(ports.attached(1));
    for (int i = 0; i < 200; ++i) // the screen comes to rest
        draw();
    REQUIRE_FALSE(draw());
    const auto dark = inkOf("IN");
    REQUIRE(inkOf("OUT") == dark);
    const auto lit = [&](std::string_view label) { return inkOf(label) != dark; };

    SECTION("IN, for 100 ms, with a frame drawn to light it and one to put it out")
    {
        const auto status = GENERATE(as<std::uint8_t> {}, 0x9F, 0xBF); // a note and a CC on a channel no track takes
        receive({status, 100, 1}, 1, 1);
        CHECK(draw());
        CHECK(lit("IN"));
        CHECK_FALSE(lit("OUT"));
        int drawn = 0;
        for (int i = 0; i < 5; ++i) // 80 ms
            drawn += draw() ? 1 : 0;
        CHECK(drawn == 0);
        CHECK(lit("IN"));
        for (int i = 0; i < 5; ++i)
            drawn += draw() ? 1 : 0;
        CHECK(drawn == 1);
        CHECK_FALSE(lit("IN"));
    }
    SECTION("a clock received leaves IN dark and the screen at rest")
    {
        for (int i = 0; i < 10; ++i)
        {
            receive({0xF8, 0xFE}, 2, 0);
            CHECK_FALSE(draw());
            CHECK_FALSE(lit("IN"));
        }
    }
    SECTION("OUT, for a note sent and not for the clock that runs on")
    {
        gui.control({hal::ControlEvent::Kind::Press, hal::Control::Play}, r.now);
        const auto written = [&] { return ports.stats(1).written; };
        for (int i = 0; i < 40; ++i) // Start has passed
        {
            draw();
            base::os::sleepForNs(1'000'000);
        }
        const auto before = written();
        for (int i = 0; i < 400 && written() < before + 12; ++i)
        {
            draw();
            CHECK_FALSE(lit("OUT"));
            base::os::sleepForNs(1'000'000);
        }
        REQUIRE(written() >= before + 12); // the clock ran
        const auto sent = ports.traffic().out;
        gui.control({.kind = hal::ControlEvent::Kind::Press, .control = hal::Control::Pad1, .value = 100}, r.now);
        r.step();
        waitFor([&] { return ports.traffic().out != sent; });
        CHECK(draw());
        CHECK(lit("OUT"));
        CHECK_FALSE(lit("IN"));
    }
}

TEST_CASE("Touch-n-Turn: panel, touchscreen and real MIDI readers", "[midi-map]")
{
    using Kind = hal::ControlEvent::Kind;
    using Mark = gui::MidiMap::Mark;
    const auto dir = std::filesystem::path(APP_ARTIFACT_DIR) / "midi-map";
    app::SampleHost samples(base::threads::ThreadMap {}, dir, [] { return std::filesystem::path {}; });
    Rig r;
    r.system.add("din", "DIN", 0);
    r.system.add("usb-b", "USB MIDI", 1);
    r.start();
    r.host->frame(0);
    app::ControllerHost controllers(r.host.get(), r.settings);
    app::AppContext ctx;
    ctx.settings = &r.settings;
    ctx.midi = r.host.get();
    ctx.controllers = &controllers;
    ctx.samples = &samples;
    app::GuiHost gui(r.bus, nullptr, APP_SOURCE_DIR "/resources/atlas", {}, ctx);
    auto& shell = gui.shell();
    auto& map = *shell.midiMap;
    platform::shared::MemorySurface screen({800, 480});
    const auto draw = [&] { gui.frame(screen, r.now += 16); };
    const auto shift = [&](int times = 3) {
        for (int i = 0; i < times; ++i)
        {
            gui.control({Kind::Press, hal::Control::Shift}, r.now += 55);
            gui.control({Kind::Release, hal::Control::Shift}, r.now += 55);
        }
    };
    const auto touch = [&](int x, int y) {
        gui.touch({hal::TouchEvent::Kind::Down, x, y}, ++r.now);
        gui.touch({hal::TouchEvent::Kind::Move, x, y - 48}, ++r.now);
        gui.touch({hal::TouchEvent::Kind::Up, x, y - 48}, ++r.now);
    };
    // A trailing clock makes a deterministic fence through the input reader. Collect what reached the engine.
    const auto send = [&](int port, std::initializer_list<std::uint8_t> bytes) {
        std::vector<std::uint8_t> data(bytes);
        data.push_back(0xf8);
        REQUIRE(r.host->ports().port(port)->write(data) == static_cast<int>(data.size()));
        const auto until = base::os::monotonicNs() + 2'000'000'000;
        std::vector<std::uint8_t> passed;
        while (base::os::monotonicNs() < until)
        {
            engine::midi_rt::MidiInEvent event;
            if (! r.midi().hub().popIn(port, event))
            {
                base::os::sleepForNs(100'000);
                continue;
            }
            if (event.bytes[0] == 0xf8)
                return passed;
            passed.push_back(event.bytes[0]);
        }
        FAIL("MIDI clock did not reach the engine");
        return passed;
    };
    const auto& values = shell.values();
    REQUIRE(shell.open("home"));
    draw();
    REQUIRE(shell.state().skin == gui::theme::Skin::Classic);
    REQUIRE(values.get("track.volume", 0) == 100);
    SECTION("holds, chords, interrupted taps and MIDI-generated Shift do not enter learn")
    {
        shift(2);
        r.now += 600;
        shift(1);
        CHECK_FALSE(map.active());
        gui.control({Kind::Press, hal::Control::Shift}, ++r.now);
        gui.control({Kind::Release, hal::Control::Shift}, r.now += 550);
        shift(2);
        CHECK_FALSE(map.active());
        gui.control({Kind::Press, hal::Control::Shift}, ++r.now);
        touch(80, 440);
        gui.control({Kind::Release, hal::Control::Shift}, ++r.now);
        shift(2);
        CHECK_FALSE(map.active());
        for (int i = 0; i < 3; ++i)
        {
            gui.control({Kind::Press, hal::Control::Shift, 0, hal::kSourceMidi}, ++r.now);
            gui.control({Kind::Release, hal::Control::Shift, 0, hal::kSourceMidi}, ++r.now);
        }
        CHECK_FALSE(map.active());
    }
    const auto loadMap = [&](std::vector<model::MidiLearn> links) {
        auto project = model::newProject();
        project->midiLearn = std::move(links);
        r.bus.replaceProject(std::move(project));
        draw();
    };
    SECTION("two quick assignments and a mode change before the next frame")
    {
        shift();
        touch(75, 450);
        CHECK(send(0, {0xb0, 17, 24}).empty());
        touch(204, 448);
        CHECK(send(0, {0xb0, 19, 30}).empty());
        touch(530, 12); // switch to REL 1 for the *next* link
        shift();
        const auto& links = r.bus.project().midiLearn;
        CHECK(links.size() == 2);
        if (links.size() == 2)
        {
            CHECK(links[0].controller == 17);
            CHECK(links[0].param == "track.volume");
            CHECK(links[1].controller == 19);
            CHECK(links[1].mode == 0);
        }
    }
    SECTION("relative bursts respect the stops when direction changes in one frame")
    {
        loadMap({{1, 11, "track.volume", 0, "din", 1}, {1, 12, "track.pan", 0, "din", 2}});
        shell.values().set("track.volume", 0, 127);
        shell.values().set("track.pan", 0, -64);
        CHECK(send(0, {0xb0, 11, 1, 12, 63, 11, 127, 12, 65}).empty());
        draw();
        CHECK(values.get("track.volume", 0) == 126);
        CHECK(values.get("track.pan", 0) == -63);
        CHECK(send(0, {0xb0, 11, 63, 11, 63, 11, 64, 11, 64, 11, 2}).empty());
        draw();
        CHECK(values.get("track.volume", 0) == 2);
    }
    SECTION("relative controls start at the displayed MIDI mixer defaults")
    {
        loadMap({{1, 11, "midi.mix.volume", 0, "din", 1}, {1, 12, "midi.mix.pan", 0, "din", 1},
                 {1, 13, "midi.mix.send", 0, "din", 1}});
        shell.values().set("track.type", 0, static_cast<float>(model::TrackType::Midi));
        REQUIRE(values.get("midi.mix.volume", 0) == -1);
        CHECK(send(0, {0xb0, 11, 1, 12, 127, 13, 1}).empty());
        draw();
        CHECK(values.get("midi.mix.volume", 0) == 101);
        CHECK(values.get("midi.mix.pan", 0) == 63);
        CHECK(values.get("midi.mix.send", 0) == 1);
    }
    SECTION("port-specific mappings win over legacy links and invalid rows cannot eat MIDI")
    {
        loadMap({{1, 7, "track.volume", -1}, {1, 7, "track.pan", 1, "usb-b"},
                 {1, 8, "track.type", 0, "din"}, {1, 9, "unknown.key", 0, "din"},
                 {1, 10, "track.volume", 0, "din", 7}, {1, 10, "track.volume", 2, "din"}});
        CHECK(send(0, {0xb0, 7, 72, 8, 33, 9, 42, 10, 21}).size() == 2);
        CHECK(send(1, {0xb0, 7, 127}).empty());
        draw();
        CHECK(values.get("track.volume", 0) == 72);
        CHECK(values.get("track.pan", 1) == 64);
        CHECK(values.get("track.volume", 2) == 21);
        shift();
        CHECK(map.mark("track.volume", 0).cc == 7);
        CHECK(map.mark("track.volume", 1).state == Mark::Free);
        CHECK(map.mark("track.volume", 2).cc == 10);
        shell.selectTrack(3);
        draw();
        CHECK(map.mark("track.volume", 2).cc == 10);
        touch(75, 450);
        CHECK(map.mark("track.volume", 2).cc == 7); // the selected-track mapping still applies
    }
    SECTION("a 128-link project handles the last channel and a full burst in one edit")
    {
        std::vector<model::MidiLearn> links;
        for (int t = 0; t < base::kTracks; ++t)
        {
            int cc = 112;
            for (const char* key : {"track.pan", "send.amount", "env.velocity", "playback.pitch",
                                    "lfo.depth", "lfo.phase", "lfo.speed", "track.volume"})
                links.push_back({t + 1, cc++, key, t, "usb-b"});
        }
        loadMap(std::move(links));
        std::vector<std::uint8_t> bytes {0xbf};
        for (int n = 0; n < 480; ++n)
        {
            bytes.push_back(119);
            bytes.push_back(static_cast<std::uint8_t>(n % 128));
        }
        int edits = 0;
        r.bus.setApplyHook([&](const edit::ChangeSet&, const model::Project&) { ++edits; });
        REQUIRE(r.host->ports().port(1)->write(bytes) == static_cast<int>(bytes.size()));
        CHECK(send(1, {0xbf, 119, 86}).empty());
        draw();
        draw();
        r.bus.setApplyHook({});
        CHECK(edits == 1);
        CHECK(values.get("track.volume", base::kTracks - 1) == 86);
        CHECK(values.get("track.volume", 0) == 100);
        REQUIRE(r.bus.undo());
        CHECK(values.get("track.volume", base::kTracks - 1) == 100);
        CHECK_FALSE(r.bus.canUndo());
    }
    SECTION("a replacement controller in the same slot updates the live readout")
    {
        shift();
        CHECK(send(1, {0xb0, 77, 37}).empty());
        draw();
        CHECK(map.status().ends_with("USB MIDI"));
        r.system.remove("usb-b");
        r.host->frame(++r.now);
        r.system.add("usb-c", "Second device", 1);
        r.host->frame(++r.now);
        CHECK(send(1, {0xb0, 77, 25}).empty());
        draw();
        CHECK(map.status().ends_with("Second device"));
    }
    SECTION("an armed mapping survives enabling a previously disabled port")
    {
        r.settings.set("midi.portIn", 0, 0);
        r.settings.set("midi.portIn", 1, 0);
        r.host->frame(++r.now);
        shift();
        touch(75, 450);
        draw();
        CHECK(map.status().starts_with("No MIDI input"));
        r.settings.set("midi.portIn", 1, 1);
        r.host->frame(++r.now);
        CHECK(send(1, {0xb0, 77, 37}).empty());
        draw();
        CHECK(map.mark("track.volume", 0).input == "USB MIDI");
    }
    SECTION("a tap on HEADPHONES learns the level without opening CUE")
    {
        REQUIRE(shell.open("mixer"));
        shift();
        draw();
        gui.touch({hal::TouchEvent::Kind::Down, 468, 444}, ++r.now);
        gui.touch({hal::TouchEvent::Kind::Up, 468, 444}, ++r.now);
        CHECK(map.mark("project.headphoneVolume", 0).state == Mark::Waiting);
        CHECK(shell.current().id == "mixer");
    }
    SECTION("the mixer send meter and master meter select distinct targets")
    {
        REQUIRE(shell.open("mixer"));
        shift();
        draw();
        touch(728, 252);
        CHECK(map.mark("project.sendVolume", 0).state == Mark::Waiting);
        touch(773, 252);
        CHECK(map.mark("project.masterVolume", 0).state == Mark::Waiting);
    }
    SECTION("a mixer number links its track's MUTE and keeps the selected track")
    {
        REQUIRE(shell.open("mixer"));
        shift();
        draw();
        const auto five = gui::ChannelStrip::numberHit(5);
        const int x = static_cast<int>((five.x + five.w / 2) / gui::touch::kToCanvas);
        const int y = static_cast<int>((five.y + five.h / 2) / gui::touch::kToCanvas);
        touch(x, y);
        CHECK(map.mark("track.mute", 4).state == Mark::Waiting);
        CHECK(shell.values().get("track.mute", 4) == 0);
        CHECK(shell.state().selectedTrack == 1);
    }
    SECTION("a popup hides learn and cannot capture a stray controller")
    {
        shift();
        touch(75, 450);
        shell.showOptionList("playback.stretch");
        REQUIRE(shell.popupOpen());
        CHECK(send(0, {0xb0, 11, 23}).empty());
        draw();
        CHECK(map.mark("track.volume", 0).state == Mark::Free);
        map.finish();
        CHECK(r.bus.project().midiLearn.empty());
    }
    SECTION("the physical controller assignment screen can learn an already mapped CC")
    {
        loadMap({{1, 17, "track.volume", 0, "din"}});
        controllers.setRole("DIN", app::ControllerHost::Role::Controller);
        controllers.frame({});
        r.host->frame(++r.now);
        REQUIRE(controllers.startLearn("DIN"));
        const std::uint8_t cc[] = {0xb0, 17, 30};
        REQUIRE(r.host->ports().port(0)->write(cc) == 3);
        for (int k = 0; k < 100 && controllers.learnState() == app::ControllerHost::Learn::Waiting; ++k)
        {
            base::os::sleepForNs(1'000'000);
            controllers.frame({});
        }
        draw();
        CHECK(controllers.learnState() == app::ControllerHost::Learn::Captured);
        CHECK(values.get("track.volume", 0) == 100);
        controllers.cancelLearn();
        REQUIRE(r.host->ports().port(0)->write(cc) == 3);
        for (int k = 0; k < 100 && values.get("track.volume", 0) == 100; ++k)
        {
            base::os::sleepForNs(1'000'000);
            draw();
        }
        CHECK(values.get("track.volume", 0) == 30);
    }
    SECTION("learn a volume control from a running-status CC burst")
    {
        shift();
        draw();
        REQUIRE(map.active());
        REQUIRE_FALSE(shell.state().shift);
        REQUIRE(map.mark("track.volume", 0).state == Mark::Free);
        CHECK(map.mark("track.type", 0).state == Mark::Unavailable);
        CHECK(map.mark("ui.theme", 0).state == Mark::Unavailable);
        // Queued activity before a touch can't bind it, even if drained after it.
        CHECK(send(0, {0xb1, 11, 52}).empty());
        touch(75, 450);
        draw();
        REQUIRE(map.mark("track.volume", 0).state == Mark::Waiting);
        CHECK(values.get("track.volume", 0) == 100);
        auto passed = send(0, {0x90, 48, 90, 0x80, 48, 0, 0xb0, 64, 0, 0xb0, 123, 0, 0xe0, 0, 64});
        CHECK(passed == std::vector<std::uint8_t>{0x90, 0x80, 0xb0, 0xb0, 0xe0});
        draw();
        REQUIRE(map.mark("track.volume", 0).state == Mark::Waiting);
        CHECK(send(0, {0xb2, 74, 1, 74, 2, 74, 3}).empty());
        draw();
        REQUIRE(map.mark("track.volume", 0).state == Mark::Linked);
        CHECK(map.mark("track.volume", 0).channel == 3);
        CHECK(map.mark("track.volume", 0).cc == 74);
        CHECK(values.get("track.volume", 0) == 100);
        CHECK(r.bus.project().midiLearn.empty());
        SECTION("absolute links stay on track, replace a stock CC and survive unplugging")
        {
            touch(204, 448);
            CHECK(send(1, {0xb2, 74, 120}).empty());
            draw();
            REQUIRE(map.mark("track.pan", 0).state == Mark::Linked);
            CHECK(map.mark("track.pan", 0).input == "USB MIDI");
            CHECK(map.mark("track.volume", 0).input == "DIN");
            REQUIRE(gui.writeScreenshot(APP_ARTIFACT_DIR "/midi-map-home.ppm"));
            shift();
            REQUIRE_FALSE(map.active());
            REQUIRE(r.bus.project().midiLearn.size() == 2);
            CHECK(r.bus.project().midiLearn[0].port == "din");
            CHECK(r.bus.project().midiLearn[1].port == "usb-b");
            CHECK(r.bus.dirtyChunks().project);
            CHECK(r.bus.undoLabel() == "MIDI MAP");
            REQUIRE(r.bus.undo());
            draw();
            CHECK(r.bus.project().midiLearn.empty());
            CHECK(send(0, {0xb2, 74, 21}).size() == 1);
            REQUIRE(r.bus.redo());
            draw();
            shell.selectTrack(4);
            CHECK(send(0, {0xb2, 74, 83, 0xb1, 74, 11, 0xb2, 10, 23}).size() == 2);
            CHECK(send(1, {0xb2, 74, 64}).empty());
            draw();
            CHECK(values.get("track.volume", 0) == 83);
            CHECK(values.get("track.volume", 3) == 100);
            CHECK(values.get("track.pan", 0) == 0);
            r.system.remove("usb-b");
            r.host->frame(++r.now);
            r.system.add("usb-b", "Reconnected", 1);
            r.host->frame(++r.now);
            CHECK(send(1, {0xb2, 74, 127}).empty());
            draw();
            CHECK(values.get("track.pan", 0) == 64);
            CHECK(send(0, {0xb2, 74, 0}).empty());
            r.bus.replaceProject(std::make_unique<model::Project>());
            draw();
            CHECK(values.get("track.volume", 0) == 100);
            CHECK(send(0, {0xb2, 74, 17}).size() == 1);
        }
        SECTION("unlink, disarm, move a CC and cancel without losing the saved map")
        {
            touch(75, 450);
            CHECK(map.mark("track.volume", 0).state == Mark::Free);
            touch(75, 450);
            touch(75, 450);
            CHECK(map.mark("track.volume", 0).state == Mark::Free);
            touch(75, 450);
            CHECK(send(0, {0xb2, 74, 9}).empty());
            draw();
            touch(204, 448);
            CHECK(send(0, {0xb2, 74, 19}).empty());
            draw();
            CHECK(map.mark("track.volume", 0).state == Mark::Free);
            CHECK(map.mark("track.pan", 0).state == Mark::Linked);
            shift();
            draw();
            shift();
            touch(204, 448);
            CHECK(map.mark("track.pan", 0).state == Mark::Free);
            touch(620, 12); // CANCEL
            CHECK_FALSE(map.active());
            REQUIRE(r.bus.project().midiLearn.size() == 1);
            CHECK(r.bus.project().midiLearn.front().param == "track.pan");
            shift();
            touch(204, 448);
            shift();
            CHECK(r.bus.project().midiLearn.empty());
        }
        SECTION("relative formats, mixer faders, and a controller port with an existing profile")
        {
            REQUIRE(shell.open("mixer"));
            draw();
            touch(530, 12); // REL 1
            REQUIRE(map.mode() == 1);
            touch(227, 259); // track 3
            REQUIRE(map.mark("track.volume", 2).state == Mark::Waiting);
            CHECK(send(0, {0xb0, 21, 1}).empty());
            draw();
            touch(530, 12); // REL 2
            touch(264, 261); // track 4
            REQUIRE(map.mark("track.volume", 3).state == Mark::Waiting);
            draw();
            REQUIRE(gui.writeScreenshot(APP_ARTIFACT_DIR "/midi-map-mixer.ppm"));
            CHECK(send(0, {0xb0, 22, 65}).empty());
            shift(); // final movement queued, no frame between
            CHECK(send(0, {0xb0, 21, 1, 21, 1, 21, 127, 22, 63, 22, 64}).empty());
            draw();
            CHECK(values.get("track.volume", 2) == 101);
            CHECK(values.get("track.volume", 3) == 99);
            controllers.setRole("DIN", app::ControllerHost::Role::Controller);
            controllers.frame({});
            r.host->frame(++r.now);
            const std::uint8_t turn[] = {0xb0, 21, 127, 0x99, 36, 90};
            REQUIRE(r.host->ports().port(0)->write(turn) == 6);
            std::vector<hal::ControlEvent> events;
            for (int k = 0; k < 200 && events.empty(); ++k)
            {
                base::os::sleepForNs(1'000'000);
                controllers.frame([&](auto e) { events.push_back(e); });
            }
            REQUIRE(events.size() == 1);
            CHECK(events.front().control == hal::pad(1));
            draw();
            CHECK(values.get("track.volume", 2) == 100);
        }
        SECTION("effect links follow the slot off-screen and leave a replacement effect alone")
        {
            REQUIRE(domain::selectFxType(r.bus, 0, 0, 0, model::EffectType::Compressor));
            REQUIRE(shell.open("track.fx1"));
            draw();
            draw();
            const auto* slots = shell.viewAs<gui::screens::FxSlotsView>("fx.slots");
            REQUIRE(slots);
            const std::string key(slots->slots.front().columns.front());
            REQUIRE_FALSE(key.empty());
            touch(75, 450);
            REQUIRE(map.mark(key, 0).state == Mark::Waiting);
            CHECK(send(1, {0xb0, 18, 0}).empty());
            draw();
            REQUIRE(map.mark(key, 0).state == Mark::Linked);
            shift();
            shell.home();
            shell.selectTrack(2);
            CHECK(send(1, {0xb0, 18, 127}).empty());
            draw();
            CHECK(values.get(key, 0) == 1.0f);
            REQUIRE(domain::selectFxType(r.bus, 0, 0, 0, model::EffectType::Reverb));
            const auto before = domain::fxSlotOf(r.bus.project(), 0, 0, 0);
            CHECK(send(1, {0xb0, 18, 0}).empty());
            draw();
            CHECK(domain::fxSlotOf(r.bus.project(), 0, 0, 0) == before);
        }
        SECTION("a MIDI FX value card maps transpose on the original track")
        {
            shell.values().set("track.type", 0, static_cast<float>(model::TrackType::Midi));
            REQUIRE(shell.command({"midiFx.setType", 0, static_cast<int>(params::midifx::Type::Pitch)}));
            REQUIRE(shell.open("track.midiFx"));
            draw();
            touch(200, 225);
            REQUIRE(map.mark("midiFx.1.1", 0).state == Mark::Waiting);
            CHECK(send(1, {0xb1, 33, 1}).empty());
            touch(742, 12); // DONE
            REQUIRE_FALSE(map.active());
            shell.home();
            shell.selectTrack(2);
            CHECK(send(1, {0xb1, 33, 127}).empty());
            draw();
            const auto& slot = r.bus.project().scenes[0].tracks[0].midiFx[0];
            CHECK(slot.values[params::midifx::pitch::Transpose] == 24);
        }
        SECTION("sample cursors use the loaded sample and region bounds")
        {
            std::filesystem::create_directories(dir);
            const auto file = dir / "sample.wav";
            platform::shared::WavWriter writer;
            REQUIRE(writer.open(file.string(), base::kEngineRate, 1, platform::shared::WavSampleFormat::Pcm16));
            REQUIRE(writer.write(std::vector<std::int16_t>(1271, 0)));
            REQUIRE(writer.close());
            samples.tracks().loadFile(base::SceneIndex {0}, base::TrackIndex {0}, file, base::kEngineRate);
            samples.workers().drain();
            samples.frame();
            REQUIRE(samples.tracks().current(base::SceneIndex {0}, base::TrackIndex {0}));
            REQUIRE(shell.open("track.playback"));
            draw();
            touch(204, 448);
            REQUIRE(map.mark("playback.start", 0).state == Mark::Waiting);
            CHECK(send(0, {0xb0, 26, 1}).empty());
            draw();
            touch(462, 448);
            REQUIRE(map.mark("playback.length", 0).state == Mark::Waiting);
            CHECK(send(0, {0xb0, 27, 1}).empty());
            shift();
            CHECK(send(0, {0xb0, 26, 50, 27, 127}).empty());
            draw();
            CHECK(values.get("playback.start", 0) == 500);
            CHECK(values.get("playback.length", 0) == 771);
            // The result must be independent of which control the user learned first.
            shift();
            touch(204, 448);
            touch(204, 448);
            CHECK(send(0, {0xb0, 26, 1}).empty());
            shift();
            CHECK(send(0, {0xb0, 26, 100, 27, 127}).empty());
            draw();
            CHECK(values.get("playback.start", 0) == 1000);
            CHECK(values.get("playback.length", 0) == 271);
        }
        SECTION("changing projects during learn discards the draft")
        {
            touch(204, 448);
            r.bus.replaceProject(std::make_unique<model::Project>());
            draw();
            CHECK_FALSE(map.active());
            CHECK(r.bus.project().midiLearn.empty());
            CHECK_FALSE(r.bus.dirty());
        }
    }
}

TEST_CASE("MidiHost: XY settings and the latest track gesture reach the output through the bridge", "[midi][xy]")
{
    Rig r;
    r.start();
    r.step();
    auto& e = r.engine.engine();
    auto& midi = e.midi();
    r.settings.set("midi.out.xyChannel", 0, 5);
    r.settings.set("midi.out.xyX", 0, 74);
    r.settings.set("midi.out.xyY", 0, -1);
    r.settings.set("midi.out.xyTouch", 0, 70);
    r.settings.set("midi.out.channel", 2, 14);
    r.step();
    midi.setUnitOutPorts(1);
    midi.hub().setOutputMask(1);
    e.router().setTrackParam(0, 2, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Midi));
    e.processBlock();
    auto pull = [&] {
        engine::midi_rt::MidiOutEvent msg;
        std::vector<std::array<std::uint8_t, 3>> bytes;
        while (midi.hub().popOut(0, msg))
            if ((msg.bytes[0] & 0xf0) == 0xb0)
                bytes.push_back(msg.bytes);
        return bytes;
    };
    pull();
    using engine::fxbank::XyField;
    e.xyFx().onField(XyField::Touch, 1);
    e.xyFx().onField(XyField::X, 0);
    r.engine.bridge().trackPad({3, 11, 0, 85, -1, 87});
    r.engine.bridge().trackPad({3, 42, 0, 85, -1, 87});
    e.processBlock();
    using Messages = std::vector<std::array<std::uint8_t, 3>>;
    CHECK(pull() == Messages{{0xb4, 70, 127}, {0xb4, 74, 0}, {0xbd, 87, 127}, {0xbd, 85, 42}});
    r.engine.bridge().trackPad({});
    e.processBlock();
    CHECK(pull() == Messages{{0xbd, 87, 0}});
    midi.hub().setOutputMask(0);
}
