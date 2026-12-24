// domain/ParamReferences: what a project keeps about a plug-in's parameter goes when the plug-in asks for it (CLAP's
// params.clear): automation, modulation, HOME pins, X/Y axes and MIDI links, one undo step.
#include "domain/ParamReferences.h"

#include "domain/FxEdits.h"
#include "edit/Command.h"
#include "edit/CommandBus.h"
#include "model/PluginMotion.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <memory>
#include <optional>
#include <string>

namespace
{
using domain::plugins::PluginPlace;
constexpr const char* kSynth = "org.example.synth";
constexpr const char* kGain = "org.example.gain";
constexpr int kScene = 1, kTrack = 6, kPattern = 3;
constexpr std::uint32_t kGone = 10, kKept = 11;

model::MidiLearn link(const char* param, const char* plugin, std::uint32_t id, int track)
{
    model::MidiLearn l;
    l.param = param;
    l.pluginId = plugin;
    l.pluginParam = std::to_string(id);
    l.track = track;
    return l;
}

model::EffectSlot& slotOf(model::Project& p, base::FxSlot slot, int scene, int track)
{
    return const_cast<model::EffectSlot&>(domain::fxSlotOf(p, static_cast<int>(slot), scene, track));
}

// Track 7 of scene 2: an instrument and an effect in FX1, each with two parameters the project refers to every way.
std::unique_ptr<model::Project> project()
{
    auto p = std::make_unique<model::Project>();
    auto& scene = p->scenes[kScene];
    auto& t = scene.tracks[kTrack];
    t.type = model::TrackType::Plugin;
    t.plugin.id = kSynth;
    t.plugin.homePins = {std::to_string(kGone), std::to_string(kKept)};
    auto& fx = slotOf(*p, base::FxSlot::Fx1, kScene, kTrack);
    fx.type = model::EffectType::Plugin;
    fx.plugin.id = kGain;
    fx.plugin.xyParams = {kGone, kKept};
    for (const int insert : {-1, 0})
        for (const auto id : {kGone, kKept})
        {
            const std::string plugin = insert < 0 ? kSynth : kGain;
            model::MotionLane lane;
            lane.param = model::pluginmotion::key(insert, plugin, id);
            t.motion.push_back(lane);
            model::PluginClip clip;
            clip.track = kTrack;
            clip.insert = insert;
            clip.pluginId = plugin;
            clip.paramId = id;
            scene.patterns[kPattern].pluginClips.push_back(clip);
            model::ModLink mod;
            mod.insert = insert;
            mod.pluginId = plugin;
            mod.paramId = id;
            t.lfo.links.push_back(mod);
        }
    p->midiLearn = {link("plugin", kSynth, kGone, kTrack), link("plugin", kSynth, kKept, kTrack),
                    link("fx1.plugin", kGain, kGone, kTrack)};
    return p;
}

int count(const model::Track& t, const model::Pattern& n, int insert, std::uint32_t id)
{
    const std::string plugin = insert < 0 ? kSynth : kGain;
    int found = 0;
    for (const auto& l : t.motion)
        found += l.param == model::pluginmotion::key(insert, plugin, id) ? 1 : 0;
    for (const auto& c : n.pluginClips)
        found += c.insert == insert && c.pluginId == plugin && c.paramId == id ? 1 : 0;
    for (const auto& l : t.lfo.links)
        found += l.insert == insert && l.pluginId == plugin && l.paramId == id ? 1 : 0;
    return found;
}
} // namespace

