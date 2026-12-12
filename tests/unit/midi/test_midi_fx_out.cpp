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

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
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

TEST_CASE("MIDI step velocity OFF silences the locked note before MIDI FX", "[midifx][midi][step-velocity]")
{
    const auto type = GENERATE(model::TrackType::Midi, model::TrackType::As1);
    const int shift = GENERATE(0, 12);
    const int trackVelocity = GENERATE(0, 94);
    Fx f;
    f.track().type = type;
    f.track().midi.velocity = trackVelocity;
    if (shift != 0)
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, shift}});
    using model::LockSlot;
    for (int i = 0; i < 4; ++i)
    {
        f.step(i);
        f.pattern().cells[0][static_cast<std::size_t>(i)].velocity = 127;
    }
    f.pattern().setLock({0, 0, LockSlot::MidiNote, 53.0});
    f.pattern().setLock({0, 0, LockSlot::MidiVelocity, 100.0});
    f.pattern().setLock({1, 0, LockSlot::MidiNote, 54.0});
    f.pattern().setLock({1, 0, LockSlot::MidiVelocity, 100.0});
    f.pattern().setLock({2, 0, LockSlot::MidiNote, 89.0});
    f.pattern().setLock({2, 0, LockSlot::Note2, 7.0});
    f.pattern().setLock({2, 0, LockSlot::MidiVelocity, 0.0});
    f.pattern().setLock({3, 0, LockSlot::MidiNote, 89.0}); // no velocity lock
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(3.5 * kSps / engine::kBlockFrames));
    const auto on = f.ons();
    REQUIRE(on.size() == 3);
    CHECK(on[0].bytes[1] == 53 + shift);
    CHECK(on[0].bytes[2] == 100);
    CHECK(on[1].bytes[1] == 54 + shift);
    CHECK(on[1].bytes[2] == 100);
    CHECK(on[2].bytes[1] == 89 + shift);
    CHECK(on[2].bytes[2] == (trackVelocity == 0 ? 127 : trackVelocity));
    CHECK(std::abs(static_cast<double>(on[2].frame - f.start) - 3.0 * kSps) <= 1.0);
}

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

TEST_CASE("MIDI tracks: a VELOCITY OFF step silences the whole chord before MIDI FX", "[midi][velocity]")
{
    const auto type = GENERATE(model::TrackType::Midi, model::TrackType::As1);
    const bool chain = GENERATE(false, true);
    CAPTURE(static_cast<int>(type), chain);
    Fx f;
    f.track().type = type;
    f.track().midi.notes[1] = 7;
    if (chain)
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    for (int step : {0, 1, 2})
    {
        f.step(step);
        f.pattern().cells[0][static_cast<std::size_t>(step)].velocity = 47;
    }
    f.pattern().setLock({0, 0, model::LockSlot::MidiVelocity, 1.0});
    f.pattern().setLock({1, 0, model::LockSlot::MidiVelocity, 0.0});
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(3.5 * kSps / engine::kBlockFrames));
    const auto ons = f.ons();
    const std::size_t voices = type == model::TrackType::As1 ? 1 : 2;
    REQUIRE(ons.size() == 2 * voices);
    for (std::size_t i = 0; i < voices; ++i)
    {
        CHECK(ons[i].bytes[2] == 1);
        CHECK(ons[voices + i].bytes[2] == 100); // no lock, track default
        CHECK(ons[voices + i].frame == Catch::Approx(2 * kSps).margin(1));
    }
    CHECK(ons.front().bytes[1] == (chain ? 72 : 60));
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

