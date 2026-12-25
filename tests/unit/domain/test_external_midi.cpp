// domain::externalMidi: one EXTERNAL MIDI track type over the two stored ones. What a track becomes on entering, leaving
// and re-entering it, when a Generic MIDI track moves to TrackType::As1, and that a stored track is left alone otherwise.
#include "domain/ExternalMidi.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/InputCodes.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <utility>

namespace em = domain::externalMidi;
using model::TrackType;

namespace
{
constexpr int kScene = 1, kTrack = 4;

struct Rig
{
    edit::CommandBus bus;
    explicit Rig(TrackType type, std::string_view key = {}, int synthInput = 0)
        : bus([&] {
              auto p = model::newProject();
              auto& t = p->scenes[kScene].tracks[kTrack];
              t.type = type;
              t.midi.synthPreset = key;
              t.midi.cc1[2] = {23, 99, true, {}};
              t.midi.notes[0] = 41;
              t.synthInput = synthInput;
              t.motion.resize(2);
              return p;
          }())
    {
    }
    const model::Track& track() const { return bus.project().scenes[kScene].tracks[kTrack]; }
    bool run(std::unique_ptr<edit::Command> c)
    {
        if (! c)
            return false;
        bus.execute(std::move(c));
        return true;
    }
    int dropped = 0;
    bool type(TrackType t) { return run(em::changeType(bus.project(), kScene, kTrack, t, dropped)); }
    bool audio(int mode) { return run(em::setAudioIn(bus.project(), kScene, kTrack, mode)); }
    bool preset(std::string_view key)
    {
        auto next = track().midi;
        next.synthPreset = key;
        return run(em::setPreset(bus.project(), kScene, kTrack, std::move(next)));
    }
};
} // namespace

TEST_CASE("external midi: a track that was never one starts on Generic MIDI", "[external-midi]")
{
    // Both stored values mean the one type on the screens.
    const auto picked = GENERATE(TrackType::Midi, TrackType::As1);
    const auto from = GENERATE(TrackType::Sample, TrackType::Thru, TrackType::Plugin);
    Rig r(from);
    const auto before = r.track();
    REQUIRE(r.type(picked));
    CHECK(r.track().type == TrackType::Midi);
    CHECK(em::preset(r.track()) == model::kGenericSynthPreset);
    CHECK(em::audioIn(r.track()) == 0);
    CHECK(r.track().midi == before.midi);
    CHECK(r.dropped == 2); // the old type's motion lanes, as on every type change
    REQUIRE(r.bus.undo());
    CHECK(r.track() == before);
    CHECK_FALSE(r.bus.canUndo());
}

TEST_CASE("external midi: picking it on either stored type changes nothing", "[external-midi]")
{
    const auto stored = GENERATE(TrackType::Midi, TrackType::As1);
    const auto picked = GENERATE(TrackType::Midi, TrackType::As1);
    Rig r(stored);
    CHECK_FALSE(r.type(picked));
    CHECK(r.dropped == 0);
    CHECK(r.track().motion.size() == 2);
}

TEST_CASE("external midi: a preset or AUDIO IN moves a stock MIDI track in one undo step", "[external-midi]")
{
    Rig r(TrackType::Midi);
    const auto before = r.track();
    SECTION("a synth preset")
    {
        REQUIRE(r.preset("Maker/Device"));
        CHECK(em::preset(r.track()) == "Maker/Device");
        CHECK(em::audioIn(r.track()) == 0);
    }
    SECTION("the TORAIZ AS-1")
    {
        REQUIRE(r.preset(model::kAs1SynthPreset));
        CHECK(r.track().usesAs1());
    }
    SECTION("AUDIO IN")
    {
        REQUIRE(r.audio(model::input::kSynthInputStereo));
        CHECK(em::audioIn(r.track()) == model::input::kSynthInputStereo);
        CHECK(em::preset(r.track()) == model::kGenericSynthPreset); // not the AS-1 of an empty key
        CHECK_FALSE(r.track().usesAs1());
    }
    CHECK(r.track().type == TrackType::As1);
    CHECK(r.track().midi.cc1 == before.midi.cc1);
    CHECK(r.track().midi.notes == before.midi.notes);
    CHECK(r.track().motion == before.motion); // the same track to the player: its lanes stay
    REQUIRE(r.bus.undo());
    CHECK(r.track() == before);
    CHECK_FALSE(r.bus.canUndo());
}

