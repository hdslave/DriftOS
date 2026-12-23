// The key and the description of a plug-in parameter's MOTION RECORD lane (model/PluginMotion.h).
#include "model/PluginMotion.h"

#include <catch_amalgamated.hpp>

using namespace model::pluginmotion;

TEST_CASE("plug-in motion: a key names insert, plug-in and parameter, and is read back", "[model][motion]")
{
    CHECK(key(-1, "com.example.synth", 4000000000u) == "plugin:-1:com.example.synth:4000000000");
    CHECK(key(5, "lv2:urn:example:gain", "gain_db") == "plugin:5:lv2:urn:example:gain:gain_db");

    const auto clap = key(-1, "com.example.synth", 4000000000u);
    const auto a = parse(clap);
    REQUIRE(a);
    CHECK(a->insert == -1);
    CHECK(a->plugin == "com.example.synth");
    CHECK(a->id() == 4000000000u);

    const auto lv2 = key(5, "lv2:urn:example:gain", "gain_db"); // an id with ':' in it
    const auto b = parse(lv2);
    REQUIRE(b);
    CHECK(b->insert == 5);
    CHECK(b->plugin == "lv2:urn:example:gain");
    CHECK(b->parameter == "gain_db");
    CHECK_FALSE(b->id());
}

TEST_CASE("plug-in motion: other and damaged keys are not one", "[model][motion]")
{
    CHECK_FALSE(isKey("plugin.bypass"));
    for (const char* other : {"", "track.volume", "plugin.k1", "plugin:", "plugin:-1", "plugin:-1:x", "plugin:-1::4",
                              "plugin:-1:x:", "plugin:6:x:4", "plugin:-2:x:4", "plugin:a:x:4", "plugin::x:4"})
    {
        CAPTURE(other);
        CHECK_FALSE(parse(other));
    }
}

TEST_CASE("plug-in motion: a lane keeps what the plug-in says of the parameter", "[model][motion]")
{
    const Target mode {key(2, "x", 3), "Example", "Mode", 1.0, 4.0, true};
    CHECK(mode.clamp(2.6) == 3.0);
    CHECK(mode.clamp(-5.0) == 1.0);
    CHECK(mode.clamp(9.0) == 4.0);
    model::MotionLane lane;
    lane.param = mode.key;
    describe(lane, mode);
    CHECK(lane.device == "Example");
    CHECK(targetOf(lane) == mode);
}