TEST_CASE("MIDI FX out: a PLUGIN track's PATTERN OFF step ends on time: a later SHIFT does not hold it longer",
          "[midifx][midi][plugin]")
{
    // The step's On and Off as the instrument gets them, with SHIFT +12 ticks in the slot or with no MIDI FX at all.
    const auto played = [](bool shift) {
        Fx d;
        d.track().type = model::TrackType::Plugin;
        d.pattern().length = 4;
        d.step(1);
        d.pattern().midiFxOff[0] = true;
        if (shift)
            d.slot(0, fxp::Type::Shift, {{fxp::shift::Ticks, 12}}); // half a step later, for what goes through it
        Recorder rec(*d.r.e);
        d.install();
        d.r.e->setInstrument(0, 0, &rec);
        d.play();
        d.r.blocks(static_cast<int>(std::ceil(3.5 * kSps / engine::kBlockFrames)));
        const auto ons = rec.of(NoteKind::On), offs = rec.of(NoteKind::Off);
        d.r.e->setInstrument(0, 0, nullptr);
        REQUIRE(ons.size() == 1);
        REQUIRE(offs.size() == 1);
        CHECK(offs[0].e.noteId == ons[0].e.noteId);
        return std::pair {ons[0].frame - d.start, offs[0].frame - d.start};
    };
    const auto plain = played(false), dry = played(true);
    CHECK(dry.first == plain.first);   // the step, on the grid
    CHECK(dry.second == plain.second); // and its Off, after its own gate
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

TEST_CASE("MIDI FX out: a PLUGIN track's PATTERN OFF steps and their repeats end on the instrument, past an ARP",
          "[midifx][midi][plugin]")
{
    const int retrig = GENERATE(0, 2);
    CAPTURE(retrig);
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.pattern().length = 4;
    f.step(1);
    if (retrig > 1)
        f.track().seq.retriggerCount = retrig; // RETRIGGER: the step's repeats
    f.pattern().midiFxOff[0] = true;
    f.slot(0, fxp::Type::Arp); // it would hold the step and drop its Off
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(std::ceil(3.0 * kSps / engine::kBlockFrames)));
    const auto ons = rec.of(NoteKind::On), offs = rec.of(NoteKind::Off);
    REQUIRE(ons.size() == static_cast<std::size_t>(retrig > 1 ? retrig : 1)); // the step (and its repeat), dry
    REQUIRE(offs.size() == ons.size());                                       // each with its own Off
    for (const auto& n : ons)
    {
        bool paired = false;
        for (const auto& o : offs)
            paired = paired || (o.e.noteId == n.e.noteId && o.frame > n.frame);
        CHECK(paired);
    }
    f.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
    f.r.blocks(2);
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("MIDI FX out: a held key ends when let go after its slot became ARP", "[midifx][midi][midi-in-tracks]")
{
    Fx f;
    f.slot(0, fxp::Type::Velocity);
    f.install();
    f.r.blocks(1);
    f.r.clear();
    f.r.in(f.r.frame() + 1, {0x90, 64, 90});
    f.r.blocks(2);
    REQUIRE(f.ons().size() == 1);
    f.slot(0, fxp::Type::Arp); // a scene switch to a scene with ARP does the same
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
    f.r.blocks(2);
    f.r.in(f.r.frame() + 1, {0x80, 64, 0});
    f.r.blocks(2);
    CHECK(f.r.sent(0x80).size() == 1);
    CHECK(f.r.e->midi().out().soundingCount() == 0);
}

TEST_CASE("MIDI FX out: a key let go while its SHIFTed start waits plays once, as long as it was held, and ends",
          "[midifx][midi][midi-in-tracks]")
{
    const int how = GENERATE(0, 1, 2); // SHIFT to 0, the slot bypassed, another effect in the slot
    CAPTURE(how);
    Fx f;
    f.slot(0, fxp::Type::Shift, {{fxp::shift::Ticks, 24}}); // one step later
    f.install();
    f.r.blocks(1);
    f.r.clear();
    f.r.in(f.r.frame() + 1, {0x90, 64, 90});
    f.r.blocks(2);
    REQUIRE(f.ons().empty()); // it waits a step
    if (how == 0)
        f.slot(0, fxp::Type::Shift, {{fxp::shift::Ticks, 0}});
    else if (how == 1)
        f.track().midiFx[0].bypass = true;
    else
        f.slot(0, fxp::Type::Velocity);
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
    f.r.blocks(2);
    f.r.in(f.r.frame() + 1, {0x80, 64, 0});
    f.r.blocks(static_cast<int>(std::ceil(2.0 * kSps / engine::kBlockFrames)));
    const auto on = f.ons();
    const auto off = f.r.sent(0x80);
    REQUIRE(on.size() == 1);
    REQUIRE(off.size() == 1);
    CHECK(off[0].frame - on[0].frame == Catch::Approx(4 * engine::kBlockFrames).margin(engine::kBlockFrames));
    CHECK(f.r.e->midi().out().soundingCount() == 0);
}

TEST_CASE("MIDI FX out: a negative SHIFT adds to a negative OFF SET; the step still plays, that much early",
          "[midifx][midi]")
{
    Fx f;
    f.pattern().length = 4;
    f.step(2);
    f.track().seq.offset = -24;                              // half a step early …
    f.slot(0, fxp::Type::Shift, {{fxp::shift::Ticks, -24}}); // … and one more step
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(std::ceil(3.5 * kSps / engine::kBlockFrames)));
    const auto on = f.ons();
    REQUIRE(on.size() == 1);
    CHECK(std::abs(on[0].frame - (f.start + static_cast<std::int64_t>(0.5 * kSps))) <= 1);
}

TEST_CASE("MIDI FX out: OUT NOTE/CC off or no output port ends a key's held chain note", "[midifx][midi][midi-in-tracks]")
{
    const bool noPort = GENERATE(false, true);
    CAPTURE(noPort);
    Fx f;
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    f.install();
    f.r.blocks(1);
    f.r.clear();
    f.r.in(f.r.frame() + 1, {0x90, 64, 90});
    f.r.blocks(2);
    REQUIRE(f.ons().size() == 1);
    if (noPort)
        f.r.e->midi().setUnitOutPorts(0);
    else
        f.r.e->midi().setEnable(true, engine::midi_rt::Enable::NoteCc, false);
    f.r.blocks(2);
    CHECK(f.r.sent(0x80).size() == 1);
    CHECK(f.r.e->midi().out().soundingCount() == 0);
}

