// MIDI IN TO MIDI TRACKS (MidiStage::keyboardNote / keyboardOut), the feedback guard (EchoGuard) and the recording of
// MIDI IN keys on note tracks (Sequencer: RecordedHit with kOriginMidi, RecordedLength at the key's release).
#include "MidiRig.h"
#include "engine/midi_rt/EchoGuard.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

using engine::EngineEvent;
using engine::midi_rt::EchoGuard;
using engine::midi_rt::Enable;
using engine::notes::NoteKind;
using engine::notes::NoteSource;
using miditest::Rig;
using model::TrackType;

namespace
{
constexpr double kRate = base::kEngineRate;
constexpr int kBlock = engine::kBlockFrames;

int blocksFor(double seconds) { return static_cast<int>(std::ceil(seconds * kRate / kBlock)); }
// A step (1/16) at 120 BPM: 0.125 s.
int stepsAt120(double steps) { return blocksFor(steps * 0.125); }

void midiTrack(Rig& r, int track, const engine::midi_rt::TxTrack& tx = {}, TrackType type = TrackType::Midi)
{
    r.setType(track, type);
    r.midi().setTrack(0, track, tx);
    r.e->sequencer().setGateSteps(0, track, tx.length); // what ParamApply gives a note track
}
void noteIn(Rig& r, int ch, int key, int vel = 100, int at = 1)
{
    r.in(r.frame() + at, {static_cast<std::uint8_t>((vel > 0 ? 0x90 : 0x80) | ch), static_cast<std::uint8_t>(key),
                          static_cast<std::uint8_t>(vel)});
}
void cc(Rig& r, int ch, int number, int value)
{
    r.in(r.frame() + 1, {static_cast<std::uint8_t>(0xB0 | ch), static_cast<std::uint8_t>(number),
                         static_cast<std::uint8_t>(value)});
}
std::vector<miditest::Heard> ons(const Rig& r, int track)
{
    std::vector<miditest::Heard> v;
    for (const auto& h : r.heard(track))
        if (h.e.kind == NoteKind::On && h.e.source == NoteSource::Midi)
            v.push_back(h);
    return v;
}
std::vector<std::uint8_t> bytes(std::uint8_t a, std::uint8_t b, std::uint8_t c) { return {a, b, c}; }
void mute(Rig& r, int track, bool solo, bool on)
{
    auto& mixer = r.e->mixer();
    auto strip = mixer.strip(0, track);
    strip.solo = solo && on;
    strip.mute = ! solo && on;
    mixer.setStrip(0, track, strip, 0);
}
int paramEvents(Rig& r, params::ParamId id)
{
    int n = 0;
    for (const auto& e : r.events(EngineEvent::Kind::MidiParam))
        n += e.value == static_cast<int>(id) ? 1 : 0;
    return n;
}
} // namespace

TEST_CASE("MIDI IN releases held keys when the input disappears or NOTE/CC is disabled", "[midi-recovery]")
{
    const auto type = GENERATE(TrackType::Midi, TrackType::As1);
    const bool disconnect = GENERATE(false, true);
    CAPTURE(type, disconnect);
    Rig r;
    midiTrack(r, 0, {}, type);
    r.midi().setUnitOutPorts(1); // output on DIN, two independent keyboards
    r.in(1, {0x90, 60, 100}, 1);
    r.in(2, {0x90, 65, 100}, 0);
    r.blocks(1);
    REQUIRE(r.midi().out().soundingCount() == 2);
    r.clear();
    if (disconnect)
        r.midi().hub().bumpGeneration(1);
    else
        r.midi().setEnable(false, Enable::NoteCc, false);
    r.blocks(1);
    CHECK(r.midi().out().soundingCount() == (disconnect ? 1 : 0));
    if (disconnect)
    {
        const auto off = r.sent(0x80);
        REQUIRE(off.size() == 1);
        CHECK(off.front().bytes[1] == 60);
        noteIn(r, 0, 65, 0);
        r.blocks(1);
    }
    CHECK(r.sent(0x80).size() == 2);
    CHECK(r.midi().out().soundingCount() == 0);
}

TEST_CASE("MIDI reconnect accepts the first new key and clock without starting on an old command", "[midi-recovery]")
{
    Rig r;
    midiTrack(r, 0);
    r.midi().setSyncSource(engine::midi_rt::SyncSource::UsbMidi);
    r.in(1, {0xFA}, 1); // disconnected between Start and the first clock
    r.blocks(1);
    auto& hub = r.midi().hub();
    REQUIRE(hub.pushIn(1, {0, 1, 3, {0x90, 59, 100}}));
    hub.bumpGeneration(1);
    REQUIRE(hub.pushIn(1, {0, 1, 1, {0xF8}}));
    REQUIRE(hub.pushIn(1, {0, 1, 3, {0x90, 63, 100}}));
    r.blocks(2);
    CHECK_FALSE(r.e->transport().playing());
    CHECK(r.midi().stats().ticksIn == 1);
    const auto on = r.sent(0x90);
    REQUIRE(on.size() == 1);
    CHECK(on[0].bytes[1] == 63);
    r.in(r.frame() + 1, {0x90, 63, 0}, 1);
    r.blocks(1);
    CHECK(r.midi().out().soundingCount() == 0);
}

TEST_CASE("A burst on one MIDI input cannot swallow another port's tick and key release", "[midi-recovery]")
{
    Rig r;
    midiTrack(r, 0);
    r.midi().setUnitOutPorts(1);
    r.midi().setSyncSource(engine::midi_rt::SyncSource::UsbMidi);
    r.in(1, {0x90, 62, 100}, 1);
    r.blocks(1);
    REQUIRE(r.midi().out().soundingCount() == 1);
    auto& hub = r.midi().hub();
    constexpr int burst = engine::midi_rt::InQueue::kMaxPending + 80;
    for (int i = 0; i < burst; ++i)
        REQUIRE(hub.pushIn(0, {0, 0, 3, {0xB0, 1, 30}}));
    REQUIRE(hub.pushIn(1, {0, 1, 1, {0xF8}}));
    REQUIRE(hub.pushIn(1, {0, 1, 3, {0x80, 62, 0}}));
    r.blocks(1);
    CHECK(r.midi().stats().ticksIn == 1);
    CHECK(r.midi().out().soundingCount() == 0);
    r.blocks(4);
    CHECK(r.midi().stats().received == burst + 2);
    CHECK(r.midi().stats().dropped == 0);
}

