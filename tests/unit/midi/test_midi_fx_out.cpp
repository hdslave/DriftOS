// MIDI FX in the engine (engine/EngineMidiFx.cpp, MidiStage::midiFxOut): a MIDI track's notes through its chain to
// the MIDI out, a PLUGIN track's to its instrument; the sequencer's steps on the transport (ARP across pattern passes,
// a negative SHIFT played early, a pattern's MIDI FX OFF); STOP; REC records what was played, never the chain's
// output; MASTER KEY; and no MIDI FX = the direct path. Built from a model project through the SceneImage, as the
// bridge installs it.
#include "MidiRig.h"

#include "engine/bridge/ParamApply.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/PatternData.h"
#include "model/Project.h"
#include "params/MidiFx.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <memory>
#include <vector>

using engine::notes::NoteKind;
using miditest::Rig;
namespace fxp = params::midifx;

namespace
{
constexpr double kSps = 5512.5; // 120 BPM

struct Fx
{
    Rig r;
    std::unique_ptr<model::Project> p = model::newProject();
    std::vector<const engine::seq::PatternData*> patterns;

    Fx()
    {
        p->scenes[0].tracks[0].type = model::TrackType::Midi;
        p->scenes[0].tracks[0].midi.length = 1.0;
    }
    ~Fx()
    {
        for (int q = 0; q < base::kPatterns; ++q)
            r.e->sequencer().install(0, q, nullptr);
        for (const auto* d : patterns)
            engine::seq::destroyPattern(d);
    }
    Fx(const Fx&) = delete;
    Fx& operator= (const Fx&) = delete;

    std::int64_t start = 0; // the frame PLAY started at
    void play()
    {
        start = r.frame();
        r.play(120.0);
    }
    model::Track& track(int t = 0) { return p->scenes[0].tracks[static_cast<std::size_t>(t)]; }
    model::Pattern& pattern(int q = 0) { return p->scenes[0].patterns[static_cast<std::size_t>(q)]; }
    void slot(int s, fxp::Type type, std::initializer_list<std::pair<int, int>> values = {}, int t = 0)
    {
        auto& sl = track(t).midiFx[static_cast<std::size_t>(s)];
        sl.type = static_cast<int>(type);
        const auto d = fxp::defaults(type);
        for (int k = 0; k < fxp::kValues; ++k)
            sl.values[static_cast<std::size_t>(k)] = d[static_cast<std::size_t>(k)];
        for (const auto& [k, v] : values)
            sl.values[static_cast<std::size_t>(k)] = v;
    }
    void step(int s, int t = 0, int q = 0)
    {
        auto& c = pattern(q).cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(s)];
        c.trig = model::Trig::Full;
        c.velocity = 100;
    }
    // The bridge's install: the scene image, then every pattern.
    void install()
    {
        r.e->installScene(*engine::scene::buildSceneImage(*p, 0, r.e->fx()));
        for (int q = 0; q < base::kPatterns; ++q)
        {
            const auto* d = engine::seq::buildPattern(pattern(q));
            patterns.push_back(d);
            r.e->sequencer().install(0, q, d);
        }
    }
    std::vector<miditest::Sent> ons(int port = 0) const
    {
        std::vector<miditest::Sent> v;
        for (const auto& s : r.sent(0x90, port))
            if (s.bytes[2] > 0)
                v.push_back(s);
        return v;
    }
};

// A PLUGIN track's instrument that records what reaches it.
class Recorder final : public engine::sources::InstrumentSource
{
public:
    struct Got
    {
        std::int64_t frame;
        engine::notes::NoteEvent e;
    };
    explicit Recorder(const engine::Engine& e) : e_(e) {}
    void push(const engine::notes::NoteEvent& e) noexcept override
    {
        got.push_back({static_cast<std::int64_t>(e_.blocks()) * engine::kBlockFrames + e.frame, e});
    }
    void allNotesOff(int) noexcept override { ++allOffs; }
    bool render(const engine::BlockContext&, float*, float*) noexcept override { return false; }
    bool sounding() const noexcept override { return false; }
    std::vector<Got> of(NoteKind k) const
    {
        std::vector<Got> v;
        for (const auto& g : got)
            if (g.e.kind == k)
                v.push_back(g);
        return v;
    }
    std::vector<Got> got;
    int allOffs = 0;

private:
    const engine::Engine& e_;
};
} // namespace