TEST_CASE("MIDI FX out: a track exchange moves a chain's queued notes and a held key's chain with its track",
          "[midifx][midi][track-exchange]")
{
    const bool held = GENERATE(false, true);
    CAPTURE(held);
    Fx f;
    f.track(1).type = model::TrackType::Midi;
    f.track(1).midi.length = 1.0;
    if (held)
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}}); // a MIDI IN key held through PITCH
    else
        f.slot(0, fxp::Type::Echo, {{fxp::echo::Time, 6}, {fxp::echo::Repeats, 3}}); // a pad's echoes still to come
    f.install();
    f.play();
    f.r.blocks(2);
    f.r.clear();
    if (held)
        f.r.in(f.r.frame() + 1, {0x90, 64, 90});
    else
        f.r.press(0, 0);
    f.r.blocks(2);
    REQUIRE(f.ons().size() == 1);
    CHECK((f.ons()[0].bytes[0] & 0x0F) == 0); // track 1's channel
    if (!held)
        REQUIRE(f.r.e->midiFx().chain(0).pending());

    // What the bridge applies (bridge/TrackExchange.h): the engine's exchange, then the scene's new image.
    std::swap(f.track(0), f.track(1));
    f.r.e->exchangeTracks(0, 0, 1);
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
    f.r.blocks(1);
    if (!held)
    {
        CHECK(f.r.e->midiFx().chain(1).pending()); // the echoes go on from where the track now is …
        CHECK_FALSE(f.r.e->midiFx().chain(0).pending());
    }
    else
    {
        auto& mixer = f.r.e->mixer(); // the track now in the first place goes silent: the moved key is not its note
        auto strip = mixer.strip(0, 0);
        strip.mute = true;
        mixer.setStrip(0, 0, strip, 0);
        f.r.blocks(2);
        CHECK(f.r.sent(0x80).empty());
        f.r.in(f.r.frame() + 1, {0x80, 64, 0});
    }
    f.r.blocks(static_cast<int>(std::ceil(12.0 * kSps / engine::kBlockFrames)));
    const auto on = f.ons();
    if (held)
    {
        REQUIRE(f.r.sent(0x80).size() == 1); // … and the key's Off goes through the chain that started its note
        CHECK(f.r.sent(0x80)[0].bytes[1] == on[0].bytes[1]);
    }
    else
    {
        REQUIRE(on.size() == 4);
        for (std::size_t i = 1; i < on.size(); ++i)
            CHECK((on[i].bytes[0] & 0x0F) == 1); // … on the channel of the place it moved to
    }
    CHECK(f.r.e->midi().out().soundingCount() == 0);
    CHECK_FALSE(f.r.e->midiFx().chain(0).pending());
    CHECK_FALSE(f.r.e->midiFx().chain(1).pending());
}

TEST_CASE("MIDI FX out: a track exchange ends a PLUGIN chain note on the instrument that moved with its track",
          "[midifx][midi][plugin][track-exchange]")
{
    Fx f;
    f.track(0).type = model::TrackType::Plugin;
    f.track(1).type = model::TrackType::Plugin;
    f.pattern().length = 4;
    f.step(0);
    f.slot(0, fxp::Type::Ratchet, {{fxp::ratchet::Repeats, 2}, {fxp::ratchet::Span, 1}});
    Recorder a(*f.r.e), b(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &a);
    f.r.e->setInstrument(0, 1, &b);
    f.play();
    f.r.blocks(2);
    REQUIRE(a.of(NoteKind::On).size() == 1); // the first hit sounds; the chain ends it after its length
    REQUIRE(a.of(NoteKind::Off).empty());

    std::swap(f.track(0), f.track(1));
    f.r.e->exchangeTracks(0, 0, 1);
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
    f.r.blocks(static_cast<int>(0.9 * kSps / engine::kBlockFrames)); // up to the next step
    const auto ons = a.of(NoteKind::On), offs = a.of(NoteKind::Off);
    REQUIRE(ons.size() == 2); // the second hit, from the chain that moved
    for (const auto& n : ons)
    {
        bool paired = false;
        for (const auto& o : offs)
            paired = paired || (o.e.noteId == n.e.noteId && o.frame > n.frame);
        CHECK(paired);
    }
    CHECK(b.got.empty()); // the other track's instrument gets none of it
    f.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
    f.r.blocks(2);
    f.r.e->setInstrument(0, 0, nullptr);
    f.r.e->setInstrument(0, 1, nullptr);
}