TEST_CASE("A full MIDI output retries its key release before a new strike", "[midi-recovery]")
{
    using namespace engine::midi_rt;
    const bool blockFull = GENERATE(false, true);
    CAPTURE(blockFull);
    auto hub = std::make_unique<MidiHub>();
    hub->setOutputMask(1);
    OutScheduler scheduler;
    scheduler.attach(hub.get());
    scheduler.beginBlock(0);
    scheduler.note(0, 3, 60, 88, 0, 64);
    scheduler.endBlock();
    MidiOutEvent e;
    REQUIRE(hub->popOut(0, e));
    REQUIRE(e.bytes[0] == 0x93);
    scheduler.beginBlock(64);
    if (blockFull)
        for (int i = 0; i < OutScheduler::kMaxBlockEvents; ++i)
            scheduler.cc(0, 3, 1, 30, 64);
    else
        while (hub->pushOut({.port = 0, .size = 3, .bytes = {0xB3, 1, 30}})) {}
    scheduler.endBlock(); // the timed Off is due, but cannot be queued
    scheduler.beginBlock(128);
    scheduler.endBlock(); // still full
    while (hub->popOut(0, e))
        if (e.bytes[0] != 0xB3)
            FAIL("Unexpected message in the full queue");
    scheduler.beginBlock(192);
    scheduler.note(0, 3, 60, 99, 192, 64);
    scheduler.endBlock();
    REQUIRE(hub->popOut(0, e));
    CHECK(e.bytes[0] == 0x83);
    CHECK(e.bytes[1] == 60);
    REQUIRE(hub->popOut(0, e));
    CHECK(e.bytes[0] == 0x93);
    CHECK_FALSE(hub->popOut(0, e));
    scheduler.beginBlock(256);
    scheduler.endBlock();
    REQUIRE(hub->popOut(0, e));
    CHECK(e.bytes[0] == 0x83);
    CHECK_FALSE(hub->popOut(0, e));
}

TEST_CASE("Program retry and a pending key release share a congested output", "[midi-recovery][midi-program-scope]")
{
    using namespace engine::midi_rt;
    const int freeSlots = GENERATE(0, 2);
    CAPTURE(freeSlots);
    auto hub = std::make_unique<MidiHub>();
    hub->setOutputMask(1);
    OutScheduler scheduler;
    scheduler.attach(hub.get());
    scheduler.beginBlock(0);
    scheduler.note(0, 3, 60, 88, 0, 64);
    scheduler.endBlock();
    MidiOutEvent e;
    REQUIRE(hub->popOut(0, e));
    REQUIRE(e.bytes[0] == 0x93);
    while (hub->pushOut({.port = 0, .size = 1, .bytes = {0xfe}})) {}
    for (int n = 0; n < freeSlots; ++n)
        REQUIRE(hub->popOut(0, e));

    scheduler.beginBlock(64);
    scheduler.bankProgram(0, 3, {}, 1, 2, 37, 64, 7);
    scheduler.message(0, 0x93, 60, 100, 3, 64); // never retrigger on the old patch
    scheduler.endBlock(); // timed Off must still pass, or wait for the writer
    REQUIRE(scheduler.hasProgramRetries());
    std::vector<int> statuses;
    while (hub->popOut(0, e))
        if (e.bytes[0] != 0xfe)
            statuses.push_back(e.bytes[0]);
    CHECK(statuses.size() == (freeSlots == 0 ? 0u : 1u));

    scheduler.beginBlock(128);
    const auto retries = scheduler.takeProgramRetries();
    REQUIRE(retries[0][3] == 8); // original track plus one
    scheduler.bankProgram(0, 3, {}, 1, 2, 37, 128, 7);
    scheduler.note(0, 3, 60, 99, 128, 64);
    scheduler.endBlock();
    while (hub->popOut(0, e))
        statuses.push_back(e.bytes[0]);
    const std::vector<int> expected {0x83, 0xb3, 0xb3, 0xc3, 0x93};
    CHECK(statuses == expected);
    CHECK_FALSE(scheduler.hasProgramRetries());
}

TEST_CASE("MIDI IN TO MIDI TRACKS: a key on a MIDI / AS-1 track's channel is sent by it until the key's Off",
          "[midi-in-tracks]")
{
    const auto type = GENERATE(TrackType::Midi, TrackType::As1);
    CAPTURE(static_cast<int>(type));
    Rig r;
    REQUIRE(r.midi().inToNoteTracks()); // the machine setting's default
    engine::midi_rt::TxTrack tx;
    tx.notes[0] = 48;   // NOTE: key 60 plays 48
    tx.length = 0.25f;  // a step's LENGTH, far shorter than the key is held
    tx.velocity = 100;  // VELOCITY belongs to steps and pads: the key keeps its own
    midiTrack(r, 0, tx, type);
    r.midi().setOutChannel(0, 3);
    r.blocks(1); // BANK / PROGRAM
    r.clear();
    noteIn(r, 0, 64, 90);
    r.blocks(2);
    auto on = r.sent(0x90);
    REQUIRE(on.size() == 1);
    CHECK(on[0].bytes == bytes(0x92, 52, 90));
    REQUIRE(ons(r, 0).size() == 1);
    CHECK(ons(r, 0)[0].e.semitones == 4);
    r.blocks(stepsAt120(2.0));
    CHECK(r.sent(0x80).empty()); // held: no LENGTH gate
    noteIn(r, 0, 64, 0);
    r.blocks(2);
    const auto off = r.sent(0x80);
    REQUIRE(off.size() == 1);
    CHECK(off[0].bytes[0] == 0x82);
    CHECK(off[0].bytes[1] == 52);
    CHECK(r.midi().out().soundingCount() == 0);

    // Every key plays (not only 24–72), and notes 0–15 on a note track's channel do not also trigger tracks 1–16.
    r.clear();
    noteIn(r, 0, 13, 70);
    noteIn(r, 0, 100, 70, 2);
    r.blocks(2);
    on = r.sent(0x90);
    REQUIRE(on.size() == 2);
    CHECK(on[0].bytes == bytes(0x92, 1, 70));
    CHECK(on[1].bytes == bytes(0x92, 88, 70));
    CHECK(ons(r, 13).empty());
    noteIn(r, 0, 13, 0);
    noteIn(r, 0, 100, 0);
    r.blocks(2);
    CHECK(r.sent(0x80).size() == 2);
    CHECK(r.midi().out().soundingCount() == 0);
}

