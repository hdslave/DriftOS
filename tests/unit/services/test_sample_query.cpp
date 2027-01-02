#include "services/library/SampleQuery.h"
#include <catch_amalgamated.hpp>

TEST_CASE("Library search combines location, pack, group, key and tempo", "[library]")
{
    using services::library::SampleQuery;
    const auto matches = [](const SampleQuery& q, std::string_view dir, std::string_view file) {
        return q.matchesFile(q.folder(dir), file);
    };
    SampleQuery q("kind:drums pack:Jazz location:usb key:Am bpm:117-123 snare");
    CHECK(matches(q, "$Ext:USB/Jazz", "Snare_Am_120BPM.wav"));
    CHECK_FALSE(matches(q, "$Ext:USB/Jazz", "Snare_A_120BPM.wav"));
    CHECK_FALSE(matches(q, "$Lib/Jazz", "Snare_Am_120BPM.wav"));
    CHECK_FALSE(matches(q, "$Ext:USB/Rock", "Snare_Am_120BPM.wav"));
    CHECK_FALSE(matches(q, "$Ext:USB/Jazz", "Kick_Am_120BPM.wav"));
    CHECK_FALSE(matches(SampleQuery("kind:drums"), "$Ext:Drum USB/Keys", "Lead.wav"));
    CHECK(matches(SampleQuery("kind:drums"), "$Ext:Drum USB/Keys", "Clap.wav"));
    CHECK(matches(SampleQuery("kind:drums"), "$Ext:USB/My Drums", "Hit.wav"));
    CHECK(q.tempo("Snare_Am_120BPM.wav", 0));
    CHECK_FALSE(q.tempo("Snare_Am_120BPM.wav", 100));
    CHECK(q.tempo("Snare.wav", 120));
    CHECK_FALSE(q.tempo("hit_1120.wav", 0));
    CHECK_FALSE(matches(SampleQuery("bpm:abc"), "x", "x.wav"));
    CHECK(matches(SampleQuery("big kick"), "", "BIG KICK.wav"));
    CHECK_FALSE(matches(SampleQuery("big kick"), "", "big slow kick.wav"));
    CHECK(matches(SampleQuery("kind:loop"), "", "Break_92bpm.aif"));
    CHECK_FALSE(matches(SampleQuery("key:C"), "", "Lead_C#_118bpm.wav"));
}
