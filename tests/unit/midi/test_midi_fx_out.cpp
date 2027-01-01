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
#include "params/MidiFxTarget.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <random>
#include <string>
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
    bool takesTranspose() const noexcept override { return takes; }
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
    bool takes = false; // it adds the track's TRANSPOSE itself

private:
    const engine::Engine& e_;
};

struct Edge // a note's start or end as the instrument gets it: by frame, on one frame in the order sent
{
    std::int64_t frame;
    bool on;
};
std::vector<Edge> edgesOf(const Recorder& rec, int lowest = 0)
{
    std::vector<Edge> v;
    for (const auto& g : rec.got)
        if ((g.e.kind == NoteKind::On || g.e.kind == NoteKind::Off) && 60 + g.e.semitones >= lowest)
            v.push_back({g.frame, g.e.kind == NoteKind::On});
    std::stable_sort(v.begin(), v.end(), [](const Edge& a, const Edge& b) { return a.frame < b.frame; });
    return v;
}
std::vector<Edge> edgesOf(const Rig& r, int lowest = 0) // on one of the ports the track plays to
{
    std::vector<Edge> v;
    int port = -1;
    for (const auto& m : r.out)
        if (const int kind = m.bytes[0] & 0xF0; (kind == 0x90 || kind == 0x80) && (port < 0 || m.port == port) &&
                                              m.bytes[1] >= lowest)
        {
            port = m.port;
            v.push_back({m.frame, kind == 0x90 && m.bytes[2] > 0});
        }
    return v;
}
// A line of notes that each end where the next starts: no note starts while another sounds, which a monophonic
// instrument would slide to. Returns how many start on the very frame the last one ends.
int joined(const std::vector<Edge>& edges)
{
    int sounding = 0, shared = 0;
    std::int64_t ended = -1;
    for (const auto& e : edges)
    {
        CAPTURE(e.frame, e.on);
        if (e.on)
        {
            CHECK(sounding == 0);
            shared += e.frame == ended;
        }
        else
            ended = e.frame;
        sounding += e.on ? 1 : -1;
    }
    CHECK(sounding == 0);
    return shared;
}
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