TEST_CASE("MIDI IN TO MIDI TRACKS off: keys on a MIDI track's channel are ignored, the sample rules stay",
          "[midi-in-tracks]")
{
    Rig r;
    midiTrack(r, 0);
    r.midi().setInToNoteTracks(false);
    r.blocks(1);
    r.clear();
    noteIn(r, 0, 64);
    noteIn(r, 0, 5, 100, 2); // note 5, any channel → track 6
    r.blocks(2);
    CHECK(r.sent(0x90).empty());
    CHECK(ons(r, 0).empty());
    CHECK(ons(r, 5).size() == 1);
}

TEST_CASE("MIDI IN TO MIDI TRACKS follows CHANNEL MAPPING (MIDI IN); a sample track on the channel keeps its range",
          "[midi-in-tracks]")
{
    Rig r;
    midiTrack(r, 0);
    midiTrack(r, 1);
    r.midi().setInChannel(0, 5);
    r.midi().setInChannel(1, 5);
    r.midi().setInChannel(2, 5); // a SAMPLE track on the same channel
    r.midi().setOutChannel(0, 1);
    r.midi().setOutChannel(1, 2);
    r.blocks(1);
    r.clear();
    noteIn(r, 0, 64); // CH1: nothing listens there now
    r.blocks(2);
    CHECK(r.sent(0x90).empty());
    noteIn(r, 4, 64); // CH5: both MIDI tracks, each on its OUT channel, and the sample track at 64 − 48
    r.blocks(2);
    auto on = r.sent(0x90);
    REQUIRE(on.size() == 2);
    std::sort(on.begin(), on.end(), [](const auto& a, const auto& b) { return a.bytes[0] < b.bytes[0]; }); // by channel
    CHECK(on[0].bytes == bytes(0x90, 64, 100));
    CHECK(on[1].bytes == bytes(0x91, 64, 100));
    REQUIRE(ons(r, 2).size() == 1);
    CHECK(ons(r, 2)[0].e.semitones == 16);
    noteIn(r, 4, 64, 0);
    r.blocks(2);
    CHECK(r.sent(0x80).size() == 2);
    r.clear();
    r.midi().setInChannel(0, 0); // OFF
    noteIn(r, 4, 65);
    r.blocks(2);
    REQUIRE(r.sent(0x90).size() == 1);
    CHECK(r.sent(0x90)[0].bytes[0] == 0x91);
}

TEST_CASE("MIDI IN leaves a frozen PLUGIN track alone: it takes no keys, and its channel stays a plug-in keyboard",
          "[midi-in-tracks][pluginfreeze]")
{
    Rig r;
    for (const int t : {2, 3})
    {
        r.setType(t, TrackType::Sample);
        r.midi().setInChannel(t, 5);
    }
    auto frozen = r.e->playback(0, 2);
    frozen.printed = true; // what the scene image gives a frozen PLUGIN track (SceneImage: the print's region)
    r.e->setPlayback(0, 2, frozen);
    r.blocks(1);
    r.clear();
    noteIn(r, 4, 64); // CH5, 24–72: each SAMPLE track of the channel, at 64 − 48
    noteIn(r, 0, 2);  // notes 0–15, any channel: track n + 1
    noteIn(r, 0, 3);
    r.blocks(2);
    CHECK(ons(r, 2).empty());
    const auto live = ons(r, 3);
    REQUIRE(live.size() == 2);
    CHECK(std::any_of(live.begin(), live.end(), [](const auto& h) { return h.e.semitones == 16; }));
    CHECK(std::any_of(live.begin(), live.end(), [](const auto& h) { return h.e.semitones == 0; }));
    // On its channel the low keys trigger no pads, as on a live PLUGIN track's; on another channel they do.
    r.setType(5, TrackType::Sample);
    r.clear();
    noteIn(r, 4, 5);
    r.blocks(2);
    CHECK(ons(r, 5).empty());
    noteIn(r, 4, 5, 0);
    noteIn(r, 0, 5);
    r.blocks(2);
    CHECK(ons(r, 5).size() == 1);
    noteIn(r, 0, 5, 0);
    r.blocks(1);
    // Unfrozen (a SAMPLE track again): the same keys reach it.
    frozen.printed = false;
    r.e->setPlayback(0, 2, frozen);
    r.clear();
    noteIn(r, 4, 64, 0);
    noteIn(r, 0, 2, 0);
    noteIn(r, 0, 3, 0);
    r.blocks(1);
    r.clear();
    noteIn(r, 4, 64);
    noteIn(r, 0, 2);
    r.blocks(2);
    CHECK(ons(r, 2).size() == 2);
}

TEST_CASE("MIDI IN: a panic on a frozen PLUGIN track's channel ends the notes UNFREEZE would play on",
          "[midi-in-tracks][pluginfreeze]")
{
    // A live PLUGIN track's ALL NOTES OFF ends its notes (the router's AllOff); a frozen one's is not routed, so the
    // notes its thaw would play on (SourceBank::chaseThaws) are forgotten there.
    Rig r;
    r.setType(2, TrackType::Sample);
    r.midi().setInChannel(2, 5);
    auto frozen = r.e->playback(0, 2);
    frozen.printed = true;
    r.e->setPlayback(0, 2, frozen);
    r.play();
    r.blocks(1);
    auto& bank = r.e->sources();
    bank.freezeState(0, 2, true, false, 0); // (Engine::activateScene: the scene image's frozen track)
    engine::notes::NoteEvent on {};
    on.kind = NoteKind::On;
    on.track = 2;
    on.noteId = 7;
    on.velocity = 100;
    on.source = NoteSource::Sequencer;
    bank.push(on); // a step the frozen track holds
    REQUIRE(bank.heldNotes(2) == 1);
    cc(r, 5, 123, 0); // another channel's
    r.blocks(1);
    REQUIRE(bank.heldNotes(2) == 1);
    cc(r, 4, 123, 0);
    r.blocks(1);
    CHECK(bank.heldNotes(2) == 0);
}

