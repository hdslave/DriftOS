// Appendix A contract tests (plan Appendix A, P8 exit criterion): one test case per row of the normative tables, named
// after the row. A.1 rows whose storage is the model's (project / machine settings) check the model's default and
// the engine's behaviour for the setting; A.2 rows check the routing of midi/Merge; A.3 / A.4 drive the engine.
#include "MidiRig.h"
#include "dsp/SampleBuffer.h"
#include "engine/bridge/ParamApply.h"
#include "midi/Merge.h"
#include "midi/Profiles.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>

using engine::midi_rt::Enable;
using engine::midi_rt::SyncSource;
using engine::notes::NoteKind;
using engine::notes::NoteSource;
using model::TrackType;
using miditest::Rig;

namespace
{
constexpr double kRate = base::kEngineRate;
constexpr int kBlock = engine::kBlockFrames;

std::vector<miditest::Heard> ons(const Rig& r, int track)
{
    std::vector<miditest::Heard> v;
    for (const auto& h : r.heard(track))
        if (h.e.kind == NoteKind::On && h.e.source == NoteSource::Midi)
            v.push_back(h);
    return v;
}
int countMidiOns(const Rig& r)
{
    int n = 0;
    for (const auto& h : r.notes)
        n += h.e.kind == NoteKind::On && h.e.source == NoteSource::Midi ? 1 : 0;
    return n;
}
std::vector<engine::EngineEvent> paramEvents(Rig& r, params::ParamId id)
{
    std::vector<engine::EngineEvent> v;
    for (const auto& e : r.events(engine::EngineEvent::Kind::MidiParam))
        if (e.value == static_cast<int>(id))
            v.push_back(e);
    return v;
}
// A MIDI track on `track` (type MIDI, transmit values `tx` in scene 0).
void midiTrack(Rig& r, int track, const engine::midi_rt::TxTrack& tx = {}, TrackType type = TrackType::Midi)
{
    r.setType(track, type);
    r.midi().setTrack(0, track, tx);
}
void cc(Rig& r, int ch, int number, int value, int port = 0)
{
    r.in(r.frame() + 1, {static_cast<std::uint8_t>(0xB0 | ch), static_cast<std::uint8_t>(number),
                         static_cast<std::uint8_t>(value)},
         port);
}
void noteIn(Rig& r, int ch, int key, int vel = 100, int port = 0, int at = 1)
{
    r.in(r.frame() + at, {static_cast<std::uint8_t>((vel > 0 ? 0x90 : 0x80) | ch), static_cast<std::uint8_t>(key),
                          static_cast<std::uint8_t>(vel)},
         port);
}
void rt(Rig& r, std::uint8_t b, int port = 0) { r.in(r.frame() + 1, {b}, port); }
// The sent CCs of port 0 other than bank select (CC0 / CC32 go out with the bank / program).
std::vector<miditest::Sent> ccsSent(const Rig& r)
{
    std::vector<miditest::Sent> v;
    for (const auto& s : r.sent(0xB0))
        if (s.bytes[1] != 0 && s.bytes[1] != 32)
            v.push_back(s);
    return v;
}
} // namespace

// ============================================================================ A.1 Setting scope

TEST_CASE("A.1 MIDI IN: CLOCK, START/STOP/CONTINUE, NOTE/CC, SONG POSITION enable / disable")
{
    const model::MidiSettings defaults {};
    CHECK(defaults.input.clock);
    CHECK(defaults.input.startStop);
    CHECK(defaults.input.noteCc);
    CHECK(defaults.input.songPosition);
    {
        Rig r; // NOTE/CC off: notes and CCs are not received
        r.midi().setEnable(false, Enable::NoteCc, false);
        noteIn(r, 0, 0);
        cc(r, 0, 7, 10);
        r.blocks(2);
        CHECK(countMidiOns(r) == 0);
        CHECK(paramEvents(r, params::ParamId::TrackVolume).empty());
    }
    {
        Rig r; // CLOCK off: the DIN clock is not followed
        r.midi().setSyncSource(SyncSource::DinMidi);
        r.midi().setEnable(false, Enable::Clock, false);
        r.blocks(1);
        CHECK_FALSE(r.midi().following());
        rt(r, 0xF8);
        r.blocks(2);
        CHECK(r.midi().stats().ticksIn == 0);
    }
    {
        Rig r; // START/STOP/CONTINUE off: FA is ignored
        r.midi().setEnable(false, Enable::StartStop, false);
        rt(r, 0xFA);
        r.blocks(3);
        CHECK_FALSE(r.e->transport().playing());
    }
    {
        Rig r; // SONG POSITION off: F2 is ignored
        r.midi().setEnable(false, Enable::SongPosition, false);
        r.in(r.frame() + 1, {0xF2, 16, 0});
        r.blocks(3);
        CHECK(r.e->transport().ppq() == 0.0);
    }
}

TEST_CASE("A.1 MIDI IN CHANNEL MAPPING: per track OFF / CH1-16, several tracks per channel")
{
    const model::MidiSettings defaults {};
    for (int t = 0; t < base::kTracks; ++t)
        CHECK(defaults.input.channels[static_cast<std::size_t>(t)] == t + 1);
    Rig r;
    r.midi().setInChannel(3, 1); // tracks 1 and 4 on CH1
    r.midi().setInChannel(1, 0); // track 2 OFF
    noteIn(r, 0, 60);
    noteIn(r, 1, 60); // CH2: track 2 is OFF
    r.blocks(2);
    CHECK(ons(r, 0).size() == 1);
    CHECK(ons(r, 3).size() == 1);
    CHECK(ons(r, 1).empty());
    CHECK(countMidiOns(r) == 2);
}

TEST_CASE("A.1 CHANNEL MAPPING RESET (IN / OUT): track n -> CH n")
{
    Rig r;
    for (int t = 0; t < base::kTracks; ++t)
    {
        CHECK(r.midi().inChannel(t) == t + 1);
        CHECK(r.midi().outChannel(t) == t + 1);
    }
    r.midi().setInChannel(5, 9);
    r.midi().setOutChannel(5, 9);
    const model::MidiSettings reset {}; // the reset writes the defaults; the engine takes them like any mapping
    for (int t = 0; t < base::kTracks; ++t)
    {
        r.midi().setInChannel(t, reset.input.channels[static_cast<std::size_t>(t)]);
        r.midi().setOutChannel(t, reset.output.channels[static_cast<std::size_t>(t)]);
    }
    CHECK(r.midi().inChannel(5) == 6);
    CHECK(r.midi().outChannel(5) == 6);
}

TEST_CASE("A.1 MIDI OUT enables: CLOCK, START/STOP/CONTINUE, NOTE/CC, SONG POSITION")
{
    const model::MidiSettings defaults {};
    CHECK(defaults.output.clock);
    CHECK(defaults.output.noteCc);
    {
        Rig r;
        midiTrack(r, 0);
        r.midi().setEnable(true, Enable::NoteCc, false);
        r.press(0);
        r.blocks(2);
        CHECK(r.sent(0x90).empty());
    }
    {
        Rig r;
        r.midi().setEnable(true, Enable::Clock, false);
        r.midi().setEnable(true, Enable::StartStop, false);
        r.play();
        r.blocks(200);
        CHECK(r.sent(0xF8).empty());
        CHECK(r.sent(0xFA).empty());
    }
    {
        Rig r;
        r.midi().setEnable(true, Enable::SongPosition, false);
        r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Locate, 4.0});
        r.blocks(2);
        CHECK(r.sent(0xF2).empty());
        r.midi().setEnable(true, Enable::SongPosition, true);
        r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Locate, 8.0});
        r.blocks(2);
        CHECK(r.sent(0xF2).size() == 1);
    }
}

TEST_CASE("A.1 MIDI OUT channel per track: CH1-16 (TRACK MENU > SELECT CH)")
{
    Rig r;
    midiTrack(r, 2);
    r.midi().setOutChannel(2, 10);
    r.press(2);
    r.blocks(1);
    const auto on = r.sent(0x90);
    REQUIRE(on.size() == 1);
    CHECK(on[0].bytes[0] == 0x99);
    r.midi().setOutChannel(2, 0); // no OFF: clamped to CH1
    CHECK(r.midi().outChannel(2) == 1);
}

TEST_CASE("A.1 SYNC SOURCE SELECT: INTERNAL / PRO DJ LINK / DIN MIDI / USB MIDI")
{
    Rig r;
    r.blocks(1);
    CHECK_FALSE(r.midi().following()); // INTERNAL: F8 is not followed
    rt(r, 0xF8);
    r.blocks(2);
    CHECK(r.midi().stats().ticksIn == 0);
    r.midi().setSyncSource(SyncSource::DinMidi);
    r.blocks(1);
    CHECK(r.midi().following());
    CHECK(r.midi().syncPort() == 0);
    rt(r, 0xF8, 1); // USB port: not the sync source
    rt(r, 0xF8, 0);
    r.blocks(2);
    CHECK(r.midi().stats().ticksIn == 1);
    r.midi().setSyncSource(SyncSource::UsbMidi);
    r.blocks(1);
    CHECK(r.midi().syncPort() == 1);
    rt(r, 0xF8, 1);
    r.blocks(2);
    CHECK(r.midi().stats().ticksIn == 2);
    CHECK(r.midi().follower().ticks() == 1); // the follower starts over on a source change
    r.midi().setSyncSource(SyncSource::ProDjLink);
    r.blocks(1);
    CHECK_FALSE(r.midi().following());
    CHECK(r.midi().followingGrid());
}

TEST_CASE("A.1 MIDI OUT MODE (DIN): OUT / OUT+MIDI IN / OUT+USB IN / THRU (MIDI IN) / THRU (USB IN)")
{
    using midi::DinOutMode;
    // The unit's output reaches the engine's unit ports only (setUnitOutPorts from route()).
    for (const auto mode : {DinOutMode::Out, DinOutMode::OutMidiIn, DinOutMode::OutUsbIn, DinOutMode::ThruMidiIn,
                            DinOutMode::ThruUsbIn})
    {
        const auto routing = midi::route(mode, midi::UsbOutMode::Out, 0, 1, true);
        Rig r;
        r.midi().setUnitOutPorts(routing.unitOut);
        midiTrack(r, 0);
        r.press(0);
        r.blocks(1);
        const bool thru = mode == DinOutMode::ThruMidiIn || mode == DinOutMode::ThruUsbIn;
        CHECK(r.sent(0x90, 0).size() == (thru ? 0u : 1u));
        CHECK(r.sent(0x90, 1).size() == 1);
    }
}

TEST_CASE("A.1 MIDI OUT MODE (USB): OUT / OUT+MIDI IN")
{
    for (const auto mode : {midi::UsbOutMode::Out, midi::UsbOutMode::OutMidiIn})
    {
        const auto routing = midi::route(midi::DinOutMode::Out, mode, 0, 1, true);
        CHECK((routing.unitOut & 2u) != 0);
        CHECK(routing.from[1] == (mode == midi::UsbOutMode::OutMidiIn ? 1u : 0u));
    }
}

TEST_CASE("A.1 PRO DJ LINK SYNC SETTING: BPM / BEAT / BAR SYNC")
{
    using engine::midi_rt::BeatGrid;
    const double nsPerFrame = 1.0e9 / kRate;
    for (const auto mode : {BeatGrid::Bpm, BeatGrid::Beat, BeatGrid::Bar})
    {
        Rig r;
        r.midi().setSyncSource(SyncSource::ProDjLink);
        r.play(120.0);
        r.blocks(10);
        // The master: 128 BPM, a beat at frame 20,000 that is beat 3 of its bar.
        const double beatFrame = 20000.0;
        BeatGrid g;
        g.valid = true;
        g.beatNs = static_cast<std::int64_t>(beatFrame * nsPerFrame);
        g.beatInBar = 3;
        g.bpm = 128.0;
        g.mode = mode;
        r.midi().setBeatGrid(g);
        r.blocks(static_cast<int>(2.0 * kRate / kBlock));
        INFO("mode " << static_cast<int>(mode));
        CHECK(std::fabs(r.e->transport().effectiveBpm() - 128.0) < 0.5);
        const double F = static_cast<double>(r.frame());
        const double master = 2.0 + (F - beatFrame) * 128.0 / (60.0 * kRate); // quarters since bar start
        const double ppq = r.e->transport().ppq();
        const auto off = [](double a, double period) { return std::fabs(std::remainder(a, period)); };
        if (mode == BeatGrid::Bpm)
            CHECK(off(ppq - master, 1.0) > 0.01); // tempo only: the phase is where it was
        else if (mode == BeatGrid::Beat)
            CHECK(off(ppq - master, 1.0) < 0.002);
        else
            CHECK(off(ppq - master, 4.0) < 0.002);
    }
}

TEST_CASE("A.1 MASTER PLAYER 1-4 / AUTO; RESET (nudge)")
{
    // NUDGE while following is a persistent phase offset; RESET clears it (the master player choice is sync/'s,
    // tests/unit/sync).
    using engine::midi_rt::BeatGrid;
    Rig r;
    r.midi().setSyncSource(SyncSource::ProDjLink);
    r.play(120.0);
    BeatGrid g;
    g.valid = true;
    g.beatNs = 0;
    g.bpm = 120.0;
    g.mode = BeatGrid::Beat;
    r.midi().setBeatGrid(g);
    r.blocks(200);
    const auto phase = [&] { return std::remainder(r.e->transport().ppq() - static_cast<double>(r.frame()) * 2.0 / kRate, 1.0); };
    CHECK(std::fabs(phase()) < 0.002);
    r.e->transport().setNudge(1);
    r.blocks(100);
    r.e->transport().setNudge(0);
    CHECK(r.midi().nudgeOffset() > 0.005); // 100 blocks at +3 %: 0.0087 quarters
    r.blocks(200);
    CHECK(std::fabs(phase() - r.midi().nudgeOffset()) < 0.002); // the offset is kept
    r.midi().resetNudge();
    CHECK(r.midi().nudgeOffset() == 0.0);
    r.blocks(400);
    CHECK(std::fabs(phase()) < 0.002);
}

TEST_CASE("A.1 TOUCH STRIP PITCH RANGE: 2 / 4 / 12 semitones (also PB RX range)")
{
    for (const int semis : {2, 4, 12})
    {
        Rig r;
        r.e->ribbon().setPitchRange(-100 * semis, 100 * semis);
        r.in(r.frame() + 1, {0xE0, 0x7F, 0x7F}); // full up on CH1
        r.blocks(2);
        const float c = engine::mod::pitchOffsetCents(
            r.e->matrix().contribution(0, params::ParamId::PlaybackPitch, engine::mod::ModSource::PitchBend));
        CHECK(std::fabs(c - 100.0f * static_cast<float>(semis)) < 1.0f);
    }
}

TEST_CASE("A.1 PATTERN QUANTIZE: STEP / BAR / PATTERN governs the CC32 timing")
{
    Rig r;
    r.e->switcher().setUnit(model::QuantizeUnit::Bar);
    r.play(120.0);
    r.blocks(20); // ~0.03 quarters into bar 1
    cc(r, 0, 0, 2);
    r.blocks(10);
    cc(r, 0, 32, 3);
    r.blocks(2);
    CHECK(r.e->switcher().state().scene == 0);
    CHECK(r.e->switcher().state().pendingScene == 1);
    CHECK(r.e->switcher().state().pendingPattern == 2);
    r.blocks(static_cast<int>(4 * 0.5 * kRate / kBlock)); // past the bar line
    CHECK(r.e->switcher().state().scene == 1);
    CHECK(r.e->switcher().state().pattern == 2);
}

TEST_CASE("A.1 MidiTrackData, ScaleSettingMidi: per scene x track")
{
    Rig r;
    engine::midi_rt::TxTrack a, b;
    a.notes[0] = 50;
    b.notes[0] = 70;
    r.setType(0, TrackType::Midi, 0);
    r.setType(0, TrackType::Midi, 1);
    r.midi().setTrack(0, 0, a);
    r.midi().setTrack(1, 0, b);
    r.press(0);
    r.blocks(1);
    r.e->switcher().request(1, 0); // stopped: immediate
    r.blocks(2);
    REQUIRE(r.e->router().scene() == 1);
    r.press(0);
    r.blocks(1);
    const auto on = r.sent(0x90);
    REQUIRE(on.size() == 2);
    CHECK(on[0].bytes[1] == 50);
    CHECK(on[1].bytes[1] == 70);
}

TEST_CASE("A.1 TRANSPOSE: -24..+24 per scene x track, added to a MIDI track's sequencer notes")
{
    Rig r;
    midiTrack(r, 0);
    r.e->router().setTrackParam(0, 0, engine::notes::TrackField::Transpose, 5.0f);
    r.press(0, 0, 100, NoteSource::Sequencer);
    r.blocks(1);
    const auto on = r.sent(0x90);
    REQUIRE(on.size() == 1);
    CHECK(on[0].bytes[1] == 65);
}

// ============================================================================ A.2 Output routing