TEST_CASE("note router: MIDI FX track masks follow edits and swaps across scenes", "[midifx][midi]")
{
    engine::notes::NoteRouter router;
    router.prepare();
    const auto type = [&](int scene, int track, model::TrackType value) {
        router.setTrackParam(scene, track, engine::notes::TrackField::Type, static_cast<float>(value));
    };
    const auto check = [&](int scene) {
        const auto mask = router.midiFxTracks(scene);
        for (int t = 0; t < base::kTracks; ++t)
        {
            CAPTURE(scene, t);
            const auto current = router.settings(scene, t).type;
            CHECK(((mask.notes >> t) & 1u) == engine::notes::isNoteTrack(current));
            CHECK(((mask.plugins >> t) & 1u) == (current == model::TrackType::Plugin));
        }
    };
    check(0);
    type(0, 1, model::TrackType::Deck);
    type(1, 0, model::TrackType::Plugin);
    type(1, 1, model::TrackType::Midi);
    type(1, base::kTracks - 1, model::TrackType::As1);
    check(0);
    check(1);
    router.exchangeTracks(1, 0, 2, false);
    check(1);
    router.setScene(1);
    router.exchangeTracks(1, 2, 1, true);
    check(1);
    type(1, 1, model::TrackType::Thru);
    type(1, 2, model::TrackType::Deck);
    check(1);
    check(0);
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

TEST_CASE("notes that meet: a one-step line never overlaps on PLUGIN, MIDI and AS-1 tracks, with a chain or without",
          "[midifx][midi][plugin][gate]")
{
    using fxp::Type;
    const auto type = GENERATE(model::TrackType::Plugin, model::TrackType::Midi, model::TrackType::As1);
    const auto chain = GENERATE(Type::None, Type::Pitch, Type::Gate);
    CAPTURE(static_cast<int>(type), static_cast<int>(chain));
    Fx f;
    f.track().type = type;
    if (chain == Type::Pitch)
        f.slot(0, Type::Pitch, {{fxp::pitch::Transpose, 12}});
    if (chain == Type::Gate) // FIXED 1/16: a length of its own, not the step's
        f.slot(0, Type::Gate, {{fxp::gate::Mode, 1}, {fxp::gate::Fixed, 3}});
    for (int s = 0; s < 8; ++s)
    {
        f.step(s);
        f.pattern().setLock({static_cast<std::uint8_t>(s), 0, model::LockSlot::MidiNote, 48.0 + s}); // no key twice
    }
    Recorder rec(*f.r.e);
    f.install();
    if (type == model::TrackType::Plugin)
        f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(9.5 * kSps / engine::kBlockFrames));
    const auto edges = type == model::TrackType::Plugin ? edgesOf(rec) : edgesOf(f.r);
    CHECK(edges.size() == 16);
    CHECK(joined(edges) >= 3); // 5512.5 frames a step: every other pair meets on one frame, its Off first
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("notes that meet: a chord note one step long never overlaps the next step's",
          "[midifx][midi][plugin][gate][chord-notes]")
{
    const auto type = GENERATE(model::TrackType::Plugin, model::TrackType::Midi);
    const bool chain = GENERATE(false, true);
    CAPTURE(static_cast<int>(type), chain);
    Fx f;
    f.track().type = type;
    if (chain)
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    for (std::uint8_t s = 0; s < 8; ++s)
    {
        f.step(s);
        f.pattern().setLock({s, 0, model::LockSlot::MidiNote, 30.0 + s}); // a bass held for four steps …
        f.pattern().setLock({s, 0, model::LockSlot::MidiLength, 4.0});
        f.pattern().setLock({s, 0, model::LockSlot::Note2, 30.0}); // … under a line of one-step notes
        f.pattern().setLock({s, 0, model::LockSlot::NoteLen2, 1.0});
    }
    Recorder rec(*f.r.e);
    f.install();
    if (type == model::TrackType::Plugin)
        f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(12.5 * kSps / engine::kBlockFrames));
    const auto edges = type == model::TrackType::Plugin ? edgesOf(rec, 60) : edgesOf(f.r, 60);
    CHECK(edges.size() == 16);
    CHECK(joined(edges) >= 3);
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("MIDI FX out: the chain hears the key that sounds, also when the plug-in adds TRANSPOSE itself",
          "[midifx][plugin][transpose]")
{
    const bool takes = GENERATE(false, true);
    const bool live = GENERATE(false, true);
    CAPTURE(takes, live);
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().triggerMode = model::TriggerMode::Gate;
    f.track().midi.notes[0] = 64;
    f.track().seq.transpose = 5;
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 1}, {fxp::pitch::Scale, 1}});
    if (! live)
        f.step(0);
    Recorder rec(*f.r.e);
    rec.takes = takes;
    f.install();
    f.r.e->midiFx().setKey(0, false); // C major
    f.r.e->setInstrument(0, 0, &rec);
    if (live)
    {
        engine::notes::LiveNote n;
        n.velocity = 100;
        REQUIRE(f.r.e->router().pushLive(n));
        f.r.blocks(4);
        n.velocity = 0;
        REQUIRE(f.r.e->router().pushLive(n));
        f.r.blocks(4);
    }
    else
    {
        f.play();
        f.r.blocks(static_cast<int>(2.5 * kSps / engine::kBlockFrames));
    }
    const auto on = rec.of(NoteKind::On), off = rec.of(NoteKind::Off);
    REQUIRE(on.size() == 1);
    REQUIRE(off.size() == 1);
    CHECK(off[0].e.noteId == on[0].e.noteId);
    CHECK(off[0].e.semitones == on[0].e.semitones);
    // E and 5 semitones is A, a degree up is B. A host adds nothing to the pad of any other plug-in: E goes up to F.
    const int sounds = 60 + on[0].e.semitones + (takes ? 5 : 0);
    CHECK(sounds == (live && ! takes ? 65 : 71));
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("notes that meet: ARP at GATE 100 % ends each note before the next starts", "[midifx][midi][plugin][gate]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().triggerMode = model::TriggerMode::Gate;
    f.track().midi.notes[1] = 7;
    f.slot(0, fxp::Type::Arp, {{fxp::arp::Gate, 100}});
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    engine::notes::LiveNote n;
    n.pad = 0;
    n.track = 0;
    n.velocity = 100;
    REQUIRE(f.r.e->router().pushLive(n));
    f.r.blocks(static_cast<int>(7.5 * kSps / engine::kBlockFrames));
    n.velocity = 0;
    REQUIRE(f.r.e->router().pushLive(n));
    f.r.blocks(static_cast<int>(2.0 * kSps / engine::kBlockFrames));
    CHECK(rec.of(NoteKind::On).size() == 8);
    CHECK(joined(edgesOf(rec)) >= 3);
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
bool ofStep(const engine::notes::NoteEvent& e)
{
    return e.source == engine::notes::NoteSource::Sequencer || e.source == engine::notes::NoteSource::Retrigger;
}
// Every On of `r` has an Off of its own noteId at the same pitch, `frames` later (0 = any time after it), a step's
// like a step's and one played by hand like that.
bool endedOnKey(const Recorder& r, std::int64_t frames = 0)
{
    const auto offs = r.of(NoteKind::Off);
    for (const auto& on : r.of(NoteKind::On))
    {
        const auto same = [&](const auto& o) { return o.e.noteId == on.e.noteId; };
        const auto off = std::find_if(offs.begin(), offs.end(), same);
        if (off == offs.end() || off->e.semitones != on.e.semitones || off->frame < on.frame ||
            ofStep(off->e) != ofStep(on.e) ||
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

namespace
{
auto& armStrip(Fx& f, bool keys = false)
{
    engine::mod::RibbonBank bank;
    bank.arp = model::touch::preset(0);
    bank.arp[model::touch::Source] = keys ? 1 : 0;
    auto& ribbon = f.r.e->ribbon();
    ribbon.setBank(0, bank);
    ribbon.setMode(model::ribbon::Mode::User1);
    return ribbon;
}
} // namespace

TEST_CASE("Touch Arp: a fresh touch plays the chord on a free grid, HOLD and lift own its offs", "[midifx][ribbon]")
{
    Fx f;
    f.track().midi.notes = {60, 3, 7, 10};
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    f.install();
    auto& ribbon = armStrip(f);
    f.r.blocks(1);
    REQUIRE(f.ons().empty());
    ribbon.onStrip(0, true);
    f.r.blocks(90);
    auto on = f.ons();
    REQUIRE(on.size() == 2);
    CHECK(on.front().bytes[1] == 60);
    CHECK(on.back().bytes[1] == 63);
    CHECK(std::abs(static_cast<double>(on.back().frame - on.front().frame) - kSps) <= 1);
    const auto off = f.r.sent(0x80);
    REQUIRE(off.size() == 1);
    CHECK(std::abs(static_cast<double>(off.front().frame - on.front().frame) - kSps * .1) <= 1);
    ribbon.setHold(true);
    ribbon.onStrip(127, true);
    ribbon.onStrip(0, false);
    f.r.blocks(86);
    REQUIRE(f.ons().size() == 3);
    CHECK(f.ons().back().bytes[1] == 67);
    ribbon.setHold(false);
    f.r.blocks(100);
    CHECK(f.ons().size() == 3);
    CHECK(f.r.sent(0x80).size() == 3);
    ribbon.onStrip(127, true);
    f.r.blocks(1);
    REQUIRE(f.ons().size() == 4);
    CHECK(f.ons().back().bytes[1] == 60);
    ribbon.setMode(model::ribbon::Mode::Pitch);
    f.r.blocks(1);
    CHECK(f.r.sent(0x80).size() == 4);
}
TEST_CASE("Touch Arp: a three-note phrase crosses the 16-column boundary in phase", "[midifx][ribbon]")
{
    Fx f;
    f.track().midi.notes = {60, 3, 7, 0};
    f.install();
    auto& ribbon = armStrip(f);
    ribbon.onStrip(64, true);
    f.r.blocks(static_cast<int>(16.5 * kSps / engine::kBlockFrames));
    const auto on = f.ons();
    REQUIRE(on.size() == 17);
    CHECK(on.back().bytes[1] == 63);
    CHECK(f.r.e->touchArp().playhead() == 16);
    ribbon.onStrip(0, false);
    f.r.blocks(1);
    CHECK(f.r.e->touchArp().playhead() == -1);
}
TEST_CASE("Touch Arp: each page of marks follows MIDI output through random, pitch and gate edits", "[midifx][ribbon]")
{
    Fx f;
    f.track().midi.notes = {60, 3, 7, 10};
    f.install();
    auto& ribbon = armStrip(f);
    engine::mod::RibbonBank bank;
    namespace a = model::touch;
    bank.arp = a::preset(0);
    bank.arp[a::Order] = fxp::arp::Random;
    bank.arp[a::Octaves] = 2;
    engine::AudioIO period{};
    period.frames = engine::kBlockFrames;
    for (int i = 0; i < 20; ++i)
    {
        bank.arp[a::Pitch] = i % 7 - 3;
        ribbon.setBank(0, bank);
        ribbon.onStrip((i * 37) % 128, true);
        while (f.r.frame() < (static_cast<double>(i) + .98) * kSps)
        {
            f.r.e->process(period);
            f.r.drain();
        }
        const auto feed = f.r.e->uiFeed();
        const auto on = f.ons();
        const auto off = f.r.sent(0x80);
        REQUIRE(on.size() == static_cast<std::size_t>(i + 1));
        REQUIRE(off.size() == on.size());
        CHECK(feed.stripStep == i);
        CHECK(feed.stripTrack == 0);
        CHECK(feed.stripBank == 0);
        for (std::size_t j = 0; j < feed.stripMarks.size(); ++j)
        {
            const auto& mark = feed.stripMarks[j];
            const auto n = on.size() - 1 - (on.size() - 1) % feed.stripMarks.size() + j;
            if (n >= on.size())
            {
                CHECK(mark.key == -1);
                continue;
            }
            CHECK(mark.key == on[n].bytes[1]);
            CHECK(off[n].bytes[1] == mark.key);
            CHECK(std::abs(static_cast<double>(mark.gate) * kSps - static_cast<double>(off[n].frame - on[n].frame)) <
                  .01);
        }
    }
    ribbon.onStrip(0, false);
    f.r.e->process(period);
    const auto stopped = f.r.e->uiFeed();
    CHECK(stopped.stripStep == -1);
    for (const auto& mark : stopped.stripMarks)
        CHECK(mark.key == -1);
}

TEST_CASE("Touch Arp: rate change shortens the displayed gate on a retrigger", "[midifx][ribbon]")
{
    Fx f;
    f.track().midi.notes = {60, 3, 7, 0};
    f.install();
    auto& ribbon = armStrip(f);
    engine::mod::RibbonBank bank;
    bank.arp = model::touch::preset(1);
    bank.arp[model::touch::Gate] = 95;
    ribbon.setBank(0, bank);
    f.play();
    ribbon.onStrip(0, true);
    f.r.blocks(12);
    ribbon.onStrip(127, true);
    f.r.blocks(35);
    const auto on = f.ons(), off = f.r.sent(0x80);
    REQUIRE(on.size() == 2);
    REQUIRE(off.size() == 1);
    CHECK(off.front().frame == on[1].frame);
    const auto& mark = f.r.e->touchArp().marks()[0];
    CHECK(mark.key == on.front().bytes[1]);
    CHECK(std::abs(static_cast<double>(mark.gate) * 4 * kSps -
                   static_cast<double>(off.front().frame - on.front().frame)) < .01);
}

TEST_CASE("Touch Arp: held MIDI keys feed only the arp and last release ends it", "[midifx][ribbon]")
{
    Fx f;
    f.install();
    auto& ribbon = armStrip(f, true);
    engine::mod::RibbonBank bank;
    bank.arp = ribbon.arp();
    bank.arp[model::touch::Scale] = model::touch::Chromatic; // play the captured E natural unchanged
    ribbon.setBank(0, bank);
    f.r.blocks(1);
    f.r.in(f.r.frame() + 1, {0x90, 67, 110});
    f.r.in(f.r.frame() + 2, {0x90, 64, 110});
    f.r.blocks(2);
    CHECK(f.ons().empty());
    ribbon.onStrip(120, true);
    f.r.blocks(90);
    auto on = f.ons();
    REQUIRE(on.size() == 2);
    CHECK(on.front().bytes[1] == 64);
    CHECK(on.back().bytes[1] == 67);
    f.r.in(f.r.frame() + 1, {0x80, 64, 0});
    f.r.in(f.r.frame() + 2, {0x80, 67, 0});
    f.r.blocks(100);
    CHECK(f.ons().size() == 2);
    CHECK(f.r.sent(0x80).size() == 2);
}
TEST_CASE("Touch Arp: a regular retrigger owns the key after lift", "[midifx][ribbon]")
{
    Fx f;
    f.install();
    auto& ribbon = armStrip(f);
    ribbon.onStrip(127, true);
    f.r.blocks(2);
    f.r.press(0);
    f.r.blocks(1);
    REQUIRE(f.ons().size() == 2);
    ribbon.onStrip(0, false);
    f.r.blocks(1);
    CHECK(f.r.sent(0x80).size() == 1);
    f.r.blocks(100);
    CHECK(f.r.sent(0x80).size() == 2);
}
TEST_CASE("Touch Arp: a plug-in gets one matched release when stopped", "[midifx][ribbon][plugin]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    auto& ribbon = armStrip(f);
    ribbon.onStrip(127, true);
    f.r.blocks(1);
    ribbon.onStrip(0, false);
    f.r.blocks(120);
    CHECK(rec.of(NoteKind::On).size() == 1);
    CHECK(rec.of(NoteKind::Off).size() == 1);
    CHECK(f.ons().empty());
    f.r.e->setInstrument(0, 0, nullptr);
}
TEST_CASE("Touch Arp: TRANSPOSE moves its notes on a plug-in that adds it itself, as it moves the pads",
          "[midifx][ribbon][plugin][transpose]")
{
    const bool takes = GENERATE(false, true);
    CAPTURE(takes);
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().midi.notes = {60, 4, 7, 0};
    f.track().seq.transpose = 5;
    Recorder rec(*f.r.e);
    rec.takes = takes;
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    engine::notes::LiveNote pad;
    pad.velocity = 100;
    REQUIRE(f.r.e->router().pushLive(pad));
    f.r.blocks(1);
    pad.velocity = 0;
    REQUIRE(f.r.e->router().pushLive(pad));
    f.r.blocks(4);
    const auto pads = rec.of(NoteKind::On);
    REQUIRE(pads.size() == 1);
    auto& ribbon = armStrip(f);
    ribbon.onStrip(127, true);
    f.r.blocks(1);
    ribbon.onStrip(0, false);
    f.r.blocks(120);
    const auto on = rec.of(NoteKind::On), off = rec.of(NoteKind::Off);
    REQUIRE(on.size() == 2);
    // Both leave without TRANSPOSE: the plug-in adds it to both, or a live note has none.
    CHECK((on[1].e.semitones - pads[0].e.semitones) % 12 == 0);
    CHECK(off.back().e.semitones == on[1].e.semitones);
    f.r.e->setInstrument(0, 0, nullptr);
}
TEST_CASE("Touch Arp: a plug-in note's Off lands exactly at its gate at the fastest settings", "[midifx][ribbon][plugin]")
{
    Fx f;
    f.track().type = model::TrackType::Plugin;
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    engine::mod::RibbonBank bank;
    namespace a = model::touch;
    bank.arp = a::preset(1); // the strip plays RATE: the top is 1/32
    bank.arp[a::Gate] = 10;
    auto& ribbon = f.r.e->ribbon();
    ribbon.setBank(0, bank);
    ribbon.setMode(model::ribbon::Mode::User1);
    f.r.play(300.0);
    f.r.blocks(1);
    ribbon.onStrip(127, true);
    f.r.blocks(200);
    const auto on = rec.of(NoteKind::On), off = rec.of(NoteKind::Off);
    REQUIRE(on.size() >= 4);
    REQUIRE(off.size() >= 4);
    const double sps = 44100.0 * 60.0 / (300.0 * 4.0);
    const auto len = static_cast<std::int64_t>(sps * .5 * 10 * .01);
    for (std::size_t i = 0; i < 4; ++i)
        CHECK(off[i].frame - on[i].frame == len);
    ribbon.onStrip(0, false);
    f.r.blocks(2);
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("Touch Arp: an armed bank keeps its ASSIGN mappings on a track the arp does not play", "[midifx][ribbon]")
{
    Fx f;
    f.track().type = model::TrackType::Sample;
    f.install();
    engine::mod::RibbonBank bank;
    bank.arp = model::touch::preset(0);
    bank.items[0].target = params::ParamId::PlaybackPitch;
    auto& ribbon = f.r.e->ribbon();
    ribbon.setBank(0, bank);
    ribbon.setMode(model::ribbon::Mode::User1);
    REQUIRE(ribbon.arpArmed());
    f.play();
    ribbon.onStrip(127, true);
    f.r.blocks(4);
    CHECK_FALSE(f.r.e->touchArp().enabled());
    CHECK(ribbon.effectivePosition() == 127);
    CHECK((ribbon.targetTracks() & 1u) != 0);
    CHECK(ribbon.mapped(0) == Catch::Approx(1.0));
    f.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
    f.r.blocks(2);
    CHECK(ribbon.effectivePosition() == 127);
    ribbon.onStrip(0, true);
    f.r.blocks(1);
    CHECK(ribbon.mapped(0) == Catch::Approx(0.0));
    CHECK(f.ons().empty());
}
TEST_CASE("Touch strip: MIDI FX only modulates the named slot and type and restores on lift", "[midifx][ribbon]")
{
    Fx f;
    f.slot(0, fxp::Type::Velocity);
    f.install();
    engine::mod::RibbonBank bank;
    bank.items[0].fx = {0, fxp::Type::Velocity, fxp::velocity::Rate};
    bank.items[0].top01 = .25f;
    bank.items[1].fx = {0, fxp::Type::Pitch, fxp::pitch::Transpose};
    auto& ribbon = f.r.e->ribbon();
    ribbon.setBank(1, bank);
    ribbon.setMode(model::ribbon::Mode::User2);
    ribbon.setApplyTo(model::ribbon::ApplyTo::SelectedTrack);
    ribbon.onStrip(127, true);
    f.r.press(0);
    f.r.blocks(2);
    ribbon.onStrip(0, false);
    f.r.press(0);
    f.r.blocks(2);
    const auto on = f.ons();
    REQUIRE(on.size() == 2);
    CHECK(on.front().bytes[2] == 50);
    CHECK(on.back().bytes[2] == 100);
    CHECK(on.front().bytes[1] == 60);
}
TEST_CASE("Touch strip: changing the key preserves a simultaneous CC ramp", "[midi][ribbon]")
{
    engine::mod::Ribbon ribbon;
    ribbon.prepare(44100);
    ribbon.setMode(model::ribbon::Mode::User1);
    engine::mod::RibbonBank bank;
    bank.arp = model::touch::preset(0);
    bank.items[0].target = params::ParamId::Cc1P3Value;
    bank.items[0].smoothMs = 120;
    ribbon.setBank(0, bank);
    ribbon.onStrip(0, true);
    ribbon.advanceUser();
    ribbon.onStrip(127, true);
    ribbon.advanceUser();
    const float first = ribbon.mapped(0);
    REQUIRE(first > 0.f);
    REQUIRE(first < 0.1f);
    bank.arpRoot = 3;
    ribbon.setBank(0, bank);
    ribbon.advanceUser();
    const float second = ribbon.mapped(0);
    CHECK(second > first);
    CHECK(second < first * 2.f);
    bank.arp[model::touch::Scale] = model::touch::Major;
    ribbon.setBank(0, bank);
    ribbon.advanceUser();
    CHECK(ribbon.mapped(0) > second);
    CHECK(ribbon.mapped(0) < second + first);
}

TEST_CASE("Touch Arp: SCALE pads play independently or supply the phrase on a non-C track", "[midifx][ribbon]")
{
    namespace a = model::touch;
    const bool keys = GENERATE(false, true);
    CAPTURE(keys);
    Fx f;
    f.track().midi.notes = {48, 0, 0, 0};
    f.track().midiScale.rootNote = 65; // F, independent of NOTE 1
    f.track().midiScale.type = 6;      // natural minor
    f.install();
    auto& router = f.r.e->router();
    router.setPadMode(engine::notes::PadMode::Scale);
    auto& ribbon = armStrip(f, keys);
    engine::mod::RibbonBank bank;
    bank.arp = ribbon.arp();
    bank.arpRoot = 3; // D
    ribbon.setBank(0, bank);
    f.r.blocks(1);
    engine::notes::LiveNote pad;
    pad.pad = 2; // third pad, A-flat
    pad.velocity = 100;
    REQUIRE(router.pushLive(pad));
    f.r.blocks(2);
    if (keys)
        REQUIRE(f.ons().empty());
    else
    {
        REQUIRE(f.ons().size() == 1);
        CHECK(f.ons().front().bytes[1] == 68);
    }
    ribbon.onStrip(100, true);
    f.r.blocks(1);
    REQUIRE(f.ons().size() == (keys ? 1 : 2));
    CHECK(f.ons().back().bytes[1] == (keys ? 65 : 45)); // F minor to D minor
    bank.arp[a::Scale] = a::Major;
    ribbon.setBank(0, bank);
    f.r.blocks(86);
    REQUIRE(f.ons().size() == (keys ? 2 : 3));
    CHECK(f.ons().back().bytes[1] == (keys ? 66 : 45));
    bank.arpRoot = 0; // follow F again
    ribbon.setBank(0, bank);
    f.r.blocks(86);
    REQUIRE(f.ons().size() == (keys ? 3 : 4));
    CHECK(f.ons().back().bytes[1] == (keys ? 69 : 48));
    pad.velocity = 0;
    REQUIRE(router.pushLive(pad));
    ribbon.onStrip(0, false);
    f.r.blocks(100);
    CHECK(f.r.sent(0x80).size() == f.ons().size());
}

TEST_CASE("Link Pads: held pad degrees follow the key under HOLD without double transposing", "[midifx][ribbon]")
{
    namespace a = model::touch;
    Fx f;
    f.track().midiScale.type = 6;
    f.install();
    auto& router = f.r.e->router();
    router.setPadMode(engine::notes::PadMode::Scale);
    auto& ribbon = armStrip(f, true);
    engine::mod::RibbonBank bank;
    bank.arp = ribbon.arp();
    bank.arpLinkPads = true;
    ribbon.setBank(0, bank);
    f.r.blocks(1);
    const auto t0 = f.r.frame();
    engine::notes::LiveNote pad;
    pad.pad = 2;
    pad.velocity = 100;
    REQUIRE(router.pushLive(pad));
    ribbon.setHold(true);
    ribbon.onStrip(87, true);
    f.r.blocks(1);
    ribbon.onStrip(0, false);
    pad.velocity = 0;
    REQUIRE(router.pushLive(pad)); // the gesture retains the pad's degree after release
    const auto gesture = ribbon.gesture();
    constexpr int roots[]{0, 3, 3, 3, 3, 0, 0};
    constexpr int scales[]{a::Minor, a::Minor, a::Major, a::MinorPenta, a::MinorPenta, a::MinorPenta, a::MinorPenta};
    constexpr int pitches[]{63, 65, 66, 67, 65, 65, 67};
    for (int i = 0; i < 7; ++i)
    {
        CAPTURE(i);
        bank.arpRoot = roots[i];
        bank.arp[a::Scale] = scales[i];
        bank.arpLinkPads = i != 4;
        bank.arp[a::Pitch] = i == 6 ? 1 : 0;
        ribbon.setBank(0, bank);
        while (f.r.frame() < t0 + (i + .15) * kSps)
            f.r.blocks(1);
        const auto& arp = f.r.e->touchArp();
        CHECK(ribbon.gesture() == gesture);
        CHECK(arp.playhead() == i);
        REQUIRE(f.ons().size() == static_cast<std::size_t>(i + 1));
        CHECK(f.ons().back().bytes[1] == pitches[i]);
        for (int j = 0; j <= i; ++j)
            CHECK(arp.marks()[static_cast<std::size_t>(j)].key == pitches[j]);
    }
    ribbon.setHold(false);
    f.r.blocks(100);
    const auto off = f.r.sent(0x80);
    REQUIRE(off.size() == std::size(pitches));
    for (std::size_t i = 0; i < off.size(); ++i)
        CHECK(off[i].bytes[1] == pitches[i]);
}

TEST_CASE("Link Pads: overlapping plug-in notes release by their original pitch and ID", "[midifx][ribbon][plugin]")
{
    namespace a = model::touch;
    const bool chain = GENERATE(false, true);
    const int transpose = chain ? 12 : 0;
    Fx f;
    f.track().type = model::TrackType::Plugin;
    f.track().midi.notes = {48, 4, 7, 0};
    f.track().midiScale.rootNote = 65;
    f.track().midiScale.type = 6;
    if (chain)
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, transpose}});
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    auto& router = f.r.e->router();
    router.setPadMode(engine::notes::PadMode::Scale);
    auto& ribbon = armStrip(f);
    engine::mod::RibbonBank bank;
    bank.arp = ribbon.arp();
    bank.arpRoot = 3;
    bank.arp[a::Scale] = a::Major;
    bank.arpLinkPads = true;
    ribbon.setBank(0, bank);
    f.r.blocks(1);
    engine::notes::LiveNote pad;
    pad.pad = 2;
    pad.velocity = 100;
    REQUIRE(router.pushLive(pad));
    f.r.blocks(1);
    auto other = pad;
    other.pad = 4;
    REQUIRE(router.pushLive(other));
    f.r.blocks(1);
    auto on = rec.of(NoteKind::On);
    REQUIRE(on.size() == 2);
    CHECK(on[0].e.semitones + 60 == 66 + transpose);
    CHECK(on[1].e.semitones + 60 == 69 + transpose);
    bank.arp[a::Scale] = a::MinorPenta;
    bank.arpRoot = 0; // F minor pentatonic, third degree B-flat
    ribbon.setBank(0, bank);
    f.r.blocks(1);
    REQUIRE(rec.of(NoteKind::On).size() == 2);
    CHECK(rec.of(NoteKind::Off).empty());
    REQUIRE(router.pushLive(pad)); // a second down replaces the first note without lifting the other pad
    f.r.blocks(1);
    on = rec.of(NoteKind::On);
    REQUIRE(on.size() == 3);
    CHECK(on.back().e.semitones + 60 == 70 + transpose);
    REQUIRE(rec.of(NoteKind::Off).size() == 1);
    bank.arpLinkPads = false;
    ribbon.setBank(0, bank);
    other.velocity = pad.velocity = 0;
    REQUIRE(router.pushLive(other));
    REQUIRE(router.pushLive(pad));
    f.r.blocks(1);
    const auto off = rec.of(NoteKind::Off);
    REQUIRE(off.size() == on.size());
    for (std::size_t i = 0; i < on.size(); ++i)
    {
        CHECK(off[i].e.noteId == on[i].e.noteId);
        CHECK(off[i].e.semitones == on[i].e.semitones);
    }
    f.r.e->setInstrument(0, 0, nullptr);
}

TEST_CASE("Link Pads: the last pad lift ends the arp after live key changes", "[midifx][ribbon]")
{
    namespace a = model::touch;
    const auto type = GENERATE(model::TrackType::Midi, model::TrackType::As1, model::TrackType::Plugin);
    Fx f;
    f.track().type = type;
    f.track().midiScale.type = 6;
    Recorder rec(*f.r.e);
    f.install();
    const bool plugin = type == model::TrackType::Plugin;
    if (plugin)
        f.r.e->setInstrument(0, 0, &rec);
    auto& router = f.r.e->router();
    router.setPadMode(engine::notes::PadMode::Scale);
    auto& ribbon = armStrip(f, true);
    engine::mod::RibbonBank bank;
    bank.arp = ribbon.arp();
    bank.arpLinkPads = true;
    ribbon.setBank(0, bank);
    f.r.blocks(1);
    const auto pad = [&](int i, std::uint8_t velocity) {
        engine::notes::LiveNote note;
        note.pad = static_cast<std::int8_t>(i);
        note.velocity = velocity;
        REQUIRE(router.pushLive(note));
    };
    const auto t0 = f.r.frame();
    const auto trigger = [&](int step) {
        while (f.r.frame() < t0 + (step + .15) * kSps)
            f.r.blocks(1);
        CHECK(f.r.e->touchArp().playhead() == step);
    };
    pad(0, 100);
    pad(2, 100);
    ribbon.onStrip(87, true);
    trigger(0);
    bank.arpRoot = 3;
    bank.arp[a::Scale] = a::Major;
    ribbon.setBank(0, bank);
    trigger(1);
    bank.arpRoot = 5;
    bank.arp[a::Scale] = a::MinorPenta;
    ribbon.setBank(0, bank);
    trigger(2);
    pad(0, 0);
    trigger(3);
    const auto lift = f.r.frame();
    pad(2, 0);
    f.r.blocks(180); // keep the strip touched, so the pad lift must stop the notes on its own
    CHECK(f.r.e->touchArp().playhead() == -1);
    CHECK(f.r.e->touchArp().size() == 0);
    constexpr int pitches[]{60, 66, 64, 69};
    if (plugin)
    {
        const auto on = rec.of(NoteKind::On), off = rec.of(NoteKind::Off);
        REQUIRE(on.size() == std::size(pitches));
        REQUIRE(off.size() == on.size());
        for (std::size_t i = 0; i < on.size(); ++i)
        {
            CHECK(on[i].e.semitones + 60 == pitches[i]);
            CHECK(off[i].e.semitones == on[i].e.semitones);
            CHECK(off[i].e.noteId == on[i].e.noteId);
        }
        CHECK(off.back().frame == lift);
        f.r.e->setInstrument(0, 0, nullptr);
    }
    else
    {
        const auto on = f.ons(), off = f.r.sent(0x80);
        REQUIRE(on.size() == std::size(pitches));
        REQUIRE(off.size() == on.size());
        for (std::size_t i = 0; i < on.size(); ++i)
        {
            CHECK(on[i].bytes[1] == pitches[i]);
            CHECK(off[i].bytes[1] == on[i].bytes[1]);
        }
        CHECK(off.back().frame == lift);
    }
}

TEST_CASE("Touch strip: an active CC sweeps and returns without a trigger", "[midi][ribbon]")
{
    Fx f;
    f.track().midi.cc1[0] = {74, 30, true, {}};
    f.install();
    engine::mod::RibbonBank bank;
    bank.items[0].target = params::ParamId::Cc1P3Value;
    auto& ribbon = f.r.e->ribbon();
    ribbon.setBank(0, bank);
    ribbon.setMode(model::ribbon::Mode::User1);
    ribbon.setApplyTo(model::ribbon::ApplyTo::SelectedTrack);
    ribbon.onStrip(127, true);
    f.r.blocks(20);
    ribbon.onStrip(0, false);
    f.r.blocks(20);
    std::vector<int> values;
    for (const auto& s : f.r.sent(0xb0))
        if (s.bytes[1] == 74)
            values.push_back(s.bytes[2]);
    REQUIRE(values.size() == 2);
    CHECK(values[0] == 127);
    CHECK(values[1] == 30);
}

TEST_CASE("Touch Arp: transport, triplet zones and STOP share the MIDI FX clock", "[ribbon][midifx]")
{
    Fx f;
    f.install();
    auto& ribbon = armStrip(f);
    engine::mod::RibbonBank bank;
    bank.arp = model::touch::preset(1);
    ribbon.setBank(0, bank);
    f.play();
    f.r.blocks(10);
    ribbon.onStrip(50, true); // eighth-note triplets
    f.r.blocks(240);
    const auto ons = f.ons();
    REQUIRE(ons.size() == 2);
    CHECK(std::abs(static_cast<double>(ons[0].frame - f.start) - kSps * 4 / 3) < 1.1);
    CHECK(std::abs(static_cast<double>(ons[1].frame - f.start) - kSps * 8 / 3) < 1.1);
    f.r.e->transport().command({engine::TransportCmd::Stop, 1.0});
    f.r.blocks(130);
    CHECK(f.ons().size() == 2);
    CHECK(f.r.sent(0x80).size() == 2);
    CHECK(ribbon.effectivePosition() == -1);
}

TEST_CASE("Touch Arp: HOLD remembers the chord across staggered key lifts", "[ribbon][midifx]")
{
    Fx f;
    f.install();
    auto& ribbon = armStrip(f, true);
    f.r.blocks(1);
    f.r.in(f.r.frame() + 1, {0x90, 60, 100});
    f.r.in(f.r.frame() + 2, {0x90, 67, 100});
    ribbon.setHold(true);
    ribbon.onStrip(96, true);
    f.r.blocks(2);
    f.r.in(f.r.frame() + 1, {0x80, 60, 0});
    f.r.blocks(3);
    f.r.in(f.r.frame() + 1, {0x80, 67, 0});
    ribbon.onStrip(0, false);
    f.r.blocks(180);
    const auto on = f.ons();
    REQUIRE(on.size() == 3);
    CHECK(on[0].bytes[1] == 60);
    CHECK(on[1].bytes[1] == 67);
    CHECK(on[2].bytes[1] == 60);
    ribbon.setHold(false);
    f.r.blocks(1);
    CHECK(f.r.sent(0x80).size() == 3);
}

TEST_CASE("Touch strip: endpoints, scale degrees and response curves", "[ribbon][midifx]")
{
    namespace a = model::touch;
    CHECK(a::effective(a::preset(0), 0)[a::Gate] == 10);
    CHECK(a::effective(a::preset(0), 127)[a::Gate] == 95);
    CHECK(a::effective(a::preset(1), 0)[a::Rate] == 0);
    CHECK(a::effective(a::preset(1), 127)[a::Rate] == 5);
    CHECK(a::effective(a::preset(2), 0)[a::Pitch] == -7);
    CHECK(a::effective(a::preset(2), 64)[a::Pitch] == 0);
    CHECK(a::effective(a::preset(2), 127)[a::Pitch] == 7);
    CHECK(a::transpose(60, 0, 2, 0) == 63);
    CHECK(a::transpose(60, 0, 2, 1) == 64);
    CHECK(a::transpose(60, 0, -2, 2) == 58);
    CHECK(a::curve(.5f, 1) == .25f);
    CHECK(a::curve(.5f, 2) == .75f);
    CHECK_FALSE(fxp::target("strip.mfx.1.5.4")); // latch
    CHECK_FALSE(fxp::target("strip.mfx.3.5.0")); // nonexistent slot
    CHECK_FALSE(fxp::target("strip.mfx.1.5.0x"));
    CHECK_FALSE(fxp::target("strip.mfx.-1.5.0"));
    CHECK_FALSE(fxp::target("strip.mfx.1.255.0"));
}

TEST_CASE("Touch Arp: every scale maps the tonic and both directions in semitones", "[ribbon][midifx]")
{
    namespace a = model::touch;
    // Independent expected pitches in persisted ID order, including the non-heptatonic scales.
    const std::vector<int> tones[] = {{0, 2, 3, 5, 7, 8, 10},
                                      {0, 2, 4, 5, 7, 9, 11},
                                      {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11},
                                      {0, 2, 3, 5, 7, 8, 11},
                                      {0, 2, 3, 5, 7, 9, 11},
                                      {0, 2, 3, 5, 7, 9, 10},
                                      {0, 1, 3, 5, 7, 8, 10},
                                      {0, 2, 4, 6, 7, 9, 11},
                                      {0, 1, 3, 6, 7, 8, 11},
                                      {0, 2, 4, 6, 8, 10},
                                      {0, 1, 5, 7, 8},
                                      {0, 3, 5, 7, 10},
                                      {0, 2, 4, 7, 9},
                                      {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}};
    static_assert(std::size(tones) == a::ScaleCount);
    for (int id = 0; id < a::ScaleCount; ++id)
    {
        CAPTURE(id);
        const auto& notes = tones[id];
        const int n = static_cast<int>(notes.size());
        for (int d = -7; d <= 7; ++d)
        {
            const int k = (id == a::Reverse ? -d : d) + 2 * n;
            const int expected = 65 + notes[static_cast<std::size_t>(k % n)] + (k / n - 2) * 12;
            CHECK(a::transpose(65, 5, d, id) == expected);
        }
        for (int key = 0; key <= 127; ++key)
        {
            const int snapped = a::transpose(key, 5, 0, id);
            CHECK((snapped >= 0 && snapped <= 127));
            CHECK(std::ranges::find(notes, (snapped - 5 + 12) % 12) != notes.end());
        }
    }
    CHECK(a::transpose(70, 0, 0, a::HarmonicMinor) == 71);
    CHECK(a::transpose(63, 0, 0, a::Japanese) == 65);
    CHECK(a::transpose(60, 0, 5, a::MinorPenta) == 72);
    CHECK(a::transpose(60, 0, -5, a::MajorPenta) == 48);
    CHECK(a::transpose(60, 0, -7, a::Japanese) == 43);
    CHECK(a::transpose(0, 0, -1, a::Japanese) == -4);
    CHECK(a::transpose(127, 7, 1, a::HarmonicMinor) == 129);
}

TEST_CASE("Touch Arp: live scale changes follow the clock without resetting the chord or marks", "[ribbon][midifx]")
{
    namespace a = model::touch;
    Fx f;
    f.track().midi.notes = {60, 3, 7, 10};
    f.install();
    auto& ribbon = armStrip(f);
    engine::mod::RibbonBank bank;
    bank.arp = ribbon.arp();
    ribbon.onStrip(127, true);
    const int scales[]{a::Minor,      a::Major,   a::Japanese,   a::HarmonicMinor,
                       a::MinorPenta, a::Reverse, a::MajorPenta, a::Japanese};
    const int offsets[]{0, 0, 0, 0, 1, 1, 1, -1};
    const int expected[]{60, 64, 67, 71, 63, 62, 69, 68};
    const auto gesture = ribbon.gesture();
    // Use complete audio periods so the engine also publishes the UI feed.
    engine::AudioIO period{};
    period.frames = engine::kBlockFrames;
    for (std::size_t i = 0; i < std::size(expected); ++i)
    {
        CAPTURE(i);
        bank.arp[a::Scale] = scales[i];
        bank.arp[a::Pitch] = offsets[i];
        ribbon.setBank(0, bank);
        CHECK(ribbon.gesture() == gesture);
        while (f.r.frame() < (static_cast<double>(i) + .1) * kSps)
        {
            f.r.e->process(period);
            f.r.drain();
        }
        const auto on = f.ons();
        REQUIRE(on.size() == i + 1);
        CHECK(on.back().bytes[1] == expected[i]);
        CHECK(std::abs(static_cast<double>(on.back().frame - on.front().frame) - static_cast<double>(i) * kSps) <= 1);
        const auto feed = f.r.e->uiFeed();
        CHECK(feed.stripStep == static_cast<int>(i));
        for (std::size_t j = 0; j <= i; ++j)
            CHECK(feed.stripMarks[j].key == expected[j]);
    }
    f.r.blocks(74);
    ribbon.onStrip(0, false);
    f.r.blocks(1);
    const auto off = f.r.sent(0x80);
    const auto on = f.ons();
    REQUIRE(off.size() == std::size(expected));
    for (std::size_t i = 0; i < off.size(); ++i)
    {
        CHECK(off[i].bytes[1] == expected[i]);
        CHECK(std::abs(static_cast<double>(off[i].frame - on[i].frame) - kSps * .95) <= 1);
    }
}

TEST_CASE("Touch Arp: changing scales on HOLD keeps the original captured note", "[ribbon][midifx]")
{
    namespace a = model::touch;
    Fx f;
    f.install();
    auto& ribbon = armStrip(f, true);
    engine::mod::RibbonBank bank;
    bank.arp = ribbon.arp();
    f.r.blocks(1);
    f.r.in(f.r.frame() + 1, {0x90, 70, 100});
    ribbon.setHold(true);
    ribbon.onStrip(96, true);
    f.r.blocks(5);
    ribbon.onStrip(0, false);
    f.r.in(f.r.frame() + 1, {0x80, 70, 0});
    for (int id : {a::HarmonicMinor, a::Japanese, a::Chromatic})
    {
        bank.arp[a::Scale] = id;
        ribbon.setBank(0, bank);
        f.r.blocks(86);
    }
    const auto on = f.ons();
    REQUIRE(on.size() == 4);
    CHECK(on[0].bytes[1] == 70);
    CHECK(on[1].bytes[1] == 71);
    CHECK(on[2].bytes[1] == 72);
    CHECK(on[3].bytes[1] == 70);
    ribbon.setHold(false);
    f.r.blocks(100);
    CHECK(f.ons().size() == 4);
    CHECK(f.r.sent(0x80).size() == 4);
}

TEST_CASE("Touch Arp: root changes move the phrase on the next trigger without losing HOLD", "[ribbon][midifx]")
{
    namespace a = model::touch;
    Fx f;
    f.track().midi.notes = {60, 3, 7, 10};
    f.install();
    auto& ribbon = armStrip(f);
    engine::mod::RibbonBank bank;
    bank.arp = ribbon.arp();
    ribbon.setHold(true);
    ribbon.onStrip(87, true);
    const auto gesture = ribbon.gesture();
    engine::AudioIO period{};
    period.frames = engine::kBlockFrames;
    constexpr int choices[]{0, 3, 3, 3, 3, 6, 12, 0};
    constexpr int expected[]{60, 65, 69, 72, 62, 68, 78, 70};
    for (std::size_t i = 0; i < std::size(expected); ++i)
    {
        bank.arpRoot = choices[i];
        ribbon.setBank(0, bank);
        CHECK(ribbon.gesture() == gesture);
        while (f.r.frame() < (static_cast<double>(i) + .15) * kSps)
        {
            f.r.e->process(period);
            f.r.drain();
        }
        if (! i)
            ribbon.onStrip(0, false);
        const auto feed = f.r.e->uiFeed();
        REQUIRE(feed.stripStep == static_cast<int>(i));
        CHECK(feed.stripChord[0] == 60);
        const auto ons = f.ons();
        REQUIRE(ons.size() == i + 1);
        CHECK(ons.back().bytes[1] == expected[i]);
        CHECK(std::abs(static_cast<double>(ons.back().frame) - static_cast<double>(i) * kSps) <= 1);
        for (std::size_t j = 0; j <= i; ++j)
            CHECK(feed.stripMarks[j].key == expected[j]);
    }
    f.r.blocks(58);
    ribbon.setHold(false);
    f.r.blocks(100);
    const auto on = f.ons(), off = f.r.sent(0x80);
    REQUIRE(on.size() == std::size(expected));
    REQUIRE(off.size() == on.size());
    for (std::size_t i = 0; i < on.size(); ++i)
    {
        CHECK(off[i].bytes[1] == expected[i]);
        CHECK(off[i].frame - on[i].frame == 3748);
    }
    CHECK(a::playKey(65, 5, 0, 0, a::Minor) == 65);
    CHECK(a::playKey(65, 5, 1, 0, a::Minor) == 60);
    CHECK(a::playKey(65, 5, 3, 1, a::Japanese) == 63);
    CHECK(a::playKey(65, 5, 12, -1, a::MinorPenta) == 69);
    CHECK(a::playKey(65, 5, 13, 0, a::Minor) == 65);
    CHECK(a::playKey(-1, 0, 12, 0, a::Chromatic) == -1);
    CHECK(a::playKey(127, 0, 12, 0, a::Chromatic) > 127);
}

TEST_CASE("MIDI IN on a MIDI track is polyphonic: held keys each sound and each end on their own Off",
          "[midi][midi-in-tracks][poly-in]")
{
    const bool chain = GENERATE(false, true);
    CAPTURE(chain);
    Fx f;
    f.track().midi.notes[0] = 48; // key 60 plays 48: each key at the track's NOTE plus its distance from 60
    if (chain)
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 0}});
    f.install();
    f.r.blocks(1);
    f.r.clear();
    const auto key = [&f](int k, int vel) {
        f.r.in(f.r.frame() + 1, {static_cast<std::uint8_t>(vel > 0 ? 0x90 : 0x80), static_cast<std::uint8_t>(k),
                                 static_cast<std::uint8_t>(vel)});
    };
    for (int k : {60, 64, 67, 71, 74}) // five keys at once: more than a step's four, all live
        key(k, 100);
    f.r.blocks(2);
    std::vector<int> on;
    for (const auto& m : f.ons())
        on.push_back(m.bytes[1]);
    std::sort(on.begin(), on.end());
    CHECK(on == std::vector<int> {48, 52, 55, 59, 62});
    key(64, 0); // one key up: only its note ends
    f.r.blocks(2);
    auto off = f.r.sent(0x80);
    REQUIRE(off.size() == 1);
    CHECK(static_cast<int>(off[0].bytes[1]) == 52);
    for (int k : {60, 67, 71, 74})
        key(k, 0);
    f.r.blocks(2);
    CHECK(f.r.sent(0x80).size() == 5);
    CHECK(f.r.e->midi().out().soundingCount() == 0);
}

