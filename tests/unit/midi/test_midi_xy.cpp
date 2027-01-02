#include "MidiRig.h"

#include <catch_amalgamated.hpp>

TEST_CASE("External XY sends only to the selected MIDI outputs and releases touch after congestion", "[midi][xy]")
{
    miditest::Rig r;
    r.setType(0, model::TrackType::Midi);
    r.midi().setUnitOutPorts(1);
    r.midi().setOutChannel(0, 16);
    r.blocks(1); // drain the initial bank and program change
    r.clear();
    r.midi().setTrackPad({1, 91, 80, 74, 71, 85, 2, 0});
    r.blocks(1);
    auto cc = r.sent(0xb0);
    REQUIRE(cc.size() == 3);
    CHECK(cc[0].bytes == std::vector<std::uint8_t>{0xbf, 85, 127});
    CHECK(cc[1].bytes == std::vector<std::uint8_t>{0xbf, 74, 91});
    CHECK(cc[2].bytes == std::vector<std::uint8_t>{0xbf, 71, 47});
    CHECK(r.sent(0xb0, 1).empty());
    r.clear();
    while (r.midi().hub().pushOut({.port = 0, .size = 1, .bytes = {0xfe}})) {}
    r.midi().setTrackPad({});
    r.blocks(1);
    CHECK(r.sent(0xb0).empty());
    r.clear();
    r.blocks(8);
    cc = r.sent(0xb0);
    REQUIRE(cc.size() == 1);
    CHECK(cc[0].bytes == std::vector<std::uint8_t>{0xbf, 85, 0});
}

TEST_CASE("Track XY reopens a replaced output and releases on disable or track change", "[midi][xy]")
{
    miditest::Rig r;
    r.setType(0, model::TrackType::Midi);
    auto& midi = r.midi();
    midi.setUnitOutPorts(1);
    midi.setCcResend(engine::midi_rt::CcResend::OnChange);
    midi.setTrackPad({1, 32, 50, 74, -1, 70});
    r.blocks(1);
    r.clear();
    midi.hub().bumpGeneration(0);
    r.blocks(10);
    auto cc = r.sent(0xb0);
    REQUIRE(cc.size() >= 2);
    CHECK(cc[0].bytes == std::vector<std::uint8_t>{0xb0, 70, 127});
    CHECK(cc[1].bytes == std::vector<std::uint8_t>{0xb0, 74, 32});
    r.clear();
    midi.setEnable(true, engine::midi_rt::Enable::NoteCc, false);
    r.blocks(2);
    cc = r.sent(0xb0);
    REQUIRE(cc.size() == 1);
    CHECK(cc[0].bytes == std::vector<std::uint8_t>{0xb0, 70, 0});
    midi.setEnable(true, engine::midi_rt::Enable::NoteCc, true);
    r.blocks(2);
    r.clear();
    r.setType(0, model::TrackType::Sample);
    r.blocks(2);
    cc = r.sent(0xb0);
    REQUIRE(cc.size() == 1);
    CHECK(cc[0].bytes == std::vector<std::uint8_t>{0xb0, 70, 0});
}

TEST_CASE("Shared XY output is opt-in, follows the touch and honors disabled axes", "[midi][xy]")
{
    using engine::fxbank::XyField;
    miditest::Rig r;
    auto& fx = r.e->xyFx();
    auto& midi = r.midi();
    midi.setUnitOutPorts(1);
    fx.onField(XyField::Touch, 1);
    fx.onField(XyField::X, 1);
    r.blocks(1);
    CHECK(r.sent(0xb0).empty());
    midi.setXyMidi(0, 7);
    midi.setXyMidi(1, 74);
    midi.setXyMidi(2, -1);
    midi.setXyMidi(3, 87);
    midi.setXyMidi(4, 1);
    r.blocks(1);
    auto cc = r.sent(0xb0);
    REQUIRE(cc.size() == 2);
    CHECK(cc[0].bytes == std::vector<std::uint8_t>{0xb6, 87, 127});
    CHECK(cc[1].bytes == std::vector<std::uint8_t>{0xb6, 74, 0});
    r.clear();
    midi.setXyMidi(0, 0);
    r.blocks(16);
    cc = r.sent(0xb0);
    REQUIRE(cc.size() == 1);
    CHECK(cc[0].bytes == std::vector<std::uint8_t>{0xb6, 87, 0});
}
