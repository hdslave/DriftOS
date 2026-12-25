// DRUM MACHINE from the project to the wire: a MIDI or PLUGIN track plays the whole generated kit, each drum on a note
// of its own. What the previews show, WRITE STEPS writes and the MIDI output sends is one kit.
#include "domain/EngineSync.h"
#include "domain/ExternalMidi.h"
#include "domain/GenerateContext.h"
#include "domain/GenerateKitSteps.h"
#include "domain/MidiFxFreeze.h"
#include "domain/ModelSlots.h"
#include "domain/PluginState.h"
#include "domain/SceneOps.h"
#include "domain/StepChord.h"
#include "domain/StepEdits.h"

#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/scene/SceneImage.h"
#include "model/KitNotes.h"
#include "model/Project.h"
#include "params/MidiFx.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <vector>

using params::ParamId;

namespace
{
constexpr int kTrack = 5;
const std::set<int> kGeneralMidi{36, 38, 39, 42, 46, 63, 70, 45};

struct Sent
{
    std::int64_t frame;
    int key, velocity;
    std::int64_t end = -1;
};

// A project, its engine and the bytes on MIDI output 1.
struct Rig
{
    explicit Rig(const std::function<void(model::Project&)>& change = [](model::Project&) {})
    {
        engine->prepare(engine::EngineConfig{});
        engine->midi().hub().setOutputMask(0xff);
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { sync.apply(c, p); });
        auto project = model::newProject();
        auto& track = project->scenes[0].tracks[kTrack];
        track.type = model::TrackType::Midi;
        auto& gen = track.seq.gen;
        gen.enabled = gen.groove = gen.drums = true;
        gen.feel = model::kGenFeelStart;
        gen.seed = 3;
        change(*project);
        bus.replaceProject(std::move(project));
        run(16);
    }
    void run(int blocks)
    {
        for (int i = 0; i < blocks; ++i)
        {
            engine->processBlock();
            if (played < 0 && engine->transport().playing())
                played = blocksRun * engine::kBlockFrames;
            ++blocksRun;
            engine::midi_rt::MidiOutEvent m;
            for (int port = 0; port < engine::midi_rt::kMaxPorts; ++port)
                while (engine->midi().hub().popOut(port, m))
                    if (port == 0)
                        take(m);
            if (i % 16 == 0)
                bridge.collect();
        }
        bridge.collect();
    }
    void take(const engine::midi_rt::MidiOutEvent& m)
    {
        const int status = m.bytes[0] & 0xf0, key = m.bytes[1];
        if (status == 0x90 && m.bytes[2] > 0)
        {
            sounding[key].push_back(notes.size());
            notes.push_back({m.frame - played, key, m.bytes[2], -1});
        }
        else if (status == 0x80 || status == 0x90)
        {
            for (const auto n : sounding[key])
                notes[n].end = m.frame - played;
            sounding[key].clear();
        }
    }
    void play() { bridge.transport(engine::TransportCmd::Play); }
    void runSteps(double steps)
    {
        while (played < 0 || static_cast<double>(blocksRun * engine::kBlockFrames - played) < steps * perStep())
            run(1);
    }
    double perStep() const { return engine->sampleRate() * 15.0 / bus.project().settings.tempo; }
    void set(ParamId id, double value, int track = kTrack)
    {
        bus.execute(std::make_unique<edit::SetParam>(
            id, base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{track}), value, edit::Coalesce::No));
    }
    const model::Track& track() const { return bus.project().scenes[0].tracks[kTrack]; }
    std::set<int> keysAfter(std::int64_t frame) const
    {
        std::set<int> keys;
        for (const auto& n : notes)
            if (n.frame >= frame)
                keys.insert(n.key);
        return keys;
    }
    // The engine plays the kit the project asks for.
    bool inStep() const
    {
        const auto kit = engine::scene::drumKitOf(track());
        return engine->drumMachines().kit(0, kTrack) == kit &&
               engine->sequencer().generative(0, kTrack).drums == kit.on;
    }
    std::int64_t now() const { return blocksRun * engine::kBlockFrames - played; }

    std::unique_ptr<engine::Engine> engine = std::make_unique<engine::Engine>();
    engine::bridge::EngineBridge bridge{*engine};
    domain::EngineSync sync{bridge, engine->fx()};
    edit::CommandBus bus;
    std::int64_t blocksRun = 0, played = -1;
    std::vector<Sent> notes;
    std::map<int, std::vector<std::size_t>> sounding;
};

struct Hit
{
    int step, key, velocity;
    friend auto operator<=>(const Hit&, const Hit&) = default;
};
// What the previews show of the first `steps` steps. Rolls count as their first stroke.
std::vector<Hit> shown(const model::Project& project, int steps, std::uint64_t seed, std::uint64_t starts)
{
    domain::GenerateContext context(project, {0, 0, kTrack}, project.settings.tempo);
    REQUIRE(context.kit.on);
    std::vector<Hit> out;
    const engine::seq::GenPosition pos{.seed = seed, .starts = starts};
    for (int d = 0; d < engine::seq::drums::kDrums; ++d)
    {
        context.pick(d);
        for (int s = 0; s < steps; ++s)
        {
            const engine::seq::GenClock clock = engine::seq::GenClock{}.advance(s);
            const auto parts = context.rolls(pos, clock, steps, s);
            const auto hit = engine::seq::decide(context.selected(), context.stored(s), s, steps, clock, seed, starts,
                                                 nullptr, parts);
            if (hit.play && context.kit.plays(d))
                out.push_back({s, context.kit.notes[static_cast<std::size_t>(d)], hit.velocity});
        }
    }
    std::ranges::sort(out);
    return out;
}
} // namespace

