// TRANSPOSE on PLUGIN tracks from the model to the plug-in (sp16plugins 4.10): one that adds it itself gets the keys as
// written and the playing scene's value before it renders, any other the transposed keys it always got.
#include "base/rt/RealtimeContract.h"
#include "domain/EngineSync.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/sources/InstrumentSource.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

using engine::Engine;
using params::ParamId;

namespace
{
// What reached a plug-in: its notes with the TRANSPOSE in force as they started, and the value of every block.
class Listener final : public engine::sources::InstrumentSource
{
public:
    struct Note
    {
        int key, transpose;
        bool operator== (const Note&) const = default;
    };
    explicit Listener(bool takes) : takes_(takes) // the calls come on the audio thread: no allocation
    {
        notes.reserve(1024);
        blocks.reserve(65536);
        pending_.reserve(256);
    }
    void push(const engine::notes::NoteEvent& e) noexcept override
    {
        if (e.kind == engine::notes::NoteKind::On)
            pending_.push_back(60 + e.semitones);
    }
    void allNotesOff(int) noexcept override {}
    bool render(const engine::BlockContext&, float*, float*) noexcept override
    {
        blocks.push_back(value_);
        for (const int key : pending_)
            notes.push_back({key, value_});
        pending_.clear();
        return false;
    }
    bool sounding() const noexcept override { return rings; }
    bool takesTranspose() const noexcept override { return takes_; }
    void setTranspose(int semitones) noexcept override
    {
        ++calls;
        value_ = semitones;
    }
    std::vector<Note> notes;
    std::vector<int> blocks;
    int calls = 0;
    bool rings = false;

private:
    const bool takes_;
    int value_ = 1000; // never told
    std::vector<int> pending_;
};

base::Scope trackScope(int s, int t) { return base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t}); }

struct Rig
{
    std::unique_ptr<Engine> engine = [] {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig {});
        return e;
    }();
    engine::bridge::EngineBridge bridge {*engine};
    domain::EngineSync sync {bridge, engine->fx()};
    edit::CommandBus bus;
    Rig()
    {
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { sync.apply(c, p); });
    }
    void run(int blocks)
    {
        std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
        std::array<float*, Engine::kOutputs> out {};
        out[0] = l.data();
        out[1] = r.data();
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        for (int k = 0; k < blocks; ++k)
        {
            base::rt::ScopedRealtimeThread rt;
            engine->process(io);
        }
        bridge.collect();
    }
    void open(std::unique_ptr<model::Project> p)
    {
        bus.replaceProject(std::move(p));
        for (int k = 0; k < 16; ++k)
            run(4);
    }
    void beats(double n) { run(static_cast<int>(std::ceil(n * 0.5 * base::kEngineRate / engine::kBlockFrames))); }
    void play() { engine->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0}); }
    void transpose(int scene, int track, int semitones)
    {
        REQUIRE(bus.execute(std::make_unique<edit::SetParam>(ParamId::SeqTranspose, trackScope(scene, track),
                                                             static_cast<double>(semitones), edit::Coalesce::No)));
    }
};

constexpr int kOwn = 2, kPlain = 3;

// Scene 1 and 2: both tracks PLUGIN, a step on beats 1 and 3 of pattern 1, the second a chord of two.
std::unique_ptr<model::Project> project(int first, int second)
{
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    for (int s = 0; s < 2; ++s)
        for (const int t : {kOwn, kPlain})
        {
            auto& scene = p->scenes[static_cast<std::size_t>(s)];
            auto& track = scene.tracks[static_cast<std::size_t>(t)];
            track.type = model::TrackType::Plugin;
            track.midi.notes[0] = 60;
            track.seq.transpose = s == 0 ? first : second;
            auto& pat = scene.patterns[0];
            pat.length = 16;
            for (const int step : {0, 8})
                pat.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(step)].trig = model::Trig::Full;
            pat.setLock({static_cast<std::uint8_t>(8), static_cast<std::uint8_t>(t), model::LockSlot::MidiNote, 64.0});
            pat.setLock({static_cast<std::uint8_t>(8), static_cast<std::uint8_t>(t), model::LockSlot::Note2, 3.0});
        }
    return p;
}
} // namespace