TEST_CASE("MIDI FX out: a MIDI track without MIDI FX keeps the direct path", "[midifx][midi]")
{
    Fx f;
    f.install();
    f.r.press(0, 5);
    f.r.blocks(1);
    CHECK(f.r.e->midiFx().routed() == 0);
    const auto on = f.ons();
    REQUIRE(on.size() == 1);
    CHECK(on[0].frame == 5);
    CHECK(on[0].bytes[1] == 60);
}

TEST_CASE("MIDI FX out: NOTE ECHO on a MIDI track sends the repeats on the grid, each with its LENGTH", "[midifx][midi]")
{
    Fx f;
    f.slot(0, fxp::Type::Echo, {{fxp::echo::Time, 3}, {fxp::echo::Pitch, 12}}); // 1/16, 3 repeats, 25 %
    f.install();
    f.r.press(0, 0, 100);
    f.r.blocks(400);
    const auto on = f.ons();
    REQUIRE(on.size() == 4);
    const int vel[] = {100, 75, 56, 42};
    for (int i = 0; i < 4; ++i)
    {
        const auto& s = on[static_cast<std::size_t>(i)];
        CHECK(std::abs(s.frame - static_cast<std::int64_t>(i * kSps)) <= 1);
        CHECK(s.bytes[1] == 60 + 12 * i);
        CHECK(s.bytes[2] == vel[i]);
    }
    // Each repeat ends after the track's LENGTH (1 step).
    std::vector<miditest::Sent> offs = f.r.sent(0x80);
    for (const auto& s : f.r.sent(0x90))
        if (s.bytes[2] == 0)
            offs.push_back(s);
    REQUIRE(offs.size() == 4);
}

TEST_CASE("MIDI FX out: ARP over a looping pattern plays one note per 1/16, across every pass boundary", "[midifx][midi]")
{
    Fx f;
    f.track().midi.length = 4.0; // the step lasts the whole 4-step pass
    f.pattern().length = 4;
    f.step(0);
    f.slot(0, fxp::Type::Arp, {{fxp::arp::Octaves, 2}});
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(std::ceil(16.5 * kSps / engine::kBlockFrames)));
    const auto on = f.ons();
    REQUIRE(on.size() == 17); // 4 passes of 4 steps, and the first tick of the fifth
    for (std::size_t i = 1; i < on.size(); ++i)
    {
        CAPTURE(i);
        CHECK(std::abs(static_cast<double>(on[i].frame - on[i - 1].frame) - kSps) <= 1.0);
        CHECK(on[i].bytes[1] == (i % 2 == 0 ? 60 : 72)); // two octaves of the one note
    }
}

TEST_CASE("MIDI FX out: a pattern change keeps the ARP grid", "[midifx][midi]")
{
    Fx f;
    f.track().midi.length = 4.0;
    f.pattern(0).length = 4;
    f.pattern(1).length = 4;
    f.step(0, 0, 0);
    f.step(0, 0, 1);
    f.pattern(1).setLock({0, 0, model::LockSlot::MidiNote, 67.0, model::LockChange::Revert});
    f.slot(0, fxp::Type::Arp, {});
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(2.5 * kSps / engine::kBlockFrames));
    f.r.e->switcher().request(0, 1); // the next pattern at the pass end
    f.r.blocks(static_cast<int>(std::ceil(10.0 * kSps / engine::kBlockFrames)));
    const auto on = f.ons();
    REQUIRE(on.size() >= 10);
    bool sixtySeven = false;
    for (std::size_t i = 1; i < on.size(); ++i)
    {
        CAPTURE(i);
        CHECK(std::abs(static_cast<double>(on[i].frame - on[i - 1].frame) - kSps) <= 1.0);
        sixtySeven = sixtySeven || on[i].bytes[1] == 67;
    }
    CHECK(sixtySeven);
}