TEST_CASE("A.2 DIN jack: unit / unit + DIN IN / unit + USB IN / DIN IN only (hardware) / USB IN only (software)")
{
    using midi::DinOutMode;
    struct Row
    {
        DinOutMode mode;
        bool unit;
        std::uint32_t from;
        bool thru, hardware;
    };
    for (const Row row : {Row {DinOutMode::Out, true, 0u, false, false}, Row {DinOutMode::OutMidiIn, true, 1u, false, false},
                          Row {DinOutMode::OutUsbIn, true, 2u, false, false},
                          Row {DinOutMode::ThruMidiIn, false, 0u, true, true},
                          Row {DinOutMode::ThruUsbIn, false, 2u, true, false}})
    {
        const auto r = midi::route(row.mode, midi::UsbOutMode::Out, 0, 1, true);
        CHECK(((r.unitOut & 1u) != 0) == row.unit);
        CHECK(r.from[0] == row.from);
        CHECK(((r.thru & 1u) != 0) == row.thru);
        CHECK(r.hardwareThru == row.hardware);
    }
}

TEST_CASE("A.2 USB-B jack: unit / unit + DIN IN")
{
    CHECK(midi::route(midi::DinOutMode::Out, midi::UsbOutMode::Out, 0, 1, true).from[1] == 0u);
    CHECK(midi::route(midi::DinOutMode::Out, midi::UsbOutMode::OutMidiIn, 0, 1, true).from[1] == 1u);
}

TEST_CASE("A.2 v2 additions: SysEx atomic, incoming realtime filtered while our clock / S/S/C is out, FE passed")
{
    midi::OwnOutput own {true, true, true};
    for (std::uint8_t s : {0xF8, 0xFA, 0xFB, 0xFC, 0xF2})
        CHECK_FALSE(midi::mergePasses(s, own));
    CHECK(midi::mergePasses(0xFE, own));
    CHECK(midi::mergePasses(0xF0, own)); // SysEx: forwarded (atomically, midi::Writer; tests/unit/midi/test_writer)
}

// ============================================================================ A.3 Receive

TEST_CASE("A.3 Note 0-15, any channel: trigger TRACK n+1")
{
    Rig r;
    noteIn(r, 7, 4);  // CH8, note 4 → track 5
    noteIn(r, 0, 15); // CH1, note 15 → track 16
    r.blocks(2);
    REQUIRE(ons(r, 4).size() == 1);
    CHECK(ons(r, 4)[0].e.semitones == 0);
    CHECK(ons(r, 15).size() == 1);
    CHECK(countMidiOns(r) == 2);
    Rig m; // MIDI / AS-1 tracks never receive notes
    m.setType(4, TrackType::Midi);
    noteIn(m, 0, 4);
    m.blocks(2);
    CHECK(ons(m, 4).empty());
}

TEST_CASE("A.3 Note 24-72, mapped channel: PITCH = note - 48 (+/-24, M.TMP and TWO BAND +/-12)")
{
    Rig r;
    noteIn(r, 0, 72);
    noteIn(r, 0, 24, 100, 0, 2);
    noteIn(r, 0, 23, 100, 0, 3); // outside: ignored
    noteIn(r, 0, 73, 100, 0, 4);
    r.blocks(2);
    const auto v = ons(r, 0);
    REQUIRE(v.size() == 2);
    CHECK(v[0].e.semitones == 24);
    CHECK(v[1].e.semitones == -24);
    CHECK(countMidiOns(r) == 2);
    for (const auto mode : {model::StretchMode::MasterTempo, model::StretchMode::TwoBand})
    {
        REQUIRE(engine::bridge::applyParam(*r.e, params::ParamId::PlaybackStretch,
                                           base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                                           static_cast<float>(mode)));
        r.clear();
        noteIn(r, 0, 72);
        noteIn(r, 0, 24, 100, 0, 2);
        r.blocks(2);
        const auto pitched = ons(r, 0);
        REQUIRE(pitched.size() == 2);
        CHECK(pitched[0].e.semitones == 12);
        CHECK(pitched[1].e.semitones == -12);
    }
}

TEST_CASE("A.3 Note Off, mapped/any: releases the voices of the same (port, ch, note)")
{
    Rig r;
    r.midi().setInChannel(3, 1);
    noteIn(r, 0, 60);
    r.blocks(2);
    REQUIRE(countMidiOns(r) == 2);
    r.clear();
    noteIn(r, 0, 60, 0, 1); // another port: not ours
    noteIn(r, 0, 61, 0);    // another key
    r.blocks(2);
    CHECK(r.notes.empty());
    noteIn(r, 0, 60, 0); // Note On velocity 0 = Off
    r.blocks(2);
    int offs = 0;
    for (const auto& h : r.notes)
        offs += h.e.kind == NoteKind::Off ? 1 : 0;
    CHECK(offs == 2);
    CHECK(r.heard(0).size() == 1);
    CHECK(r.heard(3).size() == 1);
}

namespace
{
void checkCcRow(std::initializer_list<std::pair<int, params::ParamId>> row)
{
    for (const auto& [number, id] : row)
    {
        INFO("CC " << number);
        const auto* spec = params::forMidiCc(number);
        REQUIRE(spec != nullptr);
        CHECK(spec->id == id);
        if (spec->type == params::ParamType::Frames)
            continue; // over the sample: the next test
        Rig r;
        cc(r, 0, number, 100);
        r.blocks(2);
        const auto ev = paramEvents(r, id);
        REQUIRE(ev.size() == 1);
        CHECK(ev[0].track == 0);
        CHECK(ev[0].amount == static_cast<float>(spec->fromMidi(100)));
        // THRU tracks receive CCs too; MIDI tracks do not.
        Rig t;
        t.setType(0, TrackType::Thru);
        t.setType(1, TrackType::Midi);
        t.midi().setInChannel(1, 1);
        cc(t, 0, number, 100);
        t.blocks(2);
        const auto evt = paramEvents(t, id);
        REQUIRE(evt.size() == 1);
        CHECK(evt[0].track == 0);
    }
}
} // namespace

TEST_CASE("A.3 CC 7 / 10 / 14 / 15 / 16 / 17 / 18: Volume / Pan / Time stretch / Loop / Trigger mode / Send / Mute")
{
    using P = params::ParamId;
    checkCcRow({{7, P::TrackVolume}, {10, P::TrackPan}, {14, P::PlaybackStretch}, {15, P::PlaybackLoop},
                {16, P::TrackTriggerMode}, {17, P::SendAmount}, {18, P::TrackMute}});
}

TEST_CASE("A.3 CC 20 / 21 / 22 / 23: Pitch / Start / Loop start / Length")
{
    using P = params::ParamId;
    checkCcRow({{20, P::PlaybackPitch}, {21, P::PlaybackStart}, {22, P::PlaybackLoopStart}, {23, P::PlaybackLength}});
    Rig r; // START / LOOP START / LENGTH run over the track's sample: no sample, nothing to move
    cc(r, 0, 21, 64);
    r.blocks(2);
    CHECK(paramEvents(r, params::ParamId::PlaybackStart).empty());
}

TEST_CASE("A.3 CC 26 / 27 / 28 / 29: Velocity / Attack / Hold / Release")
{
    using P = params::ParamId;
    checkCcRow({{26, P::EnvVelocity}, {27, P::EnvAttack}, {28, P::EnvHold}, {29, P::EnvRelease}});
}

TEST_CASE("A.3 CC 46-51 / 63-68: FX1 knob 1-6 / FX2 knob 1-6")
{
    Rig r;
    const int fx1 = engine::fxbank::insertSlot(0, 0), fx2 = engine::fxbank::insertSlot(0, 1);
    r.e->setFxType(0, fx1, 0);
    r.e->setFxType(0, fx2, 1);
    cc(r, 0, 46, 127);
    cc(r, 0, 68, 0);
    cc(r, 0, 51, 127);
    r.blocks(2);
    CHECK(r.e->fxScene(0).slot[static_cast<std::size_t>(fx1)].params[0] == 1.0f);
    CHECK(r.e->fxScene(0).slot[static_cast<std::size_t>(fx1)].params[base::kKnobs - 1] == 1.0f);
    CHECK(r.e->fxScene(0).slot[static_cast<std::size_t>(fx2)].params[base::kKnobs - 1] == 0.0f);
    const auto ev = r.events(engine::EngineEvent::Kind::MidiParam);
    REQUIRE(ev.size() == 3);
    CHECK(ev[0].value == static_cast<int>(params::ParamId::Fx1P1));
    CHECK(ev[1].value == static_cast<int>(params::ParamId::Fx1P1) + 2 * base::kKnobs - 1);
    Rig off; // an Off slot ignores its knobs
    cc(off, 0, 46, 127);
    off.blocks(2);
    CHECK(off.events(engine::EngineEvent::Kind::MidiParam).empty());
}

TEST_CASE("MIDI channel and poly pressure follow held notes on their input port", "[midi]")
{
    Rig r;
    noteIn(r, 0, 48);
    noteIn(r, 0, 50);
    r.blocks(2);
    r.in(r.frame() + 1, {0xD0, 43}, 0);
    r.blocks(2);
    CHECK(r.e->router().padPressure()[0] == 43);
    r.in(r.frame() + 1, {0xA0, 48, 92}, 1);
    r.blocks(2);
    CHECK(r.e->router().padPressure()[0] == 43);
    r.in(r.frame() + 1, {0xA0, 48, 92}, 0);
    r.blocks(2);
    CHECK(r.e->router().padPressure()[0] == 92);
    noteIn(r, 0, 48, 0);
    r.blocks(2);
    CHECK(r.e->router().padPressure()[0] == 43);
    cc(r, 0, 123, 0);
    r.blocks(2);
    CHECK(r.e->router().padPressure()[0] == 0);
    r.in(r.frame() + 1, {0xD0, 108}, 0);
    r.blocks(2);
    CHECK(r.e->router().padPressure()[0] == 0);
    noteIn(r, 0, 50);
    r.blocks(2);
    r.in(r.frame() + 1, {0xD0, 108}, 0);
    r.blocks(2);
    CHECK(r.e->router().padPressure()[0] == 108);
}

TEST_CASE("MIDI CC 110–115 control the third insert only", "[midi]")
{
    Rig r;
    const int slot = engine::fxbank::insertSlot(0, 2);
    r.e->setFxType(0, slot, 0);
    cc(r, 0, 109, 1);
    cc(r, 0, 110, 127);
    cc(r, 0, 115, 32);
    cc(r, 0, 116, 1);
    r.blocks(2);
    CHECK(r.e->fxScene(0).slot[static_cast<std::size_t>(slot)].params[0] == 1.0f);
    CHECK(r.e->fxScene(0).slot[static_cast<std::size_t>(slot)].params[base::kKnobs - 1] == 32.0f / 127.0f);
    CHECK(paramEvents(r, params::ParamId::Fx3P1).size() == 1);
    CHECK(paramEvents(r, params::ParamId::Fx3P6).size() == 1);
}

TEST_CASE("A.3 CC 54 / 55 / 56: Offset / Retrigger count / Retrigger speed")
{
    using P = params::ParamId;
    checkCcRow({{54, P::SeqOffset}, {55, P::SeqRetriggerCount}, {56, P::SeqRetriggerSpeed}});
}

TEST_CASE("A.3 CC 60 / 61 / 62: LFO speed / depth / phase offset")
{
    using P = params::ParamId;
    checkCcRow({{60, P::LfoSpeed}, {61, P::LfoDepth}, {62, P::LfoPhase}});
}

TEST_CASE("A.3 CC 0 then CC 32, any channel: select scene / pattern")
{
    {
        Rig r; // stopped: immediate; ≥ 16 → 16; any channel
        cc(r, 9, 0, 3);
        r.blocks(1);
        cc(r, 4, 32, 100);
        r.blocks(3);
        CHECK(r.e->switcher().state().scene == 2);
        CHECK(r.e->switcher().state().pattern == base::kPatterns - 1);
    }
    {
        Rig r; // 0 is ignored
        cc(r, 0, 0, 0);
        r.blocks(1);
        cc(r, 0, 32, 0);
        r.blocks(3);
        CHECK(r.e->switcher().state().scene == 0);
        CHECK(r.e->switcher().state().pattern == 0);
    }
    {
        Rig r; // other MIDI is ignored while the CC0 waits; ending notes pass
        cc(r, 0, 0, 2);
        r.blocks(1);
        noteIn(r, 0, 5);
        r.blocks(2);
        CHECK(countMidiOns(r) == 0);
        cc(r, 0, 32, 1);
        r.blocks(2);
        CHECK(r.e->switcher().state().scene == 1);
        noteIn(r, 0, 5);
        r.blocks(2);
        CHECK(countMidiOns(r) == 1);
    }
    {
        Rig r; // a pending CC0 times out after 1 s
        cc(r, 0, 0, 2);
        r.blocks(static_cast<int>(1.1 * kRate / kBlock));
        noteIn(r, 0, 5);
        r.blocks(2);
        CHECK(countMidiOns(r) == 1);
    }
    {
        Rig r; // disabled while SAMPLING / EDIT is open
        r.e->sampling().setScreenOpen(true);
        cc(r, 0, 0, 2);
        r.blocks(1);
        cc(r, 0, 32, 2);
        r.blocks(3);
        CHECK(r.e->switcher().state().scene == 0);
        r.e->sampling().setScreenOpen(false);
        r.e->switcher().setSwitchable(false);
        cc(r, 0, 0, 2);
        r.blocks(1);
        cc(r, 0, 32, 2);
        r.blocks(3);
        CHECK(r.e->switcher().state().scene == 0);
    }
}

TEST_CASE("A.3 CC 123 (and 120, v2), mapped: ALL NOTE OFF of the channel's tracks")
{
    for (const int number : {123, 120})
    {
        Rig r;
        r.setType(1, TrackType::Thru);
        r.midi().setInChannel(1, 1);
        cc(r, 0, number, 0);
        r.blocks(2);
        int allOff = 0;
        for (const auto& h : r.notes)
            allOff += h.e.kind == NoteKind::AllOff ? 1 : 0;
        CHECK(allOff == 2);
        CHECK(r.heard(0).size() == 1);
        CHECK(r.heard(1).size() == 1);
    }
}

TEST_CASE("A.3 Pitch bend, mapped: strip PITCH mode only, R(v-8192)/8191 up, R(8192-v)/8192 down, SAMPLE only")
{
    Rig r;
    r.e->ribbon().setPitchRange(-200, 200);
    r.setType(1, TrackType::Midi);
    r.midi().setInChannel(1, 1);
    const auto cents = [&](int t) {
        return engine::mod::pitchOffsetCents(
            r.e->matrix().contribution(t, params::ParamId::PlaybackPitch, engine::mod::ModSource::PitchBend));
    };
    r.in(r.frame() + 1, {0xE0, 0x00, 0x00}); // v = 0: −R
    r.blocks(2);
    CHECK(std::fabs(cents(0) + 200.0f) < 0.5f);
    CHECK(cents(1) == 0.0f);
    r.in(r.frame() + 1, {0xE0, 0x00, 0x60}); // v = 12288: R · 4096 / 8191
    r.blocks(2);
    CHECK(std::fabs(cents(0) - 200.0f * 4096.0f / 8191.0f) < 0.5f);
    r.e->ribbon().setMode(engine::mod::Ribbon::Mode::Repeat); // leaving PITCH releases the bend
    r.in(r.frame() + 1, {0xE0, 0x7F, 0x7F});
    r.blocks(2);
    CHECK(cents(0) == 0.0f); // not PITCH: ignored
}

TEST_CASE("A.3 Program change and SysEx are ignored, pressure without held notes is inert")
{
    Rig r;
    r.in(r.frame() + 1, {0xC0, 5});
    r.in(r.frame() + 1, {0xD0, 64});
    r.in(r.frame() + 1, {0xA0, 60, 64});
    r.blocks(2);
    CHECK(r.notes.empty());
    CHECK(r.events(engine::EngineEvent::Kind::MidiParam).empty());
    CHECK(r.midi().stats().ignored == 1);
    CHECK(r.e->router().padPressure()[0] == 0);
    // SysEx never reaches the engine: the hub carries 1–3 byte messages (midi::Parser hands SysEx to the merge only).
    STATIC_REQUIRE(sizeof(engine::midi_rt::MidiInEvent::bytes) == 3);
}

TEST_CASE("A.3 F8, sync port: only from the selected SYNC SOURCE port and with IN CLOCK")
{
    Rig r;
    r.midi().setSyncSource(SyncSource::DinMidi);
    for (int i = 0; i < 3; ++i)
    {
        rt(r, 0xF8, 0);
        rt(r, 0xF8, 2);
        r.blocks(20);
    }
    CHECK(r.midi().stats().ticksIn == 3);
}

TEST_CASE("A.3 FA / FB / FC: with IN START/STOP/CONTINUE")
{
    Rig r;
    rt(r, 0xFA);
    r.blocks(2);
    CHECK(r.e->transport().playing());
    r.blocks(100);
    rt(r, 0xFC);
    r.blocks(2);
    CHECK_FALSE(r.e->transport().playing());
    const double at = r.e->transport().ppq();
    CHECK(at > 0.0);
    rt(r, 0xFB);
    r.blocks(2);
    CHECK(r.e->transport().playing());
    CHECK(r.e->transport().ppq() > at);
    rt(r, 0xFA); // Start while playing: from the top
    r.blocks(2);
    CHECK(r.e->transport().playing());
    CHECK(r.e->transport().ppq() < at);
}

TEST_CASE("A.3 F2: with IN SONG POSITION; playback position from SPP")
{
    Rig r;
    r.in(r.frame() + 1, {0xF2, 0x10, 0x01}); // 144 sixteenths = quarter 36
    r.blocks(2);
    CHECK(r.e->transport().ppq() == 36.0);
    rt(r, 0xFB);
    r.blocks(2);
    CHECK(r.e->transport().playing());
    CHECK(r.e->transport().ppq() > 36.0);
}