TEST_CASE("MIDI FX out: a MIDI IN key on a PLUGIN track plays its ARP while held, across a scene switch too",
          "[midifx][midi][plugin][keyboard]")
{
    const bool switchScene = GENERATE(false, true);
    CAPTURE(switchScene);
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.slot(0, fxp::Type::Arp, {{fxp::arp::Gate, 50}});
    Recorder rec(*f.r.e), next(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    if (switchScene) // scene 2 has the same PLUGIN track with the same ARP: the chain's state goes on
    {
        f.p->scenes[1].tracks[0] = f.p->scenes[0].tracks[0];
        f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 1, f.r.e->fx()));
        f.r.e->setInstrument(1, 0, &next);
    }
    const auto ticks = [&f](double n) { f.r.blocks(static_cast<int>(n * kSps / engine::kBlockFrames)); };
    const auto key = [&f](int vel) {
        f.r.in(f.r.frame() + 1, {static_cast<std::uint8_t>(vel > 0 ? 0x90 : 0x80), 64, static_cast<std::uint8_t>(vel)});
    };
    key(90);
    ticks(1.5);
    if (switchScene)
    {
        f.r.e->switcher().request(1, 0); // stopped: immediate
        f.r.blocks(1);
        REQUIRE(f.r.e->switcher().state().scene == 1);
    }
    const auto before = rec.of(NoteKind::On).size(); // the first instrument's notes when its scene was left
    ticks(2.0);
    const auto played = rec.of(NoteKind::On).size() + next.of(NoteKind::On).size();
    CHECK(played >= 3); // a note per tick while the key is down
    if (switchScene)
        CHECK(! next.of(NoteKind::On).empty()); // the held key plays the scene's instrument
    else
        CHECK(rec.of(NoteKind::On).front().e.semitones == 4); // key 64
    key(0);
    ticks(1.0); // the last note's gate ends
    const auto after = rec.of(NoteKind::On).size() + next.of(NoteKind::On).size();
    ticks(3.0);
    CHECK(rec.of(NoteKind::On).size() + next.of(NoteKind::On).size() == after); // let go: the ARP stops
    // … and nothing is left sounding: every note an instrument got has its own Off there (the note that sounded at
    // the switch ended with the scene on the instrument left: allNotesOff; its Off finds nothing on the new one).
    const auto allEnded = [](const Recorder& r) {
        const auto offs = r.of(NoteKind::Off);
        for (const auto& on : r.of(NoteKind::On))
            if (std::none_of(offs.begin(), offs.end(), [&](const auto& off) { return off.e.noteId == on.e.noteId; }))
                return false;
        return true;
    };
    CHECK(allEnded(next));
    if (switchScene) // the instrument left ended with its scene (allNotesOff) and plays nothing more
    {
        CHECK(rec.allOffs > 0);
        CHECK(rec.of(NoteKind::On).size() == before);
    }
    else
        CHECK(allEnded(rec));
    f.r.e->setInstrument(0, 0, nullptr);
    f.r.e->setInstrument(1, 0, nullptr);
}

// ---- a PLUGIN track's notes: NOTE … NOTE4, VELOCITY and LENGTH per step, as a MIDI track's ----
namespace
{
// Every On of `r` has an Off of its own noteId at the same pitch, `frames` later (0 = any time after it).
bool endedOnKey(const Recorder& r, std::int64_t frames = 0)
{
    const auto offs = r.of(NoteKind::Off);
    for (const auto& on : r.of(NoteKind::On))
    {
        const auto same = [&](const auto& o) { return o.e.noteId == on.e.noteId; };
        const auto off = std::find_if(offs.begin(), offs.end(), same);
        if (off == offs.end() || off->e.semitones != on.e.semitones || off->frame < on.frame ||
            (frames > 0 && std::llabs(off->frame - on.frame - frames) > 2))
            return false;
    }
    return true;
}
std::vector<int> pitches(const std::vector<Recorder::Got>& v)
{
    std::vector<int> p;
    for (const auto& g : v)
        p.push_back(60 + g.e.semitones);
    return p;
}
} // namespace