TEST_CASE("A SAMPLE track's note is a chord by its CHORD setting or its step's STRUM lock", "[chord-mode][midi]")
{
    // The track asks playsSampleChord() for every note and works out the keys (pluginPlay) only for a chord.
    Rig r;
    std::array<float, model::kLockSlotCount> values {};
    engine::notes::LockSet locks {};
    locks.values = values.data();
    for (const bool setting : {false, true})
        for (const auto locked : {model::LockSlot::Strum, model::kNoteSlots[0], model::LockSlot::Start})
            for (const bool given : {false, true})
            {
                engine::midi_rt::TxTrack track;
                track.sampleChord = setting;
                r.midi().setTrack(0, 3, track);
                const auto slot = static_cast<int>(locked);
                locks.mask = slot < 64 ? std::uint64_t {1} << slot : 0;
                locks.maskHi = slot < 64 ? 0 : std::uint64_t {1} << (slot - 64);
                engine::notes::NoteEvent on {};
                on.track = 3;
                on.locks = given ? &locks : nullptr;
                const bool want = setting || (given && locked == model::LockSlot::Strum);
                CAPTURE(setting, slot, given);
                CHECK(r.midi().playsSampleChord(on) == want);
                CHECK(r.midi().pluginPlay(on).sampleChord == want);
            }
}

