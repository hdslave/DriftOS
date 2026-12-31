// GENERATE's BASS, LEAD, CHORDS and TECHNO from the project to the wire: the tracks that play notes share one key and
// its chords however they are set, and WRITE STEPS writes the notes that play.
#include "domain/EngineSync.h"
#include "domain/FrameOps.h"
#include "domain/GenerateContext.h"
#include "domain/MidiFxFreeze.h"
#include "domain/SceneOps.h"
#include "domain/StepChord.h"
#include "domain/StepEdits.h"

#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/seq/GenNotes.h"
#include "model/Generative.h"
#include "model/Project.h"
#include "params/MasterKey.h"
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
namespace kit = model::kit;

namespace
{
constexpr int kKick = 0, kBass = 4, kLead = 5, kChords = 6, kTechno = 7;

base::Scope on(int track)
{
    return base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{track});
}
void generate(model::Track& t, kit::Role role, int style, int beat)
{
    auto& g = t.seq.gen;
    g.enabled = true;
    g.kitRole = role;
    g.style = style;
    g.beat = g.nextBeat = beat;
    g.feel = model::kGenFeelStart;
    g.roll = 0; // a roll needs a step of its own
    g.seed = 5;
}
struct Sent
{
    std::int64_t frame;
    int key, velocity;
    std::int64_t end = -1;
};
// A kit with one part of notes on MIDI, its engine and the bytes on MIDI output 1.
struct Rig
{
    explicit Rig(const std::function<void(model::Project&)>& change)
    {
        engine->prepare(engine::EngineConfig{});
        engine->midi().hub().setOutputMask(0xff);
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { sync.apply(c, p); });
        auto project = model::newProject();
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
    void play(double steps)
    {
        bridge.transport(engine::TransportCmd::Play);
        while (played < 0 || static_cast<double>(blocksRun * engine::kBlockFrames - played) < steps * perStep())
            run(1);
    }
    double perStep() const { return engine->sampleRate() * 15.0 / bus.project().settings.tempo; }
    std::vector<Sent> byKey() const
    {
        auto out = notes;
        std::ranges::sort(out, {}, [](const Sent& n) { return std::pair(n.key, n.frame); });
        return out;
    }

    std::unique_ptr<engine::Engine> engine = std::make_unique<engine::Engine>();
    engine::bridge::EngineBridge bridge{*engine};
    domain::EngineSync sync{bridge, engine->fx()};
    edit::CommandBus bus;
    std::int64_t blocksRun = 0, played = -1;
    std::vector<Sent> notes;
    std::map<int, std::vector<std::size_t>> sounding;
};

// A scene with KICK, BASS, LEAD, CHORDS and TECHNO, no engine.
struct Scene
{
    Scene()
    {
        auto p = model::newProject();
        for (const auto& [track, role] : {std::pair{kKick, kit::Kick}, std::pair{kBass, kit::Bass},
                                          std::pair{kLead, kit::Lead}, std::pair{kChords, kit::Chords},
                                          std::pair{kTechno, kit::Techno}})
            generate(p->scenes[0].tracks[static_cast<std::size_t>(track)], role, 10, 0);
        bus.replaceProject(std::move(p));
    }
    const model::Track& track(int t) const { return bus.project().scenes[0].tracks[static_cast<std::size_t>(t)]; }
    const model::GenerativeSettings& gen(int t) const { return track(t).seq.gen; }
    void apply(const std::vector<domain::GenerateEdit>& edits)
    {
        for (const auto& e : edits)
            set(e.id, e.track.track.value(), e.value);
    }
    void set(ParamId id, int t, double value)
    {
        bus.execute(std::make_unique<edit::SetParam>(id, on(t), value, edit::Coalesce::No));
    }
    edit::CommandBus bus;
};
} // namespace