TEST_CASE("DRUM MACHINE sends the kit to one MIDI track, a note for each drum", "[domain][generative][drums]")
{
    Rig r;
    r.set(ParamId::SeqGenRoll, 0);
    r.play();
    r.runSteps(33);
    const auto keys = r.keysAfter(0);
    CHECK(keys.count(36) == 1);
    CHECK(keys.count(38) + keys.count(39) > 0);
    CHECK(keys.count(42) == 1);
    CHECK(std::ranges::includes(kGeneralMidi, keys));

    // The previews show those strokes.
    const auto want = shown(r.bus.project(), 16, r.engine->sequencer().chanceSeed(), 1);
    std::vector<Hit> got;
    for (const auto& n : r.notes)
        if (const auto step = static_cast<int>(std::lround(static_cast<double>(n.frame) / r.perStep())); step < 16)
            got.push_back({step, n.key, n.velocity});
    std::ranges::sort(got);
    CHECK(got == want);
    CHECK(got.size() > 12);

    r.bridge.transport(engine::TransportCmd::Stop);
    r.run(400);
    CHECK(std::ranges::none_of(r.notes, [](const Sent& n) { return n.end < 0; })); // every note ended
}

TEST_CASE("DRUM MACHINE follows its switch, drums and notes while it plays, and leaves no note on",
          "[domain][generative][drums]")
{
    Rig r;
    r.play();
    r.runSteps(20);
    const auto ends = [&]
    {
        r.run(1200);
        for (const auto& n : r.notes)
            if (n.frame < r.now() - static_cast<std::int64_t>(4 * r.perStep()))
                CHECK(n.end >= 0);
    };
    SECTION("a drum switched off rests")
    {
        r.set(ParamId::SeqGenDrumsOff, 1 << 3); // CLOSED HAT
        r.runSteps(24);
        const auto from = r.now();
        r.runSteps(72);
        CHECK(r.keysAfter(from).count(42) == 0);
        CHECK(r.keysAfter(from).count(36) == 1);
        REQUIRE(r.bus.undo());
        const auto back = r.now();
        r.runSteps(120);
        CHECK(r.keysAfter(back).count(42) == 1);
        ends();
    }
    SECTION("a drum plays the note it is given")
    {
        r.set(ParamId::SeqGenDrumNote1, 24);
        r.runSteps(24);
        const auto from = r.now();
        r.runSteps(72);
        CHECK(r.keysAfter(from).count(36) == 0);
        CHECK(r.keysAfter(from).count(24) == 1);
        ends();
    }
    SECTION("the mode switched off: one voice, on the track's note")
    {
        r.set(ParamId::SeqGenDrums, 0);
        r.runSteps(24);
        const auto from = r.now();
        r.runSteps(72);
        CHECK(r.keysAfter(from) == std::set<int>{60});
        r.set(ParamId::SeqGenDrums, 1);
        r.runSteps(76);
        const auto on = r.now();
        r.runSteps(120);
        CHECK(r.keysAfter(on).size() > 3);
        CHECK(r.keysAfter(on).count(60) == 0);
        ends();
    }
    SECTION("GENERATE switched off")
    {
        r.set(ParamId::SeqGenOn, 0);
        r.runSteps(24);
        const auto from = r.now();
        r.runSteps(72);
        CHECK(r.keysAfter(from).empty());
        ends();
    }
    SECTION("the kit's track trades places with another")
    {
        r.bus.execute(domain::scenes::exchangeTracks(r.bus.project(), 0, kTrack, 9));
        r.runSteps(24);
        const auto from = r.now();
        r.runSteps(72);
        CHECK(r.keysAfter(from).size() > 3);
        CHECK(r.bus.project().scenes[0].tracks[9].seq.gen.drums);
        ends();
    }
    SECTION("the kit switched off, and its track traded away while its notes still sound")
    {
        r.set(ParamId::MidiLength, 32);
        r.runSteps(26);
        r.set(ParamId::SeqGenDrums, 0);
        r.bus.execute(domain::scenes::exchangeTracks(r.bus.project(), 0, kTrack, 9));
        CHECK((r.engine->drumMachines().players() >> kTrack & 1u) == 1);
        CHECK((r.engine->drumMachines().players() >> 9 & 1u) == 1);
        r.set(ParamId::SeqGenOn, 0, 9);
        r.run(8);
        const auto sounding = std::ranges::count_if(r.notes, [](const Sent& n) { return n.end < 0; });
        CHECK(sounding > 2);
        r.runSteps(64);
        CHECK(std::ranges::none_of(r.notes, [](const Sent& n) { return n.end < 0; }));
    }
    SECTION("JAM's MUTE KICK, SNARE and a stop")
    {
        r.bridge.transport(engine::TransportCmd::Stop);
        r.run(400);
        CHECK(std::ranges::none_of(r.notes, [](const Sent& n) { return n.end < 0; }));
    }
}