TEST_CASE("Eight descending attacks reach MIDI output once each, before and through MIDI FX", "[chord-mode][midi]")
{
    for (const int shift : {0, 1})
    {
        Fx f;
        if (shift)
            f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, shift}});
        f.step(0);
        for (std::size_t i = 0; i < model::kNoteSlots.size(); ++i)
            f.pattern().setLock({0, 0, model::kNoteSlots[i], i ? static_cast<double>(2 * i) : 48.0});
        f.pattern().setLock({0, 0, model::LockSlot::Strum, -40.0});
        f.install();
        f.play();
        f.r.blocks(270);
        const auto on = f.ons();
        REQUIRE(on.size() == base::kMidiNotesPerStep);
        for (int i = 0; i < base::kMidiNotesPerStep; ++i)
        {
            CHECK(on[i].bytes[1] == 62 - 2 * i + shift);
            CHECK(std::abs(on[i].frame - f.start - i * 1260) <= 1);
        }
        auto off = f.r.sent(0x80);
        for (const auto& s : f.r.sent(0x90))
            if (s.bytes[2] == 0)
                off.push_back(s);
        CHECK(off.size() == on.size());
    }
}

TEST_CASE("Releasing a chord audition stops its MIDI notes and pending attacks", "[chord-mode][midi]")
{
    for (int destination : {0, 1, 2})
        for (bool fx : {false, true})
        {
            CAPTURE(destination, fx);
            Fx f;
            if (destination != 0)
                f.track().type = model::TrackType::As1;
            if (destination == 1)
                f.track().midi.synthPreset = "generic";
            if (fx)
                f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 1}});
            f.install();
            f.r.blocks(1);

            // An ordinary note keeps its own gate when the audition ends.
            f.r.press(0);
            f.r.blocks(1);
            engine::notes::Preview p;
            p.pitches = {48, 52, 55};
            p.count = 3;
            p.strum = 40;
            p.length = 16;
            p.type = f.track().type;
            f.r.e->router().preview(p);
            f.r.blocks(2);
            REQUIRE(f.ons().size() == 2);
            CHECK(f.ons().back().bytes[1] == (fx ? 49 : 48));
            const auto cancel = f.r.frame();
            f.r.e->router().preview({});
            f.r.blocks(160);
            REQUIRE(f.ons().size() == 2);
            const auto offs = f.r.sent(0x80);
            REQUIRE(offs.size() == 2);
            CHECK(offs[0].bytes[1] == (fx ? 49 : 48));
            CHECK(offs[0].frame == cancel);
            CHECK(offs[1].bytes[1] == (fx ? 61 : 60));
            CHECK(offs[1].frame > cancel);
        }
}