TEST_CASE("MIDI IN TO MIDI TRACKS: STOP SOUND and solo exclusion silence a track's keys like its other notes",
          "[midi-in-tracks]")
{
    const bool solo = GENERATE(false, true);
    Rig r;
    midiTrack(r, 0);
    midiTrack(r, 1);
    r.midi().setInChannel(1, 9);
    r.blocks(1);
    r.clear();
    noteIn(r, 0, 64);
    r.blocks(2);
    REQUIRE(r.sent(0x90).size() == 1);
    mute(r, solo ? 1 : 0, solo, true);
    r.blocks(1);
    REQUIRE(r.sent(0x80).size() == 1); // the held key ends with the mute
    r.clear();
    noteIn(r, 0, 64, 0);
    noteIn(r, 0, 65, 100, 2);
    r.blocks(2);
    CHECK(r.sent(0x90).empty()); // a muted track's keys do not sound
    CHECK(r.sent(0x80).empty());
    noteIn(r, 0, 65, 0);
    mute(r, solo ? 1 : 0, solo, false);
    r.blocks(2);
    noteIn(r, 0, 67);
    r.blocks(2);
    CHECK(r.sent(0x90).size() == 1);
}

TEST_CASE("MIDI IN TO MIDI TRACKS: a key's Off ends what it started whatever changed meanwhile", "[midi-in-tracks]")
{
    const int change = GENERATE(range(0, 8));
    CAPTURE(change);
    Rig r;
    midiTrack(r, 0);
    r.midi().setOutChannel(0, 4);
    r.blocks(1);
    r.clear();
    noteIn(r, 0, 64);
    r.blocks(2);
    REQUIRE(r.sent(0x90).size() == 1);
    switch (change)
    {
        case 0: r.midi().setInToNoteTracks(false); break;        // the machine setting
        case 1: r.midi().setInChannel(0, 9); break;               // CHANNEL MAPPING (MIDI IN)
        case 2: r.midi().setOutChannel(0, 7); break;              // where the track sends
        case 3: r.setType(0, TrackType::As1); break;              // still a note track
        case 4: r.setType(0, TrackType::Sample); break;           // no longer one
        case 5: cc(r, 0, 123, 0); break;                          // ALL NOTES OFF of the key's channel
        case 6: r.midi().setEnable(true, Enable::NoteCc, false); break; // OUT NOTE/CC
        case 7:                                                   // the track exchanged with another lane
            r.e->exchangeTracks(0, 0, 5);
            break;
    }
    r.blocks(2);
    noteIn(r, 0, 64, 0);
    r.blocks(2);
    const auto off = r.sent(0x80);
    REQUIRE(off.size() == 1);
    CHECK(off[0].bytes[0] == 0x83);
    CHECK(off[0].bytes[1] == 64);
    CHECK(r.midi().out().soundingCount() == 0);
}

TEST_CASE("feedback guard: a CC the unit just sent on a channel is ignored there; a new value or a late one is not",
          "[midi-echo]")
{
    Rig r;
    engine::midi_rt::TxTrack tx;
    tx.ccActive[0] = true; // CC1 P3: CC 7 = 100 with each trigger
    tx.ccNumber[0] = 7;
    tx.ccValue[0] = 100;
    tx.bankMsb = 2; // BANK MSB / LSB go out as CC 0 / CC 32: their echo must not select a scene
    tx.bankLsb = 3;
    midiTrack(r, 1, tx);
    r.midi().setInChannel(0, 2); // a SAMPLE track listening where track 2 sends (CH2)
    const auto volume = params::forMidiCc(7)->id;
    r.press(1);
    r.blocks(2);
    REQUIRE(r.sent(0xB0).size() == 3); // CC0, CC32, CC7
    cc(r, 1, 0, 2);
    r.blocks(1);
    cc(r, 1, 32, 3);
    r.blocks(1);
    cc(r, 1, 7, 100);
    r.blocks(2);
    CHECK(r.e->switcher().state().scene == 0);
    CHECK(paramEvents(r, volume) == 0);
    CHECK(r.midi().stats().echoes == 3);
    cc(r, 1, 7, 99); // a real controller moving it
    r.blocks(2);
    CHECK(paramEvents(r, volume) == 1);
    r.midi().setInChannel(2, 1);
    cc(r, 0, 7, 100); // the same CC on another channel
    r.blocks(2);
    CHECK(paramEvents(r, volume) == 2);
    CHECK(r.midi().stats().echoes == 3);
    r.blocks(blocksFor(EchoGuard::kWindowS + 0.05));
    cc(r, 1, 7, 100); // long after
    r.blocks(2);
    CHECK(paramEvents(r, volume) == 3);
    CHECK(r.midi().stats().echoes == 3);
}

TEST_CASE("feedback guard: a key echoed back on a MIDI track's channel is not played again", "[midi-echo]")
{
    Rig r;
    midiTrack(r, 0); // IN CH1, OUT CH1: a synth with a soft THRU sends every note back
    r.blocks(1);
    r.clear();
    noteIn(r, 0, 64, 90);
    r.blocks(3);
    REQUIRE(r.sent(0x90).size() == 1);
    noteIn(r, 0, 64, 90); // the echo
    r.blocks(3);
    CHECK(r.sent(0x90).size() == 1);
    CHECK(r.midi().stats().echoes == 1);
    noteIn(r, 0, 67, 90); // another key: played
    r.blocks(2);
    CHECK(r.sent(0x90).size() == 2);
    noteIn(r, 0, 64, 0);
    noteIn(r, 0, 67, 0);
    r.blocks(2);
    CHECK(r.sent(0x80).size() == 2);
    CHECK(r.midi().out().soundingCount() == 0);
}

TEST_CASE("feedback guard: a key let go and played again at the same velocity plays; a short tap's echo is caught",
          "[midi-echo]")
{
    Rig r;
    midiTrack(r, 0); // IN CH1, OUT CH1
    r.blocks(1);
    r.clear();
    for (int i = 0; i < 4; ++i) // a fixed-velocity controller: 1/16s at 120 BPM with a short gate
    {
        noteIn(r, 0, 64, 90);
        r.blocks(blocksFor(0.02));
        noteIn(r, 0, 64, 0);
        r.blocks(blocksFor(0.105));
    }
    CHECK(r.sent(0x90).size() == 4);
    CHECK(r.midi().stats().echoes == 0);
    r.clear();
    noteIn(r, 0, 67, 90); // a tap shorter than the way back of its echo
    r.blocks(1);
    noteIn(r, 0, 67, 0);
    r.blocks(blocksFor(0.02));
    noteIn(r, 0, 67, 90); // the echo of what was sent, after the key's Off
    r.blocks(2);
    noteIn(r, 0, 67, 0);
    r.blocks(2);
    CHECK(r.sent(0x90).size() == 1);
    CHECK(r.midi().stats().echoes == 1);
    CHECK(r.midi().out().soundingCount() == 0);
}

