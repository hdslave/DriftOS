// domain/PluginState setTrackPlugin (SELECT PLUGIN): the track's plug-in per scene, from the defaults, one undo step;
// setTrackPreset (PRESETS): the state and preset reference a preset load leaves, one undo step.
#include "domain/PluginState.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/notes/TrackSettings.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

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
    REQUIRE(bus.undo());
    REQUIRE(bus.undo()); // clear the custom area
    REQUIRE(domain::plugins::setTrackPlugin(bus, 1, 6, "org.example.synth", "Foundry"));
    CHECK(t.midiScale.rootNote == 60);
    REQUIRE(select()); // swapping an instrument keeps the existing track's mapping
    CHECK(t.midiScale.rootNote == 60);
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