// ---- a chord note's own velocity and length (model::kNoteVelSlots, kNoteLenSlots)
namespace
{
using model::LockSlot;
struct Note // one note as it reached the MIDI out or the instrument
{
    int key, velocity;
    double at, steps; // from PLAY; steps −1 = never ended
};
// The MIDI out's notes in the order they started, each with the Off of its key.
std::vector<Note> notesOut(const Fx& f)
{
    std::vector<Note> notes;
    std::vector<std::size_t> open;
    for (const auto& s : f.r.out)
    {
        const int status = s.bytes[0] & 0xF0;
        if (s.port != 0 || (status != 0x90 && status != 0x80))
            continue;
        const int key = s.bytes[1];
        const double at = s.at - static_cast<double>(f.start);
        if (status == 0x90 && s.bytes[2] > 0)
        {
            open.push_back(notes.size());
            notes.push_back({key, s.bytes[2], at / kSps, -1.0});
            continue;
        }
        const auto on = std::find_if(open.begin(), open.end(), [&](std::size_t i) { return notes[i].key == key; });
        REQUIRE(on != open.end()); // no Off without its On
        notes[*on].steps = at / kSps - notes[*on].at;
        open.erase(on);
    }
    return notes;
}
// An instrument's notes, each with the Off of its noteId (exactly one, on the same key).
std::vector<Note> notesOut(const Recorder& rec, std::int64_t start)
{
    std::vector<Note> notes;
    std::vector<std::pair<std::int32_t, std::size_t>> open;
    for (const auto& g : rec.got)
    {
        const double at = static_cast<double>(g.frame - start) / kSps;
        if (g.e.kind == NoteKind::On)
        {
            open.push_back({g.e.noteId, notes.size()});
            notes.push_back({60 + g.e.semitones, g.e.velocity, at, -1.0});
        }
        else if (g.e.kind == NoteKind::Off)
        {
            const auto on = std::find_if(open.begin(), open.end(), [&](const auto& o) { return o.first == g.e.noteId; });
            REQUIRE(on != open.end());
            CHECK(notes[on->second].key == 60 + g.e.semitones);
            notes[on->second].steps = at - notes[on->second].at;
            open.erase(on);
        }
        else if (g.e.kind == NoteKind::AllOff || g.e.kind == NoteKind::Choke)
        {
            for (const auto& [id, i] : open)
                notes[i].steps = at - notes[i].at;
            open.clear();
        }
    }
    return notes;
}
const Note& noteOn(const std::vector<Note>& notes, int key, double from = 0.0)
{
    const auto n = std::find_if(notes.begin(), notes.end(), [&](const Note& x) { return x.key == key && x.at >= from - 0.01; });
    REQUIRE(n != notes.end());
    return *n;
}
// A chord on step 1 at velocity 100 for four steps: C at half of it for one step, E as the step, G softer and
// shorter, the C below at 80 for half a step.
void ownChord(Fx& f, std::uint8_t step = 0)
{
    f.step(step);
    auto& p = f.pattern();
    p.setLock({step, 0, LockSlot::MidiNote, 60.0});
    p.setLock({step, 0, LockSlot::Note2, 4.0});
    p.setLock({step, 0, LockSlot::Note3, 7.0});
    p.setLock({step, 0, LockSlot::Note4, -12.0});
    p.setLock({step, 0, LockSlot::MidiLength, 4.0});
    p.setLock({step, 0, LockSlot::NoteVel1, 0.5});
    p.setLock({step, 0, LockSlot::NoteVel3, 0.25});
    p.setLock({step, 0, LockSlot::NoteVel4, 0.8});
    p.setLock({step, 0, LockSlot::NoteLen1, 1.0});
    p.setLock({step, 0, LockSlot::NoteLen3, 2.5});
    p.setLock({step, 0, LockSlot::NoteLen4, 0.5});
}
struct Route
{
    model::TrackType type;
    bool chain;
    int shift() const { return chain ? 1 : 0; }
};
// The chord's track on every way a step's notes leave it: MIDI out and a plug-in, straight and through MIDI FX.
Route route(Fx& f)
{
    const Route r {GENERATE(model::TrackType::Midi, model::TrackType::As1, model::TrackType::Plugin), GENERATE(false, true)};
    CAPTURE(static_cast<int>(r.type), r.chain);
    f.track().type = r.type;
    if (r.type == model::TrackType::As1)
        f.track().midi.synthPreset = "generic"; // the AS-1 profile plays one note
    if (r.chain)
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 1}});
    return r;
}
} // namespace

TEST_CASE("Each note of a chord plays at its own velocity for its own length", "[midi][plugin][chord-notes]")
{
    Fx f;
    const auto r = route(f);
    ownChord(f);
    f.step(6); // a plain step: the track's NOTE at the step's velocity for its LENGTH
    f.pattern().setLock({6, 0, LockSlot::Note2, 4.0});
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(8.5 * kSps / engine::kBlockFrames));
    const auto notes = r.type == model::TrackType::Plugin ? notesOut(rec, f.start) : notesOut(f);
    f.r.e->setInstrument(0, 0, nullptr);
    REQUIRE(notes.size() == 6);
    const auto check = [&](int key, int velocity, double steps, double at) {
        const auto& n = noteOn(notes, key + r.shift(), at);
        CAPTURE(key);
        CHECK(n.velocity == velocity);
        CHECK(n.steps == Catch::Approx(steps).margin(0.001));
        CHECK(n.at == Catch::Approx(at).margin(0.001));
    };
    check(60, 50, 1.0, 0.0);
    check(64, 100, 4.0, 0.0);
    check(67, 25, 2.5, 0.0);
    check(48, 80, 0.5, 0.0);
    check(60, 100, 1.0, 6.0);
    check(64, 100, 1.0, 6.0);
}

TEST_CASE("A strummed chord's notes keep their own velocity and length, up and down", "[midi][plugin][chord-notes]")
{
    const int ticks = GENERATE(40, -40);
    Fx f;
    const auto r = route(f);
    CAPTURE(ticks);
    ownChord(f);
    f.pattern().setLock({0, 0, LockSlot::Strum, static_cast<double>(ticks)});
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(8.5 * kSps / engine::kBlockFrames));
    const bool plugin = r.type == model::TrackType::Plugin;
    const auto notes = plugin ? notesOut(rec, f.start) : notesOut(f);
    f.r.e->setInstrument(0, 0, nullptr);
    REQUIRE(notes.size() == 4);
    const std::array<int, 4> rising {48, 60, 64, 67};
    for (std::size_t i = 0; i < 4; ++i)
        CHECK(notes[i].key == rising[ticks > 0 ? i : 3 - i] + r.shift());
    // Each length counts from the note's own attack. A plug-in's note of the step's LENGTH ends with the step.
    CHECK(noteOn(notes, 60 + r.shift()).velocity == 50);
    CHECK(noteOn(notes, 60 + r.shift()).steps == Catch::Approx(1.0).margin(0.001));
    CHECK(noteOn(notes, 64 + r.shift()).velocity == 100);
    if (plugin)
        CHECK(noteOn(notes, 64 + r.shift()).at + noteOn(notes, 64 + r.shift()).steps ==
              Catch::Approx(4.0 + 0.2 * 44100 / kSps).margin(0.001));
    else
        CHECK(noteOn(notes, 64 + r.shift()).steps == Catch::Approx(4.0).margin(0.001));
    CHECK(noteOn(notes, 67 + r.shift()).velocity == 25);
    CHECK(noteOn(notes, 67 + r.shift()).steps == Catch::Approx(2.5).margin(0.001));
    CHECK(noteOn(notes, 48 + r.shift()).velocity == 80);
    CHECK(noteOn(notes, 48 + r.shift()).steps == Catch::Approx(0.5).margin(0.001));
}

TEST_CASE("A chord note never outlasts its step, and VELOCITY OFF plays every note of a plug-in full",
          "[midi][plugin][chord-notes]")
{
    Fx f;
    const auto r = route(f);
    ownChord(f);
    f.pattern().setLock({0, 0, LockSlot::MidiLength, 0.75}); // the step's LENGTH turned down below its notes' own
    f.track().ampEnv.velocitySensitive = false;
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(3.5 * kSps / engine::kBlockFrames));
    const bool plugin = r.type == model::TrackType::Plugin;
    const auto notes = plugin ? notesOut(rec, f.start) : notesOut(f);
    f.r.e->setInstrument(0, 0, nullptr);
    REQUIRE(notes.size() == 4);
    for (const int key : {60, 64, 67})
        CHECK(noteOn(notes, key + r.shift()).steps == Catch::Approx(0.75).margin(0.001));
    CHECK(noteOn(notes, 48 + r.shift()).steps == Catch::Approx(0.5).margin(0.001));
    CHECK(noteOn(notes, 67 + r.shift()).velocity == (plugin ? 127 : 25));
    CHECK(noteOn(notes, 60 + r.shift()).velocity == (plugin ? 127 : 50));
}

TEST_CASE("A chord's repeats keep each note's own velocity and length", "[midi][plugin][chord-notes]")
{
    Fx f;
    const auto r = route(f);
    ownChord(f);
    f.pattern().setLock({0, 0, LockSlot::NoteLen4, 0.25}); // shorter than the gap between the repeats
    f.pattern().setLock({0, 0, LockSlot::RetriggerCount, 3.0});
    f.track().seq.retriggerSpeed = 4; // 1/2 step apart (base::retrig::kRates)
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(7.5 * kSps / engine::kBlockFrames));
    const bool plugin = r.type == model::TrackType::Plugin;
    const auto notes = plugin ? notesOut(rec, f.start) : std::vector<Note> {};
    const auto sent = f.ons();
    f.r.e->setInstrument(0, 0, nullptr);
    std::vector<std::pair<int, int>> heard; // (key, velocity)
    if (plugin)
        for (const auto& n : notes)
        {
            CHECK(n.steps > 0.0);
            if (n.key == 48 + r.shift())
                CHECK(n.steps == Catch::Approx(0.25).margin(0.001));
            heard.push_back({n.key, n.velocity});
        }
    else
        for (const auto& s : sent)
            heard.push_back({s.bytes[1], s.bytes[2]});
    REQUIRE(heard.size() == 12);
    const auto of = [&](int key) {
        std::vector<int> v;
        for (const auto& [k, velocity] : heard)
            if (k == key + r.shift())
                v.push_back(velocity);
        return v;
    };
    REQUIRE(of(64).size() == 3);
    for (std::size_t i = 0; i < 3; ++i) // the balance, whatever a repeat's own level is
    {
        const int top = of(64)[i];
        CHECK(of(60)[i] == model::ownVelocity(top, 0.5f));
        CHECK(of(67)[i] == model::ownVelocity(top, 0.25f));
        CHECK(of(48)[i] == model::ownVelocity(top, 0.8f));
    }
    CHECK(f.r.e->sources().pluginNotesHeld() == 0);
}

TEST_CASE("Each note of a chord starts at a time of its own, up to several steps late",
          "[midi][plugin][chord-notes][roll]")
{
    Fx f;
    const auto r = route(f);
    ownChord(f);
    auto& p = f.pattern();
    p.setLock({0, 0, LockSlot::NoteDelay1, 0.25});        // C
    p.setLock({0, 0, LockSlot::NoteDelay2, 1.0 / 120.0}); // E, one tick of the roll
    p.setLock({0, 0, LockSlot::NoteDelay3, 2.5});         // G, over the steps after it; the C below on the step
    p.setLock({0, 0, LockSlot::Strum, 40.0});             // … and a strum gives way
    f.step(6); // a plain step after it
    f.step(8); // the notes of a chord that start together but late, and the one that ends last
    p.setLock({8, 0, LockSlot::Note2, 4.0});
    p.setLock({8, 0, LockSlot::NoteDelay1, 0.5});
    p.setLock({8, 0, LockSlot::NoteDelay2, 0.5});
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(12.5 * kSps / engine::kBlockFrames));
    const auto notes = r.type == model::TrackType::Plugin ? notesOut(rec, f.start) : notesOut(f);
    f.r.e->setInstrument(0, 0, nullptr);
    REQUIRE(notes.size() == 7);
    const auto check = [&](int key, int velocity, double steps, double at) {
        const auto& n = noteOn(notes, key + r.shift(), at);
        CAPTURE(key);
        CHECK(n.velocity == velocity);
        CHECK(n.steps == Catch::Approx(steps).margin(0.001));
        CHECK(n.at == Catch::Approx(at).margin(0.001));
    };
    check(48, 80, 0.5, 0.0);
    check(64, 100, 4.0, 1.0 / 120.0);
    check(60, 50, 1.0, 0.25);
    check(67, 25, 2.5, 2.5);
    check(60, 100, 1.0, 6.0);
    check(60, 100, 1.0, 8.5);
    check(64, 100, 1.0, 8.5);
    CHECK(std::llround(noteOn(notes, 48 + r.shift()).at * kSps) == 0);
    CHECK(std::llround(noteOn(notes, 64 + r.shift()).at * kSps) == 45);
}