TEST_CASE("feedback guard: at a large device period a tap's echo is still caught and a 1/16 repeat still plays",
          "[midi-echo]")
{
    Rig r;
    midiTrack(r, 0); // IN CH1, OUT CH1
    r.blocks(1);
    constexpr int kPeriod = 1024; // messages leave two periods after their frame, MIDI IN plays one period late
    r.midi().beginPeriod(r.frame(), 0, kPeriod, 0);
    const std::int64_t delay = 2 * kPeriod + engine::midi_rt::InQueue::latencyFor(kPeriod);
    const auto rtt = static_cast<std::int64_t>(0.01 * kRate);
    r.clear();
    const std::int64_t on = r.frame() + 1;
    noteIn(r, 0, 67, 90); // a tap
    r.blocks(1);
    noteIn(r, 0, 67, 0);
    r.in(on + delay + rtt, {0x90, 67, 90}); // its echo: the output lead, the way back and the input latency later
    r.in(on + delay + rtt + 64, {0x80, 67, 0});
    r.blocks(static_cast<int>((delay + rtt) / kBlock) + 3);
    CHECK(r.sent(0x90).size() == 1);
    CHECK(r.midi().stats().echoes == 1);
    r.blocks(blocksFor(EchoGuard::kWindowS));
    r.clear();
    for (int i = 0; i < 4; ++i) // a fixed-velocity controller: 1/16s at 120 BPM with a short gate
    {
        noteIn(r, 0, 64, 90);
        r.blocks(blocksFor(0.02));
        noteIn(r, 0, 64, 0);
        r.blocks(blocksFor(0.105));
    }
    CHECK(r.sent(0x90).size() == 4);
    CHECK(r.midi().stats().echoes == 1);
    CHECK(r.midi().out().soundingCount() == 0);
}

TEST_CASE("feedback guard: a key pressed and let go within one block repeats at the same velocity", "[midi-echo]")
{
    Rig r;
    midiTrack(r, 0); // IN CH1, OUT CH1
    r.blocks(1);
    r.clear();
    for (int i = 0; i < 4; ++i) // trigger pads sending each On with its Off: 1/16s at 120 BPM
    {
        noteIn(r, 0, 64, 90, 1);
        noteIn(r, 0, 64, 0, 2);
        r.blocks(blocksFor(0.125));
    }
    CHECK(r.sent(0x90).size() == 4);
    CHECK(r.midi().stats().echoes == 0);
    r.clear();
    const std::int64_t on = r.frame() + 1;
    noteIn(r, 0, 67, 90, 1);
    noteIn(r, 0, 67, 0, 2);
    r.in(on + 3 * kBlock + static_cast<std::int64_t>(0.01 * kRate), {0x90, 67, 90}); // its echo, after the Off
    r.blocks(blocksFor(0.03));
    noteIn(r, 0, 67, 0);
    r.blocks(2);
    CHECK(r.sent(0x90).size() == 1);
    CHECK(r.midi().stats().echoes == 1);
    CHECK(r.midi().out().soundingCount() == 0);
}

TEST_CASE("EchoGuard: the window and the settle count after the stage's delay; a release before a mark in the block",
          "[midi-echo]")
{
    EchoGuard g;
    g.prepare(kRate);
    const auto window = static_cast<std::int64_t>(EchoGuard::kWindowS * kRate);
    const auto settle = static_cast<std::int64_t>(EchoGuard::kSettleS * kRate);
    constexpr std::int64_t kDelay = 3000;
    g.beginBlock(kDelay);
    g.mark(EchoGuard::Kind::Cc, 3, 7, 100, 1000);
    CHECK(g.echo(EchoGuard::Kind::Cc, 3, 7, 100, 1000 + window + kDelay));
    CHECK_FALSE(g.echo(EchoGuard::Kind::Cc, 3, 7, 100, 1001 + window + kDelay));
    g.mark(EchoGuard::Kind::NoteOn, 3, 60, 90, 1000);
    g.release(3, 60, 1000 + window + kDelay); // still in the window: released
    CHECK(g.echo(EchoGuard::Kind::NoteOn, 3, 60, 90, 1000 + settle + kDelay - 1));
    CHECK_FALSE(g.echo(EchoGuard::Kind::NoteOn, 3, 60, 90, 1000 + settle + kDelay));

    g.clear();
    g.beginBlock(0);
    g.release(5, 62, 2010); // let go in this block before the block's output is marked
    g.mark(EchoGuard::Kind::NoteOn, 5, 62, 80, 2005);
    g.mark(EchoGuard::Kind::NoteOn, 5, 63, 80, 2005); // another key
    g.mark(EchoGuard::Kind::NoteOn, 6, 62, 80, 2005); // another channel
    g.mark(EchoGuard::Kind::NoteOn, 5, 62, 70, 2020); // sent after the Off
    CHECK(g.echo(EchoGuard::Kind::NoteOn, 5, 62, 80, 2005 + settle - 1));
    CHECK_FALSE(g.echo(EchoGuard::Kind::NoteOn, 5, 62, 80, 2005 + settle));
    CHECK(g.echo(EchoGuard::Kind::NoteOn, 5, 63, 80, 2005 + settle));
    CHECK(g.echo(EchoGuard::Kind::NoteOn, 6, 62, 80, 2005 + settle));
    CHECK(g.echo(EchoGuard::Kind::NoteOn, 5, 62, 70, 2020 + settle));
    g.beginBlock(0); // the next block: that release no longer applies to new marks
    g.mark(EchoGuard::Kind::NoteOn, 5, 62, 60, 2005);
    CHECK(g.echo(EchoGuard::Kind::NoteOn, 5, 62, 60, 2005 + settle));
}

