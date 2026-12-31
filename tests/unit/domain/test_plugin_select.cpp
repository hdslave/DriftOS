// domain/PluginState setTrackPlugin (SELECT PLUGIN): the track's plug-in per scene, from the defaults, one undo step;
// setTrackPreset (PRESETS): the state and preset reference a preset load leaves, one undo step.
#include "domain/PluginState.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/notes/TrackSettings.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <span>
#include <string>
#include <vector>

TEST_CASE("domain: SELECT PLUGIN sets the track's plug-in in one undo step", "[domain][plugin]")
{
    edit::CommandBus bus;
    const auto& plugin = bus.project().scenes[1].tracks[6].plugin;
    REQUIRE(domain::plugins::setTrackPlugin(bus, 1, 6, "org.example.synth", "Synth"));
    CHECK(plugin.id == "org.example.synth");
    CHECK(plugin.name == "Synth");
    CHECK(plugin.state.empty());
    CHECK(bus.project().scenes[0].tracks[6].plugin.id.empty()); // per scene
    CHECK_FALSE(domain::plugins::setTrackPlugin(bus, 1, 6, "org.example.synth", "Synth")); // unchanged

    REQUIRE(domain::plugins::recordPluginState(bus, 1, 6, "sha256:abc"));
    REQUIRE(domain::plugins::setTrackPlugin(bus, 1, 6, "org.example.other", "Other"));
    CHECK(plugin.state.empty()); // a new plug-in starts from its defaults
    REQUIRE(bus.undo());
    CHECK(plugin.id == "org.example.synth");
    CHECK(plugin.state == "sha256:abc");

    REQUIRE(domain::plugins::setTrackPlugin(bus, 1, 6, "", "ignored")); // NONE
    CHECK(plugin.id.empty());
    CHECK(plugin.name.empty());
    CHECK_FALSE(domain::plugins::setTrackPlugin(bus, 16, 0, "x", "x"));
    CHECK_FALSE(domain::plugins::setTrackPlugin(bus, 0, -1, "x", "x"));
}

TEST_CASE("domain: SELECT PLUGIN aligns Foundry pads on a fresh track in one undo step", "[domain][plugin][foundry]")
{
    edit::CommandBus bus;
    const auto& t = bus.project().scenes[1].tracks[6];
    const auto select = [&] { return domain::plugins::setTrackPlugin(bus, 1, 6, "com.hdslave.foundry", "Foundry"); };
    REQUIRE(select());
    engine::notes::TrackSettings keys;
    keys.type = model::TrackType::Plugin;
    REQUIRE(t.midiScale.type == model::scales::kDrumMap);
    keys.midiScaleType = static_cast<std::uint8_t>(t.midiScale.type);
    keys.drumNotes = t.midiScale.drumNotes;
    for (int pad = 0; pad < base::kPads; ++pad)
        CHECK(engine::notes::midiScalePadNote(keys, pad) == 36 + pad);
    CHECK(bus.project().scenes[0].tracks[6].midiScale == model::MidiScale {});
    REQUIRE(bus.undo());
    CHECK(t.plugin.id.empty());
    CHECK(t.midiScale == model::MidiScale {});
    REQUIRE(bus.redo());
    CHECK(t.plugin.id == "com.hdslave.foundry");
    CHECK(t.midiScale.rootNote == 36);
    CHECK(t.midiScale.type == model::scales::kDrumMap);
    REQUIRE(bus.undo());

    const auto where = base::Scope::ofTrack(base::SceneIndex {1}, base::TrackIndex {6});
    REQUIRE(bus.execute(std::make_unique<edit::SetParam>(params::ParamId::MidiScaleDegreeOffset, where, 8)));
    REQUIRE(select());
    CHECK(t.midiScale.rootNote == 60);
    CHECK(t.midiScale.degreeOffset == 8);
    REQUIRE(domain::plugins::setTrackPlugin(bus, 1, 6, "org.example.synth", "Synth"));
    CHECK(t.midiScale.degreeOffset == 8); // a scale the player changed stays, either way
}

