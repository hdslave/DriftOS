// The feedback guard (EchoGuard): a CC the MIDI stage sent and a synth echoes back is not applied again.
#include "MidiRig.h"
#include "engine/midi_rt/EchoGuard.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <cmath>

using engine::EngineEvent;
using engine::midi_rt::EchoGuard;
using miditest::Rig;
using model::TrackType;

namespace
{
constexpr double kRate = base::kEngineRate;
constexpr int kBlock = engine::kBlockFrames;

int blocksFor(double seconds) { return static_cast<int>(std::ceil(seconds * kRate / kBlock)); }

void midiTrack(Rig& r, int track, const engine::midi_rt::TxTrack& tx = {}, TrackType type = TrackType::Midi)
{
    r.setType(track, type);
    r.midi().setTrack(0, track, tx);
    r.e->sequencer().setGateSteps(0, track, tx.length); // what ParamApply gives a note track
}
void cc(Rig& r, int ch, int number, int value)
{
    r.in(r.frame() + 1, {static_cast<std::uint8_t>(0xB0 | ch), static_cast<std::uint8_t>(number),
                         static_cast<std::uint8_t>(value)});
}
int paramEvents(Rig& r, params::ParamId id)
{
    int n = 0;
    for (const auto& e : r.events(EngineEvent::Kind::MidiParam))
        n += e.value == static_cast<int>(id) ? 1 : 0;
    return n;
}
} // namespace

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