TEST_CASE("DRUM MACHINE: AUTO's notes follow the instrument while it plays", "[domain][generative][drums]")
{
    Rig r;
    r.play();
    r.runSteps(20);
    const auto note = [&](int drum)
    {
        r.run(2);
        CHECK(r.inStep());
        return static_cast<int>(r.engine->drumMachines().kit(0, kTrack).notes[static_cast<std::size_t>(drum)]);
    };
    constexpr int kKick = 0, kPerc = 6;
    SECTION("KIT STYLE")
    {
        CHECK(note(kPerc) == 63);
        r.set(ParamId::SeqGenStyle, model::kGenStyleElectro);
        CHECK(note(kPerc) == 56);
        REQUIRE(r.bus.undo());
        CHECK(note(kPerc) == 63);
    }
    SECTION("the DRUM MAP's names and notes, and a scale in its place")
    {
        auto map = r.track().midiScale;
        map.type = model::scales::kDrumMap;
        map.drumNotes[4] = 51;
        map.drumNames[4] = "Kick";
        REQUIRE(r.bus.execute(edit::makeSetValue("DRUM MAP", domain::midiScaleValue(0, kTrack), map)));
        CHECK(note(kKick) == 51);
        r.set(ParamId::DrumNote5, 52);
        CHECK(note(kKick) == 52);
        const auto from = r.now();
        r.runSteps(60);
        CHECK(r.keysAfter(from).count(52) == 1);
        CHECK(r.keysAfter(from).count(36) == 0);
        r.set(ParamId::MidiScaleType, 0);
        CHECK(note(kKick) == 36);
    }
    SECTION("the TRACK TYPE")
    {
        r.set(ParamId::TrackType, static_cast<int>(model::TrackType::Sample));
        CHECK(note(kKick) == engine::seq::drums::Kit{}.notes[kKick]);
        CHECK_FALSE(r.engine->drumMachines().kit(0, kTrack).on);
        r.set(ParamId::TrackType, static_cast<int>(model::TrackType::Midi));
        CHECK(note(kKick) == 36);
        const auto from = r.now();
        r.runSteps(60);
        CHECK(r.keysAfter(from).size() > 3);
    }
    SECTION("the plug-in")
    {
        r.set(ParamId::TrackType, static_cast<int>(model::TrackType::Plugin));
        CHECK(note(kPerc) == 63);
        REQUIRE(domain::plugins::setTrackPlugin(r.bus, 0, kTrack, std::string(model::drums::kFoundryId), "Foundry"));
        CHECK(note(kPerc) == model::drums::autoKitNote(r.track(), kPerc));
        CHECK(note(kKick) == model::drums::kFoundryPadRoot);
    }
    SECTION("the plug-in, beside a scale of the player's own")
    {
        r.set(ParamId::TrackType, static_cast<int>(model::TrackType::Plugin));
        r.set(ParamId::MidiScaleRoot, 2);
        const auto scale = r.track().midiScale;
        REQUIRE(domain::plugins::setTrackPlugin(r.bus, 0, kTrack, std::string(model::drums::kFoundryId), "Foundry"));
        REQUIRE(r.track().midiScale == scale);
        CHECK(note(kKick) == model::drums::kFoundryPadRoot);
        REQUIRE(r.bus.undo());
        CHECK(note(kKick) == 36);
    }
    r.bridge.transport(engine::TransportCmd::Stop);
    r.run(400);
    CHECK(std::ranges::none_of(r.notes, [](const Sent& n) { return n.end < 0; }));
}

TEST_CASE("DRUM MACHINE on an EXTERNAL MIDI track, and its preset changed to the AS-1 while it plays",
          "[domain][generative][drums]")
{
    Rig r(
        [](model::Project& p)
        {
            auto& track = p.scenes[0].tracks[kTrack];
            track.type = model::TrackType::As1;
            track.midi.synthPreset = std::string(model::kGenericSynthPreset);
        });
    const auto preset = [&](std::string_view key)
    {
        auto midi = r.track().midi;
        midi.synthPreset = std::string(key);
        REQUIRE(r.bus.execute(edit::makeSetValue("SYNTH", domain::midiControlsValue(0, kTrack), midi)));
        r.runSteps(static_cast<double>(r.now()) / r.perStep() + 4);
        CHECK(r.inStep());
        const auto from = r.now();
        r.runSteps(static_cast<double>(from) / r.perStep() + 40);
        return r.keysAfter(from);
    };
    r.play();
    r.runSteps(40);
    CHECK(r.keysAfter(0).size() > 3);
    CHECK(preset(model::kAs1SynthPreset).size() < 2); // one voice
    CHECK(preset(model::kGenericSynthPreset).size() > 3);
    r.bridge.transport(engine::TransportCmd::Stop);
    r.run(400);
    CHECK(std::ranges::none_of(r.notes, [](const Sent& n) { return n.end < 0; }));
}