TEST_CASE("WRITE STEPS writes every part of notes as it plays", "[domain][generative][notes]")
{
    int count = 0;
    for (const auto role : {kit::Bass, kit::Lead, kit::Chords, kit::Techno})
        for (int style = role % 3; style < static_cast<int>(model::kGenStyles.size()); style += 3)
        {
            CAPTURE(static_cast<int>(role), style);
            const auto prepare = [&](model::Project& p)
            {
                auto& tracks = p.scenes[0].tracks;
                generate(tracks[kKick], kit::Kick, style, style % 6);
                generate(tracks[1], kit::Snare, style, style % 6);
                generate(tracks[kBass], role, style, style % 6);
                tracks[kBass].type = model::TrackType::Midi;
                tracks[kBass].seq.gen.line = style % 5;
                tracks[kBass].seq.gen.key = style;
                p.scenes[0].patterns[0].length = 64; // the whole phrase
                if (role != kit::Techno)
                    return;
                // TECHNO plays around a kick the player wrote, with MY PARTS off.
                tracks[kKick].type = model::TrackType::Sample;
                tracks[kKick].seq.gen.enabled = tracks[kBass].seq.gen.mine = false;
                for (int step = style % 4; step < 64; step += 4)
                {
                    auto& cell = p.scenes[0].patterns[0].cells[kKick][static_cast<std::size_t>(step)];
                    cell.trig = model::Trig::Full;
                    cell.velocity = 100;
                }
            };
            Rig live(prepare), written(prepare);
            live.play(63.6);
            const engine::seq::GenPosition pos{.seed = live.engine->sequencer().chanceSeed(), .starts = 1};
            REQUIRE(domain::writeGenerative(written.bus, {0, 0, kBass}, pos) > 0);
            written.bus.execute(std::make_unique<edit::SetParam>(ParamId::SeqGenOn, on(kBass), 0, edit::Coalesce::No));
            written.play(63.6);
            const auto want = live.byKey(), got = written.byKey();
            REQUIRE(got.size() == want.size());
            REQUIRE(want.size() > 4);
            if (role == kit::Techno)
                for (const auto& note : want)
                    CHECK(static_cast<int>(std::lround(static_cast<double>(note.frame) / live.perStep())) % 4 !=
                          style % 4);
            for (std::size_t i = 0; i < want.size(); ++i)
            {
                CAPTURE(i, want[i].frame, got[i].frame, want[i].end, got[i].end, want[i].velocity, got[i].velocity);
                CHECK(got[i].key == want[i].key);
                CHECK(std::abs(got[i].velocity - want[i].velocity) <= 1);
                CHECK(std::abs(static_cast<double>(got[i].frame - want[i].frame)) <= live.perStep() / 48 + 64);
                if (got[i].end >= 0 && want[i].end >= 0)
                    CHECK(std::abs(static_cast<double>(got[i].end - want[i].end)) <= live.perStep() / 24 + 128);
                ++count;
            }
        }
    CHECK(count > 200);
}