TEST_CASE("Notes that wait for their own start keep it at another RATE, and STOP drops them",
          "[midi][plugin][chord-notes][roll]")
{
    const bool ownGrid = GENERATE(false, true);
    Fx f;
    const auto r = route(f);
    CAPTURE(ownGrid);
    ownChord(f);
    auto& p = f.pattern();
    if (ownGrid)
        p.loops.rate[0] = model::TrackRate::ThirtySecond; // a start of its own is in 1/16 notes at every RATE
    p.setLock({0, 0, LockSlot::NoteDelay1, 0.5});
    p.setLock({0, 0, LockSlot::NoteDelay2, 0.5});
    p.setLock({0, 0, LockSlot::NoteDelay3, 3.0});
    p.setLock({0, 0, LockSlot::NoteDelay4, 0.75}); // none on the step
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    const auto notes = [&] { return r.type == model::TrackType::Plugin ? notesOut(rec, f.start) : notesOut(f); };
    f.r.blocks(static_cast<int>(0.45 * kSps / engine::kBlockFrames));
    CHECK(notes().empty());
    f.r.blocks(static_cast<int>(0.45 * kSps / engine::kBlockFrames));
    REQUIRE(notes().size() == 3);
    CHECK(noteOn(notes(), 60 + r.shift()).at == Catch::Approx(0.5).margin(0.001));
    CHECK(noteOn(notes(), 64 + r.shift()).at == Catch::Approx(0.5).margin(0.001));
    CHECK(noteOn(notes(), 48 + r.shift()).at == Catch::Approx(0.75).margin(0.001));
    f.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
    f.r.blocks(static_cast<int>(6.0 * kSps / engine::kBlockFrames));
    const auto all = notes();
    f.r.e->setInstrument(0, 0, nullptr);
    CHECK(all.size() == 3); // the G never came
    for (const auto& n : all)
        CHECK(n.steps > 0.0);
    CHECK(f.r.e->sources().pluginNotesHeld() == 0);
    CHECK(f.r.e->midi().out().soundingCount() == 0);
}

TEST_CASE("A tempo that rises before a note's own start still lets it sound", "[midi][plugin][chord-notes][roll]")
{
    const bool ownGrid = GENERATE(false, true);
    Fx f;
    const auto r = route(f);
    CAPTURE(ownGrid);
    f.step(0);
    auto& p = f.pattern();
    if (ownGrid)
        p.loops.rate[0] = model::TrackRate::Eighth;
    p.setLock({0, 0, LockSlot::NoteDelay1, 3.0});
    p.setLock({0, 0, LockSlot::MidiLength, 0.1}); // it would end before that at the new tempo
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(kSps / engine::kBlockFrames));
    f.r.e->transport().setTempo(240.0);
    f.r.blocks(static_cast<int>(3.0 * kSps / engine::kBlockFrames));
    const auto notes = r.type == model::TrackType::Plugin ? notesOut(rec, f.start) : notesOut(f);
    f.r.e->setInstrument(0, 0, nullptr);
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].at == Catch::Approx(3.0).margin(0.001));
    CHECK(notes[0].steps > 0.0);
    CHECK(f.r.e->sources().pluginNotesHeld() == 0);
    CHECK(f.r.e->midi().out().soundingCount() == 0);
}

TEST_CASE("… also in a bar that GENERATE holds", "[midi][plugin][chord-notes][roll]")
{
    Fx f;
    const auto r = route(f);
    f.step(0);
    auto& p = f.pattern();
    p.setLock({0, 0, LockSlot::NoteDelay1, 3.0});
    p.setLock({0, 0, LockSlot::MidiLength, 0.1});
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    engine::seq::GenSpec generator;
    generator.enabled = true;
    f.r.e->sequencer().setGenerative(0, 5, generator);
    const auto steps = [&](double n) { f.r.blocks(static_cast<int>(n * kSps / engine::kBlockFrames)); };
    f.play();
    steps(18.0);
    f.r.e->sequencer().perform(3, 0); // CATCH BAR
    steps(8.0);
    REQUIRE(f.r.e->sequencer().performanceStatus() == 3);
    steps(7.0); // one step into the held bar's second time round
    f.r.e->transport().setTempo(240.0);
    steps(3.0);
    const auto notes = r.type == model::TrackType::Plugin ? notesOut(rec, f.start) : notesOut(f);
    f.r.e->setInstrument(0, 0, nullptr);
    REQUIRE(notes.size() == 3);
    for (const auto& n : notes)
        CHECK(n.steps > 0.0);
    CHECK(f.r.e->sources().pluginNotesHeld() == 0);
    CHECK(f.r.e->midi().out().soundingCount() == 0);
}

TEST_CASE("A chord's repeats keep each note's own start", "[midi][plugin][chord-notes][roll]")
{
    Fx f;
    const auto r = route(f);
    f.step(0);
    auto& p = f.pattern();
    p.setLock({0, 0, LockSlot::MidiNote, 48.0});
    p.setLock({0, 0, LockSlot::Note2, 12.0});
    p.setLock({0, 0, LockSlot::NoteDelay2, 0.25});
    p.setLock({0, 0, LockSlot::NoteLen1, 0.25});
    p.setLock({0, 0, LockSlot::NoteLen2, 0.25});
    p.setLock({0, 0, LockSlot::RetriggerCount, 3.0});
    f.track().seq.retriggerSpeed = 4; // 1/2 step apart (base::retrig::kRates)
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(7.5 * kSps / engine::kBlockFrames));
    const auto notes = r.type == model::TrackType::Plugin ? notesOut(rec, f.start) : notesOut(f);
    f.r.e->setInstrument(0, 0, nullptr);
    REQUIRE(notes.size() == 6);
    for (std::size_t i = 0; i < notes.size(); ++i)
    {
        CAPTURE(i);
        CHECK(notes[i].key == (i % 2 == 0 ? 48 : 60) + r.shift());
        CHECK(notes[i].at == Catch::Approx(0.25 * static_cast<double>(i)).margin(0.002));
        CHECK(notes[i].steps > 0.0);
    }
    CHECK(f.r.e->sources().pluginNotesHeld() == 0);
}

TEST_CASE("The last repeat of a rolled chord gives each note the step's LENGTH", "[midi][plugin][chord-notes][roll]")
{
    Fx f;
    const auto r = route(f);
    f.step(0);
    auto& p = f.pattern();
    p.setLock({0, 0, LockSlot::MidiNote, 48.0});
    p.setLock({0, 0, LockSlot::Note2, 12.0});
    p.setLock({0, 0, LockSlot::NoteDelay2, 0.25});
    p.setLock({0, 0, LockSlot::MidiLength, 1.0});
    p.setLock({0, 0, LockSlot::RetriggerCount, 3.0});
    f.track().seq.retriggerSpeed = 4; // 1/2 step apart
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(7.5 * kSps / engine::kBlockFrames));
    const auto notes = r.type == model::TrackType::Plugin ? notesOut(rec, f.start) : notesOut(f);
    f.r.e->setInstrument(0, 0, nullptr);
    REQUIRE(notes.size() == 6);
    for (std::size_t i = 4; i < 6; ++i)
    {
        CAPTURE(i);
        CHECK(notes[i].key == (i == 4 ? 48 : 60) + r.shift());
        CHECK(notes[i].at == Catch::Approx(0.25 * static_cast<double>(i)).margin(0.002));
        CHECK(notes[i].steps == Catch::Approx(1.0).margin(0.002));
    }
    CHECK(f.r.e->sources().pluginNotesHeld() == 0);
}

TEST_CASE("An AS-1 arpeggio plays its notes at their own starts, one at a time", "[midi][chord-notes][roll]")
{
    Fx f;
    f.track().type = model::TrackType::As1;
    f.track().midi.synthPreset = model::kAs1SynthPreset;
    ownChord(f);
    auto& p = f.pattern();
    p.setLock({0, 0, LockSlot::Strum, 40.0});
    p.setLock({0, 0, LockSlot::NoteDelay1, 0.25});
    p.setLock({0, 0, LockSlot::NoteDelay2, 0.5});
    p.setLock({0, 0, LockSlot::NoteDelay3, 1.0});
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(8.5 * kSps / engine::kBlockFrames));
    const auto notes = notesOut(f);
    REQUIRE(notes.size() == 4);
    const std::array keys {48, 60, 64, 67};
    const std::array starts {0.0, 0.25, 0.5, 1.0}, lengths {0.25, 0.25, 0.5, 2.5};
    for (std::size_t i = 0; i < notes.size(); ++i)
    {
        CAPTURE(i);
        CHECK(notes[i].key == keys[i]);
        CHECK(notes[i].at == Catch::Approx(starts[i]).margin(0.001));
        CHECK(notes[i].steps == Catch::Approx(lengths[i]).margin(0.001));
        if (i + 1 < notes.size())
            CHECK(notes[i].at + notes[i].steps < notes[i + 1].at); // the synth plays one note
    }
}

TEST_CASE("A late note alone on an AS-1 arpeggio's step keeps the step's LENGTH", "[midi][chord-notes][roll]")
{
    const bool chain = GENERATE(false, true);
    CAPTURE(chain);
    Fx f;
    f.track().type = model::TrackType::As1;
    f.track().midi.synthPreset = model::kAs1SynthPreset;
    f.track().midi.strum = 40;
    if (chain)
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 1}});
    f.step(0);
    f.pattern().setLock({0, 0, LockSlot::NoteDelay1, 0.25});
    f.pattern().setLock({0, 0, LockSlot::MidiLength, 2.0});
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(4.0 * kSps / engine::kBlockFrames));
    const auto notes = notesOut(f);
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].at == Catch::Approx(0.25).margin(0.001));
    CHECK(notes[0].steps == Catch::Approx(2.0).margin(0.001));
}

TEST_CASE("A late note that TRANSPOSE brings into the key range still sounds", "[midi][plugin][chord-notes][roll]")
{
    Fx f;
    const auto r = route(f);
    f.track().seq.transpose = -12;
    f.step(0);
    auto& p = f.pattern();
    p.setLock({0, 0, LockSlot::MidiNote, 119.0});
    p.setLock({0, 0, LockSlot::Note2, 12.0}); // 131, and 119 as it plays
    p.setLock({0, 0, LockSlot::NoteDelay2, 3.0});
    p.setLock({0, 0, LockSlot::MidiLength, 1.0});
    Recorder rec(*f.r.e);
    f.install();
    f.r.e->setInstrument(0, 0, &rec);
    f.play();
    f.r.blocks(static_cast<int>(6.0 * kSps / engine::kBlockFrames));
    const auto notes = r.type == model::TrackType::Plugin ? notesOut(rec, f.start) : notesOut(f);
    f.r.e->setInstrument(0, 0, nullptr);
    REQUIRE(notes.size() == 2);
    CHECK(noteOn(notes, 107 + r.shift()).steps == Catch::Approx(1.0).margin(0.001));
    CHECK(noteOn(notes, 119 + r.shift()).at == Catch::Approx(3.0).margin(0.001));
    CHECK(noteOn(notes, 119 + r.shift()).steps == Catch::Approx(1.0).margin(0.001));
}

TEST_CASE("The start of a note that does not sound moves nothing: the chord strums on for its LENGTH",
          "[midi][plugin][chord-notes][roll]")
{
    const auto type = GENERATE(model::TrackType::Midi, model::TrackType::Plugin);
    const bool late = GENERATE(false, true); // a note that sounds has a start of its own, and LENGTH is the track's
    CAPTURE(static_cast<int>(type), late);
    const auto play = [&](bool left) {
        Fx f;
        f.track().type = type;
        ownChord(f);
        auto& p = f.pattern();
        if (late)
        {
            p.setLock({0, 0, LockSlot::NoteDelay1, 0.5});
            p.clearLock(0, 0, LockSlot::MidiLength);
        }
        p.setLock({0, 0, LockSlot::Strum, 40.0});
        p.setLock({0, 0, LockSlot::Note3, 0.0}); // OFF
        if (left)
            p.setLock({0, 0, LockSlot::NoteDelay3, 3.0}); // … with a start left behind
        Recorder rec(*f.r.e);
        f.install();
        f.r.e->setInstrument(0, 0, &rec);
        f.play();
        f.r.blocks(static_cast<int>(9.0 * kSps / engine::kBlockFrames));
        std::vector<std::array<double, 4>> out;
        for (const auto& n : type == model::TrackType::Plugin ? notesOut(rec, f.start) : notesOut(f))
            out.push_back({static_cast<double>(n.key), static_cast<double>(n.velocity), n.at, n.steps});
        f.r.e->setInstrument(0, 0, nullptr);
        return out;
    };
    const auto plain = play(false);
    REQUIRE(plain.size() == 3);
    CHECK(plain[2][2] > 0.05); // strummed, or late
    CHECK(play(true) == plain);
}

