// app/MidiHost: the platform's MIDI ports in the PortManager's slots (fixed slots, remembered slots, hot-plug) and the
// UTILITY settings — the project's MIDI switches and channel maps, SYNC SOURCE / PORT, CLOCK LOSS, MIDI OUT MODE —
// reaching the engine's MIDI stage and the port routing (plan §9.2, §9.3, Appendix A.1 / A.2).
#include "app/EngineHost.h"
#include "app/MidiHost.h"
#include "app/SettingsValues.h"
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "engine/midi_rt/MidiStage.h"
#include "model/Project.h"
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