TEST_CASE("WRITE STEPS changes nothing while GENERATE plays on, and writes the line anew",
          "[domain][generative][notes]")
{
    using model::LockSlot;
    for (const auto type : {model::TrackType::Midi, model::TrackType::Plugin, model::TrackType::Sample})
        for (const auto role : {kit::Bass, kit::Lead, kit::Chords, kit::Techno})
        {
            CAPTURE(static_cast<int>(type), static_cast<int>(role));
            const auto prepare = [&](model::Project& p) // a bar of steps under a phrase of four
            {
                auto& tracks = p.scenes[0].tracks;
                generate(tracks[kKick], kit::Kick, 10, 2);
                generate(tracks[kBass], role, 10, 2);
                tracks[kBass].type = type;
                tracks[kBass].seq.gen.mine = false;
            };
            Rig live(prepare), written(prepare);
            const engine::seq::GenPosition pos{.seed = live.engine->sequencer().chanceSeed(), .starts = 1};
            REQUIRE(domain::writeGenerative(written.bus, {0, 0, kBass}, pos) > 0);
            for (auto* rig : {&live, &written})
            {
                rig->play(31.6);
                rig->bus.execute(
                    std::make_unique<edit::SetParam>(ParamId::SeqGenKey, on(kBass), 5, edit::Coalesce::No));
                rig->play(63.6);
            }
            const auto want = live.byKey(), got = written.byKey();
            REQUIRE((want.size() > 12) == (type == model::TrackType::Midi)); // the rest play no MIDI
            REQUIRE(got.size() == want.size());
            for (std::size_t i = 0; i < want.size(); ++i)
            {
                CAPTURE(i);
                CHECK(got[i].key == want[i].key);
                // A written step keeps its own time, to the nearest step of OFFSET, and its own level.
                const double off = static_cast<double>(got[i].frame - want[i].frame);
                CHECK(std::abs(off) <= live.perStep() / 48 + 64);
                CHECK(std::abs(static_cast<double>(got[i].end - want[i].end)) <= live.perStep() / 24 + 128);
            }
            // Written once more, the steps hold the new KEY, as if they had never held another.
            REQUIRE(domain::writeGenerative(written.bus, {0, 0, kBass}, pos) > 0);
            REQUIRE(domain::writeGenerative(live.bus, {0, 0, kBass}, pos) > 0);
            const auto& once = live.bus.project().scenes[0].patterns[0];
            const auto& twice = written.bus.project().scenes[0].patterns[0];
            int held = 0;
            for (int step = 0; step < once.length; ++step)
                for (const auto slot : {LockSlot::MidiNote, LockSlot::Note2, LockSlot::Note3, LockSlot::Note4,
                                        LockSlot::MidiLength, LockSlot::Pitch})
                {
                    CAPTURE(step, static_cast<int>(slot));
                    const auto *a = once.lock(step, kBass, slot), *b = twice.lock(step, kBass, slot);
                    REQUIRE((a != nullptr) == (b != nullptr));
                    if (a != nullptr)
                        CHECK(a->value == b->value);
                    held += a != nullptr;
                }
            CHECK(held > 0);
        }
}

TEST_CASE("The page has TECHNO where it plays, beside a kick it only knows by its sample",
          "[domain][generative][notes]")
{
    std::set<std::set<int>> places;
    for (const int hits : {4, 5, 7}) // EUCLID, without a KIT ROLE and without a written step
        for (const int line : {0, 1, 2, 5})
        {
            CAPTURE(hits, line);
            const auto prepare = [&](model::Project& p)
            {
                auto& kick = p.scenes[0].tracks[kKick];
                kick.type = model::TrackType::Sample;
                kick.playback.sample = "Kick 01.wav";
                generate(kick, kit::Off, 0, 0);
                kick.seq.gen.hits = hits;
                kick.seq.gen.rotate = 2;
                auto& techno = p.scenes[0].tracks[kTechno];
                generate(techno, kit::Techno, 0, 0);
                techno.type = model::TrackType::Midi;
                techno.seq.gen.line = line;
            };
            Rig live(prepare);
            live.play(15.6);
            std::set<int> played, shown, waiting;
            for (const auto& note : live.notes)
                played.insert(static_cast<int>(std::lround(static_cast<double>(note.frame) / live.perStep())));
            // ... and it shows the same while GEN is still OFF.
            for (auto* steps : {&shown, &waiting})
            {
                if (steps == &waiting)
                    live.bus.execute(
                        std::make_unique<edit::SetParam>(ParamId::SeqGenOn, on(kTechno), 0, edit::Coalesce::No));
                const domain::GenerateContext page(live.bus.project(), {0, 0, kTechno}, 120.0);
                auto spec = page.selected();
                spec.enabled = true;
                for (int step = 0; step < base::kStepsPerBar; ++step)
                    if (engine::seq::decide(spec, false, step, base::kStepsPerBar,
                                            engine::seq::GenClock{}.advance(step), 0, 1)
                            .play)
                        steps->insert(step);
            }
            CHECK_FALSE(played.empty());
            CHECK(shown == played);
            CHECK(waiting == played);
            for (const int step : played)
                CHECK_FALSE(engine::seq::genHit(hits, base::kStepsPerBar, 2, 0, step));
            places.insert(played);
        }
    CHECK(places.size() > 4);
}