TEST_CASE("A chord whose notes all start as late strums from there, for its LENGTH",
          "[midi][plugin][chord-notes][roll]")
{
    const auto type = GENERATE(model::TrackType::Midi, model::TrackType::Plugin, model::TrackType::As1);
    const double strum = GENERATE(40.0, -40.0);
    const int repeats = GENERATE(0, 2);
    CAPTURE(static_cast<int>(type), strum, repeats);
    const auto play = [&](double late) {
        Fx f;
        f.track().type = type;
        if (type == model::TrackType::As1)
            f.track().midi.synthPreset = model::kAs1SynthPreset; // an arpeggio
        ownChord(f);
        auto& p = f.pattern();
        p.setLock({0, 0, LockSlot::Strum, strum});
        if (repeats > 0)
        {
            p.setLock({0, 0, LockSlot::RetriggerCount, static_cast<double>(repeats)});
            f.track().seq.retriggerSpeed = 4; // half a step: longer than the delay
        }
        for (const auto slot : model::kNoteDelaySlots)
            if (late > 0.0)
                p.setLock({0, 0, slot, late});
        Recorder rec(*f.r.e);
        f.install();
        f.r.e->setInstrument(0, 0, &rec);
        f.play();
        f.r.blocks(static_cast<int>(9.0 * kSps / engine::kBlockFrames));
        const auto out = type == model::TrackType::Plugin ? notesOut(rec, f.start) : notesOut(f);
        f.r.e->setInstrument(0, 0, nullptr);
        return out;
    };
    const auto plain = play(0.0), late = play(0.25);
    REQUIRE(plain.size() >= 4);
    CHECK(plain[3].at > 0.05); // strummed
    REQUIRE(late.size() == plain.size());
    for (std::size_t i = 0; i < plain.size(); ++i)
    {
        CAPTURE(i);
        CHECK(late[i].key == plain[i].key);
        CHECK(late[i].velocity == plain[i].velocity);
        CHECK(late[i].at - plain[i].at == Catch::Approx(0.25).margin(0.001));
        // A PLUGIN track's repeat ends the notes before it when it is due, before its own late notes start.
        const bool cut = type == model::TrackType::Plugin && repeats > 0 && plain[i].at < 0.4;
        CHECK(late[i].steps == Catch::Approx(plain[i].steps - (cut ? 0.25 : 0.0)).margin(0.001));
    }
}

TEST_CASE("Where a note was played before QUANTIZE plays nothing: a chord strums on", "[midi][chord-notes][roll]")
{
    const auto play = [](bool remembered) {
        Fx f;
        ownChord(f);
        f.pattern().setLock({0, 0, LockSlot::Strum, 40.0});
        if (remembered)
        {
            model::StepLock l {0, 0, LockSlot::NoteDelay2, 0.0};
            l.takeAt = 55;
            f.pattern().setLock(l);
        }
        f.install();
        f.play();
        f.r.blocks(static_cast<int>(6.0 * kSps / engine::kBlockFrames));
        std::vector<std::array<double, 4>> out;
        for (const auto& n : notesOut(f))
            out.push_back({static_cast<double>(n.key), static_cast<double>(n.velocity), n.at, n.steps});
        return out;
    };
    const auto plain = play(false);
    REQUIRE(plain.size() == 4);
    CHECK(plain[3][2] > 0.1); // strummed
    CHECK(play(true) == plain);
}

TEST_CASE("Own values equal to the step's change nothing a random project sends", "[midi][plugin][midifx][chord-notes]")
{
    // The same project with and without own values that say what the step says: the same MIDI bytes and the same
    // instrument notes, frame for frame, over strums, repeats, loops, MIDI FX, live notes, chokes and a STOP.
    const auto seed = GENERATE(range(1u, 13u));
    std::array<std::vector<std::string>, 2> streams;
    for (int own = 0; own < 2; ++own)
    {
        std::mt19937 rng(seed);
        const auto pick = [&](int lo, int hi) { return lo + static_cast<int>(rng() % static_cast<unsigned>(hi - lo + 1)); };
        Fx f;
        std::vector<std::unique_ptr<Recorder>> recorders;
        for (int t = 0; t < 6; ++t)
        {
            auto& trk = f.track(t);
            trk.type = t % 2 ? model::TrackType::Midi : model::TrackType::Plugin;
            trk.midi.length = 0.25 * pick(1, 10);
            trk.midi.velocity = pick(0, 1) ? 0 : 96;
            trk.seq.retriggerSpeed = pick(0, 5);
            if (t >= 3)
                f.slot(0, static_cast<fxp::Type>(pick(1, 7)), {}, t);
            f.pattern().loops.rate[static_cast<std::size_t>(t)] =
                t == 2 ? model::TrackRate::EighthTriplet : model::TrackRate::Sixteenth;
            for (int i = 0; i < 16; ++i)
            {
                if (pick(0, 9) > 4)
                    continue;
                f.step(i, t);
                const auto lock = [&](LockSlot slot, double v) {
                    f.pattern().setLock({static_cast<std::uint8_t>(i), static_cast<std::uint8_t>(t), slot, v});
                };
                f.pattern().cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(i)].velocity =
                    static_cast<std::uint8_t>(pick(1, 127));
                lock(LockSlot::MidiNote, pick(36, 84));
                for (std::size_t k = 1; k < model::kNoteSlots.size(); ++k)
                    if (pick(0, 2) == 0)
                        lock(model::kNoteSlots[k], pick(-12, 24));
                if (pick(0, 2) == 0)
                    lock(LockSlot::MidiLength, 0.25 * pick(1, 20));
                if (pick(0, 3) == 0)
                    lock(LockSlot::Strum, pick(-40, 40));
                if (pick(0, 4) == 0)
                    lock(LockSlot::RetriggerCount, pick(2, 5));
                for (std::size_t k = 0; own != 0 && k < model::kNoteSlots.size(); ++k)
                {
                    lock(model::kNoteVelSlots[k], 1.0);
                    lock(model::kNoteLenSlots[k], 64.0);
                }
            }
        }
        f.install();
        for (int t = 0; t < 6; t += 2)
        {
            recorders.push_back(std::make_unique<Recorder>(*f.r.e));
            f.r.e->setInstrument(0, t, recorders.back().get());
        }
        f.play();
        for (int b = 0; b < 60; ++b)
        {
            f.r.blocks(20);
            if (pick(0, 7) == 0)
                f.r.press(pick(0, 5), pick(0, 63), pick(1, 127));
            if (pick(0, 9) == 0)
                f.r.press(pick(0, 5), pick(0, 63), 0, engine::notes::NoteSource::Pad, NoteKind::Choke);
        }
        f.r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 0.0});
        f.r.blocks(40);
        auto& lines = streams[static_cast<std::size_t>(own)];
        for (const auto& s : f.r.out)
        {
            lines.push_back(std::to_string(s.at));
            for (const auto byte : s.bytes)
                lines.back() += " " + std::to_string(byte);
        }
        for (const auto& rec : recorders)
            for (const auto& g : rec->got)
                lines.push_back(std::to_string(g.frame) + " " + std::to_string(static_cast<int>(g.e.kind)) + " " +
                                std::to_string(g.e.noteId) + " " + std::to_string(g.e.semitones) + " " +
                                std::to_string(g.e.velocity));
        for (int t = 0; t < 6; t += 2)
            f.r.e->setInstrument(0, t, nullptr);
    }
    REQUIRE(streams[0].size() > 200);
    CHECK(streams[0] == streams[1]);
}

namespace
{
// An instrument that keeps its open notes: each On has an id of its own, each Off ends one of them.
class Ledger final : public engine::sources::InstrumentSource
{
public:
    void push(const engine::notes::NoteEvent& e) noexcept override
    {
        const auto it = std::find(open.begin(), open.end(), e.noteId);
        if (e.kind == NoteKind::On)
        {
            doubled += it != open.end() ? 1 : 0;
            open.push_back(e.noteId);
            ++started;
        }
        else if (e.kind == NoteKind::Off || (e.kind == NoteKind::Choke && e.noteId != engine::notes::kNoNote))
        {
            if (it != open.end())
                open.erase(it);
            else
                ++strays;
        }
        else if (e.kind == NoteKind::AllOff || e.kind == NoteKind::Choke)
            open.clear();
    }
    void allNotesOff(int) noexcept override { open.clear(); }
    bool render(const engine::BlockContext&, float*, float*) noexcept override { return false; }
    bool sounding() const noexcept override { return ! open.empty(); }
    std::vector<std::int32_t> open;
    int started = 0, strays = 0, doubled = 0;
};
} // namespace

TEST_CASE("No note of a chord with own lengths hangs or ends twice, whatever cuts it short",
          "[midi][plugin][midifx][chord-notes]")
{
    // Random chords with own values on PLUGIN and MIDI tracks, straight, through MIDI FX, strummed, repeated and on
    // their own grid, under pads, chokes, STOP, PLAY, locates, tempo changes, pattern and scene switches, track
    // exchanges and replaced plug-ins.
    const auto seed = GENERATE(range(1u, 25u));
    const bool chains = seed % 2 == 0;
    CAPTURE(seed);
    std::mt19937 rng(seed);
    const auto pick = [&](int lo, int hi) { return lo + static_cast<int>(rng() % static_cast<unsigned>(hi - lo + 1)); };
    constexpr int kUsed = 6;
    Fx f;
    for (int s = 0; s < 2; ++s)
    {
        auto& scene = f.p->scenes[static_cast<std::size_t>(s)];
        for (int t = 0; t < kUsed; ++t)
        {
            auto& trk = scene.tracks[static_cast<std::size_t>(t)];
            trk.type = t < 4 ? model::TrackType::Plugin : model::TrackType::Midi;
            trk.midi.length = 0.25 * pick(1, 24);
            trk.seq.retriggerSpeed = pick(0, 5);
            if (chains && pick(0, 1) == 0)
            {
                auto& slot = trk.midiFx[0];
                const auto type = static_cast<fxp::Type>(pick(1, 7));
                slot.type = static_cast<int>(type);
                const auto d = fxp::defaults(type);
                std::copy(d.begin(), d.begin() + fxp::kValues, slot.values.begin());
            }
            for (int q = 0; q < 2; ++q)
            {
                auto& pat = scene.patterns[static_cast<std::size_t>(q)];
                if (pick(0, 3) == 0)
                    pat.loops.rate[static_cast<std::size_t>(t)] = model::TrackRate::EighthTriplet;
                for (int i = 0; i < 16; ++i)
                {
                    if (pick(0, 2) == 0)
                        continue;
                    pat.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(i)].trig = model::Trig::Full;
                    const auto lock = [&](LockSlot slot, double v) {
                        pat.setLock({static_cast<std::uint8_t>(i), static_cast<std::uint8_t>(t), slot, v});
                    };
                    for (std::size_t k = 1; k < model::kNoteSlots.size(); ++k)
                        if (pick(0, 1) == 0)
                            lock(model::kNoteSlots[k], pick(-12, 12));
                    if (pick(0, 3) == 0)
                        lock(LockSlot::Strum, pick(-40, 40));
                    if (pick(0, 3) == 0)
                        lock(LockSlot::RetriggerCount, pick(2, 6));
                    for (std::size_t k = 0; k < model::kNoteSlots.size(); ++k)
                    {
                        if (pick(0, 1) == 0)
                            lock(model::kNoteLenSlots[k], 0.25 * pick(1, 12));
                        if (pick(0, 1) == 0)
                            lock(model::kNoteVelSlots[k], 0.01 * pick(1, 100));
                    }
                }
            }
        }
    }
    std::vector<const engine::seq::PatternData*> built;
    for (int s = 0; s < 2; ++s)
    {
        f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, s, f.r.e->fx()));
        for (int q = 0; q < 2; ++q)
        {
            built.push_back(
                engine::seq::buildPattern(f.p->scenes[static_cast<std::size_t>(s)].patterns[static_cast<std::size_t>(q)]));
            f.r.e->sequencer().install(s, q, built.back());
        }
    }
    std::vector<std::unique_ptr<Ledger>> plugins, gone;
    for (int s = 0; s < 2; ++s)
        for (int t = 0; t < 4; ++t)
        {
            plugins.push_back(std::make_unique<Ledger>());
            f.r.e->setInstrument(s, t, plugins.back().get());
        }
    f.r.e->switcher().setUnit(model::QuantizeUnit::Beat);
    const auto command = [&](engine::TransportCmd::Kind kind, double value) {
        f.r.e->transport().command(engine::TransportCmd {kind, value});
    };
    f.r.play(150.0);
    int held = -1;
    const auto lift = [&] {
        engine::notes::LiveNote n;
        n.track = n.pad = static_cast<std::uint8_t>(held);
        if (held >= 0)
            f.r.e->router().pushLive(n);
        held = -1;
    };
    for (int b = 0; b < 400; ++b)
    {
        f.r.blocks(pick(1, 16));
        switch (pick(0, 23))
        {
            case 0: command(engine::TransportCmd::Stop, 0.0); break;
            case 1:
            case 2: command(engine::TransportCmd::Play, 0.0); break;
            case 3: command(engine::TransportCmd::Locate, 0.25 * pick(0, 15)); break;
            case 4: command(engine::TransportCmd::SetTempo, pick(60, 240)); break;
            case 5: f.r.e->switcher().request(pick(0, 1), pick(0, 1)); break;
            case 6:
                f.r.press(pick(0, kUsed - 1), pick(0, 63), 0, engine::notes::NoteSource::Pad, NoteKind::Choke);
                break;
            case 7:
                if (held >= 0)
                    lift();
                else
                {
                    held = pick(0, kUsed - 1);
                    engine::notes::LiveNote n;
                    n.track = n.pad = static_cast<std::uint8_t>(held);
                    n.velocity = 90;
                    f.r.e->router().pushLive(n);
                }
                break;
            case 8:
                if (held < 0)
                    f.r.e->exchangeTracks(f.r.e->currentScene(), pick(0, 1), pick(2, 3));
                break;
            case 9:
            {
                gone.push_back(std::make_unique<Ledger>());
                auto* old = f.r.e->sources().instrument(1);
                for (auto& plugin : plugins)
                    if (plugin.get() == old)
                    {
                        std::swap(plugin, gone.back());
                        f.r.e->setInstrument(f.r.e->currentScene(), 1, plugin.get());
                        break;
                    }
                break;
            }
            default: break;
        }
    }
    lift();
    command(engine::TransportCmd::Stop, 0.0);
    f.r.blocks(2);
    command(engine::TransportCmd::HardStop, 0.0);
    f.r.blocks(1500); // past every note's length on the MIDI out
    int started = 0;
    for (const auto& plugin : plugins)
    {
        started += plugin->started;
        CHECK(plugin->open.empty());
        CHECK(plugin->doubled == 0);
        if (! chains) // (a chain's Off may come after a switch or another plug-in has ended the note)
            CHECK(plugin->strays == 0);
    }
    CHECK(started > 100);
    CHECK(f.r.e->sources().pluginNotesHeld() == 0);
    CHECK(f.r.midi().out().soundingCount() == 0);
    for (int s = 0; s < 2; ++s)
    {
        for (int t = 0; t < 4; ++t)
            f.r.e->setInstrument(s, t, nullptr);
        for (int q = 0; q < 2; ++q)
            f.r.e->sequencer().install(s, q, nullptr);
    }
    for (const auto* d : built)
        engine::seq::destroyPattern(d);
}