TEST_CASE("EchoGuard: a key let go stops its earlier Note Ons counting once they are kSettleS old", "[midi-echo]")
{
    EchoGuard g;
    g.prepare(kRate);
    const auto settle = static_cast<std::int64_t>(EchoGuard::kSettleS * kRate);
    g.mark(EchoGuard::Kind::NoteOn, 3, 60, 90, 1000);
    g.mark(EchoGuard::Kind::NoteOn, 3, 61, 90, 1000);
    g.mark(EchoGuard::Kind::NoteOn, 4, 60, 90, 1000);
    g.mark(EchoGuard::Kind::Cc, 3, 60, 90, 1000);
    g.release(3, 60, 1010);
    g.mark(EchoGuard::Kind::NoteOn, 3, 60, 70, 1020); // sent after the key's Off
    CHECK(g.echo(EchoGuard::Kind::NoteOn, 3, 60, 90, 1000 + settle - 1)); // an echo may still be on its way
    CHECK_FALSE(g.echo(EchoGuard::Kind::NoteOn, 3, 60, 90, 1000 + settle));
    CHECK(g.echo(EchoGuard::Kind::NoteOn, 3, 60, 70, 1000 + settle)); // not released
    CHECK(g.echo(EchoGuard::Kind::NoteOn, 3, 61, 90, 1000 + settle)); // another key
    CHECK(g.echo(EchoGuard::Kind::NoteOn, 4, 60, 90, 1000 + settle)); // another channel
    CHECK(g.echo(EchoGuard::Kind::Cc, 3, 60, 90, 1000 + settle));     // a CC is not a key
}

TEST_CASE("EchoGuard: same kind, channel, number and value within the window; one entry per message", "[midi-echo]")
{
    EchoGuard g;
    g.prepare(kRate);
    const auto window = static_cast<std::int64_t>(EchoGuard::kWindowS * kRate);
    g.mark(EchoGuard::Kind::Cc, 3, 7, 100, 1000);
    g.mark(EchoGuard::Kind::Cc, 3, 7, 100, 1000); // the same message to another port
    g.mark(EchoGuard::Kind::NoteOn, 3, 60, 90, 1000);
    CHECK(g.echo(EchoGuard::Kind::Cc, 3, 7, 100, 1000 + window));
    CHECK_FALSE(g.echo(EchoGuard::Kind::Cc, 3, 7, 100, 1001 + window));
    CHECK_FALSE(g.echo(EchoGuard::Kind::Cc, 3, 7, 101, 1200));
    CHECK_FALSE(g.echo(EchoGuard::Kind::Cc, 4, 7, 100, 1200));
    CHECK_FALSE(g.echo(EchoGuard::Kind::Cc, 3, 8, 100, 1200));
    CHECK_FALSE(g.echo(EchoGuard::Kind::NoteOn, 3, 7, 100, 1200)); // a key is not a CC
    CHECK(g.echo(EchoGuard::Kind::NoteOn, 3, 60, 90, 1200));
    for (int i = 0; i < EchoGuard::kRing - 1; ++i) // the ring keeps the newest kRing messages
        g.mark(EchoGuard::Kind::Cc, 0, i & 127, i >> 7, 1100);
    CHECK(g.echo(EchoGuard::Kind::NoteOn, 3, 60, 90, 1200));
    g.mark(EchoGuard::Kind::Cc, 0, 1, 127, 1100);
    CHECK_FALSE(g.echo(EchoGuard::Kind::NoteOn, 3, 60, 90, 1200));
    g.clear();
    CHECK_FALSE(g.echo(EchoGuard::Kind::Cc, 0, 1, 127, 1100));
}

TEST_CASE("recording: a DECK records cue numbers on its assigned MIDI input only", "[midi-in-tracks][record][deck-seq]")
{
    Rig r;
    r.setType(2, TrackType::Deck);
    r.midi().setInChannel(2, 8);
    r.e->sequencer().setRecordArmed(true);
    r.play();
    r.blocks(4);
    noteIn(r, 2, 36); // previous assignment
    noteIn(r, 7, 35);
    noteIn(r, 7, 52);
    noteIn(r, 7, 51, 90, 13);
    noteIn(r, 7, 51, 0, 25);
    r.blocks(2);
    const auto played = ons(r, 2);
    REQUIRE(played.size() == 1);
    CHECK(played.front().e.deck == engine::notes::DeckPad::HotCue);
    CHECK(played.front().e.frame == 13);
    const auto hits = r.events(EngineEvent::Kind::RecordedHit);
    const auto cue = std::find_if(hits.begin(), hits.end(), [](const auto& h) { return h.track == 2; });
    REQUIRE(cue != hits.end());
    CHECK(cue->slice == 15);
    CHECK(cue->origin == EngineEvent::kOriginMidi);
    r.clear();
    r.midi().setInChannel(2, 0);
    noteIn(r, 7, 36);
    noteIn(r, 7, 2); // existing global track pad still toggles PLAY
    r.blocks(2);
    const auto pad = ons(r, 2);
    REQUIRE(pad.size() == 1);
    CHECK(pad.front().e.deck == engine::notes::DeckPad::Play);
}

TEST_CASE("recording: MIDI IN keys on a MIDI track are recorded with their pitch, velocity and held length",
          "[midi-in-tracks][record]")
{
    const bool quantize = GENERATE(false, true);
    CAPTURE(quantize);
    Rig r;
    midiTrack(r, 0);
    auto& seq = r.e->sequencer();
    seq.setRecordArmed(true);
    seq.setRecordQuantize(quantize ? model::QuantizeUnit::Step : model::QuantizeUnit::Off);
    r.play(120.0);
    while (r.e->transport().ppq() < 4.3 * 0.25) // 0.3 step after step 5's line
        r.blocks(1);
    r.events(EngineEvent::Kind::RecordedHit);
    r.all.clear();
    noteIn(r, 0, 60, 80); // a chord: C, E, G
    noteIn(r, 0, 64, 100);
    noteIn(r, 0, 67, 90);
    r.blocks(stepsAt120(2.0));
    noteIn(r, 0, 60, 0);
    noteIn(r, 0, 64, 0);
    r.blocks(stepsAt120(1.0));
    noteIn(r, 0, 67, 0);
    r.blocks(2);
    auto hits = r.events(EngineEvent::Kind::RecordedHit);
    REQUIRE(hits.size() == 3);
    std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.semitones < b.semitones; });
    const int semis[] = {0, 4, 7}, vels[] = {80, 100, 90};
    for (std::size_t i = 0; i < hits.size(); ++i)
    {
        CHECK(hits[i].origin == EngineEvent::kOriginMidi);
        CHECK(hits[i].pitched);
        CHECK(hits[i].semitones == semis[i]);
        CHECK(hits[i].value == vels[i]);
        CHECK(hits[i].step == 4);
        if (quantize)
            CHECK(hits[i].offset48 == 0);
        else
            CHECK((hits[i].offset48 >= 12 && hits[i].offset48 <= 18)); // 0.3 step + the input's frame
    }
    auto lengths = r.events(EngineEvent::Kind::RecordedLength);
    REQUIRE(lengths.size() == 3);
    std::sort(lengths.begin(), lengths.end(), [](const auto& a, const auto& b) { return a.amount < b.amount; });
    const double held[] = {2.0, 2.0, 3.0};
    for (std::size_t i = 0; i < lengths.size(); ++i)
    {
        CHECK(lengths[i].origin == EngineEvent::kOriginMidi);
        CHECK(lengths[i].track == 0);
        CHECK(lengths[i].step == 4);
        CHECK(lengths[i].scene == 0);
        CHECK(lengths[i].pattern == 0);
        CHECK(lengths[i].amount == Catch::Approx(held[i]).margin(0.05));
        CHECK(lengths[i].pitched); // each names its key
    }
    std::sort(lengths.begin(), lengths.end(), [](const auto& a, const auto& b) { return a.semitones < b.semitones; });
    for (std::size_t i = 0; i < lengths.size(); ++i)
        CHECK(lengths[i].semitones == semis[i]);
}