TEST_CASE("MIDI FX out: a negative SHIFT plays the steps early, a pattern's MIDI FX OFF plays them dry", "[midifx][midi]")
{
    Fx f;
    f.pattern().length = 4;
    f.step(1);
    f.slot(0, fxp::Type::Shift, {{fxp::shift::Ticks, -12}});
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(std::ceil(4.0 * kSps / engine::kBlockFrames)));
    auto on = f.ons();
    REQUIRE(on.size() == 1);
    CHECK(std::abs(on[0].frame - (f.start + static_cast<std::int64_t>(0.5 * kSps))) <= 1);

    Fx d;
    d.pattern().length = 4;
    d.step(1);
    d.pattern().midiFxOff[0] = true;
    d.slot(0, fxp::Type::Shift, {{fxp::shift::Ticks, -12}});
    d.slot(1, fxp::Type::Pitch, {{fxp::pitch::Transpose, 7}});
    d.install();
    d.play();
    d.r.blocks(static_cast<int>(std::ceil(4.0 * kSps / engine::kBlockFrames)));
    on = d.ons();
    REQUIRE(on.size() == 1);
    CHECK(std::abs(on[0].frame - (d.start + static_cast<std::int64_t>(kSps))) <= 1); // on the grid
    CHECK(on[0].bytes[1] == 60);                         // no PITCH either
    d.r.clear();
    d.r.press(0, 0);
    d.r.blocks(1);
    on = d.ons();
    REQUIRE(on.size() == 1);
    CHECK(on[0].bytes[1] == 67); // a pad still goes through the MIDI FX
}

TEST_CASE("MIDI FX out: STOP drops the queued notes and ends what sounds", "[midifx][midi]")
{
    Fx f;
    f.slot(0, fxp::Type::Echo, {{fxp::echo::Time, 6}, {fxp::echo::Repeats, 8}, {fxp::echo::Feedback, 5}});
    f.install();
    f.play();
    f.r.blocks(2);
    f.r.press(0, 0);
    f.r.blocks(static_cast<int>(2.5 * kSps / engine::kBlockFrames)); // the note and one echo
    REQUIRE(f.ons().size() == 2);
    f.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
    f.r.blocks(2);
    const auto sentBefore = f.ons().size();
    f.r.blocks(static_cast<int>(10 * kSps / engine::kBlockFrames));
    CHECK(f.ons().size() == sentBefore); // the other seven never come
    CHECK(f.r.e->midiFx().chain(0).pending() == false);
    CHECK(f.r.e->midi().out().soundingCount() == 0);
}

TEST_CASE("MIDI FX out: REC records the pads as played, never the chain's notes", "[midifx][midi]")
{
    Fx f;
    f.pattern().length = 16;
    f.slot(0, fxp::Type::Echo, {{fxp::echo::Time, 3}});
    f.install();
    f.r.e->sequencer().setRecordArmed(true);
    f.play();
    f.r.blocks(4);
    engine::notes::LiveNote n;
    n.pad = 0;
    n.track = 0;
    n.velocity = 100;
    REQUIRE(f.r.e->router().pushLive(n));
    f.r.blocks(static_cast<int>(5 * kSps / engine::kBlockFrames));
    CHECK(f.ons().size() == 4);
    CHECK(f.r.events(engine::EngineEvent::Kind::RecordedHit).size() == 1);
}

TEST_CASE("MIDI FX out: MASTER KEY reaches the scale-aware effects", "[midifx][midi]")
{
    Fx f;
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 1}, {fxp::pitch::Scale, 1}});
    f.install();
    REQUIRE(engine::bridge::applyParam(*f.r.e, params::ParamId::ProjectMasterKey, base::Scope::project(), 16.0f)); // 8B · C
    f.r.press(0, 0);
    f.r.blocks(1);
    auto on = f.ons();
    REQUIRE(on.size() == 1);
    CHECK(on[0].bytes[1] == 62); // C → D, one degree of C major
    REQUIRE(engine::bridge::applyParam(*f.r.e, params::ParamId::ProjectMasterKey, base::Scope::project(), 0.0f));
    f.r.clear();
    f.r.press(0, 0);
    f.r.blocks(1);
    on = f.ons();
    REQUIRE(on.size() == 1);
    CHECK(on[0].bytes[1] == 61); // no key: a semitone
}