TEST_CASE("domain: the keys a plug-in names go on the pads of a track without a scale of its own", "[domain][plugin][pads]")
{
    edit::CommandBus bus;
    const auto& t = bus.project().scenes[1].tracks[6];
    std::vector<std::string> names;
    for (int k = 0; k < 20; ++k)
        names.push_back("Drum " + std::to_string(k + 1));
    std::vector<model::drums::NamedKey> keys;
    for (int k = 0; k < 20; ++k)
        keys.push_back({60 - k, names[static_cast<std::size_t>(k)]});
    const auto full = model::drums::namedPadMap("Kit", keys);
    const auto few = model::drums::namedPadMap("Kit", std::span(keys).first(3));
    CHECK(full.type == model::scales::kDrumMap);
    CHECK(full.drumMapName == "Kit");
    CHECK(full.drumNotes.front() == 60); // the plug-in's order, the first sixteen
    CHECK(full.drumNotes.back() == 45);
    CHECK(full.drumNames.back() == "Drum 16");
    CHECK(few.drumNotes[2] == 58);
    CHECK(few.drumNotes[3] == model::scales::kDrumOff);
    CHECK(few.drumNames[3].empty());
    CHECK(model::drums::namedPadMap("Kit", {}) == model::MidiScale {});

    REQUIRE(domain::plugins::setTrackPlugin(bus, 1, 6, "org.example.kit", "Kit"));
    CHECK_FALSE(domain::plugins::givePadMap(bus, 1, 6, model::MidiScale {}));
    CHECK_FALSE(domain::plugins::givePadMap(bus, 16, 6, full));
    REQUIRE(domain::plugins::givePadMap(bus, 1, 6, full)); // one undo step
    CHECK(t.midiScale == full);
    REQUIRE(bus.undo());
    CHECK(t.midiScale == model::MidiScale {});
    CHECK(t.plugin.id == "org.example.kit");
    REQUIRE(bus.redo());

    SECTION("other names later")
    {
        REQUIRE(bus.undo());
        REQUIRE(bus.canRedo());
        CHECK_FALSE(domain::plugins::followPadMap(bus, 1, 6, full, few)); // the pads are not on the names
        CHECK_FALSE(domain::plugins::followPadMap(bus, 1, 6, model::MidiScale {}, full)); // nor ever were
        CHECK(t.midiScale == model::MidiScale {});
        REQUIRE(bus.redo());
        REQUIRE(domain::plugins::followPadMap(bus, 1, 6, full, few));
        CHECK(t.midiScale == few);
        CHECK_FALSE(domain::plugins::turnPadMapOn(bus, 1, 6, full)); // they are on names already
        REQUIRE(bus.undo()); // no step of its own: undo is the giving of the map
        CHECK(t.midiScale == model::MidiScale {});
        CHECK(t.plugin.id == "org.example.kit");
    }
    SECTION("the next plug-in takes them away again")
    {
        REQUIRE(domain::plugins::setTrackPlugin(bus, 1, 6, "org.example.synth", "Synth", &full));
        CHECK(t.midiScale == model::MidiScale {});
        REQUIRE(bus.undo()); // with the plug-in, one step
        CHECK(t.midiScale == full);
        CHECK(t.plugin.id == "org.example.kit");
        REQUIRE(domain::plugins::setTrackPlugin(bus, 1, 6, "com.hdslave.foundry", "Foundry", &full));
        CHECK(t.midiScale == model::drums::foundryPadMap());
    }
    SECTION("a scale the player changed stays")
    {
        const auto where = base::Scope::ofTrack(base::SceneIndex {1}, base::TrackIndex {6});
        REQUIRE(bus.execute(std::make_unique<edit::SetParam>(params::ParamId::MidiScaleDegreeOffset, where, 8)));
        const auto own = t.midiScale;
        CHECK_FALSE(domain::plugins::givePadMap(bus, 1, 6, few));
        CHECK_FALSE(domain::plugins::followPadMap(bus, 1, 6, full, few));
        REQUIRE(domain::plugins::setTrackPlugin(bus, 1, 6, "org.example.synth", "Synth", &full));
        CHECK(t.midiScale == own);
    }
}

TEST_CASE("domain: swapping instruments brings Foundry's pads and takes them away again", "[domain][plugin][foundry]")
{
    edit::CommandBus bus;
    const auto& t = bus.project().scenes[1].tracks[6];
    const auto choose = [&](const char* id) { return domain::plugins::setTrackPlugin(bus, 1, 6, id, "Name"); };
    const auto map = model::drums::foundryPadMap();
    CHECK(map.drumNames.front() == "Bass Drum");
    CHECK(map.drumNames[8] == "Low Tom");
    CHECK(map.drumNames.back() == "Conga");
    REQUIRE(choose("org.example.synth"));
    REQUIRE(choose("com.hdslave.foundry"));
    CHECK(t.midiScale == map);
    REQUIRE(bus.undo());
    CHECK(t.plugin.id == "org.example.synth");
    CHECK(t.midiScale == model::MidiScale {});
    REQUIRE(bus.redo());
    const std::string next = GENERATE("org.example.synth", "");
    CAPTURE(next);
    SECTION("the map as Foundry gave it")
    {
        REQUIRE(choose(next.c_str()));
        CHECK(t.midiScale == model::MidiScale {});
        REQUIRE(bus.undo());
        CHECK(t.plugin.id == "com.hdslave.foundry");
        CHECK(t.midiScale == map);
    }
    SECTION("the map 0.0.7 gave, without the names")
    {
        auto old = map;
        old.drumNames = {};
        const_cast<model::Project&>(bus.project()).scenes[1].tracks[6].midiScale = old;
        REQUIRE(choose(next.c_str()));
        CHECK(t.midiScale == model::MidiScale {});
    }
    SECTION("a map the player changed")
    {
        const auto where = base::Scope::ofTrack(base::SceneIndex {1}, base::TrackIndex {6});
        REQUIRE(bus.execute(std::make_unique<edit::SetParam>(params::ParamId::DrumNote1, where, 40)));
        const auto changed = t.midiScale;
        REQUIRE(choose(next.c_str()));
        CHECK(t.midiScale == changed);
    }
}

