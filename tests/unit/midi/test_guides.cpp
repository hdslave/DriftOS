#include "midi/Guides.h"

#include <catch_amalgamated.hpp>

using Type = midi::GuideControl::Type;

TEST_CASE("MIDI guide CSV resolves CC, paired CC, and NRPN addresses", "[midi-guide]")
{
    const auto guide = midi::readGuide(
        "\xef\xbb\xbf" "section,parameter_name,cc_msb,cc_lsb,nrpn_msb,nrpn_lsb\r\n"
        "Filter,\"Cutoff, coarse\",17,,,\r\n"
        "Filter,\"Cutoff \"\"fine\"\"\",21,53,,\r\n"
        "Modulation,Envelope,,,8,6");
    REQUIRE(guide);
    const auto& c = guide.value();
    REQUIRE(c.size() == 3);
    CHECK(c[0].name == "Cutoff, coarse");
    CHECK(c[0].type == Type::Cc7);
    CHECK(c[0].number == 17);
    CHECK(c[1].name == "Cutoff \"fine\"");
    CHECK(c[1].type == Type::Cc14);
    CHECK(c[1].number == 21);
    CHECK(c[2].section == "Modulation");
    CHECK(c[2].type == Type::Nrpn);
    CHECK(c[2].number == 1030);
    CHECK_FALSE(midi::readGuide("parameter_name,cc_msb\nTest,2\n\""));
}

TEST_CASE("MIDI trigger CSV keeps fixed drum notes and names in file order", "[midi-guide]")
{
    const auto map = midi::readTriggers(
        "\xef\xbb\xbf" "sound_name,note_number_min_value,note_number_max_value,note_number_default_value\r\n"
        "\"Kick, hard\",0,,\r\n"
        "Chromatic,20,60,\r\n"
        "Clap,40,40,127\r\n"
        "Clap soft,127,127,\r\n"
        "Invalid,36,,132\r\n");
    REQUIRE(map);
    REQUIRE(map.value().size() == 3);
    CHECK(map.value()[0].name == "Kick, hard");
    CHECK(map.value()[0].note == 0);
    CHECK(map.value()[1].note == 127);
    CHECK(map.value()[2].note == 127);
    CHECK_FALSE(midi::readTriggers("parameter_name,cc_msb\nKick,2\n"));
    CHECK_FALSE(midi::readTriggers("sound_name,note_number_default_value\n\"Kick,36\n"));
}