TEST_CASE("recording: a MIDI IN key is recorded where it was heard, as a pad is (input latency + output lead back)",
          "[midi-in-tracks][record]")
{
    // A device clock (not synthetic): 256-frame periods heard 1024 frames after they are rendered. A key arrives,
    // plays one input latency (256) later, and was pressed while the player heard the frame the output lead (1024)
    // before its arrival: 1280 frames before the frame it plays at. At 120 BPM that is 0.232 step (≈ 11/48).
    constexpr int kPeriod = 256, kLead = 1024;
    constexpr std::int64_t kStart = 5'000'000'000;
    const double nsPerFrame = 1e9 / kRate;
    Rig r;
    midiTrack(r, 0);
    auto& seq = r.e->sequencer();
    seq.setRecordArmed(true);
    seq.setRecordQuantize(model::QuantizeUnit::Off);
    std::vector<float> left(kPeriod), right(kPeriod);
    std::array<float*, engine::Engine::kOutputs> outs {};
    outs[0] = left.data();
    outs[1] = right.data();
    std::int64_t periods = 0;
    const auto period = [&] {
        engine::AudioIO io;
        io.out = outs.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = kPeriod;
        io.timeNs = kStart + std::llround(static_cast<double>(periods++ * kPeriod) * nsPerFrame);
        io.outputLatencyFrames = kLead;
        r.e->process(io);
    };
    for (int i = 0; i < 8; ++i) // the clock settles before the transport runs
        period();
    REQUIRE_FALSE(r.midi().clock().synthetic());
    const int back = r.midi().inputLatency() + kLead;
    REQUIRE(back == 1280);
    r.play(120.0);
    while (r.e->transport().ppq() < 6.5 * 0.25) // past step 7's line
        period();
    r.events(EngineEvent::Kind::RecordedHit);
    r.all.clear();
    const double qpf = 120.0 / (60.0 * kRate);
    const double plays = r.e->transport().ppq(); // the key plays at the next block's first frame
    noteIn(r, 0, 60, 90, 0);
    const int heldPeriods = static_cast<int>(std::ceil(2.0 * 0.25 / qpf / kPeriod)); // about two steps
    for (int i = 0; i < heldPeriods; ++i)
        period();
    const double releasePlays = r.e->transport().ppq();
    noteIn(r, 0, 60, 0, 0);
    for (int i = 0; i < 2; ++i)
        period();
    const auto hits = r.events(EngineEvent::Kind::RecordedHit);
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].origin == EngineEvent::kOriginMidi);
    const double recorded = hits[0].step + hits[0].offset48 / 48.0; // steps
    const double heard = (plays - back * qpf) / 0.25;
    CAPTURE(plays / 0.25, heard, recorded);
    CHECK(recorded == Catch::Approx(heard).margin(1.0 / 48.0));
    CHECK(plays / 0.25 - recorded > 10.0 / 48.0); // not where it played
    // The key-up is compensated the same way: the recorded length is what was held.
    const auto lengths = r.events(EngineEvent::Kind::RecordedLength);
    REQUIRE(lengths.size() == 1);
    CHECK(lengths[0].amount == Catch::Approx((releasePlays - plays) / 0.25).margin(0.01));
}

TEST_CASE("recording: a key still held at STOP or REC off records no length; sample tracks get none",
          "[midi-in-tracks][record]")
{
    const bool stop = GENERATE(false, true);
    CAPTURE(stop);
    Rig r;
    midiTrack(r, 0);
    auto& seq = r.e->sequencer();
    seq.setRecordArmed(true);
    r.play(120.0);
    r.blocks(stepsAt120(1.5));
    noteIn(r, 0, 60); // track 1 (MIDI)
    noteIn(r, 1, 60); // track 2 (SAMPLE): no LENGTH to record
    r.blocks(stepsAt120(1.0));
    if (stop) // STOP, then PLAY again: the key's step belonged to the pass that ended
    {
        r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
        r.blocks(4);
        r.play(120.0);
    }
    else // REC off and on again: a new take
    {
        seq.setRecordArmed(false);
        r.blocks(4);
        seq.setRecordArmed(true);
    }
    r.blocks(4);
    noteIn(r, 0, 60, 0);
    noteIn(r, 1, 60, 0);
    r.blocks(2);
    CHECK(r.events(EngineEvent::Kind::RecordedHit).size() == 2);
    CHECK(r.events(EngineEvent::Kind::RecordedLength).empty());
    CHECK(r.midi().out().soundingCount() == 0);
}