TEST_CASE("domain: DRUM MAP chosen on a Foundry track without a map loads its drums", "[domain][plugin][foundry]")
{
    edit::CommandBus bus;
    auto& t = const_cast<model::Project&>(bus.project()).scenes[1].tracks[6];
    const auto choose = [&] {
        auto change = domain::plugins::chooseDrumMap(bus.project(), 1, 6);
        return change && bus.execute(std::move(change));
    };
    t.type = model::TrackType::Midi;
    CHECK_FALSE(choose());
    t.type = model::TrackType::Plugin;
    t.plugin.id = "org.example.synth";
    CHECK_FALSE(choose());
    t.plugin.id = "com.hdslave.foundry";
    t.midiScale.type = 6;
    t.midiScale.rootNote = 48;
    REQUIRE(choose());
    CHECK(t.midiScale.type == model::scales::kDrumMap);
    CHECK(t.midiScale.drumNotes == model::drums::foundryPadMap().drumNotes);
    CHECK(t.midiScale.drumNames == model::drums::foundryPadMap().drumNames);
    CHECK(t.midiScale.rootNote == 48); // the player's, for the other scales
    REQUIRE(bus.undo());
    CHECK(t.midiScale.type == 6);
    t.midiScale.drumNotes[3] = 50; // a map of the player's own comes back as it was
    CHECK_FALSE(choose());
}

TEST_CASE("domain: a preset load names the new state and the preset in one undo step", "[domain][plugin][presets]")
{
    edit::CommandBus bus;
    const auto& plugin = bus.project().scenes[2].tracks[4].plugin;
    CHECK_FALSE(domain::plugins::setTrackPreset(bus, 2, 4, "sha256:new", "plugin:pad")); // no plug-in there
    REQUIRE(domain::plugins::setTrackPlugin(bus, 2, 4, "org.example.synth", "Synth"));
    // The host records the live state first (no undo step), then the preset's step.
    REQUIRE(domain::plugins::recordPluginState(bus, 2, 4, "sha256:before"));
    const auto depth = bus.history().undoDepth();
    REQUIRE(domain::plugins::setTrackPreset(bus, 2, 4, "sha256:pad", "plugin:pad"));
    CHECK(bus.history().undoDepth() == depth + 1);
    CHECK(bus.undoLabel() == "LOAD PRESET");
    CHECK(plugin.state == "sha256:pad");
    CHECK(plugin.preset == "plugin:pad");
    CHECK(plugin.id == "org.example.synth"); // the rest is kept
    CHECK(plugin.name == "Synth");
    CHECK_FALSE(domain::plugins::setTrackPreset(bus, 2, 4, "sha256:pad", "plugin:pad")); // unchanged
    REQUIRE(domain::plugins::setTrackPreset(bus, 2, 4, "sha256:init", "", "INIT PRESET"));
    CHECK(bus.undoLabel() == "INIT PRESET");
    CHECK(plugin.preset.empty());
    REQUIRE(bus.undo());
    CHECK(plugin.state == "sha256:pad");
    CHECK(plugin.preset == "plugin:pad");
    REQUIRE(bus.undo());
    CHECK(plugin.state == "sha256:before");
    CHECK(plugin.preset.empty());
    REQUIRE(bus.redo());
    CHECK(plugin.preset == "plugin:pad");
    // SELECT PLUGIN starts the next plug-in without a preset.
    REQUIRE(domain::plugins::setTrackPlugin(bus, 2, 4, "org.example.other", "Other"));
    CHECK(plugin.preset.empty());
    CHECK_FALSE(domain::plugins::setTrackPreset(bus, 16, 0, "x", "y"));
}