TEST_CASE("MIDI FX out: a PLUGIN track's chain notes reach its instrument, each ended, the step's own Off replaced",
          "[midifx][midi][plugin]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.pattern().length = 4;
    f.step(0);
    f.slot(0, fxp::Type::Ratchet, {{fxp::ratchet::Repeats, 2}, {fxp::ratchet::Span, 1}});
    f.slot(1, fxp::Type::Pitch, {{fxp::pitch::Transpose, -12}});
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(std::ceil(3.0 * kSps / engine::kBlockFrames)));
    const auto ons = rec.of(NoteKind::On), offs = rec.of(NoteKind::Off);
    REQUIRE(ons.size() == 2);
    CHECK(ons[0].e.semitones == -12);
    CHECK(std::abs(ons[1].frame - ons[0].frame - static_cast<std::int64_t>(kSps / 2)) <= 1);
    REQUIRE(offs.size() == 2); // one per hit, the sequencer's own Off swallowed
    for (const auto& o : offs)
    {
        CHECK(o.e.semitones == -12);
        bool paired = false;
        for (const auto& n : ons)
            paired = paired || n.e.noteId == o.e.noteId;
        CHECK(paired);
    }
    f.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
    f.r.blocks(2);
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("MIDI FX out: a PLUGIN track's held live note through ARP, released by its Off", "[midifx][midi][plugin]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().triggerMode = model::TriggerMode::Gate;
    f.slot(0, fxp::Type::Arp, {{fxp::arp::Gate, 50}});
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    engine::notes::LiveNote n;
    n.pad = 0;
    n.track = 0;
    n.velocity = 100;
    REQUIRE(f.r.e->router().pushLive(n));
    f.r.blocks(static_cast<int>(3.5 * kSps / engine::kBlockFrames));
    n.velocity = 0;
    REQUIRE(f.r.e->router().pushLive(n));
    f.r.blocks(static_cast<int>(3.0 * kSps / engine::kBlockFrames));
    const auto ons = rec.of(NoteKind::On), offs = rec.of(NoteKind::Off);
    CHECK(ons.size() == 4); // ticks 0, 1, 2, 3 while held, none after the release
    CHECK(offs.size() == ons.size());
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("MIDI FX out: a MIDI IN key on a MIDI track plays through its chain once; its Off ends it, chain or not",
          "[midifx][midi][midi-in-tracks]")
{
    const bool removeChain = GENERATE(false, true);
    CAPTURE(removeChain);
    Fx f;
    f.track().midi.notes[0] = 48; // key 64 plays 52 …
    f.track().midi.velocity = 110; // … at the key's own velocity (VELOCITY belongs to steps and pads) …
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}}); // … and the chain plays it an octave up
    f.install();
    f.r.blocks(1);
    f.r.clear();
    const auto key = [&f](int vel) {
        f.r.in(f.r.frame() + 1, {static_cast<std::uint8_t>(vel > 0 ? 0x90 : 0x80), 64, static_cast<std::uint8_t>(vel)});
    };
    key(90);
    f.r.blocks(2);
    const auto on = f.ons();
    REQUIRE(on.size() == 1); // the chain's note only, never the key's direct one as well
    CHECK(on[0].bytes[1] == 64);
    CHECK(on[0].bytes[2] == 90);
    f.r.blocks(static_cast<int>(2.0 * kSps / engine::kBlockFrames));
    CHECK(f.r.sent(0x80).empty()); // held while the key is
    if (removeChain) // the chain goes while the key is down: the key's Off must still end the chain's note
    {
        f.track().midiFx[0] = {};
        f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
        f.r.blocks(2);
        REQUIRE(f.r.e->midiFx().routed() == 0);
    }
    key(0);
    f.r.blocks(2);
    const auto off = f.r.sent(0x80);
    REQUIRE(off.size() == 1);
    CHECK(off[0].bytes[1] == 64);
    CHECK(f.r.e->midi().out().soundingCount() == 0);
}