TEST_CASE("domain.transpose: a plug-in that adds TRANSPOSE itself gets the written keys and the value, any other the "
          "transposed keys",
          "[domain][transpose]")
{
    using Note = Listener::Note;
    Rig r;
    r.open(project(5, 5));
    Listener own(true), plain(false);
    r.engine->setInstrument(0, kOwn, &own);
    r.engine->setInstrument(0, kPlain, &plain);
    r.play();
    r.beats(3.0);
    CHECK(own.notes == std::vector<Note> {{60, 5}, {64, 5}, {67, 5}});
    CHECK(plain.notes == std::vector<Note> {{65, 1000}, {69, 1000}, {72, 1000}});
    CHECK(plain.calls == 0);
    // Every block of the one, its first included: a sequence of its own plays between the track's notes too.
    CHECK(std::all_of(own.blocks.begin(), own.blocks.end(), [](int v) { return v == 5; }));

    // The knob while the pattern plays: the next block has the value, with no note to bring it.
    const auto before = own.blocks.size(), started = own.notes.size();
    r.transpose(0, kOwn, -7);
    r.transpose(0, kPlain, -7);
    r.run(2);
    REQUIRE(own.blocks.size() == before + 2);
    CHECK(own.blocks.back() == -7);
    CHECK(own.notes.size() == started);

    // Played live: the plug-in adds it, a track with any other plays the key alone, as it always did.
    for (const int t : {kOwn, kPlain})
    {
        engine::notes::LiveNote n;
        n.track = static_cast<std::uint8_t>(t);
        n.key = 72;
        n.velocity = 100;
        REQUIRE(r.bridge.postNote(n));
    }
    r.run(2);
    CHECK(own.notes.back() == Note {72, -7});
    CHECK(plain.notes.back() == Note {72, 1000});
    r.beats(1.0); // the next pass
    CHECK(own.notes.back() == Note {60, -7});
    CHECK(plain.notes.back() == Note {53, 1000});
    r.engine->setInstrument(0, kOwn, nullptr);
    r.engine->setInstrument(0, kPlain, nullptr);
}

TEST_CASE("domain.transpose: a scene change brings its TRANSPOSE to its own plug-in, the one left keeps the old value",
          "[domain][transpose][scene]")
{
    Rig r;
    r.open(project(5, -3));
    std::array<Listener, 2> own {Listener(true), Listener(true)};
    for (int s = 0; s < 2; ++s)
        r.engine->setInstrument(s, kOwn, &own[static_cast<std::size_t>(s)]);
    own[0].rings = true; // it fades out over the new scene
    r.play();
    r.beats(1.0);
    REQUIRE(own[0].notes.size() == 1);
    CHECK(own[1].calls == 0);
    r.engine->switcher().request(1, 0);
    for (int k = 0; k < 4000 && r.engine->currentScene() != 1; ++k)
        r.run(1);
    REQUIRE(r.engine->currentScene() == 1);
    const auto rendered = own[0].blocks.size();
    r.beats(1.0);
    REQUIRE(own[0].blocks.size() > rendered); // still fading
    CHECK(std::all_of(own[0].blocks.begin(), own[0].blocks.end(), [](int v) { return v == 5; }));
    REQUIRE_FALSE(own[1].blocks.empty());
    CHECK(std::all_of(own[1].blocks.begin(), own[1].blocks.end(), [](int v) { return v == -3; }));
    REQUIRE_FALSE(own[1].notes.empty());
    CHECK(own[1].notes.front() == Listener::Note {60, -3});
    for (int s = 0; s < 2; ++s)
        r.engine->setInstrument(s, kOwn, nullptr);
}
