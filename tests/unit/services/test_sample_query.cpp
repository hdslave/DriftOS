#include "services/library/SampleQuery.h"
#include <catch_amalgamated.hpp>

TEST_CASE("Library search combines location, pack, group, key and tempo", "[library]")
{
    using services::library::SampleQuery;
    SampleQuery q("kind:drums pack:Jazz location:usb key:Am bpm:117-123 snare");
    CHECK(q.matches("$Ext:USB/Jazz", "Snare_Am_120BPM.wav"));
    CHECK_FALSE(q.matches("$Ext:USB/Jazz", "Snare_A_120BPM.wav"));
    CHECK_FALSE(q.matches("$Lib/Jazz", "Snare_Am_120BPM.wav"));
    CHECK_FALSE(q.matches("$Ext:USB/Rock", "Snare_Am_120BPM.wav"));
    CHECK_FALSE(q.matches("$Ext:USB/Jazz", "Kick_Am_120BPM.wav"));
    CHECK(q.tempo("Snare_Am_120BPM.wav", 0));
    CHECK_FALSE(q.tempo("Snare_Am_120BPM.wav", 100));
    CHECK(q.tempo("Snare.wav", 120));
    CHECK_FALSE(q.tempo("hit_1120.wav", 0));
    CHECK_FALSE(SampleQuery("bpm:abc").matches("x", "x.wav"));
    CHECK(SampleQuery("big kick").matches("", "BIG KICK.wav"));
    CHECK_FALSE(SampleQuery("big kick").matches("", "big slow kick.wav"));
    CHECK(SampleQuery("kind:loop").matches("", "Break_92bpm.aif"));
    CHECK_FALSE(SampleQuery("key:C").matches("", "Lead_C#_118bpm.wav"));
}