// ============================================================================ A.4 Transmit

TEST_CASE("A.4 NOTE: C0-B9 (0-119), default C5 (60), a step's NOTE lock")
{
    Rig r;
    midiTrack(r, 0);
    CHECK(r.midi().track(0, 0).notes[0] == 60);
    r.press(0, 5);
    r.blocks(1);
    auto on = r.sent(0x90);
    REQUIRE(on.size() == 1);
    CHECK(on[0].bytes[1] == 60);
    CHECK(on[0].frame == 5);
    std::array<float, model::kLockSlotCount> values {};
    values[static_cast<std::size_t>(model::LockSlot::MidiNote)] = 72.0f;
    engine::notes::LockSet locks;
    locks.mask = 1ull << static_cast<int>(model::LockSlot::MidiNote);
    locks.values = values.data();
    engine::notes::NoteEvent n;
    n.track = 0;
    n.velocity = 100;
    n.source = NoteSource::Sequencer;
    n.locks = &locks;
    r.e->router().push(n);
    r.blocks(1);
    on = r.sent(0x90);
    REQUIRE(on.size() == 2);
    CHECK(on[1].bytes[1] == 72);
    REQUIRE(r.midi().setTrackParam(0, 0, params::ParamId::MidiNote, 200.0f));
    CHECK(r.midi().track(0, 0).notes[0] == 119);
}

TEST_CASE("MIDI SCALE reports the selected track's sequenced pitches", "[scale-lamps]")
{
    Rig r;
    const auto type = GENERATE(TrackType::Midi, TrackType::As1);
    const int output = GENERATE(0, 1, 2);
    auto tx = engine::midi_rt::TxTrack {};
    tx.notes = {60, 3, 18, 0};
    midiTrack(r, 0, tx, type);
    midiTrack(r, 1);
    if (output == 1)
        r.midi().setUnitOutPorts(0);
    else if (output == 2)
        r.midi().setEnable(true, Enable::NoteCc, false);
    auto& router = r.e->router();
    router.setPadMode(engine::notes::PadMode::Scale);

    using model::LockSlot;
    std::array<float, static_cast<std::size_t>(LockSlot::Count_)> values {};
    values[static_cast<std::size_t>(LockSlot::MidiNote)] = 64.0f;
    const engine::notes::LockSet locks {std::uint64_t {1} << static_cast<int>(LockSlot::MidiNote), values.data()};
    engine::notes::NoteEvent step;
    step.kind = NoteKind::Half;
    step.source = NoteSource::Sequencer;
    step.velocity = 100;
    step.locks = &locks;
    REQUIRE(router.push(step));
    r.press(1, 0, 100, NoteSource::Sequencer);
    r.blocks(1);
    const auto& hits = r.midi().scalePadHits();
    CHECK(hits.scene == 0);
    CHECK(hits.track == 0);
    CHECK(hits.blocks[0] == 0); // the other track's note
    CHECK(hits.blocks[4] == 1); // the step lock, note 64
    CHECK(hits.blocks[7] == (type == TrackType::Midi ? 1 : 0)); // a chord tone, absent on AS-1
    const auto sent = r.sent(0x90);
    if (output == 0)
    {
        REQUIRE(sent.size() == (type == TrackType::Midi ? 4 : 2));
        CHECK(sent[0].bytes[1] == 64);
    }
    else
        CHECK(sent.empty());

    engine::AudioIO io;
    io.frames = kBlock;
    r.e->process(io);
    const auto feed = r.e->uiFeed();
    CHECK(feed.scalePads.track == 0);
    CHECK(feed.scalePads.blocks[4] == 1); // short hits survive subsequent blocks until the UI reads them
    router.setTrackParam(0, 0, engine::notes::TrackField::MidiScaleDegreeOffset, 4.0f);
    r.blocks(1);
    CHECK(hits.blocks[4] == 0);
    REQUIRE(router.push(step));
    r.blocks(1);
    CHECK(hits.blocks[0] == r.e->blocks()); // note 64 moved from pad 5 to pad 1
    const auto lastHit = hits.blocks[0];
    auto silent = locks;
    silent.set(static_cast<int>(LockSlot::MidiVelocity)); // explicit OFF, including the chord
    step.locks = &silent;
    REQUIRE(router.push(step));
    r.blocks(1);
    CHECK(hits.blocks[0] == lastHit);
    router.setSelected(1);
    r.press(1, 0, 100, NoteSource::Retrigger);
    r.blocks(1);
    CHECK(hits.track == 1);
    CHECK(hits.blocks[0] == r.e->blocks());
    router.setPadMode(engine::notes::PadMode::Play);
    r.blocks(1);
    CHECK(hits.track == -1);
}

TEST_CASE("PLUGIN tracks flash the SCALE pads of their sequenced notes, on a DRUM MAP each drum its own", "[scale-lamps]")
{
    using model::LockSlot;
    Rig r;
    auto tx = engine::midi_rt::TxTrack {};
    tx.notes = {60, 0, 0, 0};
    midiTrack(r, 0, tx, TrackType::Plugin);
    auto& router = r.e->router();
    router.setPadMode(engine::notes::PadMode::Scale);
    std::array<float, static_cast<std::size_t>(LockSlot::Count_)> values {};
    engine::notes::LockSet locks {0, values.data()};
    locks.set(static_cast<int>(LockSlot::MidiNote));
    locks.set(static_cast<int>(LockSlot::MidiVelocity)); // 0: a plug-in's notes do not read it
    const auto& hits = r.midi().scalePadHits();
    const auto play = [&](int note, NoteSource source) {
        values[static_cast<std::size_t>(LockSlot::MidiNote)] = static_cast<float>(note);
        engine::notes::NoteEvent step;
        step.kind = NoteKind::On;
        step.source = source;
        step.velocity = 100;
        step.locks = &locks;
        REQUIRE(router.push(step));
        r.blocks(1);
        std::uint32_t pads = 0;
        for (int pad = 0; pad < base::kPads; ++pad)
            if (hits.blocks[static_cast<std::size_t>(pad)] == r.e->blocks())
                pads |= 1u << pad;
        return pads;
    };
    CHECK(play(64, NoteSource::Sequencer) == 1u << 4); // CHROMATIC from 60
    CHECK(play(64, NoteSource::Pad) == 0);             // a live note is the finger's
    router.setTrackParam(0, 0, engine::notes::TrackField::MidiScaleType, static_cast<float>(model::scales::kDrumMap));
    for (int pad = 0; pad < base::kPads; ++pad)
        router.setDrumNote(0, 0, pad, 36 + pad);
    CHECK(play(40, NoteSource::Sequencer) == 1u << 4);
    CHECK(play(51, NoteSource::Retrigger) == 1u << 15);
    CHECK(play(60, NoteSource::Sequencer) == 0);
}

TEST_CASE("sample SCALE flashes the pitches of sequenced sample notes", "[scale-lamps]")
{
    using engine::notes::PadMode;
    using engine::notes::TrackField;
    using engine::voice::PlaybackField;
    const std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> sample(
        dsp::allocateSampleBuffer(4096, 1, kRate));
    REQUIRE(sample);
    Rig r;
    auto& router = r.e->router();
    router.setPadMode(PadMode::Scale);
    router.setSelected(1);
    r.e->setPlaybackField(0, 1, PlaybackField::Pitch, -2.0f);
    const auto& hits = r.midi().scalePadHits();
    const auto last = [&](int pad) { return hits.blocks[static_cast<std::size_t>(pad)]; };
    r.press(1, 0, 100, NoteSource::Sequencer);
    r.blocks(1);
    CHECK(last(0) == 0); // no sample loaded

    dsp::retain(sample.get()); // the engine owns the slot reference
    r.e->setSample(0, 1, sample.get());
    r.press(1, 0, 100, NoteSource::Sequencer);
    r.blocks(1);
    CHECK(hits.track == 1);
    CHECK(last(0) == r.e->blocks()); // the track's base pitch

    std::array<float, model::kLockSlotCount> values {};
    std::array<std::uint8_t, model::kLockSlotCount> changes {};
    const auto pitch = static_cast<std::size_t>(model::LockSlot::Pitch);
    values[pitch] = 2;
    changes[pitch] = static_cast<std::uint8_t>(model::LockChange::Hold);
    const engine::notes::LockSet locks {std::uint64_t {1} << pitch, values.data(), changes.data()};
    engine::notes::NoteEvent step;
    step.track = 1;
    step.velocity = 100;
    step.source = NoteSource::Sequencer;
    step.locks = &locks;
    REQUIRE(router.push(step));
    r.blocks(1);
    CHECK(last(4) == r.e->blocks()); // locked pitch +2 st is four semitones above the track
    r.press(1, 0, 100, NoteSource::Retrigger);
    r.blocks(1);
    CHECK(last(4) == r.e->blocks()); // lock with HOLD still applies
    r.press(1, 0, 100, NoteSource::Sequencer, NoteKind::Half);
    r.blocks(1);
    CHECK(last(4) == r.e->blocks()); // HALF flashes the note already sounding

    const auto flash = last(4);
    r.press(1);
    r.blocks(1);
    CHECK(last(4) == flash); // live hits are handled by the surface

    router.setTrackParam(0, 1, TrackField::KeyShift, 1.0f);
    r.press(1, 0, 100, NoteSource::Sequencer);
    r.blocks(1);
    CHECK(last(4) == 0);
    CHECK(last(3) == r.e->blocks());
    engine::AudioIO io;
    io.frames = kBlock;
    r.e->process(io);
    CHECK(r.e->uiFeed().scalePads.blocks[3] == last(3));

    router.setSelected(0);
    r.blocks(1);
    CHECK(hits.track == 0);
    CHECK(last(3) == 0);
    router.setPadMode(PadMode::Play);
    r.blocks(1);
    CHECK(hits.track == -1);
}

TEST_CASE("A.4 VELOCITY: OFF, 1-127, default 100; OFF = the pad / step velocity")
{
    Rig r;
    midiTrack(r, 0);
    r.press(0, 0, 40);
    r.blocks(1);
    engine::midi_rt::TxTrack off;
    off.velocity = 0;
    r.midi().setTrack(0, 0, off);
    r.press(0, 0, 40);
    r.blocks(1);
    const auto on = r.sent(0x90);
    REQUIRE(on.size() == 2);
    CHECK(on[0].bytes[2] == 100);
    CHECK(on[1].bytes[2] == 40);

    off.velocity = 94;
    r.midi().setTrack(0, 0, off);
    using model::LockSlot;
    std::array<float, static_cast<std::size_t>(LockSlot::Count_)> values {};
    values[static_cast<std::size_t>(LockSlot::MidiVelocity)] = 14.0f;
    const engine::notes::LockSet locks {std::uint64_t {1} << static_cast<int>(LockSlot::MidiVelocity), values.data()};
    engine::notes::NoteEvent step;
    step.kind = NoteKind::Half;
    step.source = NoteSource::Sequencer;
    step.velocity = 127;
    step.locks = &locks;
    REQUIRE(r.e->router().push(step));
    r.blocks(1);
    const auto locked = r.sent(0x90);
    REQUIRE(locked.size() == 3);
    CHECK(locked.back().bytes[2] == 14);
}

TEST_CASE("A.4 LENGTH: 0.25-64 STEP, default 1, the gate -> its paired Note Off")
{
    for (const float steps : {1.0f, 0.25f, 4.0f})
    {
        Rig r;
        engine::midi_rt::TxTrack tx;
        tx.length = steps;
        midiTrack(r, 0, tx);
        r.e->transport().setTempo(120.0);
        r.press(0, 3);
        r.blocks(static_cast<int>(static_cast<double>(steps) * 0.125 * kRate / kBlock) + 3);
        const auto on = r.sent(0x90), offs = r.sent(0x80);
        REQUIRE(on.size() == 1);
        REQUIRE(offs.size() == 1);
        CHECK(offs[0].bytes[1] == on[0].bytes[1]);
        // Rounded down: a note never outlasts its steps, so its off comes before the next step's note.
        CHECK(offs[0].frame - on[0].frame == static_cast<std::int64_t>(static_cast<double>(steps) * 0.125 * kRate));
    }
}

TEST_CASE("A.4 NOTE2-4: -127..OFF..+127 relative, default OFF, not on AS-1")
{
    engine::midi_rt::TxTrack tx;
    tx.notes = {60, 4, 7, 0};
    {
        Rig r;
        midiTrack(r, 0, tx);
        r.press(0);
        r.blocks(1);
        const auto on = r.sent(0x90);
        REQUIRE(on.size() == 3);
        CHECK(on[0].bytes[1] == 60);
        CHECK(on[1].bytes[1] == 64);
        CHECK(on[2].bytes[1] == 67);
    }
    {
        Rig r;
        midiTrack(r, 0, tx, TrackType::As1);
        r.press(0);
        r.blocks(1);
        const auto on = r.sent(0x90);
        REQUIRE(on.size() == 1);
        CHECK(on[0].bytes[1] == 60);
    }
    {
        Rig r; // two of NOTE…NOTE4 on one key: sent once
        engine::midi_rt::TxTrack same;
        same.notes = {60, 12, 12, 0};
        midiTrack(r, 0, same);
        r.press(0);
        r.blocks(1);
        CHECK(r.sent(0x90).size() == 2);
    }
}

TEST_CASE("A.4 CC1 P1 / P2: Pitch Bend / After Touch (fixed), value 0, ACTIVE off; sent with each trigger when ACTIVE")
{
    Rig r;
    engine::midi_rt::TxTrack tx;
    midiTrack(r, 0, tx);
    r.press(0);
    r.blocks(1);
    CHECK(r.sent(0xE0).empty());
    CHECK(r.sent(0xD0).empty());
    tx.pitchBendActive = tx.aftertouchActive = true;
    tx.pitchBend = 100;
    tx.aftertouch = 33;
    r.midi().setTrack(0, 0, tx);
    const std::int64_t when = r.frame() + 7;
    r.press(0, 7);
    r.press(0, 30);
    r.blocks(1);
    const auto pb = r.sent(0xE0), at = r.sent(0xD0);
    REQUIRE(pb.size() == 2); // EVERY TRIGGER (the manual)
    CHECK((pb[0].bytes[1] | pb[0].bytes[2] << 7) == 8192 + 100);
    REQUIRE(at.size() == 2);
    CHECK(at[0].bytes[1] == 33);
    CHECK(pb[0].frame == when);
    // Before the trigger's note on the same frame.
    std::size_t iPb = 0, iOn = 0;
    for (std::size_t i = 0; i < r.out.size(); ++i)
        if (r.out[i].port == 0 && r.out[i].frame == when)
        {
            if ((r.out[i].bytes[0] & 0xF0) == 0xE0)
                iPb = i;
            if ((r.out[i].bytes[0] & 0xF0) == 0x90)
                iOn = i;
        }
    CHECK(iPb < iOn);
}

TEST_CASE("Drum Map pads send one assigned absolute note regardless of the MIDI root or chord", "[drum-map]")
{
    Rig r;
    engine::midi_rt::TxTrack tx;
    tx.notes[0] = 72;
    tx.notes[1] = 4;
    midiTrack(r, 0, tx);
    r.e->router().setPadMode(engine::notes::PadMode::Scale);
    r.e->router().setTrackParam(0, 0, engine::notes::TrackField::MidiScaleType,
                               static_cast<float>(model::scales::kDrumMap));
    r.e->router().setDrumNote(0, 0, 2, 49);
    engine::notes::LiveNote pad;
    pad.pad = 2;
    pad.velocity = 100;
    REQUIRE(r.e->router().pushLive(pad));
    r.blocks(1);
    const auto on = r.sent(0x90);
    REQUIRE(on.size() == 1);
    CHECK(on[0].bytes[1] == 49);
    r.clear();
    pad.pad = 3;
    r.e->router().setDrumNote(0, 0, pad.pad, model::scales::kDrumOff);
    REQUIRE(r.e->router().pushLive(pad));
    r.blocks(1);
    CHECK(r.sent(0x90).empty());

    r.e->router().setDrumNote(0, 0, 2, 72);
    r.press(0, 0, 100, NoteSource::Sequencer);
    r.blocks(1);
    const auto& lights = r.midi().scalePadHits().blocks;
    CHECK(lights[2] == r.e->blocks());
    CHECK(lights[3] == 0);
}

TEST_CASE("live pad aftertouch sends channel or poly pressure and clears on lift", "[pad-aftertouch]")
{
    Rig r;
    engine::midi_rt::TxTrack tx;
    tx.notes[0] = 71;
    tx.notes[1] = 4;
    const bool poly = GENERATE(false, true);
    tx.padAftertouchMode = poly ? 2 : 1;
    midiTrack(r, 0, tx);
    engine::notes::LiveNote pad;
    pad.pad = 0;
    pad.velocity = 100;
    REQUIRE(r.e->router().pushLive(pad));
    r.blocks(1);
    REQUIRE(r.sent(0x90).size() == 2);
    REQUIRE(r.midi().setTrackParam(0, 0, params::ParamId::MidiNote, 84));
    r.clear();
    pad.pressure = true;
    pad.velocity = 76;
    REQUIRE(r.e->router().pushLive(pad));
    r.blocks(1);
    if (poly)
    {
        const auto out = r.sent(0xA0);
        REQUIRE(out.size() == 2);
        CHECK(out[0].bytes == std::vector<std::uint8_t>{0xA0, 71, 76});
        CHECK(out[1].bytes == std::vector<std::uint8_t>{0xA0, 75, 76});
    }
    else
    {
        const auto out = r.sent(0xD0);
        REQUIRE(out.size() == 1);
        CHECK(out[0].bytes == std::vector<std::uint8_t>{0xD0, 76});
    }
    r.clear();
    pad.pressure = false;
    pad.velocity = 0;
    REQUIRE(r.e->router().pushLive(pad));
    r.blocks(1);
    const auto released = r.sent(poly ? 0xA0 : 0xD0);
    REQUIRE(released.size() == (poly ? 2 : 1));
    for (const auto& message : released)
        CHECK(message.bytes.back() == 0);
}

