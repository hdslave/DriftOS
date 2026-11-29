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