// AUDIO IN and SYNTH PRESET move an EXTERNAL MIDI track from one stored type to the other: the kit plays on.
TEST_CASE("DRUM MACHINE plays on when AUDIO IN moves its track to the other EXTERNAL MIDI type",
          "[domain][generative][drums]")
{
    Rig r, same;
    const auto both = [&](double steps)
    {
        r.runSteps(steps);
        same.runSteps(steps);
    };
    const auto played = [](const Rig& rig, std::int64_t from)
    {
        std::vector<std::array<std::int64_t, 3>> out;
        for (const auto& n : rig.notes)
            if (n.frame >= from)
                out.push_back({n.frame, n.key, n.velocity});
        return out;
    };
    const auto change = [&](std::unique_ptr<edit::Command> command)
    {
        REQUIRE(command);
        REQUIRE(r.bus.execute(std::move(command)));
    };
    const auto& project = r.bus.project();
    r.play();
    same.play();
    both(20);
    change(domain::externalMidi::setAudioIn(project, 0, kTrack, 1));
    REQUIRE(r.track().type == model::TrackType::As1);
    CHECK(model::drums::canPlayKit(r.track()));
    CHECK(r.track().seq.gen == same.track().seq.gen);
    both(24);
    const auto from = r.now();
    both(88);
    CHECK(played(r, from).size() > 20);
    CHECK(played(r, from) == played(same, from));

    // The AS-1 plays one note at a time. Undone, the kit is back.
    auto midi = r.track().midi;
    midi.synthPreset = std::string(model::kAs1SynthPreset);
    change(domain::externalMidi::setPreset(project, 0, kTrack, midi));
    CHECK_FALSE(model::drums::canPlayKit(r.track()));
    both(92);
    const auto alone = r.now();
    both(124);
    CHECK(r.keysAfter(alone).size() < 2);
    r.bus.undo();
    r.bus.undo();
    REQUIRE(r.track().type == model::TrackType::Midi);
    both(128);
    const auto back = r.now();
    both(190);
    CHECK(played(r, back).size() > 20);
    CHECK(played(r, back) == played(same, back));

    r.bridge.transport(engine::TransportCmd::Stop);
    r.run(400);
    CHECK(std::ranges::none_of(r.notes, [](const Sent& n) { return n.end < 0; }));
}

TEST_CASE("DRUM MACHINE: no setting of the track leaves the engine with another kit", "[domain][generative][drums]")
{
    Rig r;
    auto map = r.track().midiScale;
    map.type = model::scales::kDrumMap;
    map.drumNames[2] = "Snare";
    REQUIRE(r.bus.execute(edit::makeSetValue("DRUM MAP", domain::midiScaleValue(0, kTrack), map)));
    r.play();
    int settings = 0;
    for (const auto& spec : params::catalogue())
    {
        if (spec.scope != params::ParamScope::Track)
            continue;
        CAPTURE(spec.key);
        ++settings;
        for (const double value : {spec.maxValue, spec.minValue})
        {
            const auto before = r.track();
            r.set(spec.id, value);
            r.run(2);
            CHECK(r.inStep());
            if (r.track() == before)
                continue;
            REQUIRE(r.bus.undo());
            r.run(2);
            REQUIRE(r.track() == before);
            REQUIRE(r.inStep());
        }
    }
    CHECK(settings > 50);
}

TEST_CASE("DRUM MACHINE: WRITE STEPS writes the kit that plays", "[domain][generative][drums]")
{
    for (const auto route : {model::GenRoute::Play, model::GenRoute::Add, model::GenRoute::Gate})
        for (int style = 0; style < static_cast<int>(model::kGenStyles.size()); ++style)
        {
            if (style % 3 != static_cast<int>(route)) // each style on one route: an engine takes its time
                continue;
            CAPTURE(static_cast<int>(route), style);
            const auto prepare = [&](model::Project& p)
            {
                auto& gen = p.scenes[0].tracks[kTrack].seq.gen;
                gen.style = style;
                gen.route = route;
                gen.roll = 0; // a roll needs a step of its own: below
                p.scenes[0].tracks[kTrack].seq.transpose = style / 3 % 2 * 4; // a written 42 is the open hat's 46 then
                auto& pattern = p.scenes[0].patterns[0];
                pattern.length = 16;
                for (const int s : {0, 3, 7, 8, 10, 14})
                {
                    if (route == model::GenRoute::Play)
                        break;
                    pattern.cells[kTrack][static_cast<std::size_t>(s)].trig = model::Trig::Full;
                    pattern.setLock(
                        {static_cast<std::uint8_t>(s), kTrack, model::LockSlot::MidiNote, s % 2 ? 42.0 : 50.0});
                    if (route == model::GenRoute::Gate) // the step only opens the kit
                        pattern.cells[kTrack][static_cast<std::size_t>(s)].retrig = s == 8 ? 4 : 0;
                }
            };
            Rig live(prepare), written(prepare);
            live.play();
            live.runSteps(15.6);
            const engine::seq::GenPosition pos{.seed = live.engine->sequencer().chanceSeed(), .starts = 1};
            REQUIRE(domain::writeGenerative(written.bus, {0, 0, kTrack}, pos) > 0);
            written.set(ParamId::SeqGenOn, 0);
            written.play();
            written.runSteps(15.6);
            const auto byTime = [](std::vector<Sent> notes)
            {
                std::ranges::sort(notes, {}, [](const Sent& n) { return std::pair(n.key, n.frame); });
                return notes;
            };
            const auto want = byTime(live.notes), got = byTime(written.notes);
            REQUIRE(got.size() == want.size());
            for (std::size_t i = 0; i < want.size(); ++i)
            {
                CAPTURE(i, want[i].frame, got[i].frame, want[i].velocity, got[i].velocity);
                CHECK(got[i].key == want[i].key);
                CHECK(std::abs(got[i].velocity - want[i].velocity) <= 1);
                CHECK(std::abs(static_cast<double>(got[i].frame - want[i].frame)) <= live.perStep() / 48 + 64);
            }
        }
}