TEST_CASE("pad channel pressure clears once at stop and resumes after idle blocks", "[pad-aftertouch]")
{
    Rig r;
    engine::midi_rt::TxTrack tx;
    tx.notes[0] = 71;
    tx.padAftertouchMode = 1;
    midiTrack(r, 0, tx);
    for (int pass = 0; pass < 2; ++pass)
    {
        CAPTURE(pass);
        r.play();
        r.blocks(4);
        r.clear();
        engine::notes::LiveNote pad;
        pad.pad = 0;
        pad.velocity = 100;
        REQUIRE(r.e->router().pushLive(pad));
        r.blocks(1);
        pad.pressure = true;
        pad.velocity = 76;
        REQUIRE(r.e->router().pushLive(pad));
        r.blocks(1);
        const auto pressed = r.sent(0xD0);
        REQUIRE(pressed.size() == 1);
        CHECK(pressed[0].bytes.back() == 76);
        r.clear();
        r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 0.0});
        r.blocks(4);
        const auto released = r.sent(0xD0);
        REQUIRE(released.size() == 1);
        CHECK(released[0].bytes.back() == 0);
        pad.pressure = false;
        pad.velocity = 0;
        r.e->router().pushLive(pad);
        r.blocks(1);
    }
}

TEST_CASE("AT ATTACK and AT RELEASE ease the pad pressure sent, back to 0 after the lift",
          "[pad-aftertouch][aftertouch]")
{
    Rig r;
    engine::midi_rt::TxTrack tx;
    tx.notes[0] = 71;
    const bool poly = GENERATE(false, true);
    tx.padAftertouchMode = poly ? 2 : 1;
    tx.length = 4.0f; // the note outlasts the release
    midiTrack(r, 0, tx);
    r.e->pressureFollow().setAttackMs(10.0f);
    r.e->pressureFollow().setReleaseMs(25.0f);
    engine::notes::LiveNote pad;
    pad.pad = 0;
    pad.velocity = 100;
    REQUIRE(r.e->router().pushLive(pad));
    r.blocks(1);
    r.clear();
    pad.pressure = true;
    pad.velocity = 76;
    REQUIRE(r.e->router().pushLive(pad));
    const std::uint8_t status = poly ? 0xA0 : 0xD0;
    r.blocks(1);
    auto out = r.sent(status);
    REQUIRE(out.size() == 1);
    CHECK(out[0].bytes.back() > 0);
    CHECK(out[0].bytes.back() < 76); // eased in
    r.blocks(60); // ≈ 87 ms: the last half step snaps to the value
    out = r.sent(status);
    REQUIRE(! out.empty());
    CHECK(out.back().bytes.back() == 76);
    for (std::size_t i = 1; i < out.size(); ++i)
        CHECK(out[i].bytes.back() > out[i - 1].bytes.back());
    r.clear();
    pad.pressure = false;
    pad.velocity = 0;
    REQUIRE(r.e->router().pushLive(pad));
    r.blocks(1);
    out = r.sent(status);
    REQUIRE(out.size() == 1);
    CHECK(out[0].bytes.back() > 0); // gliding back, not at once
    r.blocks(12);                   // ≈ 17 ms: 76 of 127 at full scale per 25 ms
    out = r.sent(status);
    REQUIRE(out.size() > 2);
    CHECK(out.back().bytes.back() == 0);
    r.clear();
    r.blocks(4);
    CHECK(r.sent(status).empty());
}

TEST_CASE("AT ATTACK / AT RELEASE turned on while a pad is pressed ease on from the pressure already sent",
          "[pad-aftertouch][aftertouch]")
{
    Rig r;
    engine::midi_rt::TxTrack tx;
    tx.notes[0] = 71;
    const bool poly = GENERATE(false, true);
    const bool lift = GENERATE(false, true); // the next event: a lighter press, or the lift
    tx.padAftertouchMode = poly ? 2 : 1;
    tx.length = 4.0f;
    midiTrack(r, 0, tx);
    engine::notes::LiveNote pad;
    pad.pad = 0;
    pad.velocity = 100;
    REQUIRE(r.e->router().pushLive(pad));
    r.blocks(1);
    pad.pressure = true;
    pad.velocity = 100;
    REQUIRE(r.e->router().pushLive(pad));
    r.blocks(1);
    const std::uint8_t status = poly ? 0xA0 : 0xD0;
    auto out = r.sent(status);
    REQUIRE(! out.empty());
    REQUIRE(out.back().bytes.back() == 100); // both times OFF: sent as it came
    r.e->pressureFollow().setAttackMs(10.0f);
    r.e->pressureFollow().setReleaseMs(25.0f);
    r.clear();
    pad.pressure = ! lift;
    pad.velocity = lift ? 0 : 40;
    REQUIRE(r.e->router().pushLive(pad));
    r.blocks(1);
    out = r.sent(status);
    REQUIRE(out.size() == 1);
    CHECK(out[0].bytes.back() > 80); // gliding down from 100, not dropping to 0 and rising again
    CHECK(out[0].bytes.back() < 100);
    r.blocks(40);
    out = r.sent(status);
    REQUIRE(out.size() > 2);
    for (std::size_t i = 1; i < out.size(); ++i)
        CHECK(out[i].bytes.back() < out[i - 1].bytes.back());
    CHECK(out.back().bytes.back() == (lift ? 0 : 40));
}

TEST_CASE("MIDI and AS-1 stop sounding notes on mute or solo exclusion", "[midi-mute]")
{
    Rig r;
    const bool solo = GENERATE(false, true);
    const bool as1 = GENERATE(false, true);
    engine::midi_rt::TxTrack tx;
    midiTrack(r, 0, tx, as1 ? TrackType::As1 : TrackType::Midi);
    midiTrack(r, 1, tx);
    r.press(0);
    r.press(1);
    r.blocks(1);
    REQUIRE(r.sent(0x90).size() == 2);
    r.clear();
    auto& mixer = r.e->mixer();
    const int changedTrack = solo ? 1 : 0;
    auto strip = mixer.strip(0, changedTrack);
    strip.solo = solo;
    strip.mute = ! solo;
    mixer.setStrip(0, changedTrack, strip, 0);
    r.press(0);
    r.blocks(1);
    CHECK(r.sent(0x90).empty());
    const auto off = r.sent(0x80);
    REQUIRE(off.size() == 1);
    CHECK(off.front().bytes[0] == 0x80);
    r.clear();
    r.press(0);
    r.blocks(1);
    CHECK(r.sent(0x90).empty());
    CHECK(r.sent(0x80).empty());
    strip.solo = strip.mute = false;
    mixer.setStrip(0, changedTrack, strip, 0);
    r.press(0);
    r.blocks(1);
    REQUIRE(r.sent(0x90).size() == 1);
}

TEST_CASE("A.4 CC1 P3-6: CC 7 / 1 / 2 / 10 (MIDI); 70 / 71 / 78 / 79 (AS-1)")
{
    Rig r;
    engine::midi_rt::TxTrack tx;
    tx.ccActive[0] = tx.ccActive[3] = true;
    tx.ccValue[0] = 90;
    tx.ccValue[3] = 20;
    midiTrack(r, 0, tx);
    r.press(0);
    r.blocks(1);
    auto ccs = ccsSent(r);
    REQUIRE(ccs.size() == 2);
    CHECK(ccs[0].bytes[1] == 7);
    CHECK(ccs[0].bytes[2] == 90);
    CHECK(ccs[1].bytes[1] == 10);
    tx.cc1Bypass = true; // bypassed: not sent
    r.midi().setTrack(0, 0, tx);
    r.clear();
    r.press(0);
    r.blocks(1);
    CHECK(ccsSent(r).empty());
    const auto as1 = midi::defaultsFor(midi::toraizAs1());
    CHECK(as1.ccNumber[0] == 70);
    CHECK(as1.ccNumber[3] == 79);
}

TEST_CASE("A.4 CC2 P1-6: CC 71-76 (MIDI); 47 / 54 / 50 / 51 / 52 / 53 (AS-1)")
{
    Rig r;
    engine::midi_rt::TxTrack tx;
    for (int i = 4; i < engine::midi_rt::kCcSlots; ++i)
        tx.ccActive[static_cast<std::size_t>(i)] = true;
    midiTrack(r, 0, tx);
    r.midi().setCcResend(engine::midi_rt::CcResend::OnChange); // ours: a repeat is skipped
    r.press(0);
    r.blocks(1);
    r.press(0);
    r.blocks(1);
    const auto ccs = ccsSent(r);
    REQUIRE(ccs.size() == static_cast<std::size_t>(base::kKnobs));
    for (int k = 0; k < base::kKnobs; ++k)
        CHECK(ccs[static_cast<std::size_t>(k)].bytes[1] == 71 + k);
    const auto as1 = midi::defaultsFor(midi::toraizAs1());
    CHECK(as1.ccNumber[4] == 47);
    CHECK(as1.ccNumber[5] == 54);
}

TEST_CASE("CC3 and CC4 send 7-bit controls, complete 14-bit pairs and addressed NRPN", "[cc3-cc4]")
{
    using Mode = model::MidiControlMode;
    using params::ParamId;
    Rig r;
    model::MidiTrack track;
    track.cc3[0] = {Mode::Cc7, 17, 73, true};
    track.cc3[1] = {Mode::Cc14, 21, 8191, true};
    track.cc4[5] = {Mode::Nrpn, 1030, 291, true};
    midiTrack(r, 0, engine::midi_rt::txTrackOf(track));
    REQUIRE(r.midi().setTrackParam(0, 0, ParamId::Cc3P2Value, 8193));
    r.midi().setCcResend(engine::midi_rt::CcResend::OnChange);
    r.press(0);
    r.blocks(1);

    const std::array<std::array<int, 2>, 7> expected {{{17, 73}, {21, 64}, {53, 1}, {99, 8}, {98, 6}, {6, 2}, {38, 35}}};
    const auto controllers = ccsSent(r);
    REQUIRE(controllers.size() == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i)
    {
        CHECK(controllers[i].bytes[1] == expected[i][0]);
        CHECK(controllers[i].bytes[2] == expected[i][1]);
    }

    r.clear();
    r.press(0);
    r.blocks(1);
    REQUIRE(ccsSent(r).size() == 4); // NRPN still sends its address and data
    REQUIRE(r.midi().setTrackParam(0, 0, ParamId::MidiCc4Bypass, 1));
    r.clear();
    r.press(0);
    r.blocks(1);
    CHECK(ccsSent(r).empty());
}

TEST_CASE("A.4 BANK MSB / LSB / PROG: CC0, CC32, PC on confirm, type change, scene change, first Start; AS-1 NRPN")
{
    {
        Rig r; // generic MIDI: CC0, CC32, PC on the first block of a MIDI track (project load)
        engine::midi_rt::TxTrack tx;
        tx.bankMsb = 1;
        tx.bankLsb = 2;
        tx.program = 3;
        midiTrack(r, 0, tx);
        r.blocks(1);
        auto ccs = r.sent(0xB0);
        REQUIRE(ccs.size() == 2);
        CHECK((ccs[0].bytes[1] == 0 && ccs[0].bytes[2] == 1));
        CHECK((ccs[1].bytes[1] == 32 && ccs[1].bytes[2] == 2));
        auto pc = r.sent(0xC0);
        REQUIRE(pc.size() == 1);
        CHECK(pc[0].bytes[1] == 3);
        r.blocks(5);
        CHECK(r.sent(0xC0).size() == 1); // not repeated
        r.midi().requestBankProgram();   // the popup's confirm / a type change
        r.blocks(1);
        CHECK(r.sent(0xC0).size() == 2);
        r.play();
        r.blocks(1);
        CHECK(r.sent(0xC0).size() == 3); // the first Start
        r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
        r.blocks(1);
        r.play();
        r.blocks(1);
        CHECK(r.sent(0xC0).size() == 3); // not every Start
    }
    {
        Rig r; // AS-1: the NRPN 1030 = 1 preamble first
        engine::midi_rt::TxTrack tx;
        tx.bankLsb = 7; // F3
        tx.program = 41;
        midiTrack(r, 0, tx, TrackType::As1);
        r.blocks(1);
        const auto ccs = r.sent(0xB0);
        REQUIRE(ccs.size() == 6);
        const int expect[6][2] = {{99, 8}, {98, 6}, {6, 0}, {38, 1}, {0, 0}, {32, 7}}; // lint-ok: the message rows
        for (std::size_t i = 0; i < ccs.size(); ++i)
        {
            CHECK(ccs[i].bytes[1] == expect[i][0]);
            CHECK(ccs[i].bytes[2] == expect[i][1]);
        }
        REQUIRE(r.sent(0xC0).size() == 1);
        CHECK(r.sent(0xC0)[0].bytes[1] == 41);
        char name[8];
        midi::as1BankName(7, name, sizeof name);
        CHECK(std::string(name) == "F3");
    }
}

TEST_CASE("Pattern bank and program are sent at the quantized switch before the first note", "[midi-program-scope]")
{
    const auto type = GENERATE(TrackType::Midi, TrackType::As1);
    using Unit = model::QuantizeUnit;
    const auto unit = GENERATE(Unit::Off, Unit::Step, Unit::Beat, Unit::Bar, Unit::Pattern);
    model::Pattern pattern;
    pattern.midiPrograms[0] = {.bankLsb = 7, .program = 41};
    pattern.cells[0][0].trig = model::Trig::Full;
    const std::unique_ptr<const engine::seq::PatternData, decltype(&engine::seq::destroyPattern)> data(
        engine::seq::buildPattern(pattern), &engine::seq::destroyPattern);
    Rig r;
    engine::midi_rt::TxTrack tx;
    tx.bankLsb = 2;
    tx.program = 3;
    midiTrack(r, 0, tx, type);
    r.e->sequencer().install(0, 1, data.get());
    r.e->switcher().setUnit(unit);
    r.e->switcher().setPatternLength(0, 0, 4);
    r.blocks(1);
    r.clear();

    r.e->switcher().request(0, 1);
    r.blocks(1);
    CHECK(r.sent(0xc0).empty()); // scene mode ignores same-scene pattern changes
    r.midi().setProgramPerPattern(true);
    r.blocks(1);
    REQUIRE(r.sent(0xc0).size() == 1);
    CHECK(r.sent(0xc0).front().bytes[1] == 41);

    r.clear();
    r.e->switcher().request(0, 0);
    r.blocks(1);
    REQUIRE(r.sent(0xc0).size() == 1);
    CHECK(r.sent(0xc0).front().bytes[1] == 3); // pattern 1 inherits the scene's values
    const int framesToSwitch = unit == Unit::Off ? kBlock : unit == Unit::Step ? 5512 : 22050;
    const auto boundary = r.frame() + framesToSwitch;
    r.play();
    r.blocks(1);
    r.clear();
    r.e->switcher().request(0, 1);
    while (r.frame() <= boundary)
        r.blocks(1);
    for (int port : {0, 1})
    {
        const auto pcs = r.sent(0xc0, port);
        REQUIRE(pcs.size() == 1);
        CHECK(pcs.front().frame == boundary);
        CHECK(pcs.front().bytes[1] == 41);
        const auto ccs = r.sent(0xb0, port);
        REQUIRE(ccs.size() >= 2);
        CHECK(ccs.back().bytes == std::vector<std::uint8_t>{0xb0, 32, 7});
        CHECK(ccs.back().frame == boundary);
        const auto pc = std::find_if(r.out.begin(), r.out.end(), [=](const auto& e) {
            return e.port == port && e.bytes[0] == 0xc0;
        });
        const auto note = std::find_if(r.out.begin(), r.out.end(), [=](const auto& e) {
            return e.port == port && e.bytes[0] == 0x90;
        });
        REQUIRE(note != r.out.end());
        CHECK(note->frame == boundary);
        CHECK(pc < note);
    }
}

TEST_CASE("PLAY sends Start and the first clock, then the step's patch, then its notes and the mix",
          "[midi-program-scope][roll]")
{
    model::Pattern pattern;
    pattern.cells[0][0].trig = model::Trig::Full;
    pattern.setLock({0, 0, model::LockSlot::Note2, 7.0});
    pattern.setLock({0, 0, model::LockSlot::MidiBankMsb, 4.0});
    pattern.setLock({0, 0, model::LockSlot::MidiBankLsb, 9.0});
    pattern.setLock({0, 0, model::LockSlot::MidiProgram, 17.0});
    const std::unique_ptr<const engine::seq::PatternData, decltype(&engine::seq::destroyPattern)> data(
        engine::seq::buildPattern(pattern), &engine::seq::destroyPattern);
    Rig r;
    midiTrack(r, 0);
    REQUIRE(r.midi().setTrackParam(0, 0, params::ParamId::MidiMixVolume, 90));
    r.e->sequencer().install(0, 0, data.get());
    r.blocks(10); // the mix is out
    r.clear();
    r.play();
    r.blocks(1);
    std::vector<std::vector<std::uint8_t>> sent;
    for (const auto& s : r.out)
        if (s.port == 0 && s.bytes[0] != 0xF2) // where it starts from
            sent.push_back(s.bytes);
    using Bytes = std::vector<std::uint8_t>;
    REQUIRE(sent.size() == 8);
    CHECK(sent[0] == Bytes {0xFA});
    CHECK(sent[1] == Bytes {0xF8});
    CHECK(sent[2] == Bytes {0xB0, 0, 4});
    CHECK(sent[3] == Bytes {0xB0, 32, 9});
    CHECK(sent[4] == Bytes {0xC0, 17});
    CHECK(sent[5][0] == 0x90);
    CHECK(sent[6][0] == 0x90);
    CHECK(sent[7] == Bytes {0xB0, 7, 90}); // the new patch gets the track's volume again
    CHECK(r.sent(0xC0).size() == 1);
    r.e->sequencer().install(0, 0, nullptr);
}