TEST_CASE("WRITE STEPS writes the same notes on every kind of track, and undoes at once", "[domain][generative][notes]")
{
    for (const auto type : {model::TrackType::Midi, model::TrackType::Plugin, model::TrackType::Sample})
        for (const int t : {kBass, kLead, kChords, kTechno})
        {
            CAPTURE(static_cast<int>(type), t);
            Scene s;
            const_cast<model::Track&>(s.track(t)).type = type; // before the first edit
            s.set(ParamId::SeqGenSampleKey, t, type == model::TrackType::Sample ? 9 : 0);
            const auto before = s.bus.project().scenes[0].patterns[0];
            REQUIRE(domain::writeGenerative(s.bus, {0, 0, t}, {.seed = 1, .starts = 1}) > 0);
            const auto& p = s.bus.project().scenes[0].patterns[0];
            std::set<int> classes;
            int most = 0;
            for (int step = 0; step < p.length; ++step)
            {
                if (p.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(step)].empty())
                    continue;
                const auto chord = domain::chordOf(p, s.track(t), t, step, 0);
                most = std::max(most, chord.count);
                for (int n = 0; n < chord.count; ++n)
                {
                    const auto& note = chord.notes[static_cast<std::size_t>(n)];
                    classes.insert((note.pitch + (type == model::TrackType::Sample ? 9 : 0)) % 12);
                    CHECK(note.length > 0);
                }
            }
            CHECK_FALSE(classes.empty());
            CHECK((most > 1) == (t == kChords));
            // A sample that plays an A sounds the notes a synthesizer would.
            static std::map<int, std::set<int>> first;
            const auto [seen, fresh] = first.try_emplace(t, classes);
            CHECK(seen->second == classes);
            REQUIRE(s.bus.undo());
            CHECK(s.bus.project().scenes[0].patterns[0] == before);
        }
}