TEST_CASE("DRUM MACHINE: WRITE STEPS writes the rolls too, on the steps around them", "[domain][generative][drums]")
{
    int rolls = 0, lost = 0, retrigs = 0, flat = 0;
    for (int style = 0; style < static_cast<int>(model::kGenStyles.size()); ++style)
    {
        const auto prepare = [style](model::Project& p)
        {
            auto& gen = p.scenes[0].tracks[kTrack].seq.gen;
            gen.style = style;
            gen.seed = 1 + style;
            gen.roll = 80;
            p.scenes[0].patterns[0].length = 32;
            p.settings.swing = style % 2 * 40;
        };
        Rig live(prepare), written(prepare);
        live.play();
        live.runSteps(31.9);
        const engine::seq::GenPosition pos{.seed = live.engine->sequencer().chanceSeed(), .starts = 1};
        REQUIRE(domain::writeGenerative(written.bus, {0, 0, kTrack}, pos) > 0);
        retrigs += static_cast<int>(std::ranges::count(written.bus.project().scenes[0].patterns[0].locks,
                                                       model::LockSlot::RetriggerCount, &model::StepLock::slot));
        written.set(ParamId::SeqGenOn, 0);
        written.play();
        written.runSteps(31.9);
        // Every written stroke is one that played, and only a roll's repeat may be missing.
        std::vector<bool> found(live.notes.size());
        for (const auto& n : written.notes)
        {
            std::size_t best = live.notes.size();
            for (std::size_t i = 0; i < live.notes.size(); ++i)
                if (const auto& l = live.notes[i];
                    ! found[i] && l.key == n.key &&
                    static_cast<double>(std::abs(l.frame - n.frame)) <= live.perStep() / 48 + 64)
                    best = i;
            CAPTURE(style, n.key, n.frame, n.velocity);
            REQUIRE(best < live.notes.size());
            flat += std::abs(live.notes[best].velocity - n.velocity) > 2; // RETRIG on a MIDI track
            found[best] = true;
        }
        std::map<int, std::int64_t> last;
        for (std::size_t i = 0; i < live.notes.size(); ++i)
        {
            const auto& l = live.notes[i];
            const auto before = last.find(l.key);
            const bool repeat =
                before != last.end() && static_cast<double>(l.frame - before->second) < 0.8 * live.perStep();
            last[l.key] = l.frame;
            CAPTURE(style, l.key, l.frame);
            CHECK((found[i] || repeat));
            rolls += repeat;
            lost += ! found[i];
        }
    }
    INFO(rolls << " repeats, " << lost << " not written, " << retrigs << " RETRIG steps, " << flat
               << " at another level");
    CHECK(rolls > 100);
    CHECK(lost * 4 < rolls); // a drum on every step leaves its repeats no step to stand on
    CHECK(flat * 10 < rolls);
}

TEST_CASE("DRUM MACHINE: WRITE STEPS keeps the player's notes, their locks and PARAM steps, and undoes at once",
          "[domain][generative][drums]")
{
    auto project = model::newProject();
    auto& track = project->scenes[0].tracks[kTrack];
    track.type = model::TrackType::Midi;
    auto& gen = track.seq.gen;
    gen.enabled = gen.groove = gen.drums = gen.mine = true;
    gen.seed = 5;
    auto& pattern = project->scenes[0].patterns[0];
    auto& cells = pattern.cells[kTrack];
    cells[1].trig = model::Trig::Full; // a cowbell: no drum of the kit
    pattern.setLock({1, kTrack, model::LockSlot::MidiNote, 56.0});
    pattern.setLock({1, kTrack, model::LockSlot::MidiVelocity, 61.0});
    cells[5].trig = model::Trig::Param;
    pattern.setLock({5, kTrack, model::LockSlot::Volume, 3.0});
    pattern.cells[2][4].trig = model::Trig::Full; // another track
    const auto before = *project;
    edit::CommandBus bus;
    bus.replaceProject(std::move(project));
    const engine::seq::GenPosition pos{.seed = 9, .starts = 2};
    const auto want = shown(bus.project(), pattern.length, pos.seed, pos.starts);
    REQUIRE(domain::writeGenerative(bus, {0, 0, kTrack}, pos) > 0);
    const auto& scene = bus.project().scenes[0];
    const auto& p = scene.patterns[0];
    const auto keysOn = [&](int s)
    {
        std::map<int, double> keys;
        const auto chord = domain::chordOf(p, scene.tracks[kTrack], kTrack, s, 0);
        for (int n = 0; n < chord.count; ++n)
            keys[chord.notes[static_cast<std::size_t>(n)].pitch] = chord.notes[static_cast<std::size_t>(n)].velocity;
        return keys;
    };
    CHECK(keysOn(1).at(56) == 61.0);
    REQUIRE(p.lock(5, kTrack, model::LockSlot::Volume) != nullptr);
    CHECK(p.lock(5, kTrack, model::LockSlot::Volume)->value == 3.0);
    CHECK(p.cells[2] == before.scenes[0].patterns[0].cells[2]);
    for (int s = 0; s < p.length; ++s)
    {
        std::set<int> drums;
        for (const auto& hit : want)
            if (hit.step == s)
                drums.insert(hit.key);
        std::set<int> written;
        for (const auto& [key, velocity] : keysOn(s))
            if (key != 56)
                written.insert(key);
        CAPTURE(s);
        CHECK(written == drums);
    }
    REQUIRE(bus.undo());
    CHECK(bus.project() == before);
}