TEST_CASE("A step's program lock on the downbeat replaces the pattern's recall: the synth loads one patch",
          "[midi-program-scope][roll]")
{
    model::Pattern pattern;
    pattern.midiPrograms[0] = {.bankLsb = 7, .program = 41};
    pattern.cells[0][0].trig = model::Trig::Full;
    pattern.setLock({0, 0, model::LockSlot::MidiBankMsb, 5.0});
    pattern.setLock({0, 0, model::LockSlot::MidiProgram, 19.0});
    const std::unique_ptr<const engine::seq::PatternData, decltype(&engine::seq::destroyPattern)> data(
        engine::seq::buildPattern(pattern), &engine::seq::destroyPattern);
    Rig r;
    midiTrack(r, 0);
    r.e->sequencer().install(0, 0, data.get());
    r.midi().setProgramPerPattern(true);
    r.blocks(1);
    r.clear();
    r.play();
    r.blocks(1);
    for (int port : {0, 1})
    {
        const auto pcs = r.sent(0xC0, port);
        REQUIRE(pcs.size() == 1);
        CHECK(pcs.front().bytes[1] == 19);
        const auto ccs = r.sent(0xB0, port);
        REQUIRE(ccs.size() >= 2);
        CHECK(ccs[0].bytes == std::vector<std::uint8_t> {0xB0, 0, 5});
        CHECK(ccs[1].bytes == std::vector<std::uint8_t> {0xB0, 32, 7}); // the pattern's
        REQUIRE(r.sent(0x90, port).size() == 1);
        CHECK(r.sent(0x90, port).front().frame == pcs.front().frame);
    }
    r.e->sequencer().install(0, 0, nullptr);
}

TEST_CASE("A patch that a step locks gets the track's mix again, once", "[midi-program-scope][midi-mix][roll]")
{
    model::Pattern pattern;
    pattern.length = 16;
    for (const std::uint8_t at : {4, 8})
    {
        pattern.cells[0][at].trig = model::Trig::Full;
        pattern.setLock({at, 0, model::LockSlot::MidiProgram, 17.0});
    }
    const std::unique_ptr<const engine::seq::PatternData, decltype(&engine::seq::destroyPattern)> data(
        engine::seq::buildPattern(pattern), &engine::seq::destroyPattern);
    Rig r;
    midiTrack(r, 0);
    REQUIRE(r.midi().setTrackParam(0, 0, params::ParamId::MidiMixVolume, 90));
    r.e->sequencer().install(0, 0, data.get());
    r.blocks(10);
    r.play();
    r.blocks(static_cast<int>(3.0 * 5512.5 / kBlock)); // the mix went out with PLAY
    r.clear();
    r.blocks(static_cast<int>(3.0 * 5512.5 / kBlock)); // step 5: another patch
    REQUIRE(r.sent(0xC0).size() == 1);
    REQUIRE(r.sent(0xB0).size() == 3); // its bank, then the volume
    CHECK(r.sent(0xB0).back().bytes == std::vector<std::uint8_t> {0xB0, 7, 90});
    r.clear();
    r.blocks(static_cast<int>(4.0 * 5512.5 / kBlock)); // step 9: the synth has it
    CHECK(r.sent(0x90).size() == 1);
    CHECK(r.sent(0xC0).empty());
    CHECK(r.sent(0xB0).empty());
    r.e->sequencer().install(0, 0, nullptr);
}

TEST_CASE("Without a patch lock the mix goes out before the notes that play with it", "[midi-program-scope][midi-mix]")
{
    model::Pattern pattern;
    pattern.cells[0][0].trig = model::Trig::Full;
    const std::unique_ptr<const engine::seq::PatternData, decltype(&engine::seq::destroyPattern)> data(
        engine::seq::buildPattern(pattern), &engine::seq::destroyPattern);
    Rig r;
    midiTrack(r, 0);
    r.midi().setProgramPerPattern(true); // PLAY recalls the patch, which resets its mix
    REQUIRE(r.midi().setTrackParam(0, 0, params::ParamId::MidiMixVolume, 90));
    r.e->sequencer().install(0, 0, data.get());
    r.blocks(10);
    r.clear();
    r.play();
    r.blocks(1);
    const auto at = [&](const std::vector<std::uint8_t>& start)
    {
        return std::find_if(r.out.begin(), r.out.end(),
                            [&](const auto& s)
                            {
                                return s.port == 0 && s.bytes.size() >= start.size() &&
                                       std::equal(start.begin(), start.end(), s.bytes.begin());
                            });
    };
    REQUIRE(at({0xB0, 7, 90}) != r.out.end());
    REQUIRE(at({0x90}) != r.out.end());
    CHECK(at({0xC0}) < at({0xB0, 7, 90}));
    CHECK(at({0xB0, 7, 90}) < at({0x90}));
    r.e->sequencer().install(0, 0, nullptr);
}

TEST_CASE("A patch lock at a recall reloads what the synth has only where the recall would",
          "[midi-program-scope][roll]")
{
    using Policy = engine::midi_rt::As1SceneProgram;
    const auto policy = GENERATE(Policy::Changed, Policy::Always, Policy::Hold);
    const auto type = GENERATE(TrackType::Midi, TrackType::As1);
    CAPTURE(policy, static_cast<int>(type));
    model::Pattern pattern;
    pattern.cells[0][0].trig = model::Trig::Full;
    pattern.setLock({0, 0, model::LockSlot::MidiProgram, 19.0});
    const std::unique_ptr<const engine::seq::PatternData, decltype(&engine::seq::destroyPattern)> data(
        engine::seq::buildPattern(pattern), &engine::seq::destroyPattern);
    Rig r;
    midiTrack(r, 0, {}, type);
    r.midi().setAs1SceneProgram(policy);
    r.midi().setProgramPerPattern(true);
    r.e->sequencer().install(0, 0, data.get());
    r.play();
    r.blocks(4);
    REQUIRE_FALSE(r.sent(0xC0).empty());
    CHECK(r.sent(0xC0).back().bytes[1] == 19);
    r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 0.0});
    r.blocks(4);
    r.clear();
    r.play();
    r.blocks(4);
    const bool reloads = type == TrackType::Midi || policy == Policy::Always;
    CHECK(r.sent(0xC0).size() == (reloads ? 1u : 0u));
    r.e->sequencer().install(0, 0, nullptr);
}

TEST_CASE("A patch a step chose while its track was muted goes out with the first note after it",
          "[midi-program-scope][roll]")
{
    model::Pattern pattern;
    for (const int s : {0, 2, 4, 6})
        pattern.cells[0][static_cast<std::size_t>(s)].trig = model::Trig::Full;
    pattern.setLock({2, 0, model::LockSlot::MidiProgram, 19.0});
    const std::unique_ptr<const engine::seq::PatternData, decltype(&engine::seq::destroyPattern)> data(
        engine::seq::buildPattern(pattern), &engine::seq::destroyPattern);
    Rig r;
    midiTrack(r, 0);
    r.e->sequencer().install(0, 0, data.get());
    const auto mute = [&](bool on) {
        auto strip = r.e->mixer().strip(0, 0);
        strip.mute = on;
        r.e->mixer().setStrip(0, 0, strip, 0);
    };
    const auto steps = [&](double n) { r.blocks(static_cast<int>(n * 5512.5 / kBlock)); };
    r.play();
    steps(1.0);
    mute(true);
    r.clear();
    steps(2.0); // step 3
    CHECK(r.sent(0xC0).empty());
    CHECK(r.sent(0x90).empty());
    mute(false);
    steps(1.5); // step 5, without a lock
    const auto pcs = r.sent(0xC0);
    REQUIRE(pcs.size() == 1);
    CHECK(pcs[0].bytes[1] == 19);
    REQUIRE_FALSE(r.sent(0x90).empty());
    CHECK(pcs[0].frame == r.sent(0x90).front().frame);
    r.clear();
    steps(2.0); // step 7: the synth has it
    CHECK(r.sent(0xC0).empty());
    r.e->sequencer().install(0, 0, nullptr);
}

TEST_CASE("A program lock holds until the next one, through the loop, and PLAY brings the track's own back",
          "[midi-program-scope][roll]")
{
    const auto type = GENERATE(TrackType::Midi, TrackType::As1);
    CAPTURE(static_cast<int>(type));
    model::Pattern pattern;
    pattern.length = 8;
    for (const int s : {0, 1, 2, 4, 5, 6, 7})
        pattern.cells[0][static_cast<std::size_t>(s)].trig = model::Trig::Full;
    pattern.cells[0][5].trig = model::Trig::Param; // sounds nothing: it selects nothing
    pattern.setLock({1, 0, model::LockSlot::MidiProgram, 19.0});
    pattern.setLock({2, 0, model::LockSlot::MidiProgram, 19.0});
    pattern.setLock({3, 0, model::LockSlot::MidiProgram, 60.0}); // a step without a trigger
    pattern.setLock({4, 0, model::LockSlot::MidiBankLsb, 5.0});  // the program it leaves free is the track's
    pattern.setLock({6, 0, model::LockSlot::MidiProgram, 20.0});
    const std::unique_ptr<const engine::seq::PatternData, decltype(&engine::seq::destroyPattern)> data(
        engine::seq::buildPattern(pattern), &engine::seq::destroyPattern);
    Rig r;
    engine::midi_rt::TxTrack tx;
    tx.bankLsb = 2;
    tx.program = 3;
    midiTrack(r, 0, tx, type);
    r.e->switcher().setPatternLength(0, 0, 8);
    r.e->sequencer().install(0, 0, data.get());
    r.blocks(1);
    r.clear();
    auto start = r.frame();
    using Got = std::vector<std::pair<int, int>>; // {step, program}
    const auto programs = [&] {
        Got got;
        for (const auto& s : r.sent(0xC0))
            got.emplace_back(static_cast<int>(std::lround((s.at - static_cast<double>(start)) / 5512.5)), s.bytes[1]);
        return got;
    };
    r.play();
    r.blocks(static_cast<int>(11.5 * 5512.5 / kBlock)); // a pass, and three steps of the next
    const auto pcs = r.sent(0xC0);
    const auto first = programs();
    REQUIRE_FALSE(first.empty());
    CHECK(first.front() == std::pair {0, 3}); // the first PLAY recalls
    CHECK(Got(first.begin() + 1, first.end()) == Got {{1, 19}, {4, 3}, {6, 20}, {9, 19}}); // step 1 again: still 20
    const auto banks = r.sent(0xB0);
    CHECK(std::any_of(banks.begin(), banks.end(), [&](const auto& s) { // step 5
        return s.bytes == std::vector<std::uint8_t> {0xB0, 32, 5} && s.at > static_cast<double>(start) + 3.9 * 5512.5;
    }));
    for (const auto& pc : pcs) // each before the notes of its step
    {
        const auto at = std::find_if(r.out.begin(), r.out.end(), [&](const auto& e) {
            return e.port == 0 && e.bytes[0] == 0xC0 && e.frame == pc.frame;
        });
        const auto note = std::find_if(r.out.begin(), r.out.end(), [&](const auto& e) {
            return e.port == 0 && e.bytes[0] == 0x90 && e.bytes[2] > 0 && e.frame == pc.frame;
        });
        REQUIRE(note != r.out.end());
        CHECK(at < note);
    }

    r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 0.0}); // on step 4, which plays 19
    r.blocks(4);
    r.clear();
    start = r.frame();
    r.play();
    r.blocks(static_cast<int>(1.5 * 5512.5 / kBlock));
    CHECK(programs() == Got {{0, 3}, {1, 19}}); // as the first time
    r.e->sequencer().install(0, 0, nullptr);
}

TEST_CASE("AS-1 PROGRAM on SCENE = HOLD keeps a locked patch through PLAY only for an AS-1's own profile",
          "[midi-program-scope][roll]")
{
    const bool as1 = GENERATE(false, true); // an AS-1 track can play another synth
    CAPTURE(as1);
    model::Pattern pattern;
    pattern.length = 8;
    pattern.cells[0][0].trig = pattern.cells[0][1].trig = model::Trig::Full;
    pattern.setLock({1, 0, model::LockSlot::MidiProgram, 19.0});
    const std::unique_ptr<const engine::seq::PatternData, decltype(&engine::seq::destroyPattern)> data(
        engine::seq::buildPattern(pattern), &engine::seq::destroyPattern);
    Rig r;
    engine::midi_rt::TxTrack tx;
    tx.program = 3;
    tx.as1Profile = as1;
    r.midi().setAs1SceneProgram(engine::midi_rt::As1SceneProgram::Hold);
    midiTrack(r, 0, tx, TrackType::As1);
    r.e->switcher().setPatternLength(0, 0, 8);
    r.e->sequencer().install(0, 0, data.get());
    r.play();
    r.blocks(static_cast<int>(1.5 * 5512.5 / kBlock));
    r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 0.0});
    r.blocks(4);
    r.clear();
    r.play();
    r.blocks(static_cast<int>(0.5 * 5512.5 / kBlock));
    const auto sent = r.sent(0xC0);
    REQUIRE(sent.size() == (as1 ? 0u : 1u));
    if (! as1)
        CHECK(sent[0].bytes[1] == 3);
    r.e->sequencer().install(0, 0, nullptr);
}

TEST_CASE("A program lock ends with its pattern", "[midi-program-scope][roll]")
{
    const bool perPattern = GENERATE(false, true);
    const bool locked = GENERATE(false, true); // the next pattern's first step has one of its own
    CAPTURE(perPattern, locked);
    model::Pattern a, b;
    a.length = b.length = 4;
    a.cells[0][0].trig = a.cells[0][3].trig = b.cells[0][0].trig = b.cells[0][2].trig = model::Trig::Full;
    a.setLock({0, 0, model::LockSlot::MidiProgram, 19.0});
    if (locked)
        b.setLock({0, 0, model::LockSlot::MidiProgram, 19.0});
    using Data = std::unique_ptr<const engine::seq::PatternData, decltype(&engine::seq::destroyPattern)>;
    const Data first(engine::seq::buildPattern(a), &engine::seq::destroyPattern);
    const Data second(engine::seq::buildPattern(b), &engine::seq::destroyPattern);
    Rig r;
    engine::midi_rt::TxTrack tx;
    tx.program = 3;
    midiTrack(r, 0, tx);
    r.midi().setProgramPerPattern(perPattern);
    r.e->switcher().setPatternLength(0, 0, 4);
    r.e->switcher().setPatternLength(0, 1, 4);
    r.e->sequencer().install(0, 0, first.get());
    r.e->sequencer().install(0, 1, second.get());
    r.blocks(1);
    r.play();
    r.blocks(static_cast<int>(2.0 * 5512.5 / kBlock));
    r.clear();
    r.e->switcher().request(0, 1);
    r.blocks(static_cast<int>(5.0 * 5512.5 / kBlock)); // step 4, and three steps of the second pattern
    std::vector<int> got;
    for (const auto& s : r.sent(0xC0))
        got.push_back(s.bytes[1]);
    if (locked && ! perPattern)
        CHECK(got.empty()); // the synth has it
    else
        CHECK(got == std::vector<int> {locked ? 19 : 3});
    r.e->sequencer().install(0, 0, nullptr);
    r.e->sequencer().install(0, 1, nullptr);
}

TEST_CASE("A step's program lock follows its track through a track exchange", "[midi-program-scope][track-exchange]")
{
    model::Pattern pattern;
    pattern.length = 8;
    pattern.cells[0][0].trig = pattern.cells[0][4].trig = model::Trig::Full;
    pattern.cells[1][4].trig = model::Trig::Full;
    pattern.setLock({0, 0, model::LockSlot::MidiProgram, 19.0});
    using Data = std::unique_ptr<const engine::seq::PatternData, decltype(&engine::seq::destroyPattern)>;
    const Data before(engine::seq::buildPattern(pattern), &engine::seq::destroyPattern);
    std::swap(pattern.cells[0], pattern.cells[1]);
    for (auto& l : pattern.locks)
        l.track = 1;
    const Data after(engine::seq::buildPattern(pattern), &engine::seq::destroyPattern);
    Rig r;
    engine::midi_rt::TxTrack a, b;
    a.program = 3;
    b.program = 8;
    midiTrack(r, 0, a);
    midiTrack(r, 1, b);
    r.e->sequencer().install(0, 0, before.get());
    r.blocks(1);
    r.play();
    r.blocks(static_cast<int>(2.0 * 5512.5 / kBlock));
    r.e->exchangeTracks(0, 0, 1);
    r.midi().setTrack(0, 0, b);
    r.midi().setTrack(0, 1, a);
    r.e->sequencer().install(0, 0, after.get());
    r.clear();
    r.blocks(static_cast<int>(3.0 * 5512.5 / kBlock)); // step 5 of both tracks
    const auto pcs = r.sent(0xC0);
    REQUIRE(pcs.size() == 2); // the lock holds on its track's new channel, and the synth it left has the other's patch
    CHECK(pcs[0].bytes == std::vector<std::uint8_t> {0xC0, 8});
    CHECK(pcs[1].bytes == std::vector<std::uint8_t> {0xC1, 19});
    r.e->sequencer().install(0, 0, nullptr);
}