TEST_CASE("WRITE STEPS moves a slice or a stretched sample by its PITCH, as it plays", "[domain][generative][notes]")
{
    using model::LockSlot;
    for (const int t : {kBass, kLead, kChords, kTechno})
        for (const int transpose : {0, 12})
        {
            CAPTURE(t, transpose);
            Scene s;
            auto& track = const_cast<model::Track&>(s.track(t)); // before the first edit
            auto& pattern = const_cast<model::Pattern&>(s.bus.project().scenes[0].patterns[0]);
            const auto lane = static_cast<std::size_t>(t);
            track.type = model::TrackType::Sample;
            track.playback.pitchCents = 200;
            track.seq.transpose = transpose; // playback adds it to a step, generated or written
            const auto check = [&](int slices)
            {
                const domain::GenerateContext context(s.bus.project(), {0, 0, t}, 120);
                const auto spec = context.selected();
                const auto before = pattern;
                REQUIRE(domain::writeGenerative(s.bus, {0, 0, t}, {.seed = 1, .starts = 1}) > 0);
                const auto& p = s.bus.project().scenes[0].patterns[0];
                int whole = 0;
                for (int step = 0; step < p.length; ++step)
                {
                    if (p.cells[lane][static_cast<std::size_t>(step)].empty())
                        continue;
                    CAPTURE(step);
                    const auto* pitch = p.lock(step, t, LockSlot::Pitch);
                    const bool slice = p.lock(step, t, LockSlot::Slice) != nullptr;
                    CHECK(p.lock(step, t, LockSlot::MidiLength) != nullptr);
                    CHECK(p.lock(step, t, LockSlot::Strum) != nullptr);
                    if (! slice && track.playback.stretch == model::StretchMode::Off)
                    {
                        CHECK(pitch == nullptr);
                        CHECK(p.lock(step, t, LockSlot::MidiNote) != nullptr);
                        continue;
                    }
                    ++whole;
                    CHECK(p.lock(step, t, LockSlot::MidiNote) == nullptr);
                    REQUIRE(pitch != nullptr);
                    const auto clock = engine::seq::GenClock{}.advance(step);
                    const auto d = engine::seq::decide(spec, false, step, p.length, clock, 1, 1);
                    const auto line =
                        engine::seq::sungOn(spec, d, slice, p.length, 1, 1, true, [&](int i)
                                            { return engine::seq::GridStep{clock.advance(i), (step + i) % p.length}; });
                    CHECK(pitch->value == 2 + line.keys[0] - engine::seq::kSampleKey);
                }
                CHECK(whole > 0);
                CHECK((slices == 0 || whole < p.length));
                // The steps hold the line now: writing them again moves nothing.
                const auto once = p;
                domain::writeGenerative(s.bus, {0, 0, t}, {.seed = 1, .starts = 1});
                CHECK(s.bus.project().scenes[0].patterns[0].locks == once.locks);
                while (s.bus.project().scenes[0].patterns[0] != before)
                    REQUIRE(s.bus.undo());
            };
            const std::uint8_t first = t == kTechno ? 1 : 0; // TECHNO plays between the beats here
            for (std::uint8_t step = first; step < 16; step += 2) // chopped, on every other step
            {
                pattern.cells[lane][step].trig = model::Trig::Full;
                pattern.cells[lane][step].velocity = 100;
                pattern.setLock({step, static_cast<std::uint8_t>(t), LockSlot::Slice, static_cast<double>(step / 2)});
            }
            check(8);
            for (std::uint8_t step = first; step < 16; step += 2)
                pattern.setLock({step, static_cast<std::uint8_t>(t), LockSlot::Pitch, -3});
            check(8); // PLAY, and so WRITE STEPS, puts the line in their place
            pattern = {};
            track.playback.stretch = model::StretchMode::Grain;
            check(0);
        }
}

TEST_CASE("WRITE STEPS writes no notes on a DECK, whose steps are hot cues", "[domain][generative][notes]")
{
    Scene s;
    const_cast<model::Track&>(s.track(kBass)).type = model::TrackType::Deck; // before the first edit
    REQUIRE(domain::writeGenerative(s.bus, {0, 0, kBass}, {.starts = 1}) > 0);
    const auto& p = s.bus.project().scenes[0].patterns[0];
    CHECK(std::ranges::none_of(p.locks, [](const model::StepLock& l) { return l.track == kBass; }));
}

TEST_CASE("KEY, SCALE and the chords belong to every part of the kit that plays notes", "[domain][generative][notes]")
{
    Scene s;
    for (const auto& [id, value] : {std::pair{ParamId::SeqGenKey, 9}, std::pair{ParamId::SeqGenScale, 7},
                                    std::pair{ParamId::SeqGenChord1, 6}, std::pair{ParamId::SeqGenChord4, 5}})
    {
        CHECK(domain::isKitTune(id));
        s.apply(domain::kitTuneEdits(s.bus.project(), on(kBass), id, value));
        for (const int t : {kBass, kLead, kChords, kTechno})
            CHECK(params::get(s.bus.project(), id, on(t)) == value);
        CHECK(params::get(s.bus.project(), id, on(kKick)) == 0);
        CHECK(domain::kitTuneEdits(s.bus.project(), on(kLead), id, value).empty()); // nothing left to change
    }
    for (const auto id : {ParamId::SeqGenOctave, ParamId::SeqGenLine, ParamId::SeqGenMotion, ParamId::SeqGenNoteLength,
                          ParamId::SeqGenTones, ParamId::SeqGenSampleKey, ParamId::SeqGenMorph})
        CHECK_FALSE(domain::isKitTune(id));

    // A track that joins takes the harmony of the others. One that plays notes already keeps what it has.
    s.apply(domain::melodyEdits(s.bus.project(), on(8)));
    CHECK(s.gen(8).key == 9);
    CHECK(s.gen(8).scale == 7);
    CHECK(s.gen(8).chords == s.gen(kChords).chords);
    CHECK(domain::melodyEdits(s.bus.project(), on(kLead)).empty());
}