TEST_CASE("external midi: AUDIO IN back to OFF keeps Generic MIDI", "[external-midi]")
{
    Rig r(TrackType::Midi);
    CHECK_FALSE(r.audio(0));
    REQUIRE(r.audio(model::input::kSynthInputIn1));
    CHECK_FALSE(r.audio(model::input::kSynthInputIn1));
    REQUIRE(r.audio(0));
    CHECK(em::audioIn(r.track()) == 0);
    CHECK(em::preset(r.track()) == model::kGenericSynthPreset);
}

TEST_CASE("external midi: words a stock MIDI track stores but does not play stay unheard", "[external-midi]")
{
    // An older version leaves these behind when External Synth is changed to MIDI.
    Rig r(TrackType::Midi, "Maker/Device", model::input::kSynthInputIn2);
    CHECK(em::preset(r.track()) == model::kGenericSynthPreset);
    CHECK(em::audioIn(r.track()) == 0);
    SECTION("a new preset does not switch the old input on")
    {
        REQUIRE(r.preset("Maker/Other"));
        CHECK(em::audioIn(r.track()) == 0);
        CHECK(em::preset(r.track()) == "Maker/Other");
    }
    SECTION("AUDIO IN does not bring the old preset back")
    {
        REQUIRE(r.audio(model::input::kSynthInputIn2));
        CHECK(em::audioIn(r.track()) == model::input::kSynthInputIn2);
        CHECK(em::preset(r.track()) == model::kGenericSynthPreset);
    }
    SECTION("nor does a trip through SAMPLE")
    {
        REQUIRE(r.type(TrackType::Sample));
        REQUIRE(r.type(TrackType::Midi));
        CHECK(r.track().type == TrackType::Midi);
        CHECK(em::preset(r.track()) == model::kGenericSynthPreset);
        CHECK(em::audioIn(r.track()) == 0);
    }
}

TEST_CASE("external midi: a track comes back from another type as it left", "[external-midi]")
{
    const auto via = GENERATE(TrackType::Sample, TrackType::Thru, TrackType::Plugin);
    const std::string key = GENERATE("", "TORAIZ AS-1", "generic", "Maker/Device");
    const int input = GENERATE(0, 1);
    Rig r(TrackType::As1, key == "TORAIZ AS-1" ? std::string(model::kAs1SynthPreset)
                          : key == "generic"   ? std::string(model::kGenericSynthPreset)
                                               : key, input);
    const auto before = r.track();
    const std::string preset(em::preset(before));
    CAPTURE(preset, input);
    REQUIRE(r.type(via));
    CHECK(r.track().type == via);
    REQUIRE(r.type(TrackType::Midi));
    CHECK(r.track().type == TrackType::As1);
    CHECK(em::preset(r.track()) == preset);
    CHECK(em::audioIn(r.track()) == input);
    CHECK(r.track().midi.cc1 == before.midi.cc1);
    REQUIRE(r.bus.undo());
    REQUIRE(r.bus.undo());
    CHECK(r.track() == before);
}

TEST_CASE("external midi: other tracks take no preset and no AUDIO IN", "[external-midi]")
{
    Rig r(GENERATE(TrackType::Sample, TrackType::Thru, TrackType::Plugin));
    CHECK_FALSE(r.preset("Maker/Device"));
    CHECK_FALSE(r.audio(1));
    CHECK_FALSE(em::changeType(r.bus.project(), base::kScenes, 0, TrackType::Midi, r.dropped));
    CHECK_FALSE(em::changeType(r.bus.project(), 0, -1, TrackType::Midi, r.dropped));
}