TEST_CASE("recording: MIDI IN keys on a PLUGIN track are reported with their pitch, velocity and held length",
          "[midi-in-tracks][record][keyboard]")
{
    Rig r;
    r.setType(0, TrackType::Plugin);
    r.e->sequencer().setGateSteps(0, 0, engine::midi_rt::TxTrack {}.length); // what ParamApply gives a note track
    auto& seq = r.e->sequencer();
    seq.setRecordArmed(true);
    seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.play(120.0);
    while (r.e->transport().ppq() < 4.3 * 0.25) // 0.3 step after step 5's line
        r.blocks(1);
    r.events(EngineEvent::Kind::RecordedHit);
    r.all.clear();
    noteIn(r, 0, 55, 80);
    noteIn(r, 0, 72, 100);
    r.blocks(stepsAt120(2.0));
    noteIn(r, 0, 55, 0);
    r.blocks(stepsAt120(1.0));
    noteIn(r, 0, 72, 0);
    r.blocks(2);
    auto hits = r.events(EngineEvent::Kind::RecordedHit);
    REQUIRE(hits.size() == 2);
    std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.semitones < b.semitones; });
    const int semis[] = {-5, 12}, vels[] = {80, 100};
    for (std::size_t i = 0; i < hits.size(); ++i)
    {
        CHECK(hits[i].origin == EngineEvent::kOriginMidi);
        CHECK(hits[i].pitched);
        CHECK(hits[i].semitones == semis[i]);
        CHECK(hits[i].value == vels[i]);
        CHECK(hits[i].track == 0);
        CHECK(hits[i].step == 4);
    }
    auto lengths = r.events(EngineEvent::Kind::RecordedLength);
    REQUIRE(lengths.size() == 2);
    std::sort(lengths.begin(), lengths.end(), [](const auto& a, const auto& b) { return a.amount < b.amount; });
    CHECK(lengths[0].amount == Catch::Approx(2.0).margin(0.05));
    CHECK(lengths[1].amount == Catch::Approx(3.0).margin(0.05));
}

TEST_CASE("recording: a pad held on a note track reports how long it was held; a SAMPLE track's pad reports none",
          "[midi-in-tracks][record]")
{
    const auto type = GENERATE(TrackType::Plugin, TrackType::Midi, TrackType::Sample);
    CAPTURE(static_cast<int>(type));
    Rig r;
    r.setType(0, type);
    if (type != TrackType::Sample) // what ParamApply gives a note track (a sample track has no LENGTH)
        r.e->sequencer().setGateSteps(0, 0, engine::midi_rt::TxTrack {}.length);
    auto& seq = r.e->sequencer();
    seq.setRecordArmed(true);
    seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.play(120.0);
    while (r.e->transport().ppq() < 4.0 * 0.25) // step 5's line
        r.blocks(1);
    r.events(EngineEvent::Kind::RecordedHit);
    r.all.clear();
    const auto pad = [&](int velocity) {
        engine::notes::LiveNote n; // as the panel's pads post it (PadTriggers, Performer)
        n.pad = 0;
        n.track = 0;
        n.velocity = static_cast<std::uint8_t>(velocity);
        REQUIRE(r.e->router().pushLive(n));
    };
    pad(90);
    r.blocks(stepsAt120(2.5));
    pad(0); // the pad lifts
    r.blocks(2);
    const auto hits = r.events(EngineEvent::Kind::RecordedHit);
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].origin == EngineEvent::kOriginLive);
    CHECK(hits[0].value == 90);
    const auto lengths = r.events(EngineEvent::Kind::RecordedLength);
    if (type == TrackType::Sample)
    {
        CHECK(lengths.empty());
        return;
    }
    REQUIRE(lengths.size() == 1);
    CHECK(lengths[0].origin == EngineEvent::kOriginLive); // a pad's (domain::Recorder keeps it on a PLUGIN track)
    CHECK(lengths[0].track == 0);
    CHECK(lengths[0].step == hits[0].step);
    CHECK(lengths[0].scene == 0);
    CHECK(lengths[0].pattern == 0);
    CHECK(lengths[0].amount == Catch::Approx(2.5).margin(0.1));
}

TEST_CASE("feedback guard: a sustain pedal's lift the unit also sent still reaches a PLUGIN track; its press does not",
          "[midi-echo][keyboard]")
{
    const int value = GENERATE(0, 127);
    CAPTURE(value);
    Rig r;
    engine::midi_rt::TxTrack tx;
    tx.ccActive[0] = true; // CC1 P3: CC 64 with each trigger, on CH2
    tx.ccNumber[0] = 64;
    tx.ccValue[0] = static_cast<std::uint8_t>(value);
    midiTrack(r, 1, tx);
    r.setType(5, TrackType::Plugin);
    r.midi().setInChannel(5, 2); // a PLUGIN track listening where track 2 sends
    r.press(1);
    r.blocks(2);
    const auto out = r.sent(0xB0); // with the track's bank select
    const auto pedal = [&](const auto& m) { return m.bytes[1] == 64 && m.bytes[2] == value; };
    REQUIRE(std::any_of(out.begin(), out.end(), pedal));
    r.clear();
    cc(r, 1, 64, value); // the same message comes back in (a synth's soft THRU), or the keyboard's pedal sends it
    r.blocks(2);
    CHECK(r.midi().stats().echoes == 1);
    const auto got = r.heard(5);
    if (value == 0) // a lift only ends sound: taken
    {
        REQUIRE(got.size() == 1);
        CHECK(got[0].e.kind == NoteKind::Cc);
        CHECK(got[0].e.key == 64);
        CHECK(got[0].e.value == 0);
    }
    else
        CHECK(got.empty());
}

TEST_CASE("MIDI IN: eight layered sample tracks cannot leave a later GATE hit without a key-up", "[midi-recovery]")
{
    Rig r;
    for (int t = 0; t < base::kTracks; ++t)
        r.midi().setInChannel(t, t > 0 && t <= 8 ? 5 : 0);
    r.e->router().setTrackParam(0, 0, engine::notes::TrackField::TriggerMode,
                                static_cast<float>(model::TriggerMode::Gate));
    for (int key = 48; key < 56; ++key)
    {
        noteIn(r, 4, key);
        r.blocks(1);
    }
    for (int t = 1; t <= 8; ++t)
        REQUIRE(ons(r, t).size() == 8);
    r.clear();
    noteIn(r, 0, 0); // note 0 directly triggers the first track
    r.blocks(1);
    noteIn(r, 0, 0, 0);
    r.blocks(2);
    CAPTURE(r.heard(0).size(), ons(r, 0).size());
    CHECK(r.heard(0).empty()); // no slot for its key-up
    r.clear();
    noteIn(r, 4, 48, 0);
    r.blocks(1);
    noteIn(r, 0, 0);
    r.blocks(1);
    noteIn(r, 0, 0, 0);
    r.blocks(2);
    const auto pair = r.heard(0);
    REQUIRE(pair.size() == 2);
    CHECK(pair[0].e.kind == NoteKind::On);
    CHECK(pair[1].e.kind == NoteKind::Off);
    CHECK(pair[0].e.noteId == pair[1].e.noteId);
}