TEST_CASE("The first part that plays notes starts in the project's MASTER KEY", "[domain][generative][notes]")
{
    for (int key = 0; key <= params::masterKey::kLast; ++key)
    {
        CAPTURE(key);
        Scene s;
        for (const int t : {kBass, kLead, kChords, kTechno})
            s.set(ParamId::SeqGenKit, t, kit::Off);
        const_cast<model::Project&>(s.bus.project()).settings.masterKey = key;
        s.apply(domain::melodyEdits(s.bus.project(), on(kBass)));
        CHECK(s.gen(kBass).key == (key ? params::masterKey::pitchClass(key) : 0));
        const int scale = s.gen(kBass).scale;
        CHECK((scale == 0) == (key == 0));
        if (key) // its third is the key's own
        {
            auto g = s.gen(kBass);
            g.kitRole = kit::Bass;
            const auto tune = engine::seq::harmony::Tune{.key = static_cast<std::uint8_t>(g.key),
                                                         .scale = static_cast<std::uint8_t>(g.scale)};
            const auto notes = engine::seq::harmony::scaleOf(tune, engine::seq::harmony::songOf(0, 0));
            CHECK(engine::seq::harmony::has(notes, params::masterKey::minor(key) ? 3 : 4));
            CHECK_FALSE(engine::seq::harmony::has(notes, params::masterKey::minor(key) ? 4 : 3));
        }
    }
}

TEST_CASE("The notes of a kit follow a new MASTER KEY together", "[domain][generative][notes]")
{
    Scene s;
    const auto keys = [&] { return std::array{s.gen(kBass).key, s.gen(kLead).key, s.gen(kChords).key}; };
    s.bus.execute(domain::frame::setMasterKey(s.bus.project(), 8));
    const int now = params::masterKey::pitchClass(8);
    CHECK(keys() == std::array{now, now, now});
    CHECK(s.gen(kKick).key == 0);
    // One of them set to stay holds all three, for they play one harmony.
    s.bus.execute(domain::frame::setMasterKeyFollow(s.bus.project(), on(kLead), 2));
    s.bus.execute(domain::frame::setMasterKey(s.bus.project(), 3));
    CHECK(keys() == std::array{now, now, now});
    // Let go, and they catch up.
    s.bus.execute(domain::frame::setMasterKeyFollow(s.bus.project(), on(kLead), 0));
    const int next = params::masterKey::pitchClass(3);
    CHECK(keys() == std::array{next, next, next});
}

TEST_CASE("A DRUM MACHINE that becomes a part of notes stops being one", "[domain][generative][notes]")
{
    Scene s;
    s.set(ParamId::SeqGenDrums, 9, 1);
    REQUIRE(s.gen(9).drums);
    s.apply(domain::melodyEdits(s.bus.project(), on(9)));
    CHECK_FALSE(s.gen(9).drums);
}