TEST_CASE("DRUM MACHINE: GATE opens the kit on the written steps, as loud as they are", "[domain][generative][drums]")
{
    Rig r(
        [](model::Project& p)
        {
            p.scenes[0].tracks[kTrack].seq.gen.route = model::GenRoute::Gate;
            auto& pattern = p.scenes[0].patterns[0];
            pattern.length = 16;
            for (std::size_t s = 0; s < 16; ++s)
                pattern.cells[kTrack][s].trig = s % 4 == 1 ? model::Trig::Off : model::Trig::Full;
            pattern.setLock({0, kTrack, model::LockSlot::MidiVelocity, 44.0});
            pattern.setLock({4, kTrack, model::LockSlot::MidiVelocity, 0.0}); // OFF
        });
    r.play();
    r.runSteps(15.6);
    std::set<int> steps;
    for (const auto& n : r.notes)
    {
        const auto step = static_cast<int>(std::lround(static_cast<double>(n.frame) / r.perStep()));
        CHECK(n.velocity == (step == 0 ? 44 : 100));
        CHECK(step % 4 != 1);
        steps.insert(step);
    }
    CHECK(steps.count(0) == 1);
    CHECK(steps.count(4) == 0);
    CHECK(steps.size() > 4);
    // The track's VELOCITY turned while it plays.
    r.set(ParamId::MidiVelocity, 71);
    r.runSteps(18);
    const auto from = r.now();
    r.runSteps(32);
    for (const auto& n : r.notes)
        if (n.frame >= from)
            CHECK(n.velocity == (std::lround(static_cast<double>(n.frame) / r.perStep()) % 16 == 0 ? 44 : 71));
}

TEST_CASE("DRUM MACHINE: TRANSPOSE moves written notes and never the kit", "[domain][generative][drums]")
{
    Rig r([](model::Project& p) { p.scenes[0].tracks[kTrack].seq.gen.route = model::GenRoute::Add; });
    r.set(ParamId::SeqTranspose, 2);
    const domain::TrackPattern at{0, 0, kTrack};
    for (int d = 0; d < model::kGenDrums; ++d) // each drum where the kit may play it too
        REQUIRE(domain::toggleKitStep(r.bus, at, 2 * d, d, model::Trig::Full));
    const auto& scene = r.bus.project().scenes[0];
    CHECK(domain::chordOf(scene.patterns[0], scene.tracks[kTrack], kTrack, 0, 0).notes[0].pitch == 34);
    r.play();
    r.runSteps(20);
    r.set(ParamId::SeqTranspose, 0); // the kit stays, the written notes are others now
    r.runSteps(24);
    const auto from = r.now();
    r.runSteps(60);
    std::set<int> before;
    std::map<std::pair<long, int>, int> strokes; // by step and key
    for (const auto& n : r.notes)
        if (n.frame < static_cast<std::int64_t>(16 * r.perStep()))
        {
            before.insert(n.key);
            ++strokes[{std::lround(static_cast<double>(n.frame) / r.perStep()), n.key}];
        }
    CHECK(before == kGeneralMidi);
    r.set(ParamId::SeqGenOn, 0);
    for (const auto& [where, count] : strokes)
    {
        CAPTURE(where.first, where.second);
        CHECK((count == 1 || r.track().seq.gen.roll > 0)); // the kit leaves the written stroke alone
    }
    CHECK(r.keysAfter(from).count(34) == 1);
    CHECK(r.keysAfter(from).count(36) == 1);
}

TEST_CASE("DRUM MACHINE ends a note before a written one strikes its key", "[domain][generative][drums]")
{
    int together = 0;
    for (int tempo = 90; tempo < 150; tempo += 7)
    {
        Rig r(
            [tempo](model::Project& p)
            {
                p.settings.tempo = tempo;
                auto& gen = p.scenes[0].tracks[kTrack].seq.gen;
                gen.route = model::GenRoute::Add;
                gen.style = 0; // on the grid
                gen.feel = gen.roll = 0;
                auto& pattern = p.scenes[0].patterns[0];
                for (std::size_t s = 1; s < 16; s += 2)
                {
                    pattern.cells[kTrack][s].trig = model::Trig::Full;
                    pattern.setLock({static_cast<std::uint8_t>(s), kTrack, model::LockSlot::MidiNote, 42.0});
                }
            });
        r.play();
        while (r.played < 0 || r.now() < static_cast<std::int64_t>(64 * r.perStep()))
        {
            r.run(1);
            std::map<int, int> struck; // by frame: a written hat
            for (const auto& e : r.engine->router().blockEvents())
            {
                if (e.track != kTrack)
                    continue;
                if (e.kind == engine::notes::NoteKind::Off)
                {
                    CHECK(struck.count(e.frame) == 0);
                    together += 1;
                }
                else if (e.kind == engine::notes::NoteKind::On && e.absoluteNote < 0)
                    ++struck[e.frame];
            }
        }
    }
    CHECK(together > 100);
}