namespace
{
constexpr int kSwing = 60;                // a fifth of a step
constexpr double kLate = kSwing / 300.0;  // as model::musictime::kSwingPerStep

// A project whose steps swing, in stock's timing or DriftOS's own.
void swings(Fx& f, bool stock)
{
    if (stock)
    {
        f.p->origin.format = "sp16-prj";
        f.p->origin.sourceVersion = 3;
    }
    REQUIRE(f.p->origin.usesStockTiming() == stock);
    f.r.e->sequencer().setSwing(kSwing);
}

struct Span // a note at the MIDI out, in steps from PLAY
{
    int key;
    double on, off;
};
std::vector<Span> spansOf(const Fx& f)
{
    std::vector<Span> v;
    const auto at = [&f](const miditest::Sent& m) { return static_cast<double>(m.frame - f.start) / kSps; };
    for (const auto& m : f.r.out)
    {
        const int kind = m.bytes[0] & 0xF0;
        if (m.port != 0 || (kind != 0x90 && kind != 0x80))
            continue;
        if (kind == 0x90 && m.bytes[2] > 0)
            v.push_back({m.bytes[1], at(m), -1.0});
        else
            for (auto& n : v)
                if (n.key == m.bytes[1] && n.off < 0.0)
                    n.off = at(m);
    }
    return v;
}
constexpr double kFrame = 1.01 / kSps; // each time is rounded down to a frame
} // namespace

TEST_CASE("The notes of a stock project's swung steps end on the straight grid at the MIDI out",
          "[midifx][midi][stock-midi-gate]")
{
    using model::LockSlot;
    const auto type = GENERATE(model::TrackType::Midi, model::TrackType::As1);
    const bool stock = GENERATE(true, false);
    const bool chain = GENERATE(false, true); // through MIDI FX
    CAPTURE(static_cast<int>(type), stock, chain);
    Fx f;
    f.track().type = type;
    if (chain)
        f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    struct Case
    {
        int step;
        double length;
        double sounds; // from its start, in stock's timing
    };
    constexpr std::array cases {Case {0, 1.0, 1.0}, Case {3, 1.0, 1.0 - kLate}, Case {5, 2.5, 2.5 - kLate},
                                Case {8, 2.5, 2.5}, Case {11, 0.25, 0.25 - kLate}};
    for (const auto& c : cases)
    {
        f.step(c.step);
        if (c.length != 1.0)
            f.pattern().setLock({static_cast<std::uint8_t>(c.step), 0, LockSlot::MidiLength, c.length});
    }
    swings(f, stock);
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(13.0 * kSps / engine::kBlockFrames));
    const auto notes = spansOf(f);
    REQUIRE(notes.size() == cases.size());
    for (std::size_t i = 0; i < cases.size(); ++i)
    {
        const auto& c = cases[i];
        CAPTURE(c.step);
        CHECK(notes[i].on == Catch::Approx(c.step + (c.step % 2 != 0 ? kLate : 0.0)).margin(kFrame));
        CHECK(notes[i].off - notes[i].on == Catch::Approx(stock ? c.sounds : c.length).margin(kFrame));
    }
    // The sequencer's own release, which a plug-in would get, is the same.
    const auto heard = f.r.heard(0);
    for (const auto& on : heard)
        if (on.e.kind == NoteKind::On)
        {
            const auto off = std::ranges::find_if(heard, [&](const auto& h) {
                return h.e.kind == NoteKind::Off && h.e.noteId == on.e.noteId;
            });
            REQUIRE(off != heard.end());
            const double at = static_cast<double>(off->frame - f.start) / kSps;
            CHECK(std::ranges::any_of(notes, [&](const Span& n) { return std::abs(n.off - at) <= kFrame; }));
        }
}

TEST_CASE("A LENGTH that SWING would use up sounds in full from the late start at the MIDI out",
          "[midifx][midi][stock-midi-gate]")
{
    Fx f;
    f.track().midi.length = 0.25;
    f.step(1);
    swings(f, true);
    f.r.e->sequencer().setSwing(100); // a third of a step
    f.install();
    f.play();
    f.r.blocks(static_cast<int>(3.0 * kSps / engine::kBlockFrames));
    const auto notes = spansOf(f);
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].on == Catch::Approx(1.0 + 1.0 / 3.0).margin(kFrame));
    CHECK(notes[0].off - notes[0].on == Catch::Approx(0.25).margin(kFrame));
}

TEST_CASE("Chords, strums and repeats of a stock project's swung step keep to the straight grid too",
          "[midifx][midi][stock-midi-gate]")
{
    using model::LockSlot;
    const bool stock = GENERATE(true, false);
    CAPTURE(stock);
    const double late = stock ? kLate : 0.0; // what LENGTH loses
    {
        Fx f; // a note of the chord with a LENGTH of its own, and one with a start of its own
        f.track().midi.notes = {60, 4, 7, 0};
        f.track().midi.length = 2.0;
        f.step(3);
        f.pattern().setLock({3, 0, model::kNoteLenSlots[1], 1.5});
        f.pattern().setLock({3, 0, model::kNoteDelaySlots[2], 0.5});
        swings(f, stock);
        f.install();
        f.play();
        f.r.blocks(static_cast<int>(7.0 * kSps / engine::kBlockFrames));
        const auto notes = spansOf(f);
        REQUIRE(notes.size() == 3);
        CHECK(notes[0].off - notes[0].on == Catch::Approx(2.0 - late).margin(kFrame));
        CHECK(notes[1].off - notes[1].on == Catch::Approx(1.5 - late).margin(kFrame));
        CHECK(notes[2].on == Catch::Approx(3.5 + kLate).margin(kFrame));
        CHECK(notes[2].off - notes[2].on == Catch::Approx(2.0 - late).margin(kFrame));
    }
    {
        Fx f; // a strum
        f.track().midi.notes = {60, 4, 7, 0};
        f.track().midi.strum = 4;
        f.step(3);
        swings(f, stock);
        f.install();
        f.play();
        f.r.blocks(static_cast<int>(6.0 * kSps / engine::kBlockFrames));
        const auto notes = spansOf(f);
        REQUIRE(notes.size() == 3);
        CHECK(notes[2].on > notes[0].on);
        for (const auto& n : notes)
            CHECK(n.off - n.on == Catch::Approx(1.0 - late).margin(kFrame));
    }
    {
        Fx f; // repeats: the last one has nothing after it to end it sooner
        f.step(3);
        f.pattern().cells[0][3].retrig = 3;
        swings(f, stock);
        f.install();
        f.play();
        f.r.blocks(static_cast<int>(8.0 * kSps / engine::kBlockFrames));
        const auto notes = spansOf(f);
        REQUIRE(notes.size() == 3);
        CHECK(notes[2].off - notes[2].on == Catch::Approx(1.0 - late).margin(kFrame));
    }
}

TEST_CASE("Notes To plays two parts on one instrument and releases only the changed route", "[midifx][midi][parts]")
{
    Fx f;
    Recorder rec(*f.r.e);
    f.track(1).type = model::TrackType::Plugin;
    f.track(2).type = model::TrackType::Midi;
    f.track().midi.notesTo = base::part(2, 6);
    f.track(2).midi.notesTo = base::part(2, 16);
    f.track(2).midi.notes[0] = 64;
    f.install();
    f.r.e->setInstrument(0, 1, &rec);
    f.r.press(0, 3);
    f.r.press(2, 7);
    f.r.blocks(1);
    const auto on = rec.of(NoteKind::On);
    REQUIRE(on.size() == 2);
    CHECK(on[0].e.channel == 5);
    CHECK(on[0].e.frame == 3);
    CHECK(on[1].e.channel == 15);
    CHECK(on[1].e.semitones == 4);
    CHECK(on[0].e.noteId != on[1].e.noteId);
    CHECK(f.ons().empty());
    f.track().midi.notesTo = 0;
    f.r.e->setMidiControls(0, 0, engine::scene::trackImageOf(f.track()));
    f.r.blocks(1);
    REQUIRE(rec.of(NoteKind::Off).size() == 1);
    CHECK(rec.of(NoteKind::Off)[0].e.noteId == on[0].e.noteId);
    f.r.press(0);
    f.r.blocks(100);
    const auto off = rec.of(NoteKind::Off);
    REQUIRE(off.size() == 2);
    CHECK(off[1].e.channel == 15);
    CHECK(off[1].e.noteId == on[1].e.noteId);
    CHECK(f.ons().size() == 1);
    f.r.e->setInstrument(0, 1, nullptr);
}

TEST_CASE("Notes To follows the source effects without a connected port and silences missing or cyclic parts",
          "[midifx][midi][parts]")
{
    Fx f;
    Recorder rec(*f.r.e);
    f.track(1).type = model::TrackType::Plugin;
    f.track().midi.notesTo = base::part(2, 8);
    f.slot(0, fxp::Type::Pitch, {{fxp::pitch::Transpose, 12}});
    f.step(0);
    f.install();
    f.r.press(0);
    f.r.blocks(1);
    CHECK(f.ons().empty());
    f.r.e->setInstrument(0, 1, &rec);
    f.track(1).midi.pluginThru = 1;
    f.r.e->setMidiControls(0, 1, engine::scene::trackImageOf(f.track(1)));
    f.r.press(0);
    f.r.blocks(1);
    CHECK(rec.of(NoteKind::On).empty());
    CHECK(f.ons().empty());
    f.r.midi().hub().setOutputMask(0);
    f.track(1).midi.pluginThru = 0;
    f.r.e->setMidiControls(0, 1, engine::scene::trackImageOf(f.track(1)));
    f.play();
    f.r.blocks(100);
    const auto on = rec.of(NoteKind::On);
    REQUIRE(on.size() == 1);
    CHECK(on[0].e.channel == 7);
    CHECK(on[0].e.semitones == 12);
    CHECK(rec.of(NoteKind::Off).size() == 1);
    f.r.e->setInstrument(0, 1, nullptr);
}

TEST_CASE("Scene switches replace the active part without carrying the capture arm or leaking hardware notes",
          "[midi][parts]")
{
    Fx f;
    Recorder first(*f.r.e), second(*f.r.e);
    f.track(1).type = model::TrackType::Plugin;
    f.track().midi.notesTo = base::part(2, 4);
    f.install();
    f.r.e->setInstrument(0, 1, &first);
    auto& next = f.p->scenes[1].tracks;
    next[0].type = model::TrackType::Midi;
    next[0].midi.notesTo = base::part(3, 13);
    next[2].type = model::TrackType::Plugin;
    f.r.e->installScene(*engine::scene::buildSceneImage(*f.p, 1, f.r.e->fx()));
    f.r.e->setInstrument(1, 2, &second);
    f.r.midi().armCapture(0, 1, 3);
    f.r.press(0);
    f.r.blocks(1);
    REQUIRE(first.of(NoteKind::On).size() == 1);
    CHECK(first.of(NoteKind::On)[0].e.channel == 3);
    CHECK(f.r.midi().captureMode(1) == 3);
    f.r.e->switcher().request(1, 0);
    f.r.blocks(2);
    REQUIRE(f.r.e->switcher().state().scene == 1);
    CHECK(f.r.midi().captureMode(1) == 0);
    f.r.press(0);
    f.r.blocks(1);
    REQUIRE(second.of(NoteKind::On).size() == 1);
    CHECK(second.of(NoteKind::On)[0].e.channel == 12);
    CHECK(first.of(NoteKind::On).size() == 1);
    CHECK(f.ons().empty());
    f.r.e->setInstrument(0, 1, nullptr);
    f.r.e->setInstrument(1, 2, nullptr);
}