TEST_CASE("A pasted part of notes joins the harmony of the scene", "[domain][generative][notes]")
{
    Scene s;
    for (const int t : {kBass, kLead, kChords, kTechno})
    {
        auto& g = const_cast<model::Track&>(s.track(t)).seq.gen; // before the first edit
        g.key = 9;
        g.scale = 2;
        g.chords = {1, 4, 5, 6};
    }
    auto& alone = const_cast<model::Track&>(s.track(9)); // a DRUM MACHINE's stored role leads nobody
    alone.type = model::TrackType::Plugin;
    alone.seq.gen.kitRole = kit::Chords;
    alone.seq.gen.drums = alone.seq.gen.enabled = true;
    alone.seq.gen.key = 1;
    auto from = model::newProject();
    generate(from->scenes[0].tracks[2], kit::Lead, 3, 1);
    from->scenes[0].tracks[2].seq.gen.key = 4;
    domain::scenes::Clipboard clip;
    REQUIRE(clip.copyTrack(*from, 0, 2, false));
    REQUIRE(s.bus.execute(clip.pasteTrack(s.bus.project(), 0, kLead, false)));
    CHECK(s.gen(kLead).style == 3);
    CHECK(s.gen(kLead).key == 9);
    CHECK(s.gen(kLead).scale == 2);
    CHECK(s.gen(kLead).chords == s.gen(kBass).chords);
    // Into a scene without another part it brings its own.
    REQUIRE(s.bus.execute(clip.pasteTrack(s.bus.project(), 1, kLead, false)));
    CHECK(s.bus.project().scenes[1].tracks[kLead].seq.gen.key == 4);
}

TEST_CASE("Written steps end where they did in a project with stock's timing", "[domain][generative][notes]")
{
    for (const auto& [role, rate] : {std::pair{kit::Bass, model::TrackRate::Sixteenth},
                                     std::pair{kit::Bass, model::TrackRate::Eighth},
                                     std::pair{kit::Closed, model::TrackRate::Sixteenth}})
    {
        CAPTURE(static_cast<int>(role), static_cast<int>(rate));
        const auto prepare = [&](model::Project& p)
        {
            p.origin.format = "sp16-prj";
            p.origin.sourceVersion = 3;
            p.settings.swing = 60;
            generate(p.scenes[0].tracks[kBass], role, 10, 0);
            p.scenes[0].tracks[kBass].type = model::TrackType::Midi;
            p.scenes[0].tracks[kBass].midi.length = 0.5; // over before the next hit
            p.scenes[0].patterns[0].loops.rate[kBass] = rate;
        };
        Rig live(prepare), written(prepare), both(prepare); // both: GENERATE plays on over the steps it wrote
        REQUIRE(live.bus.project().origin.usesStockTiming());
        const engine::seq::GenPosition pos{.seed = live.engine->sequencer().chanceSeed(), .starts = 1};
        REQUIRE(domain::writeGenerative(written.bus, {0, 0, kBass}, pos) > 0);
        written.bus.execute(std::make_unique<edit::SetParam>(ParamId::SeqGenOn, on(kBass), 0, edit::Coalesce::No));
        REQUIRE(domain::writeGenerative(both.bus, {0, 0, kBass}, pos) > 0);
        const auto once = both.bus.project().scenes[0].patterns[0];
        domain::writeGenerative(both.bus, {0, 0, kBass}, pos);
        CHECK(both.bus.project().scenes[0].patterns[0] == once);
        for (auto* rig : {&live, &written, &both})
            rig->play(15.6);
        const auto want = live.byKey();
        REQUIRE(want.size() >= 4);
        for (const auto* rig : {&written, &both})
        {
            const auto got = rig->byKey();
            REQUIRE(got.size() == want.size());
            for (std::size_t i = 0; i < want.size(); ++i)
            {
                CAPTURE(rig == &both, i, want[i].frame, want[i].end, got[i].end);
                CHECK(got[i].key == want[i].key);
                if (got[i].end >= 0 && want[i].end >= 0)
                    CHECK(std::abs(static_cast<double>(got[i].end - want[i].end)) <= live.perStep() / 48 + 64);
            }
        }
        if (role == kit::Closed) // GENERATE's own hits last the whole LENGTH from where they start
        {
            int swung = 0;
            for (const auto& n : want)
            {
                swung += static_cast<int>(std::lround(static_cast<double>(n.frame) / live.perStep() - 0.2)) % 2;
                if (n.end >= 0)
                    CHECK(std::abs(static_cast<double>(n.end - n.frame) - live.perStep() / 2) <= engine::kBlockFrames);
            }
            CHECK(swung > 0);
        }
    }
}