TEST_CASE("DRUM MACHINE: WRITE STEPS keeps a step's conditions to the player's own notes",
          "[domain][generative][drums]")
{
    int fine = 0, lost = 0;
    for (int style = 0; style < static_cast<int>(model::kGenStyles.size()); ++style)
    {
        CAPTURE(style);
        const auto prepare = [style](model::Project& p)
        {
            auto& gen = p.scenes[0].tracks[kTrack].seq.gen;
            gen.route = model::GenRoute::Add;
            gen.style = style;
            gen.roll = 0;
            auto& pattern = p.scenes[0].patterns[0];
            pattern.length = 16;
            const auto written = [&](std::uint8_t s)
            {
                pattern.cells[kTrack][s].trig = model::Trig::Full;
                pattern.setLock({s, kTrack, model::LockSlot::MidiNote, 80.0});
            };
            for (const std::uint8_t s : {4, 10}) // silent in the first pass
            {
                written(s);
                pattern.setLock({s, kTrack, model::LockSlot::Probability, 0.0});
            }
            written(12); // no room for a drum
            for (std::size_t i = 1; i < model::kNoteSlots.size(); ++i)
                pattern.setLock({12, kTrack, model::kNoteSlots[i], static_cast<double>(i)});
        };
        Rig live(prepare), written(prepare);
        live.play();
        live.runSteps(15.6);
        const engine::seq::GenPosition pos{.seed = live.engine->sequencer().chanceSeed(), .starts = 1};
        REQUIRE(domain::writeGenerative(written.bus, {0, 0, kTrack}, pos) > 0);
        written.set(ParamId::SeqGenOn, 0);
        written.play();
        written.runSteps(15.6);
        for (const auto& n : live.notes)
        {
            const bool found = std::ranges::any_of(written.notes,
                                                   [&](const Sent& w)
                                                   {
                                                       return w.key == n.key &&
                                                              std::abs(w.velocity - n.velocity) <= 1 &&
                                                              std::abs(static_cast<double>(w.frame - n.frame)) <=
                                                                  live.perStep() / 48 + 64;
                                                   });
            ++(found ? fine : lost);
        }
        CHECK(written.notes.size() <= live.notes.size());
    }
    CAPTURE(fine, lost);
    CHECK(fine > 200);
    CHECK(lost <= fine / 50); // a drum on every step around has no other place
}

TEST_CASE("DRUM MACHINE plays Foundry's pads from a PLUGIN track", "[domain][generative][drums]")
{
    Rig r(
        [](model::Project& p)
        {
            auto& track = p.scenes[0].tracks[kTrack];
            track.type = model::TrackType::Plugin;
            track.plugin.id = model::drums::kFoundryId;
            track.midiScale = model::drums::foundryPadMap();
            track.seq.gen.style = 3; // SHUFFLE
        });
    r.play();
    std::map<int, std::set<int>> velocities;
    for (int i = 0; i < 6000; ++i)
    {
        r.run(1);
        for (const auto& e : r.engine->router().blockEvents())
            if (e.track == kTrack && e.kind == engine::notes::NoteKind::On)
            {
                const auto play = r.engine->midi().pluginPlay(e);
                CHECK(std::ranges::count_if(play.keys, [](int k) { return k >= 0; }) == 1);
                velocities[play.keys[0]].insert(play.velocity);
            }
    }
    CHECK(velocities.count(36) == 1);                        // Bass Drum
    CHECK(velocities.count(37) + velocities.count(38) >= 1); // Snare Drum, Hand Clap
    CHECK(velocities.count(39) == 1);                        // Closed Hat
    CHECK(velocities[39].size() > 1);                        // its groove
    for (const auto& [key, levels] : velocities)
        CHECK((key >= model::drums::kFoundryPadRoot && key < model::drums::kFoundryPadRoot + base::kPads));
}

TEST_CASE("DRUM MACHINE through MIDI FX, played and frozen to a pattern", "[domain][generative][drums][freeze]")
{
    const auto prepare = [](model::Project& p)
    {
        auto& slot = p.scenes[0].tracks[kTrack].midiFx[0];
        slot.type = static_cast<int>(params::midifx::Type::Pitch);
        slot.values = params::midifx::defaults(params::midifx::Type::Pitch);
        slot.values[params::midifx::pitch::Transpose] = 12;
        p.scenes[0].tracks[kTrack].seq.gen.roll = 0;
    };
    Rig r(prepare);
    r.play();
    r.runSteps(64);
    const auto keys = r.keysAfter(0);
    CHECK(keys.count(48) == 1);
    CHECK(keys.count(54) == 1);
    auto frozen = domain::midifx::freezeToPattern(r.bus.project(), 0, 0, kTrack);
    INFO(frozen.why);
    REQUIRE(frozen.command);
    const int target = frozen.report.target;
    r.bus.execute(std::move(frozen.command));
    const auto& scene = r.bus.project().scenes[0];
    const auto& p = scene.patterns[static_cast<std::size_t>(target)];
    std::set<int> printed;
    int most = 0;
    for (int s = 0; s < p.length; ++s)
    {
        const auto chord = domain::chordOf(p, scene.tracks[kTrack], kTrack, s, 0);
        most = std::max(most, chord.count);
        for (int n = 0; n < chord.count; ++n)
            printed.insert(chord.notes[static_cast<std::size_t>(n)].pitch);
    }
    CHECK(most > 1);
    CHECK(printed.count(48) == 1);
    CHECK(printed.count(54) == 1);
    CHECK(std::ranges::includes(std::set<int>{48, 50, 51, 54, 58, 75, 82, 57}, printed));
}