TEST_CASE("A program lock goes out again when its channel plays another patch", "[midi-program-scope][roll]")
{
    model::Pattern pattern;
    pattern.length = 16;
    const auto step = [&](int track, int at, double program) {
        pattern.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(at)].trig = model::Trig::Full;
        pattern.setLock({static_cast<std::uint8_t>(at), static_cast<std::uint8_t>(track), model::LockSlot::MidiProgram,
                         program});
    };
    step(0, 0, 19.0);
    step(0, 4, 19.0);
    step(0, 8, 19.0);
    Rig r;
    midiTrack(r, 0);
    const auto play = [&](const engine::seq::PatternData* data) {
        r.e->sequencer().install(0, 0, data);
        r.blocks(1);
        r.clear();
        r.play();
        r.blocks(static_cast<int>(2.0 * 5512.5 / kBlock));
    };
    const auto on = [&](int port) {
        std::vector<std::vector<std::uint8_t>> got;
        for (const auto& s : r.sent(0xC0, port))
            got.push_back(s.bytes);
        r.clear();
        return got;
    };
    const auto on4Steps = [&] { r.blocks(static_cast<int>(4.0 * 5512.5 / kBlock)); };
    using Sent = std::vector<std::vector<std::uint8_t>>;
    using Data = std::unique_ptr<const engine::seq::PatternData, decltype(&engine::seq::destroyPattern)>;
    SECTION("another track of the channel")
    {
        midiTrack(r, 1);
        r.midi().setOutChannel(1, 1);
        step(1, 2, 20.0);
        const Data data(engine::seq::buildPattern(pattern), &engine::seq::destroyPattern);
        play(data.get());
        on(0);
        on4Steps(); // steps 3 to 6
        CHECK(on(0) == Sent {{0xC0, 20}, {0xC0, 19}});
        on4Steps(); // to step 10: it has it
        CHECK(on(0).empty());
        r.e->sequencer().install(0, 0, nullptr);
    }
    SECTION("the track's OUT channel, and a synth plugged in")
    {
        const Data data(engine::seq::buildPattern(pattern), &engine::seq::destroyPattern);
        r.midi().hub().setOutputMask(1);
        play(data.get());
        CHECK(on(0).back() == std::vector<std::uint8_t> {0xC0, 19});
        r.midi().setOutChannel(0, 5);
        on4Steps();
        CHECK(on(0).back() == std::vector<std::uint8_t> {0xC4, 19});
        r.midi().hub().setOutputMask(3);
        r.midi().hub().bumpGeneration(1);
        on4Steps();
        const auto plugged = on(1);
        REQUIRE_FALSE(plugged.empty());
        CHECK(plugged.back() == std::vector<std::uint8_t> {0xC4, 19});
        r.e->sequencer().install(0, 0, nullptr);
    }
    SECTION("PROGRAM CHANGE PATTERN: a synth plugged in gets the patch the track plays at once")
    {
        const Data data(engine::seq::buildPattern(pattern), &engine::seq::destroyPattern);
        r.midi().setProgramPerPattern(true);
        r.midi().hub().setOutputMask(1);
        play(data.get()); // steps 1 and 2
        on(0);
        r.midi().hub().setOutputMask(3);
        r.blocks(4); // no step
        CHECK(on(1) == Sent {{0xC0, 19}});
        CHECK(on(0).empty());
        r.e->sequencer().install(0, 0, nullptr);
    }
}

TEST_CASE("MIDI patch recall covers all scene and pattern slots, with all AS-1 policies", "[midi-program-scope]")
{
    using Policy = engine::midi_rt::As1SceneProgram;
    const auto policy = GENERATE(Policy::Changed, Policy::Always, Policy::Hold);
    const bool perPattern = GENERATE(false, true);
    using Grid = std::array<std::array<engine::seq::PatternData, base::kPatterns>, base::kScenes>;
    auto data = std::make_unique<Grid>();
    Rig r;
    r.midi().setAs1SceneProgram(policy);
    r.midi().setProgramPerPattern(perPattern);
    for (int scene = 0; scene < base::kScenes; ++scene)
    {
        engine::midi_rt::TxTrack tx;
        tx.bankLsb = static_cast<std::uint8_t>(scene % 10);
        tx.program = static_cast<std::uint8_t>(scene + 1);
        r.setType(0, TrackType::Midi, scene);
        r.setType(1, TrackType::As1, scene);
        r.midi().setTrack(scene, 0, tx);
        r.midi().setTrack(scene, 1, tx);
        tx.as1Profile = false;
        r.setType(2, TrackType::As1, scene); // EXTERNAL MIDI with a non-AS-1 profile
        r.midi().setTrack(scene, 2, tx);
        for (int pattern = 0; pattern < base::kPatterns; ++pattern)
        {
            auto& row = (*data)[static_cast<std::size_t>(scene)][static_cast<std::size_t>(pattern)];
            if (pattern % 4 >= 2)
            {
                row.midiPrograms[0] = row.midiPrograms[1] = {.bankLsb = 7, .program = pattern == 15 ? 0 : 41};
                row.midiPrograms[2] = {.bankMsb = 127, .bankLsb = 7, .program = pattern == 15 ? 127 : 41};
            }
            r.e->sequencer().install(scene, pattern, &row);
        }
    }
    int as1Bank = -1, as1Program = -1;
    for (int scene = 0; scene < base::kScenes; ++scene)
        for (int pattern = 0; pattern < base::kPatterns; ++pattern)
        {
            CAPTURE(scene, pattern, perPattern, policy);
            r.clear();
            r.e->switcher().request(scene, pattern);
            r.blocks(1);
            REQUIRE(r.e->buffers().timing.scene == scene);
            REQUIRE(r.e->buffers().timing.pattern == pattern);
            const bool initial = scene == 0 && pattern == 0;
            const bool recall = pattern == 0 || perPattern;
            const bool over = perPattern && pattern % 4 >= 2;
            const int bank = over ? 7 : scene % 10;
            const int program = over ? (pattern == 15 ? 0 : 41) : scene + 1;
            const bool recallAs1 = initial || (recall && (policy == Policy::Always ||
                (policy == Policy::Changed && (bank != as1Bank || program != as1Program))));
            for (const int port : {0, 1})
            {
                std::vector<std::vector<std::uint8_t>> programs;
                for (const auto& pc : r.sent(0xc0, port))
                    programs.push_back(pc.bytes);
                std::vector<std::vector<std::uint8_t>> expected;
                if (recall)
                    expected.push_back({0xc0, static_cast<std::uint8_t>(program)});
                if (recallAs1)
                    expected.push_back({0xc1, static_cast<std::uint8_t>(program)});
                if (recall)
                    expected.push_back({0xc2, static_cast<std::uint8_t>(over && pattern == 15 ? 127 : program)});
                REQUIRE(programs == expected);
                for (const int channel : {0, 1, 2})
                {
                    if (!(channel == 1 ? recallAs1 : recall))
                        continue;
                    const auto ccs = r.sent(0xb0, port);
                    const auto bankSelect = std::find_if(ccs.begin(), ccs.end(), [=](const auto& cc) {
                        return cc.bytes[0] == (0xb0 | channel) && cc.bytes[1] == 32;
                    });
                    REQUIRE(bankSelect != ccs.end());
                    CHECK(bankSelect->bytes[2] == bank);
                    const auto msb = std::find_if(ccs.begin(), ccs.end(), [=](const auto& cc) {
                        return cc.bytes[0] == (0xb0 | channel) && cc.bytes[1] == 0;
                    });
                    REQUIRE(msb != ccs.end());
                    CHECK(msb->bytes[2] == (channel == 2 && over ? 127 : 0));
                }
            }
            if (recallAs1)
            {
                as1Bank = bank;
                as1Program = program;
            }
        }
}

TEST_CASE("Pattern program recall follows MIDI port attachment and reconnection", "[midi-program-scope]")
{
    const auto type = GENERATE(TrackType::Midi, TrackType::As1);
    engine::seq::PatternData pattern;
    pattern.midiPrograms[0].program = 74;
    Rig r;
    midiTrack(r, 0, {}, type);
    r.e->sequencer().install(0, 0, &pattern);
    r.midi().setProgramPerPattern(true);
    r.midi().hub().setOutputMask(1);
    r.play();
    r.blocks(2);
    r.clear();

    r.midi().hub().setOutputMask(3);
    r.midi().hub().bumpGeneration(1);
    r.press(0);
    r.blocks(1);
    CHECK(r.sent(0xc0, 0).empty());
    const auto usb = r.sent(0xc0, 1);
    REQUIRE(usb.size() == 1);
    CHECK(usb.front().bytes[1] == 74);
    r.clear();
    r.midi().hub().bumpGeneration(1); // same slot, output mask didn't change
    r.blocks(1);
    CHECK(r.sent(0xc0, 0).empty());
    REQUIRE(r.sent(0xc0, 1).size() == 1);
    CHECK(r.sent(0xc0, 1).front().bytes[1] == 74);
}

TEST_CASE("Pattern patch recall follows chains and arranger rows", "[midi-program-scope]")
{
    const bool songMode = GENERATE(false, true);
    const bool perPattern = GENERATE(false, true);
    engine::seq::ChainPlan chain;
    chain.length = 2;
    chain.patterns[1] = 1;
    engine::seq::ArrangementPlan song;
    song.count = 3;
    song.rows[1].pattern = 1;
    song.rows[2].scene = 1;
    song.rows[2].pattern = 1;
    for (int i = 0; i <= song.count; ++i)
        song.startPpq16[static_cast<std::size_t>(i)] = 4 * i;
    engine::seq::PatternData first, second, third;
    first.midiPrograms[0].program = 20;
    second.midiPrograms[0].program = 21;
    third.midiPrograms[0].program = 22;
    Rig r;
    engine::midi_rt::TxTrack tx;
    tx.program = 8;
    midiTrack(r, 0, tx);
    tx.program = 9;
    r.setType(0, TrackType::Midi, 1);
    r.midi().setTrack(1, 0, tx);
    r.midi().setProgramPerPattern(perPattern);
    r.e->sequencer().install(0, 0, &first);
    r.e->sequencer().install(0, 1, &second);
    r.e->sequencer().install(1, 1, &third);
    r.e->switcher().setPatternLength(0, 0, 4);
    r.e->switcher().setPatternLength(0, 1, 4);
    r.e->switcher().setPatternLength(1, 1, 4);
    if (songMode)
    {
        r.e->setArrangementPlan(&song);
        r.e->arranger().setSongMode(true);
    }
    else
        r.e->setChainPlan(&chain);
    r.blocks(3);
    const auto origin = r.frame();
    r.play();
    r.blocks(1);
    r.clear();
    while (r.frame() <= origin + 2 * 22050)
        r.blocks(1);
    std::vector<std::pair<std::int64_t, int>> actual;
    for (const auto& pc : r.sent(0xc0))
        actual.emplace_back(pc.frame - origin, pc.bytes[1]);
    std::vector<std::pair<std::int64_t, int>> expected;
    if (perPattern)
        expected.emplace_back(22050, 21);
    if (songMode || perPattern)
        expected.emplace_back(44100, songMode ? (perPattern ? 22 : 9) : 20);
    CHECK(actual == expected);
}

TEST_CASE("Pattern program retries respect AS-1 HOLD on shared channels", "[midi-program-scope]")
{
    using namespace engine::midi_rt;
    engine::seq::PatternData pattern;
    pattern.midiPrograms[0].program = 20;
    pattern.midiPrograms[1].program = 35;
    Rig r;
    midiTrack(r, 0);
    midiTrack(r, 1, {}, TrackType::As1);
    r.midi().setOutChannel(1, 1);
    r.midi().setAs1SceneProgram(As1SceneProgram::Hold);
    r.midi().setProgramPerPattern(true);
    r.e->sequencer().install(0, 1, &pattern);
    r.blocks(1);
    r.clear();
    MidiOutEvent filler;
    filler.size = 1;
    filler.bytes[0] = 0xfe;
    for (std::size_t i = 0; i < MidiHub::kOutQueue - 2; ++i)
        REQUIRE(r.midi().hub().pushOut(filler));
    r.e->switcher().request(0, 1);
    r.press(0);
    r.blocks(1);
    CHECK(r.sent(0xc0, 0).empty());
    CHECK(r.sent(0x90, 0).empty()); // the note must not arrive on the old patch
    REQUIRE(r.sent(0xc0, 1).size() == 1);
    CHECK(r.sent(0xc0, 1).front().bytes[1] == 20);
    r.clear();
    r.blocks(1);
    CHECK(r.sent(0xc0, 1).empty());
    REQUIRE(r.sent(0xc0, 0).size() == 1);
    CHECK(r.sent(0xc0, 0).front().bytes[1] == 20);
}

TEST_CASE("Adding the first MIDI track to a playing scene applies its program policy", "[as1-scene]")
{
    const auto type = GENERATE(TrackType::Midi, TrackType::As1);
    const auto program = GENERATE(0, 37);
    Rig r;
    midiTrack(r, 0, {}, type);
    r.play();
    r.blocks(2);
    r.e->router().setScene(1);
    r.blocks(2);
    r.clear();

    engine::midi_rt::TxTrack tx;
    tx.program = static_cast<std::uint8_t>(program);
    r.setType(0, type, 1);
    r.midi().setTrack(1, 0, tx);
    r.blocks(3);
    for (int port : {0, 1})
    {
        const auto pcs = r.sent(0xc0, port);
        const bool recall = type == TrackType::Midi || program != 0;
        REQUIRE(pcs.size() == (recall ? 1u : 0u));
        if (recall)
            CHECK(pcs.front().bytes[1] == program);
    }
}

TEST_CASE("Arranger sends the AS-1 program at its scene boundary and keeps live input continuous", "[as1-scene]")
{
    using engine::midi_rt::As1SceneProgram;
    const auto policy = GENERATE(As1SceneProgram::Changed, As1SceneProgram::Hold, As1SceneProgram::Always);
    engine::seq::ArrangementPlan plan;
    Rig r;
    r.midi().setAs1SceneProgram(policy);
    plan.count = 3;
    for (int scene = 0; scene < plan.count; ++scene)
    {
        const auto i = static_cast<std::size_t>(scene);
        plan.rows[i].scene = static_cast<std::uint8_t>(scene);
        plan.startPpq16[i + 1] = 4 * (scene + 1);
        r.e->switcher().setPatternLength(scene, 0, 4);
        r.setType(0, TrackType::As1, scene);
        r.setType(1, TrackType::Thru, scene);
        engine::midi_rt::TxTrack tx;
        tx.program = 41;
        tx.notes[0] = static_cast<std::uint8_t>(60 + scene);
        tx.bankLsb = scene == 2 ? 7 : 1; // a bank-only change must reload even with the same PC
        tx.mixValue[0] = static_cast<std::int8_t>(60 + scene);
        r.midi().setTrack(scene, 0, tx);
    }
    r.e->setArrangementPlan(&plan);
    r.e->arranger().setSongMode(true);
    std::array<float, kBlock> left, right, outL, outR;
    left.fill(0.25f);
    right.fill(-0.125f);
    const float* in[] = {left.data(), right.data()};
    float* out[] = {outL.data(), outR.data()};
    const auto block = [&] { r.e->process({in, 2, out, 2, kBlock}); r.drain(); };
    for (int i = 0; i < 5; ++i)
        block();
    REQUIRE(outL == left);
    REQUIRE(outR == right);
    const auto origin = r.frame();
    r.play();
    block();
    REQUIRE(r.sent(0xc0).size() == 2); // initial setup and the first Start
    r.clear();
    for (int scene = 1; scene <= 2; ++scene)
    {
        const auto boundary = origin + 22050 * scene;
        while (r.frame() <= boundary)
        {
            if (r.frame() + kBlock > boundary)
            {
                const int offset = static_cast<int>(boundary - r.frame());
                r.press(0, offset - 1);
                r.press(0, offset);
            }
            block();
            REQUIRE(outL == left);
            REQUIRE(outR == right);
        }
        REQUIRE(r.e->currentScene() == scene);
        const bool recall = policy == As1SceneProgram::Always || (policy == As1SceneProgram::Changed && scene == 2);
        for (int port : {0, 1})
        {
            const auto notes = r.sent(0x90, port);
            REQUIRE(notes.size() == 2);
            CHECK(notes[0].frame == boundary - 1);
            CHECK(notes[0].bytes[1] == 59 + scene);
            CHECK(notes[1].frame == boundary);
            CHECK(notes[1].bytes[1] == 60 + scene);
            const auto pcs = r.sent(0xc0, port);
            REQUIRE(pcs.size() == (recall ? 1u : 0u));
            const auto ccs = r.sent(0xb0, port);
            REQUIRE(ccs.size() == (recall ? 7u : 1u));
            for (const auto& cc : ccs)
                CHECK(cc.frame == boundary);
            CHECK(ccs.back().bytes == std::vector<std::uint8_t>{0xb0, 7, static_cast<std::uint8_t>(60 + scene)});
            if (recall)
            {
                const auto pc = std::find_if(r.out.begin(), r.out.end(), [&](const auto& e) {
                    return e.port == port && e.bytes[0] == 0xc0;
                });
                const auto note = std::find_if(r.out.begin(), r.out.end(), [&](const auto& e) {
                    return e.port == port && e.frame == boundary && e.bytes[0] == 0x90;
                });
                CHECK(pc < note);
                CHECK(pcs.front().frame == boundary);
                CHECK(pcs.front().bytes[1] == 41);
                CHECK(ccs[5].bytes[2] == (scene == 2 ? 7 : 1));
            }
        }
        r.clear();
    }
    r.midi().requestBankProgram();
    block();
    CHECK(r.sent(0xc0).size() == 1);
}