TEST_CASE("PLUGIN velocity controls playback before MIDI FX while REC keeps pad and key strengths", "[midi][velocity]")
{
    const bool sensitive = GENERATE(true, false);
    const bool chain = GENERATE(false, true);
    CAPTURE(sensitive, chain);
    Fx f;
    f.track().type = model::TrackType::Plugin;
    REQUIRE(f.track().ampEnv.velocitySensitive);
    if (! sensitive)
        f.track().ampEnv.velocitySensitive = false;
    if (chain)
        f.slot(0, fxp::Type::Velocity, {{fxp::velocity::Offset, -10}});
    f.step(0);
    f.pattern().cells[0][0].velocity = 72;
    f.pattern().setLock({0, 0, model::LockSlot::Note2, 7.0});
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.r.e->sequencer().setRecordArmed(true);
    f.play();
    f.r.blocks(4);
    engine::notes::LiveNote pad;
    pad.pad = 0;
    pad.velocity = 40;
    REQUIRE(f.r.e->router().pushLive(pad));
    f.r.blocks(2);
    pad.velocity = 0;
    REQUIRE(f.r.e->router().pushLive(pad));
    f.r.in(f.r.frame() + 1, {0x90, 65, 113});
    f.r.blocks(2);
    f.r.in(f.r.frame() + 1, {0x80, 65, 0});
    f.r.blocks(2);
    const auto ons = rec.of(NoteKind::On);
    const auto heard = [&](int v) { return (sensitive ? v : 127) - (chain ? 10 : 0); };
    REQUIRE(ons.size() == 4);
    CHECK(ons[0].e.velocity == heard(72));
    CHECK(ons[1].e.velocity == heard(72));
    CHECK(ons[2].e.velocity == heard(40));
    CHECK(ons[3].e.velocity == heard(113));
    const auto hits = f.r.events(engine::EngineEvent::Kind::RecordedHit);
    REQUIRE(hits.size() == 2);
    CHECK(hits[0].value == 40);
    CHECK(hits[1].value == 113);
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("A PLUGIN track's step plays its NOTE and chord at its own velocity, each note ended on its key after LENGTH",
          "[midi][plugin][keyboard]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().midi.notes[0] = 62; // NOTE: D4, for a step without a NOTE of its own
    f.track().midi.velocity = 55; // a MIDI track's VELOCITY: not a PLUGIN track's
    f.track().seq.transpose = 1;
    f.step(0);
    f.pattern().cells[0][0].velocity = 77;
    f.step(2);
    f.pattern().setLock({2, 0, model::LockSlot::MidiNote, 72.0}); // C5 with a major third and a fifth
    f.pattern().setLock({2, 0, model::LockSlot::Note2, 4.0});
    f.pattern().setLock({2, 0, model::LockSlot::Note3, 7.0});
    f.pattern().setLock({2, 0, model::LockSlot::MidiLength, 0.5});
    f.step(4);
    f.pattern().cells[0][4].velocity = 90;
    f.pattern().setLock({4, 0, model::LockSlot::MidiVelocity, 33.0}); // a MIDI track's lock: the step's own plays
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(6.5 * kSps / engine::kBlockFrames));
    const auto ons = rec.of(NoteKind::On);
    REQUIRE(ons.size() == 5);
    CHECK(pitches(ons) == std::vector<int> {63, 73, 77, 80, 63}); // each moved by TRANSPOSE
    CHECK(ons[0].e.velocity == 77); // the step's own
    CHECK(ons[1].e.velocity == 100);
    CHECK(ons[3].e.velocity == 100);
    CHECK(ons[4].e.velocity == 90);
    CHECK(ons[1].e.noteId < 0x40000000);                           // NOTE: the trigger's own id,
    CHECK(static_cast<std::uint32_t>(ons[2].e.noteId) >= 0x60000000u); // NOTE2–4: apart from the chain's ids too
    CHECK(ons[1].frame == ons[2].frame);
    CHECK(ons[1].frame == ons[3].frame);
    for (std::size_t i = 0; i < ons.size(); ++i)
        for (std::size_t j = 0; j < i; ++j)
            CHECK(ons[i].e.noteId != ons[j].e.noteId);
    CHECK(endedOnKey(rec));
    const auto offs = rec.of(NoteKind::Off);
    REQUIRE(offs.size() == 5);
    const auto endOf = [&](const Recorder::Got& on) {
        return std::find_if(offs.begin(), offs.end(), [&](const auto& o) { return o.e.noteId == on.e.noteId; })->frame;
    };
    CHECK(endOf(ons[0]) - ons[0].frame == Catch::Approx(kSps).margin(2));       // LENGTH 1 step
    CHECK(endOf(ons[1]) - ons[1].frame == Catch::Approx(0.5 * kSps).margin(2)); // its LENGTH lock, all three
    CHECK(endOf(ons[2]) == endOf(ons[1]));
    CHECK(endOf(ons[3]) == endOf(ons[1]));
    CHECK(f.r.e->sources().pluginNotesHeld() == 0);
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("A PLUGIN track's pads play the track's chord while held; a MIDI IN key plays its own pitch alone",
          "[midi][plugin][keyboard]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().midi.notes[1] = 7; // NOTE2: a fifth above NOTE
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    engine::notes::LiveNote pad;
    pad.pad = 0;
    pad.track = 0;
    pad.velocity = 80;
    REQUIRE(f.r.e->router().pushLive(pad));
    f.r.blocks(4);
    auto ons = rec.of(NoteKind::On);
    REQUIRE(ons.size() == 2);
    CHECK(pitches(ons) == std::vector<int> {60, 67});
    CHECK(ons[0].e.velocity == 80);
    CHECK(rec.of(NoteKind::Off).empty()); // held
    CHECK(f.r.e->sources().pluginNotesHeld() == 2);
    pad.velocity = 0;
    REQUIRE(f.r.e->router().pushLive(pad));
    f.r.blocks(2);
    CHECK(rec.of(NoteKind::Off).size() == 2);
    CHECK(endedOnKey(rec));
    CHECK(f.r.e->sources().pluginNotesHeld() == 0);

    rec.got.clear();
    f.r.in(f.r.frame() + 1, {0x90, 64, 70}); // a keyboard's E4
    f.r.blocks(2);
    ons = rec.of(NoteKind::On);
    REQUIRE(ons.size() == 1); // no chord
    CHECK(pitches(ons) == std::vector<int> {64});
    CHECK(ons[0].e.velocity == 70);
    f.r.in(f.r.frame() + 1, {0x80, 64, 0});
    f.r.blocks(2);
    CHECK(endedOnKey(rec));

    rec.got.clear();
    REQUIRE(f.r.e->router().pushLive([&] { pad.velocity = 80; return pad; }()));
    f.r.blocks(2);
    REQUIRE(f.r.e->sources().pluginNotesHeld() == 2);
    f.r.in(f.r.frame() + 1, {0xB0, 123, 0}); // ALL NOTES OFF: the instrument ends them, nothing is left remembered
    f.r.blocks(2);
    CHECK(rec.of(NoteKind::AllOff).size() == 1);
    CHECK(f.r.e->sources().pluginNotesHeld() == 0);
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("A PLUGIN track's chord goes through its MIDI FX chain: a step's by its LENGTH, a pad's while held",
          "[midifx][midi][plugin][keyboard]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().midi.notes[1] = 4; // NOTE2: a major third
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}}); // the chain plays everything an octave up
    Recorder rec(*f.r.e);
    SECTION("a step")
    {
        f.track().ampEnv.velocitySensitive = false;
        f.step(1);
        f.pattern().cells[0][1].velocity = 36;
        f.pattern().setLock({1, 0, model::LockSlot::MidiNote, 65.0});
        f.install();
        f.r.e->setInstrument(0, 0, &rec);
        f.play();
        f.r.blocks(static_cast<int>(3.5 * kSps / engine::kBlockFrames));
        const auto ons = rec.of(NoteKind::On);
        REQUIRE(ons.size() == 2);
        CHECK(pitches(ons) == std::vector<int> {77, 81});
        CHECK(ons[0].e.velocity == 127);
        CHECK(ons[1].e.velocity == 127);
        CHECK(f.pattern().cells[0][1].velocity == 36);
        CHECK(endedOnKey(rec, std::llround(kSps)));
    }
    SECTION("a pad")
    {
        f.install();
        f.r.e->setInstrument(0, 0, &rec);
        engine::notes::LiveNote pad;
        pad.pad = 0;
        pad.track = 0;
        pad.velocity = 100;
        REQUIRE(f.r.e->router().pushLive(pad));
        f.r.blocks(8);
        REQUIRE(rec.of(NoteKind::On).size() == 2);
        CHECK(pitches(rec.of(NoteKind::On)) == std::vector<int> {72, 76});
        CHECK(rec.of(NoteKind::Off).empty());
        pad.velocity = 0;
        REQUIRE(f.r.e->router().pushLive(pad));
        f.r.blocks(4);
        CHECK(rec.of(NoteKind::Off).size() == 2);
        CHECK(endedOnKey(rec));
    }
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("Notes nothing ends cannot use up a PLUGIN track's room: the oldest end, the other tracks play on",
          "[midi][plugin][keyboard]")
{
    using Bank = engine::sources::SourceBank;
    Fx f;
    f.track(0).type = model::TrackType::Plugin;
    f.track(1).type = model::TrackType::Plugin;
    Recorder rec(*f.r.e), other(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.r.e->setInstrument(0, 1, &other);
    engine::notes::LiveNote held; // track 2 holds a pad all along
    held.pad = 1;
    held.track = 1;
    held.velocity = 100;
    REQUIRE(f.r.e->router().pushLive(held));
    f.r.blocks(1);
    REQUIRE(other.of(NoteKind::On).size() == 1);
    // One-note hits that nothing ends (the touch strip's REPEAT), more than the track remembers.
    constexpr int kHits = Bank::kPluginNotesPerTrack + 8;
    for (int i = 0; i < kHits; ++i)
    {
        f.r.press(0, 0, 100, engine::notes::NoteSource::Repeat);
        f.r.blocks(1);
    }
    CHECK(rec.of(NoteKind::On).size() == static_cast<std::size_t>(kHits)); // every hit played
    CHECK(rec.of(NoteKind::Off).size() == 8);                              // the eight oldest ended
    CHECK(f.r.e->sources().pluginNotesHeld() == Bank::kPluginNotesPerTrack + 1);
    // A four-note chord now needs the room of four of them.
    f.track(0).midi.notes[1] = 3;
    f.track(0).midi.notes[2] = 7;
    f.track(0).midi.notes[3] = 10;
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
    f.r.press(0, 0, 100, engine::notes::NoteSource::Repeat);
    f.r.blocks(1);
    const auto ons = rec.of(NoteKind::On);
    const auto offs = rec.of(NoteKind::Off);
    REQUIRE(ons.size() == static_cast<std::size_t>(kHits) + 4);
    CHECK(pitches({ons.end() - 4, ons.end()}) == std::vector<int> {60, 63, 67, 70});
    REQUIRE(offs.size() == 12);
    for (std::size_t i = 0; i < ons.size(); ++i) // exactly the twelve oldest ended, each on its own id and key
    {
        const auto same = [&](const auto& o) { return o.e.noteId == ons[i].e.noteId; };
        const auto off = std::find_if(offs.begin(), offs.end(), same);
        CHECK((off != offs.end()) == (i < offs.size()));
        if (off != offs.end())
            CHECK(off->e.semitones == ons[i].e.semitones);
    }
    CHECK(f.r.e->sources().pluginNotesHeld() == Bank::kPluginNotesPerTrack + 1);
    CHECK(other.of(NoteKind::Off).empty()); // track 2's held pad was never touched …
    held.velocity = 0;
    REQUIRE(f.r.e->router().pushLive(held));
    f.r.blocks(1);
    CHECK(endedOnKey(other)); // … and its lift still ends it
    f.r.e->setInstrument(0, 0, nullptr);
    f.r.e->setInstrument(0, 1, nullptr);
}

TEST_CASE("A PLUGIN track's held chord ends when its MIDI FX chain comes or goes under it",
          "[midifx][midi][plugin][keyboard]")
{
    const bool chainFirst = GENERATE(false, true);
    CAPTURE(chainFirst);
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().midi.notes[1] = 4;
    f.track().midi.notes[2] = 7;
    if (chainFirst)
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    // A key on CH1 from a keyboard would do; a pad holds a chord (a key plays alone).
    engine::notes::LiveNote pad;
    pad.pad = 0;
    pad.track = 0;
    pad.velocity = 100;
    REQUIRE(f.r.e->router().pushLive(pad));
    f.r.blocks(4);
    REQUIRE(rec.of(NoteKind::On).size() == 3);
    CHECK(rec.of(NoteKind::Off).empty());
    CHECK(f.r.e->sources().pluginNotesHeld() == (chainFirst ? 0 : 3)); // the chain's notes are the engine's to end
    if (chainFirst) // the chain goes while the pad is down
        f.track().midiFx[0] = {};
    else // … or comes
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
    f.r.blocks(4);
    CHECK(rec.of(NoteKind::Off).size() == 3); // all three, the pad's lift could no longer reach them …
    CHECK(endedOnKey(rec));                   // … each on its own key
    CHECK(f.r.e->sources().pluginNotesHeld() == 0);
    pad.velocity = 0;
    REQUIRE(f.r.e->router().pushLive(pad));
    f.r.blocks(4);
    CHECK(rec.of(NoteKind::On).size() == 3);  // the lift starts nothing
    CHECK(rec.of(NoteKind::Off).size() == 3); // … and ends nothing twice
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("A PLUGIN track's chain going does not cut a step's note short; STOP keeps a held chord's Offs to come",
          "[midifx][midi][plugin][keyboard]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().midi.notes[1] = 7;
    f.track().midi.length = 2.0;
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    Recorder rec(*f.r.e);
    SECTION("a step's timed notes")
    {
        f.step(0);
        f.install();
        f.r.e->setInstrument(0, 0, &rec);
        f.play();
        f.r.blocks(static_cast<int>(0.5 * kSps / engine::kBlockFrames));
        REQUIRE(rec.of(NoteKind::On).size() == 2);
        f.track().midiFx[0] = {}; // the chain goes half a step into a two-step note
        f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
        f.r.blocks(4);
        CHECK(rec.of(NoteKind::Off).empty()); // not cut
        f.r.blocks(static_cast<int>(2.0 * kSps / engine::kBlockFrames));
        CHECK(endedOnKey(rec, std::llround(2.0 * kSps))); // each ends when its LENGTH is over
    }
    SECTION("a pad held through STOP")
    {
        f.slot(0, fxp::Type::Arp, {{fxp::arp::Gate, 50}});
        f.install();
        f.r.e->setInstrument(0, 0, &rec);
        f.play();
        engine::notes::LiveNote pad;
        pad.pad = 0;
        pad.track = 0;
        pad.velocity = 100;
        REQUIRE(f.r.e->router().pushLive(pad));
        f.r.blocks(static_cast<int>(2.5 * kSps / engine::kBlockFrames));
        f.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
        f.r.blocks(4);
        pad.velocity = 0;
        REQUIRE(f.r.e->router().pushLive(pad)); // the lift ends both of the chord's notes in the chain
        f.r.blocks(static_cast<int>(1.0 * kSps / engine::kBlockFrames));
        const auto after = rec.of(NoteKind::On).size();
        f.r.blocks(static_cast<int>(4.0 * kSps / engine::kBlockFrames));
        CHECK(rec.of(NoteKind::On).size() == after); // nothing goes on arpeggiating
    }
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("A MIDI IN key on a PLUGIN track plays from the track's NOTE, and its poly pressure goes where it sounds",
          "[midi][plugin][keyboard]")
{
    Fx f;
    f.track(0).type = model::TrackType::Plugin;
    f.track(0).midi.notes[0] = 48; // an octave down: key 60 sounds C3
    f.track(3).type = model::TrackType::Plugin;
    f.track(3).midi.notes[0] = 67; // a fifth up
    Recorder low(*f.r.e), high(*f.r.e);
    f.install();
    f.r.midi().setInChannel(3, 1); // both listen on CH1
    f.r.e->setInstrument(0, 0, &low);
    f.r.e->setInstrument(0, 3, &high);
    f.r.in(f.r.frame() + 1, {0x90, 64, 70});
    f.r.blocks(2);
    REQUIRE(low.of(NoteKind::On).size() == 1);
    REQUIRE(high.of(NoteKind::On).size() == 1);
    CHECK(pitches(low.of(NoteKind::On)) == std::vector<int> {52});
    CHECK(pitches(high.of(NoteKind::On)) == std::vector<int> {71});
    f.r.in(f.r.frame() + 1, {0xA0, 64, 99});
    f.r.in(f.r.frame() + 2, {0xA0, 5, 98});   // would sound below 0 on the first: only the second has it (12)
    f.r.in(f.r.frame() + 3, {0xA0, 125, 97}); // … above 127 on the second: only the first has it (113)
    f.r.blocks(2);
    const auto keys = [](const Recorder& r) {
        std::vector<int> v;
        for (const auto& g : r.of(NoteKind::PolyPressure))
            v.push_back(g.e.key);
        return v;
    };
    CHECK(keys(low) == std::vector<int> {52, 113});
    CHECK(keys(high) == std::vector<int> {71, 12});
    CHECK(low.of(NoteKind::PolyPressure)[0].e.velocity == 99);
    f.r.in(f.r.frame() + 1, {0x80, 64, 0});
    f.r.blocks(2);
    CHECK(endedOnKey(low));
    CHECK(endedOnKey(high));
    f.r.e->setInstrument(0, 0, nullptr);
    f.r.e->setInstrument(0, 3, nullptr);
}

TEST_CASE("A PLUGIN note ended for want of room, or by a chain coming, ends on the channel it was played on",
          "[midi][plugin][keyboard]")
{
    Fx f;
    f.track(1).type = model::TrackType::Plugin; // track 2: CH2
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 1, &rec);
    f.r.in(f.r.frame() + 1, {0x91, 64, 70}); // a keyboard's key, held
    f.r.blocks(2);
    REQUIRE(rec.of(NoteKind::On).size() == 1);
    CHECK(rec.of(NoteKind::On)[0].e.channel == 1);
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}}, 1); // a chain comes under it
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 0, f.r.e->fx()));
    f.r.blocks(2);
    const auto offs = rec.of(NoteKind::Off);
    REQUIRE(offs.size() == 1);
    CHECK(offs[0].e.channel == 1);
    CHECK(offs[0].e.semitones == 4);
    f.r.in(f.r.frame() + 1, {0x81, 64, 0}); // the key's own lift: nothing is left for it to end
    f.r.blocks(2);
    CHECK(rec.of(NoteKind::Off).size() == 1);
    f.r.e->setInstrument(0, 1, nullptr);
}