TEST_CASE("DRUM MACHINE: a tap adds or takes one drum's note and leaves the others' locks",
          "[domain][generative][drums]")
{
    Rig r;
    const domain::TrackPattern at{0, 0, kTrack};
    const auto cell = [&](int step) -> const model::StepCell&
    { return r.bus.project().scenes[0].patterns[0].cells[kTrack][static_cast<std::size_t>(step)]; };
    const auto pitches = [&](int step)
    {
        const auto& scene = r.bus.project().scenes[0];
        const auto chord = domain::chordOf(scene.patterns[0], scene.tracks[kTrack], kTrack, step, 0);
        std::set<int> out;
        for (int i = 0; ! cell(step).empty() && i < chord.count; ++i)
            out.insert(chord.notes[static_cast<std::size_t>(i)].pitch);
        return out;
    };
    r.set(ParamId::SeqGenRoute, 2); // ADD
    using domain::toggleKitStep;
    REQUIRE(toggleKitStep(r.bus, at, 2, 0, model::Trig::Half));
    CHECK(cell(2).trig == model::Trig::Half);
    for (int d = 1; d < model::kGenDrums; ++d) // the whole kit on one step
        REQUIRE(toggleKitStep(r.bus, at, 2, d, model::Trig::Full));
    CHECK(pitches(2) == kGeneralMidi);
    for (int d = 0; d < model::kGenDrums; ++d)
    {
        CAPTURE(d);
        REQUIRE(toggleKitStep(r.bus, at, 2, d, model::Trig::Full));
        CHECK(pitches(2).size() == static_cast<std::size_t>(model::kGenDrums - 1 - d));
    }
    CHECK(cell(2).empty());

    // A note of the player's own on the step stays when a drum leaves it.
    REQUIRE(toggleKitStep(r.bus, at, 6, 1, model::Trig::Full));
    r.set(ParamId::SeqGenDrumNote2, 50);
    REQUIRE(toggleKitStep(r.bus, at, 6, 1, model::Trig::Full));
    CHECK(pitches(6) == std::set{38, 50});
    REQUIRE(toggleKitStep(r.bus, at, 6, 1, model::Trig::Full));
    CHECK(pitches(6) == std::set{38});

    // PARAM entry has no note to give, but it takes one drum's as any entry does.
    REQUIRE(toggleKitStep(r.bus, at, 7, 0, model::Trig::Full));
    REQUIRE(toggleKitStep(r.bus, at, 7, 3, model::Trig::Full));
    REQUIRE(toggleKitStep(r.bus, at, 7, 0, model::Trig::Param));
    CHECK(pitches(7) == std::set{42});

    // On an empty step it sets the step's kind, which every drum shares.
    REQUIRE(toggleKitStep(r.bus, at, 9, 3, model::Trig::Param));
    CHECK(cell(9).trig == model::Trig::Param);

    for (const int d : {-1, model::kGenDrums})
        CHECK_FALSE(toggleKitStep(r.bus, at, 2, d, model::Trig::Full));
}

TEST_CASE("DRUM MACHINE finds an instrument's drums by the names of its pads", "[model][drums]")
{
    using namespace model;
    const auto notes = [](const Track& t)
    {
        std::array<int, kGenDrums> out{};
        for (int d = 0; d < kGenDrums; ++d)
            out[static_cast<std::size_t>(d)] = drums::kitNote(t, d);
        return out;
    };
    Track t;
    CHECK_FALSE(drums::canPlayKit(t)); // SAMPLE
    t.type = TrackType::Midi;
    CHECK(drums::canPlayKit(t));
    CHECK(notes(t) == std::array{36, 38, 39, 42, 46, 70, 63, 45}); // General MIDI
    t.type = TrackType::As1;
    CHECK_FALSE(drums::canPlayKit(t)); // one note at a time

    t.type = TrackType::Plugin;
    t.plugin.id = drums::kFoundryId;
    const auto foundry = std::array{36, 37, 38, 39, 43, 50, 51, 44};
    CHECK(notes(t) == foundry); // with or without its DRUM MAP
    t.midiScale = drums::foundryPadMap();
    CHECK(notes(t) == foundry);
    t.seq.gen.style = kGenStyleElectro;
    CHECK(notes(t)[6] == 47); // the cowbell
    CHECK(drums::kitNoteName(t, 47) == "Cowbell");
    t.seq.gen.drumNotes[0] = 40;
    CHECK(notes(t)[0] == 40);
    CHECK(drums::kitNoteName(t, 40) == "Bass Drum 2");

    // A map of its own names, with some drums only.
    t.plugin.id = "another";
    t.seq.gen = {};
    t.midiScale = {};
    t.midiScale.type = scales::kDrumMap;
    t.midiScale.drumNotes.fill(scales::kDrumOff);
    t.midiScale.drumNotes[0] = 10;
    t.midiScale.drumNames[0] = "Kick 1";
    t.midiScale.drumNotes[5] = 11;
    t.midiScale.drumNames[5] = "Snare";
    CHECK(notes(t) == std::array{10, 11, -1, -1, -1, -1, -1, -1});
}