TEST_CASE("Arranger crossfades a changed THRU input at the actual scene frame", "[as1-scene]")
{
    engine::seq::ArrangementPlan plan;
    plan.count = 2;
    plan.rows[1].scene = 1;
    plan.startPpq16[1] = 4;
    plan.startPpq16[2] = 8;
    Rig r;
    for (int s = 0; s < plan.count; ++s)
    {
        r.setType(0, TrackType::Thru, s);
        r.e->router().setTrackParam(s, 0, engine::notes::TrackField::Input, static_cast<float>(s + 1));
        r.e->switcher().setPatternLength(s, 0, 4);
    }
    r.e->setArrangementPlan(&plan);
    r.e->arranger().setSongMode(true);
    std::array<float, kBlock> left, right, outL, outR;
    left.fill(0.5f);
    right.fill(-0.5f);
    const float* in[] = {left.data(), right.data()};
    float* out[] = {outL.data(), outR.data()};
    const auto block = [&] { r.e->process({in, 2, out, 2, kBlock}); };
    for (int i = 0; i < 5; ++i)
        block();
    const auto boundary = r.frame() + 22050;
    r.play();
    while (r.frame() <= boundary + 128)
    {
        const auto start = r.frame();
        block();
        if (start + kBlock <= boundary)
            continue;
        for (int i = 0; i < kBlock; ++i)
        {
            const float elapsed = static_cast<float>(start + i - boundary);
            const float expected = 0.5f - std::clamp(elapsed / 88.0f, 0.0f, 1.0f);
            CHECK(outL[static_cast<std::size_t>(i)] == Catch::Approx(expected).margin(1e-6f));
            CHECK(outR[static_cast<std::size_t>(i)] == outL[static_cast<std::size_t>(i)]);
        }
    }
}

TEST_CASE("AS-1 recall follows the last track on a shared channel and the known state of each port", "[as1-scene]")
{
    Rig r;
    for (int scene = 0; scene < 3; ++scene)
        for (int t = 0; t < 2; ++t)
        {
            engine::midi_rt::TxTrack tx;
            tx.program = static_cast<std::uint8_t>(10 + t);
            r.setType(t, TrackType::As1, scene);
            r.midi().setTrack(scene, t, tx);
            r.midi().setOutChannel(t, 1);
        }
    r.blocks(1);
    r.clear();
    r.e->router().setScene(1);
    r.blocks(1);
    CHECK(r.sent(0xc0, 0).empty());
    CHECK(r.sent(0xc0, 1).empty());
    r.midi().hub().forgetOutputPrograms(1, 1); // a merged PC on the USB port
    r.e->router().setScene(2);
    r.blocks(1);
    CHECK(r.sent(0xc0, 0).empty());
    const auto usb = r.sent(0xc0, 1);
    REQUIRE(usb.size() == 1);
    CHECK(usb.front().bytes[1] == 11);
}

TEST_CASE("A congested AS-1 port retries the entire program without recalling the healthy port", "[as1-scene]")
{
    Rig r;
    engine::midi_rt::TxTrack tx;
    tx.mixValue[0] = 73;
    midiTrack(r, 0, tx, TrackType::As1);
    r.blocks(1);
    r.clear();
    engine::midi_rt::MidiOutEvent filler;
    filler.size = 1;
    filler.bytes[0] = 0xfe;
    for (std::size_t i = 0; i < engine::midi_rt::MidiHub::kOutQueue - 2; ++i)
        REQUIRE(r.midi().hub().pushOut(filler));
    r.midi().requestBankProgram();
    r.blocks(1);
    const auto firstCc = r.sent(0xb0, 0);
    REQUIRE(firstCc.size() == 1);
    CHECK(firstCc.front().bytes == std::vector<std::uint8_t>{0xb0, 7, 73});
    CHECK(r.sent(0xc0, 0).empty());
    CHECK(r.sent(0xc0, 1).size() == 1);
    r.clear();
    r.blocks(2);
    const auto retriedCc = r.sent(0xb0, 0);
    REQUIRE(retriedCc.size() == 7);
    CHECK(retriedCc.back().bytes == std::vector<std::uint8_t>{0xb0, 7, 73});
    CHECK(r.sent(0xb0, 1).empty());
    CHECK(r.sent(0xc0, 0).size() == 1);
    CHECK(r.sent(0xc0, 1).empty());
}

TEST_CASE("external synth preset uses chords and skips the AS-1 bank preamble", "[midi-guide]")
{
    Rig r;
    model::MidiTrack setup;
    setup.synthPreset = "KORG/minilogue xd";
    r.midi().setAs1SceneProgram(engine::midi_rt::As1SceneProgram::Hold);
    setup.notes[1] = 7;
    setup.bankLsb = 2;
    setup.cc1[0] = {16, 40, true, {}};
    midiTrack(r, 0, engine::midi_rt::txTrackOf(setup), TrackType::As1);
    r.blocks(1);
    const auto bank = r.sent(0xB0);
    REQUIRE(bank.size() == 2);
    CHECK(bank[0].bytes[1] == 0);
    CHECK(bank[1].bytes[1] == 32);
    CHECK(bank[1].bytes[2] == 2);
    r.press(0, 0, 100, NoteSource::Sequencer);
    r.blocks(1);
    const auto notes = r.sent(0x90);
    REQUIRE(notes.size() == 2);
    CHECK(notes[0].bytes[1] == 60);
    CHECK(notes[1].bytes[1] == 67);
    const auto cc = r.sent(0xB0);
    REQUIRE(cc.size() == 3);
    CHECK(cc.back().bytes[1] == 16);
    CHECK(cc.back().bytes[2] == 40);
}

TEST_CASE("A.4 Clock: 24 PPQN; FA from top; F2 + FB resume; FC stop; regenerated when slaved")
{
    Rig r;
    r.play(120.0);
    r.blocks(static_cast<int>(0.5 * kRate / kBlock) + 1); // one quarter at 120 BPM (22,050 frames) and a bit
    CHECK(r.sent(0xFA).size() == 1);
    CHECK(r.sent(0xF8).size() == static_cast<std::size_t>(base::kPpqn) + 1); // ticks 0…24 of [0, 22,080)
    r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 0.0});
    r.blocks(1);
    CHECK(r.sent(0xFC).size() == 1);
    r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Continue, 0.0});
    r.blocks(1);
    CHECK(r.sent(0xF2).size() == 1);
    CHECK(r.sent(0xFB).size() == 1);
    // Regenerated when slaved: tests/unit/midi/test_clock_sync ("the clock out follows the clock in tick for tick").
}

TEST_CASE("A.4 AS-1 CC names (picker): \"MIDI CC #3 (Arpeggiator / Sequencer BPM)\"")
{
    const auto& p = midi::toraizAs1();
    char buf[64];
    midi::ccCaption(p, 3, buf, sizeof buf);
    CHECK(std::string(buf) == "MIDI CC #3 (Arpeggiator / Sequencer BPM)");
    CHECK(midi::ccName(p, 102) == "LPF Cutoff");
    CHECK(midi::ccName(p, 109) == "HPF Velocity");
    CHECK(midi::ccName(p, 65) == "Glide On");
}

TEST_CASE("MIDI controller groups are dropped whole when the destination queue fills", "[cc3-cc4]")
{
    using namespace engine::midi_rt;
    auto hub = std::make_unique<MidiHub>();
    hub->setOutputMask(1);
    MidiOutEvent event;
    event.size = 3;
    event.bytes = {0xB0, 7, 100};
    for (std::size_t i = 0; i + 1 < MidiHub::kOutQueue; ++i)
    {
        if (! hub->pushOut(event))
            FAIL("Could not fill the output queue");
    }

    OutScheduler scheduler;
    scheduler.attach(hub.get());
    constexpr std::array<OutScheduler::Controller, 2> pair {{{21, 64}, {53, 1}}};
    REQUIRE(scheduler.controllerGroup(0, 0, pair, 0));
    scheduler.endBlock();
    CHECK(scheduler.dropped() == 2);
    CHECK(scheduler.sent() == 0);
    std::size_t remaining = 0;
    while (hub->popOut(0, event))
    {
        if (event.bytes[1] != 7)
            FAIL("A partial controller group reached the writer");
        ++remaining;
    }
    CHECK(remaining == MidiHub::kOutQueue - 1);

    REQUIRE(scheduler.controllerGroup(0, 0, pair, 0));
    scheduler.endBlock();
    REQUIRE(hub->popOut(0, event));
    CHECK(event.bytes[1] == 21);
    REQUIRE(hub->popOut(0, event));
    CHECK(event.bytes[1] == 53);
    CHECK_FALSE(hub->popOut(0, event));
}

TEST_CASE("MIDI mixer sends assigned controls once per destination and retries after reconnect", "[midi-mix]")
{
    using enum params::ParamId;
    Rig r;
    midiTrack(r, 0, {}, GENERATE(TrackType::Midi, TrackType::As1));
    r.midi().setUnitOutPorts(1);
    r.midi().setEnable(true, Enable::NoteCc, true);
    r.blocks(10);
    const auto heard = [&](int number, int value, int channel = 0, int port = 0) {
        const auto events = r.sent(0xb0, port);
        return std::count_if(events.begin(), events.end(), [&](const auto& event) {
            return event.bytes[0] == (0xb0 | channel) && event.bytes[1] == number && event.bytes[2] == value;
        });
    };
    CHECK(heard(7, 0) == 0);
    r.clear();
    REQUIRE(r.midi().setTrackParam(0, 0, MidiMixVolume, 0));
    REQUIRE(r.midi().setTrackParam(0, 0, MidiMixPan, 64));
    r.blocks(10);
    CHECK(heard(7, 0) == 1);
    CHECK(heard(10, 64) == 1);
    r.clear();
    REQUIRE(r.midi().setTrackParam(0, 0, MidiMixVolume, 20));
    REQUIRE(r.midi().setTrackParam(0, 0, MidiMixVolume, 78));
    REQUIRE(r.midi().setTrackParam(0, 0, MidiMixVolumeCc, 11));
    REQUIRE(r.midi().setTrackParam(0, 0, MidiMixPanCc, -1));
    r.blocks(40);
    CHECK(heard(11, 78) == 1);
    CHECK(heard(11, 20) == 0);
    CHECK(heard(10, 64) == 0);
    r.clear();
    r.midi().setUnitOutPorts(3);
    r.blocks(10);
    CHECK(heard(11, 78) == 0);
    CHECK(heard(11, 78, 0, 1) == 1);
    r.clear();
    // A route can be switched off and back on between two mixer ticks.
    r.midi().setUnitOutPorts(2);
    r.midi().setUnitOutPorts(3);
    r.blocks(10);
    CHECK(heard(11, 78) == 1);
    CHECK(heard(11, 78, 0, 1) == 0);
    r.clear();
    r.midi().hub().bumpGeneration(0);
    r.blocks(10);
    CHECK(heard(11, 78) == 1);
    CHECK(heard(11, 78, 0, 1) == 0);
    r.clear();
    r.midi().setOutChannel(0, 4);
    r.blocks(10);
    CHECK(heard(11, 78, 3) == 1);
    CHECK(heard(11, 78, 3, 1) == 1);
}

TEST_CASE("MIDI mixer retries a full output queue without resending to the other port", "[midi-mix]")
{
    Rig r;
    midiTrack(r, 0);
    r.midi().setUnitOutPorts(3);
    r.midi().setEnable(true, Enable::NoteCc, true);
    r.blocks(10);
    r.clear();
    auto& hub = r.midi().hub();
    engine::midi_rt::MidiOutEvent filler {.port = 0, .size = 3, .bytes = {0xb0, 1, 1}};
    while (hub.pushOut(filler)) {}
    REQUIRE(r.midi().setTrackParam(0, 0, params::ParamId::MidiMixSend, 89));
    // Keep port 0 full until at least one mixer tick has dropped there.
    for (int i = 0; i < 7; ++i)
        r.e->processBlock();
    r.drain();
    r.blocks(15);
    for (int port = 0; port < 2; ++port)
    {
        const auto events = r.sent(0xb0, port);
        CHECK(std::count_if(events.begin(), events.end(), [](const auto& e) {
            return e.bytes[1] == 91 && e.bytes[2] == 89;
        }) == 1);
    }
}

TEST_CASE("MIDI activity follows queued attacks, mirrored chord pitches, releases and port loss", "[midi-mix]")
{
    using namespace engine::midi_rt;
    auto hub = std::make_unique<MidiHub>();
    hub->setOutputMask(3);
    OutScheduler scheduler;
    scheduler.attach(hub.get());
    scheduler.beginBlock(0);
    scheduler.note(0, 0, 60, 108, 0, 256, 0);
    scheduler.note(1, 0, 60, 108, 0, 256, 0);
    scheduler.note(1, 0, 67, 123, 1, 256, 0);
    scheduler.note(2, 0, 72, 50, 2, 256, 0); // disconnected
    scheduler.endBlock();
    CHECK(scheduler.activity()[0].velocity == 123);
    CHECK(scheduler.activity()[0].notes == 2);
    scheduler.beginBlock(64);
    scheduler.note(1, 0, 67, 70, 64, 1, 1); // retrigger under another owner; gate ends in this block
    scheduler.endBlock();
    CHECK(scheduler.activity()[1].notes == 0);
    CHECK(scheduler.activity()[1].velocity == 70);
    CHECK(scheduler.activity()[1].attacks > 0);
    CHECK(scheduler.activity()[0].notes == 1);
    scheduler.forgetPortActivity(1);
    CHECK(scheduler.activity()[0].notes == 1);
    scheduler.exchangeOwners(0, 3);
    CHECK(scheduler.activity()[3].notes == 1);
    scheduler.trackNotesOff(3);
    scheduler.endBlock();
    CHECK(scheduler.activity()[3].notes == 0);

    MidiOutEvent filler {.port = 0, .size = 3, .bytes = {0xb0, 1, 1}};
    while (hub->pushOut(filler)) {}
    scheduler.note(0, 0, 70, 127, 128, 500, 4);
    scheduler.endBlock();
    CHECK(scheduler.activity()[4].attacks == 0);
}

TEST_CASE("MIDI channel mode releases clear only the accepted port and channel", "[midi-mix]")
{
    using namespace engine::midi_rt;
    auto hub = std::make_unique<MidiHub>();
    hub->setOutputMask(3);
    OutScheduler out;
    out.attach(hub.get());
    out.beginBlock(0);
    out.note(0, 0, 60, 64, 0, 4000, 0);
    out.note(1, 0, 60, 64, 0, 4000, 0);
    out.note(0, 1, 62, 90, 0, 4000, 0);
    out.endBlock();
    REQUIRE(out.activity()[0].notes == 2);
    const int release = GENERATE(120, 123, 124, 125, 126, 127);
    out.beginBlock(64);
    out.cc(0, 0, release, 0, 64);
    out.endBlock();
    CHECK(out.activity()[0].notes == 2); // pitch 60 still has a second destination
    out.beginBlock(128);
    const std::array<OutScheduler::Controller, 2> controls {{{11, 100}, {release, 0}}};
    REQUIRE(out.controllerGroup(1, 0, controls, 128));
    out.endBlock();
    CHECK(out.activity()[0].notes == 1);
    out.beginBlock(192);
    out.cc(0, 1, 121, 0, 192); // Reset All Controllers leaves notes alone
    out.endBlock();
    CHECK(out.activity()[0].notes == 1);
    MidiOutEvent filler {.port = 0, .size = 3, .bytes = {0xb0, 1, 1}};
    while (hub->pushOut(filler)) {}
    out.beginBlock(256);
    out.cc(0, 1, release, 0, 256);
    out.endBlock();
    CHECK(out.activity()[0].notes == 1);
}