TEST_CASE("CATCH BAR holds the note ends of a project with stock's timing", "[domain][generative][notes][perform]")
{
    for (const auto& [role, write] : {std::pair{kit::Bass, false}, std::pair{kit::Closed, false},
                                      std::pair{kit::Closed, true}}) // write: over steps with LENGTHs of their own
    {
        CAPTURE(static_cast<int>(role), write);
        Rig rig([&](model::Project& p)
                {
                    p.origin.format = "sp16-prj";
                    p.origin.sourceVersion = 3;
                    p.settings.swing = 60;
                    generate(p.scenes[0].tracks[kBass], role, 10, 0);
                    p.scenes[0].tracks[kBass].type = model::TrackType::Midi;
                    p.scenes[0].tracks[kBass].midi.length = 0.5; // over before the next hit
                });
        const engine::seq::GenPosition pos{.seed = rig.engine->sequencer().chanceSeed(), .starts = 1};
        REQUIRE((! write || domain::writeGenerative(rig.bus, {0, 0, kBass}, pos) > 0));
        rig.play(16.2);
        rig.engine->sequencer().perform(3, 0);
        REQUIRE(rig.engine->sequencer().performanceStatus() == 3);
        rig.play(34.0);
        const auto bar = static_cast<std::int64_t>(16 * rig.perStep());
        int swung = 0;
        for (const auto& n : rig.notes)
        {
            if (n.frame >= bar - 64 || n.end < 0)
                continue;
            CAPTURE(n.frame, n.end, n.key);
            const auto repeats = [&](const Sent& m)
            { return m.key == n.key && std::abs(m.frame - n.frame - bar) <= 2; };
            const auto again = std::ranges::find_if(rig.notes, repeats);
            REQUIRE(again != rig.notes.end());
            CHECK(std::abs(again->end - n.end - bar) <= 2);
            swung += static_cast<int>(static_cast<double>(n.frame) / rig.perStep()) % 2;
        }
        CHECK(swung > 0);
    }
}

TEST_CASE("MIDI FX freeze keeps the generated bass, lead and chords", "[domain][generative][notes][freeze]")
{
    for (const int t : {kBass, kLead, kChords})
    {
        CAPTURE(t);
        Scene s;
        auto& track = const_cast<model::Track&>(s.track(t)); // before the first edit
        track.type = model::TrackType::Midi;
        auto& slot = track.midiFx[0];
        slot.type = static_cast<int>(params::midifx::Type::Pitch);
        slot.values = params::midifx::defaults(params::midifx::Type::Pitch);
        slot.values[params::midifx::pitch::Transpose] = 12;
        const auto pitches = [&](const model::Pattern& p, int up)
        {
            std::set<int> out;
            for (int step = 0; step < p.length; ++step)
            {
                const auto chord = domain::chordOf(p, s.track(t), t, step, 0);
                for (int n = 0; n < chord.count; ++n)
                    out.insert(chord.notes[static_cast<std::size_t>(n)].pitch + up);
            }
            return out;
        };
        auto frozen = domain::midifx::freezeToPattern(s.bus.project(), 0, 0, t);
        INFO(frozen.why);
        REQUIRE(frozen.command);
        const auto target = static_cast<std::size_t>(frozen.report.target);
        s.bus.execute(std::move(frozen.command));
        const auto kept = pitches(s.bus.project().scenes[0].patterns[target], 0);
        REQUIRE(domain::writeGenerative(s.bus, {0, 0, t}, {.starts = 1}) > 0);
        const auto written = pitches(s.bus.project().scenes[0].patterns[0], 12);
        REQUIRE_FALSE(written.empty());
        // The freeze runs over the whole phrase, WRITE STEPS over one bar of it.
        CHECK(std::ranges::includes(kept, written));
    }
}