// The sustain pedal a keyboard holds on a PLUGIN track, with an instrument on the track in both scenes.
TEST_CASE("The sustain pedal follows the instruments through scene switches", "[midi][plugin][keyboard]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.p->scenes[1].tracks[0] = f.p->scenes[0].tracks[0];
    Recorder a(*f.r.e), b(*f.r.e); // scene 1's and scene 2's
    f.install();
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 1, f.r.e->fx()));
    f.r.e->setInstrument(0, 0, &a);
    f.r.e->setInstrument(1, 0, &b);
    const auto pedal = [&f](int value) { f.r.in(f.r.frame() + 1, {0xB0, 64, static_cast<std::uint8_t>(value)}); };
    const auto to = [&f](int scene) {
        f.r.e->switcher().request(scene, 0); // stopped: immediate
        f.r.blocks(1);
        REQUIRE(f.r.e->switcher().state().scene == scene);
    };
    const auto pedals = [](const Recorder& r) {
        std::vector<int> v;
        for (const auto& g : r.of(NoteKind::Cc))
            if (g.e.key == 64)
                v.push_back(static_cast<int>(g.e.value));
        return v;
    };
    SECTION("down in scene 1, lifted in scene 2, back to scene 1: each instrument hears one lift")
    {
        pedal(127);
        f.r.blocks(1);
        to(1);
        pedal(0);
        f.r.blocks(1);
        to(0);
        f.r.blocks(2);
        CHECK(pedals(a) == std::vector<int> {127, 0});
        CHECK(pedals(b) == std::vector<int> {0});
    }
    SECTION("held down through scene 2 and back: lifted where it was pressed, and nothing sent to scene 2's")
    {
        pedal(127);
        f.r.blocks(1);
        to(1);
        to(0);
        f.r.blocks(2);
        CHECK(pedals(a) == std::vector<int> {127, 0});
        CHECK(pedals(b).empty());
    }
    SECTION("pressed in the block of the switch: scene 2's instrument has it, and a forced lift still finds it")
    {
        pedal(127);
        to(1);
        CHECK(pedals(b) == std::vector<int> {127});
        f.r.midi().setInChannel(0, 9); // the track's channel is remapped: the pedal's own lift will not come
        f.r.blocks(1);
        CHECK(pedals(b) == std::vector<int> {127, 0});
    }
    SECTION("a lift a full block refused is given to the instrument left, and not again to the next")
    {
        pedal(127);
        f.r.blocks(1);
        engine::notes::NoteEvent filler {};
        filler.track = 5;
        filler.kind = NoteKind::LockOnly;
        for (int i = 0; i < engine::notes::NoteRouter::kMaxEvents; ++i)
            REQUIRE(f.r.e->router().push(filler));
        pedal(0);
        f.r.blocks(1); // refused: owed
        for (int i = 0; i < engine::notes::NoteRouter::kMaxEvents; ++i)
            REQUIRE(f.r.e->router().push(filler)); // … and the retry is refused too, in the block of the switch
        to(1);
        f.r.blocks(2);
        CHECK(pedals(a) == std::vector<int> {127, 0});
        CHECK(pedals(b).empty());
    }
    f.r.e->setInstrument(0, 0, nullptr);
    f.r.e->setInstrument(1, 0, nullptr);
}