TEST_CASE("External keyboard plays every pitch and pairs eight independent gates on its PLUGIN track",
          "[midi][keyboard]")
{
    Rig r;
    constexpr int track = 4;
    r.setType(track, TrackType::Plugin);
    r.e->router().setTrackParam(0, track, engine::notes::TrackField::TriggerMode,
                                static_cast<float>(model::TriggerMode::Toggle)); // a pad preference
    r.midi().setInChannel(track, 11);
    r.midi().setInChannel(10, 0);
    const std::array<int, 8> keys {0, 16, 23, 24, 60, 72, 73, 127};
    for (int i = 0; i < 8; ++i)
        noteIn(r, 10, keys[i], 42 + i, 1, 5 + i);
    noteIn(r, 2, 96); // a different receive channel
    r.blocks(1);
    const auto on = ons(r, track);
    REQUIRE(on.size() == keys.size());
    CHECK(countMidiOns(r) == 8); // the keyboard's low C did not also trigger sample track 1
    for (int i = 0; i < 8; ++i)
    {
        CHECK(on[i].frame == 5 + i);
        CHECK(on[i].e.gate);
        CHECK(on[i].e.velocity == 42 + i);
        CHECK(on[i].e.semitones + 60 == keys[i]);
        CHECK(on[i].e.channel == 10);
        CHECK(on[i].e.port == 1);
        REQUIRE(on[i].e.noteId > 0);
        for (int j = 0; j < i; ++j)
            CHECK(on[i].e.noteId != on[j].e.noteId);
    }
    r.clear();
    for (int i = 7; i >= 0; --i)
        r.in(r.frame() + 10 - i, {static_cast<std::uint8_t>(i % 2 ? 0x8a : 0x9a),
                                  static_cast<std::uint8_t>(keys[i]), static_cast<std::uint8_t>(i % 2 ? 53 : 0)}, 1);
    r.blocks(1);
    const auto off = r.heard(track);
    REQUIRE(off.size() == keys.size());
    for (int i = 0; i < 8; ++i)
    {
        CHECK(off[7 - i].e.kind == NoteKind::Off);
        CHECK(off[7 - i].e.noteId == on[i].e.noteId);
        CHECK(off[7 - i].e.velocity == (i % 2 ? 53 : 0));
        CHECK(off[7 - i].e.key == keys[i]);
    }
}

TEST_CASE("A PLUGIN keyboard channel owns bank select and keeps an explicitly layered sample in pitch range",
          "[midi][keyboard]")
{
    Rig r;
    r.setType(3, TrackType::Plugin);
    r.midi().setInChannel(2, 4); // sample and plug-in both listen to CH4
    cc(r, 3, 0, 2);
    cc(r, 3, 32, 3);
    cc(r, 3, 64, 127);
    r.in(3, {0xe3, 5, 83});
    r.in(4, {0xd3, 99});
    r.in(5, {0xa3, 126, 56});
    r.in(6, {0xc3, 41});
    noteIn(r, 3, 60, 90, 0, 7);
    r.blocks(1);
    CHECK(r.e->currentScene() == 0);
    const auto events = r.heard(3);
    REQUIRE(events.size() == 8);
    CHECK(events[0].e.kind == NoteKind::Cc);
    CHECK(events[0].e.key == 0);
    CHECK(events[1].e.key == 32);
    CHECK(events[2].e.key == 64);
    CHECK(events[2].e.value == 127);
    CHECK(events[3].e.kind == NoteKind::Bend);
    CHECK(events[3].e.value == ((83 * 128 + 5) - 8192) / 4096.0f);
    CHECK(events[4].e.kind == NoteKind::Pressure);
    CHECK(events[4].e.value == 99 / 127.0f);
    CHECK(events[5].e.kind == NoteKind::PolyPressure);
    CHECK(events[5].e.key == 126);
    CHECK(events[5].e.velocity == 56);
    CHECK(events[6].e.kind == NoteKind::Program);
    CHECK(events[6].e.key == 41);
    REQUIRE(ons(r, 2).size() == 1);
    CHECK(ons(r, 2)[0].e.semitones == 12);
    CHECK(events[7].e.semitones == 0);

    r.clear();
    SECTION("remapping while sustained releases the old assignment") { r.midi().setInChannel(3, 9); }
    SECTION("disabling MIDI IN releases the old assignment") { r.midi().setEnable(false, Enable::NoteCc, false); }
    noteIn(r, 3, 84);
    r.blocks(1);
    const auto end = r.heard(3);
    REQUIRE(end.size() == 2);
    CHECK(end[0].e.kind == NoteKind::Cc);
    CHECK(end[0].e.channel == 3);
    CHECK(end[0].e.key == 64);
    CHECK(end[0].e.value == 0);
    CHECK(end[1].e.kind == NoteKind::Off);
    CHECK(end[1].e.noteId == events[7].e.noteId);
}

TEST_CASE("Keyboard note ownership survives overlapping strikes, port changes and a full event block",
          "[midi][keyboard]")
{
    Rig r;
    r.setType(0, TrackType::Plugin);
    noteIn(r, 0, 60, 90, 0);
    noteIn(r, 0, 60, 99, 0);
    noteIn(r, 0, 60, 91, 1);
    cc(r, 0, 64, 127, 1);
    r.blocks(1);
    const auto held = ons(r, 0);
    REQUIRE(held.size() == 3);
    r.clear();
    noteIn(r, 0, 60, 0, 0);
    r.blocks(1);
    REQUIRE(r.notes.size() == 1);
    CHECK(r.notes.front().e.noteId == held[0].e.noteId);
    r.clear();

    r.midi().hub().bumpGeneration(1);
    r.blocks(1);
    REQUIRE(r.notes.size() == 2);
    CHECK(r.notes[0].e.kind == NoteKind::Cc);
    CHECK(r.notes[0].e.key == 64);
    CHECK(r.notes[0].e.value == 0);
    CHECK(r.notes[1].e.noteId == held[2].e.noteId);
    r.clear();

    // A full block defers the key-up. Its owner and release velocity must survive to the next block.
    engine::notes::NoteEvent filler {};
    filler.kind = NoteKind::LockOnly;
    for (int i = 0; i < engine::notes::NoteRouter::kMaxEvents; ++i)
        REQUIRE(r.e->router().push(filler));
    r.in(r.frame() + 1, {0x80, 60, 47}, 0);
    r.blocks(1);
    r.clear();
    r.blocks(1);
    REQUIRE(r.notes.size() == 1);
    CHECK(r.notes[0].e.noteId == held[1].e.noteId);
    CHECK(r.notes[0].e.velocity == 47);
}

TEST_CASE("A MIDI track on a PLUGIN track's channel still plays every key", "[midi][keyboard]")
{
    Rig r;
    r.setType(3, TrackType::Plugin);
    midiTrack(r, 7);
    r.midi().setInChannel(7, 4); // the MIDI track listens on CH4 with the plug-in
    noteIn(r, 3, 5, 100, 0, 1);   // below the sampler's pitched range
    noteIn(r, 3, 100, 100, 0, 2); // above it
    r.blocks(1);
    CHECK(ons(r, 3).size() == 2);
    CHECK(ons(r, 7).size() == 2);
    CHECK(countMidiOns(r) == 4); // and key 5 did not trigger SAMPLE track 6
    r.clear();
    noteIn(r, 3, 5, 0);
    noteIn(r, 3, 100, 0);
    r.blocks(1);
    for (const int track : {3, 7})
    {
        const auto ended = r.heard(track);
        REQUIRE(ended.size() == 2);
        CHECK(ended[0].e.kind == NoteKind::Off);
        CHECK(ended[1].e.kind == NoteKind::Off);
    }
}

TEST_CASE("A port change drops the port's queued note-ons and pedal presses, and keeps the rest", "[midi][keyboard]")
{
    Rig r;
    midiTrack(r, 2); // a key on a MIDI track sounds until its Off
    noteIn(r, 2, 64, 100, 1);
    r.blocks(1);
    REQUIRE(ons(r, 2).size() == 1);
    r.clear();
    const int later = GENERATE(0, 2 * kBlock); // due in the block of the change, or still scheduled after it
    r.in(r.frame() + later + 3, {0x82, 64, 33}, 1);
    r.in(r.frame() + later + 4, {0x92, 67, 100}, 1);
    r.in(r.frame() + later + 5, {0x93, 62, 100}, 1); // CH4: a PLUGIN track's
    r.in(r.frame() + later + 6, {0xB3, 64, 127}, 1);
    r.in(r.frame() + later + 7, {0xB3, 1, 55}, 1);
    r.setType(3, TrackType::Plugin);
    r.midi().hub().bumpGeneration(1); // the port changes before any of them is played
    r.blocks(1 + later / kBlock);
    const auto key = r.heard(2);
    REQUIRE(key.size() == 1);
    CHECK(key[0].e.kind == NoteKind::Off);
    CHECK(key[0].e.velocity == 0); // a release velocity is a plug-in track's only
    CHECK(countMidiOns(r) == 0);
    const auto plug = r.heard(3);
    REQUIRE(plug.size() == 1); // the mod wheel alone: neither the key nor the pedal press
    CHECK(plug[0].e.kind == NoteKind::Cc);
    CHECK(plug[0].e.key == 1);
}

TEST_CASE("Pressure on a PLUGIN track's channel is routed to the track and feeds its aftertouch", "[midi][keyboard]")
{
    Rig r;
    r.setType(3, TrackType::Plugin);
    noteIn(r, 3, 60);
    r.blocks(2);
    r.clear();
    r.in(r.frame() + 1, {0xD3, 99}, 0);
    r.blocks(2);
    auto pressed = r.heard(3);
    REQUIRE(pressed.size() == 1);
    CHECK(pressed[0].e.kind == NoteKind::Pressure);
    CHECK(pressed[0].e.value == 99 / 127.0f);
    CHECK(r.e->router().padPressure()[3] == 99);
    r.clear();
    r.in(r.frame() + 1, {0xA3, 60, 120}, 0);
    r.blocks(2);
    pressed = r.heard(3);
    REQUIRE(pressed.size() == 1);
    CHECK(pressed[0].e.kind == NoteKind::PolyPressure);
    CHECK(r.e->router().padPressure()[3] == 120);
    cc(r, 3, 123, 0);
    r.blocks(2);
    CHECK(r.e->router().padPressure()[3] == 0);
}

TEST_CASE("A key held on a PLUGIN track through a scene switch still gets its key-up", "[midi][keyboard]")
{
    Rig r;
    r.setType(3, TrackType::Plugin, 0);
    r.setType(3, TrackType::Plugin, 1);
    noteIn(r, 3, 60);
    SECTION("held before the switch")
    {
        r.blocks(1);
        r.e->switcher().request(1, 0); // stopped: immediate
        r.blocks(1);
    }
    SECTION("struck in the block of the switch")
    {
        r.e->switcher().request(1, 0);
        r.blocks(1);
    }
    REQUIRE(r.e->switcher().state().scene == 1);
    const auto on = ons(r, 3);
    REQUIRE(on.size() == 1);
    r.clear();
    noteIn(r, 3, 60, 0);
    r.blocks(1);
    const auto off = r.heard(3);
    REQUIRE(off.size() == 1);
    CHECK(off[0].e.kind == NoteKind::Off);
    CHECK(off[0].e.noteId == on[0].e.noteId);
}

TEST_CASE("ALL NOTES OFF or ALL SOUND OFF in a full block still reaches a PLUGIN track, with its keys' Offs",
          "[midi][keyboard]")
{
    Rig r;
    r.setType(3, TrackType::Plugin);
    noteIn(r, 3, 60);
    r.blocks(1);
    const auto on = ons(r, 3);
    REQUIRE(on.size() == 1);
    engine::notes::NoteEvent filler {};
    filler.kind = NoteKind::LockOnly;
    for (int i = 0; i < engine::notes::NoteRouter::kMaxEvents; ++i)
        REQUIRE(r.e->router().push(filler));
    const int number = GENERATE(123, 120); // ALL NOTES OFF, ALL SOUND OFF
    cc(r, 3, number, 0);
    r.blocks(1); // the full block refuses the message and the key's Off
    r.clear();
    r.blocks(1); // both are sent in the next one
    const auto end = r.heard(3);
    REQUIRE(end.size() == 2);
    CHECK(end[0].e.kind == NoteKind::Off);
    CHECK(end[0].e.noteId == on[0].e.noteId);
    CHECK(end[1].e.kind == (number == 123 ? NoteKind::AllOff : NoteKind::Choke));
    r.clear();
    r.blocks(2);
    CHECK(r.heard(3).empty()); // once
}

TEST_CASE("Controllers on a PLUGIN track's channel: a bunched stream keeps its last value; the live share holds",
          "[midi][keyboard]")
{
    Rig r;
    r.setType(3, TrackType::Plugin);
    SECTION("a continuous controller's later values replace its earlier one in the block, per port and track")
    {
        r.setType(8, TrackType::Plugin);
        r.midi().setInChannel(8, 4); // a second PLUGIN track on CH4: it gets its own copy
        for (int i = 0; i < 100; ++i)
        {
            r.in(r.frame() + 1 + i / 4, {0xB3, 1, static_cast<std::uint8_t>(i)}, 0);       // the mod wheel
            r.in(r.frame() + 1 + i / 4, {0xE3, 0, static_cast<std::uint8_t>(i + 20)}, 0); // pitch bend
        }
        r.in(r.frame() + 30, {0xB3, 7, 99}, 0); // another controller keeps its own
        r.in(r.frame() + 31, {0xB3, 1, 5}, 1);  // the same wheel from another port: not merged with port 0's
        r.blocks(1);
        for (const int track : {3, 8})
        {
            const auto got = r.heard(track);
            REQUIRE(got.size() == 4);
            CHECK(got[0].e.kind == NoteKind::Cc);
            CHECK(got[0].e.key == 1);
            CHECK(got[0].e.value == 99);
            CHECK(got[0].e.port == 0);
            CHECK(got[1].e.kind == NoteKind::Bend);
            CHECK(got[1].e.value == ((119 * 128) - 8192) / 4096.0f);
            CHECK(got[2].e.key == 7);
            CHECK(got[3].e.key == 1);
            CHECK(got[3].e.value == 5);
            CHECK(got[3].e.port == 1);
        }
    }
    SECTION("messages whose order counts are all kept, in order: an RPN, and a pedal lifted and pressed again")
    {
        const std::array<std::array<int, 2>, 9> sent {{{101, 0}, {100, 0}, {6, 12}, {38, 0}, {101, 127}, {100, 127},
                                                       {64, 127}, {64, 0}, {64, 127}}};
        for (std::size_t i = 0; i < sent.size(); ++i)
            r.in(r.frame() + 1 + static_cast<int>(i),
                 {0xB3, static_cast<std::uint8_t>(sent[i][0]), static_cast<std::uint8_t>(sent[i][1])}, 0);
        r.blocks(1);
        const auto got = r.heard(3);
        REQUIRE(got.size() == sent.size());
        for (std::size_t i = 0; i < sent.size(); ++i)
        {
            CHECK(got[i].e.key == sent[i][0]);
            CHECK(got[i].e.value == sent[i][1]);
        }
    }
    SECTION("more messages than the live share: the rest wait for their next one, a pedal lift still goes")
    {
        constexpr int sent = engine::notes::NoteRouter::kMaxLiveEvents + 10;
        for (int i = 0; i < sent; ++i)
            r.in(r.frame() + 1, {0xB3, static_cast<std::uint8_t>(i + 1), 5}, 0); // CC 1 … 58
        r.in(r.frame() + 2, {0xB3, 64, 0}, 0);
        r.blocks(1);
        const auto got = r.heard(3);
        REQUIRE(got.size() == engine::notes::NoteRouter::kMaxLiveEvents + 1);
        for (int i = 0; i < engine::notes::NoteRouter::kMaxLiveEvents; ++i)
            CHECK(got[static_cast<std::size_t>(i)].e.key == i + 1); // the first ones, in order
        CHECK(got.back().e.key == 64);
    }
}

TEST_CASE("A track exchange takes a PLUGIN track's held key and pedal along", "[midi][keyboard]")
{
    Rig r;
    r.setType(3, TrackType::Plugin); // CH4
    r.setType(5, TrackType::Plugin); // CH6
    noteIn(r, 3, 60);
    cc(r, 3, 64, 127);
    r.blocks(1);
    const auto on = ons(r, 3);
    REQUIRE(on.size() == 1);
    r.clear();
    r.e->exchangeTracks(0, 3, 5); // the track with the key and the pedal is now track 6
    r.blocks(1);
    const auto lift = r.heard(5); // CH4's pedal lift would no longer reach it: lifted now, on its old channel
    REQUIRE(lift.size() == 1);
    CHECK(lift[0].e.kind == NoteKind::Cc);
    CHECK(lift[0].e.key == 64);
    CHECK(lift[0].e.value == 0);
    CHECK(lift[0].e.channel == 3);
    CHECK(r.heard(3).empty());
    r.clear();
    noteIn(r, 3, 60, 0); // the key-up still ends the note it started, where it went
    r.blocks(1);
    const auto off = r.heard(5);
    REQUIRE(off.size() == 1);
    CHECK(off[0].e.kind == NoteKind::Off);
    CHECK(off[0].e.noteId == on[0].e.noteId);
    CHECK(r.heard(3).empty());
}

TEST_CASE("A sustain pedal's lift that a full block refuses is sent in the next block", "[midi][keyboard]")
{
    Rig r;
    r.setType(3, TrackType::Plugin);
    cc(r, 3, 64, 127);
    r.blocks(1);
    r.clear();
    engine::notes::NoteEvent filler {};
    filler.kind = NoteKind::LockOnly;
    for (int i = 0; i < engine::notes::NoteRouter::kMaxEvents; ++i)
        REQUIRE(r.e->router().push(filler));
    SECTION("the pedal's own lift") { cc(r, 3, 64, 0); }
    SECTION("the track's channel is remapped") { r.midi().setInChannel(3, 9); }
    r.blocks(1);
    CHECK(r.heard(3).empty()); // the block was full
    r.blocks(1);
    const auto lift = r.heard(3);
    REQUIRE(lift.size() == 1);
    CHECK(lift[0].e.kind == NoteKind::Cc);
    CHECK(lift[0].e.key == 64);
    CHECK(lift[0].e.value == 0);
    CHECK(lift[0].e.channel == 3);
    r.clear();
    r.blocks(2);
    CHECK(r.heard(3).empty()); // once
}