TEST_CASE("domain: a parameter a plug-in asks to have forgotten leaves the project in one undo step",
          "[domain][plugin][clap-rules]")
{
    edit::CommandBus bus;
    bus.replaceProject(project());
    const auto before = std::make_unique<model::Project>(bus.project());
    const auto& t = bus.project().scenes[kScene].tracks[kTrack];
    const auto& n = bus.project().scenes[kScene].patterns[kPattern];
    const auto& fx = domain::fxSlotOf(bus.project(), static_cast<int>(base::FxSlot::Fx1), kScene, kTrack);
    const auto& links = bus.project().midiLearn;
    const auto clear = [&](std::optional<base::FxSlot> slot, const char* id, domain::plugins::ParamReferences which)
    { return domain::plugins::clearParamReferences(bus.project(), {kScene, kTrack, slot}, id, kGone, which); };

    SECTION("everything, of the instrument")
    {
        REQUIRE(bus.execute(clear({}, kSynth, {.everything = true})));
        CHECK(count(t, n, -1, kGone) == 0);
        CHECK(count(t, n, -1, kKept) == 3);
        CHECK(count(t, n, 0, kGone) == 3); // the same id in another plug-in is another parameter
        CHECK(t.plugin.homePins[0].empty());
        CHECK(t.plugin.homePins[1] == std::to_string(kKept));
        CHECK(fx.plugin.xyParams[0] == kGone);
        CHECK(links == std::vector {before->midiLearn[1], before->midiLearn[2]});
    }
    SECTION("everything, of an insert")
    {
        REQUIRE(bus.execute(clear(base::FxSlot::Fx1, kGain, {.everything = true})));
        CHECK(count(t, n, 0, kGone) == 0);
        CHECK(count(t, n, 0, kKept) == 3);
        CHECK(count(t, n, -1, kGone) == 3);
        CHECK(fx.plugin.xyParams[0] == UINT32_MAX);
        CHECK(fx.plugin.xyParams[1] == kKept);
        CHECK(t.plugin.homePins[0] == std::to_string(kGone));
        CHECK(links == std::vector {before->midiLearn[0], before->midiLearn[1]});
    }
    SECTION("its automation alone")
    {
        REQUIRE(bus.execute(clear({}, kSynth, {.automation = true})));
        CHECK(count(t, n, -1, kGone) == 1); // the modulation
        CHECK(t.lfo.links == before->scenes[kScene].tracks[kTrack].lfo.links);
        CHECK(links == before->midiLearn);
    }
    SECTION("its modulation alone")
    {
        REQUIRE(bus.execute(clear({}, kSynth, {.modulation = true})));
        CHECK(count(t, n, -1, kGone) == 2); // the lane and the clip
        CHECK(t.motion == before->scenes[kScene].tracks[kTrack].motion);
    }
    REQUIRE(bus.undo());
    CHECK_FALSE(bus.canUndo());
    CHECK(t.motion == before->scenes[kScene].tracks[kTrack].motion);
    CHECK(t.lfo.links == before->scenes[kScene].tracks[kTrack].lfo.links);
    CHECK(t.plugin.homePins == before->scenes[kScene].tracks[kTrack].plugin.homePins);
    CHECK(n.pluginClips == before->scenes[kScene].patterns[kPattern].pluginClips);
    CHECK(fx.plugin.xyParams == std::array {kGone, kKept});
    CHECK(links == before->midiLearn);
}

TEST_CASE("domain: a parameter nothing refers to, or of a plug-in that has left, clears nothing",
          "[domain][plugin][clap-rules]")
{
    const auto p = project();
    const domain::plugins::ParamReferences all {.everything = true};
    CHECK(domain::plugins::clearParamReferences(*p, {kScene, kTrack}, kSynth, 99, all) == nullptr);
    CHECK(domain::plugins::clearParamReferences(*p, {kScene, kTrack}, "org.example.other", kGone, all) == nullptr);
    CHECK(domain::plugins::clearParamReferences(*p, {kScene, kTrack + 1}, kSynth, kGone, all) == nullptr);
    CHECK(domain::plugins::clearParamReferences(*p, {base::kScenes, kTrack}, kSynth, kGone, all) == nullptr);
    CHECK(domain::plugins::clearParamReferences(*p, {kScene, kTrack}, kSynth, kGone, {}) == nullptr);
}

TEST_CASE("domain: a MIDI link another place still needs stays", "[domain][plugin][clap-rules]")
{
    const domain::plugins::ParamReferences all {.everything = true};
    auto p = project();
    p->midiLearn = {link("plugin", kSynth, kGone, kTrack), link("plugin", kSynth, kGone, -1),
                    link("master.plugin", kGain, kGone, -1)};
    const auto left = [&](const PluginPlace& place, const char* id)
    {
        edit::CommandBus bus;
        bus.replaceProject(std::make_unique<model::Project>(*p));
        bus.execute(domain::plugins::clearParamReferences(*p, place, id, kGone, all));
        return bus.project().midiLearn;
    };
    CHECK(left({kScene, kTrack}, kSynth) == std::vector {p->midiLearn[2]});

    // The same instrument on another track: the link of the selected track still reaches it.
    p->scenes[4].tracks[kTrack + 1].type = model::TrackType::Plugin;
    p->scenes[4].tracks[kTrack + 1].plugin.id = kSynth;
    CHECK(left({kScene, kTrack}, kSynth) == std::vector {p->midiLearn[1], p->midiLearn[2]});
    // On the same track in another scene: so does the track's own.
    p->scenes[4].tracks[kTrack].type = model::TrackType::Plugin;
    p->scenes[4].tracks[kTrack].plugin.id = kSynth;
    CHECK(left({kScene, kTrack}, kSynth) == p->midiLearn);

    // A MASTER effect: its axes and its link (no automation, no modulation there).
    auto& master = slotOf(*p, base::FxSlot::Master, kScene, 0);
    master.type = model::EffectType::Plugin;
    master.plugin.id = kGain;
    master.plugin.xyParams = {kGone, UINT32_MAX};
    CHECK(left({kScene, 0, base::FxSlot::Master}, kGain) == std::vector {p->midiLearn[0], p->midiLearn[1]});
    auto& other = slotOf(*p, base::FxSlot::Master, 0, 0);
    other = master;
    CHECK(left({kScene, 0, base::FxSlot::Master}, kGain) == p->midiLearn);
}
